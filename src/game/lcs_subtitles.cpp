#include "game/lcs_subtitles.h"
#include "ui/diag_overlay.h"

#include "cpu/callbacks.h"
#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"
#include "game/lcs_hud_layout.h"
#include "game/lcs_prompts.h"
#include "game/lcs_trainer.h"
#include "graphics/render_bridge.h"
#include "input/pc_controls.h"
#include "settings/settings.h"
#include "ui/ui_assets.h"
#include "ui/ui_theme.h"
#include "vfs/logical_fs.h"

#include "imgui.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <mutex>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

#if defined(LCS_PLATFORM_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include "core/win32_compat.h"
#endif

namespace lcs::subtitles {
namespace {

constexpr uint64_t kGotFontInitPerFrameRva = 0x802b60ULL; // CFont::InitPerFrame()
constexpr uint64_t kGotFontPrintStringRva  = 0x8030b8ULL; // CFont::PrintString(float, float, uint16_t*, int*)
constexpr uint64_t kGotFontDetailsRva      = 0x7fbbd8ULL; // CFont::Details*
constexpr uint64_t kGotDrawBordersRva      = 0x801d68ULL; // CCamera::DrawBordersForWideScreen()
constexpr uint64_t kBordersWideCheckRva    = 0x327f88ULL; // DrawBordersForWideScreen: cbnz m_PrefsUseWideScreen -> no bars

constexpr uint64_t kRaHudCutsceneSub  = 0x4818a4ULL; // CHud::Draw letterbox subtitle
constexpr uint64_t kRaHudGameplaySub  = 0x4817ecULL; // CHud::Draw gameplay subtitle
constexpr uint64_t kRaFadeCutsceneSub = 0x484aacULL; // CHud::DrawAfterFade letterbox subtitle
constexpr uint64_t kRaFadeGameplaySub = 0x484bc4ULL; // CHud::DrawAfterFade gameplay subtitle
constexpr uint64_t kRaHelpBox         = 0x481dc4ULL; // CHud::Draw tutorial help box

struct QueuedText {
    bool is_help_box = false;
    bool is_cutscene = false;
    float x = 320.0f;
    float y = 397.0f;
    float alpha = 1.0f;
    float bg_alpha = 0.0f;
    std::string raw_tagged;
};

struct ColorSeg {
    enum class Kind { Text, Token, NewLine };
    Kind kind = Kind::Text;
    std::string text;
    ImU32 color = IM_COL32(220, 220, 220, 255);
};

std::mutex g_sub_mutex;
std::vector<QueuedText> g_sub_queue;
bool g_letterbox_active = false;
std::string g_debug_help;  // debug_queue_help: a help text the rig shows
std::string g_debug_sub;   // debug_queue_subtitle
std::chrono::steady_clock::time_point g_debug_help_until{};

// Other CHud texts redrawn in Oswald where the game places them, with its alignment, scale,
// colour and drop shadow (CFont::Details). Positions are the game's 640x448 virtual canvas.
struct HudText {
    float x = 0.0f, y = 0.0f;
    float scale_x = 1.0f, scale_y = 1.0f;
    float wrap_w = 0.0f;  // centred texts wrap at this virtual width (0: one line)
    int align = 0;        // 0 left, 1 centre, 2 right
    int style = 1;        // CFont style: 0 the title font, 1 the HUD / subtitle font
    ImU32 color = 0;
    uint8_t alpha = 255;
    float shadow = 0.0f;  // drop shadow offset (virtual px)
    ImU32 shadow_color = 0;
    std::string raw_tagged;
    uint64_t ra = 0;      // CFont::PrintString return address (classify_hud_ra)
};
std::vector<HudText> g_hud_queue;

// COnscreenTimer labels (clock, counter, bar counter): right-aligned by the game at the value's
// left edge measured in its bitmap font, so with Oswald they sit at ragged x. Drawn in one column.
bool is_timer_label_ra(uint64_t ra_rva) {
    return ra_rva == 0x480a08ULL || ra_rva == 0x480b44ULL || ra_rva == 0x4806d8ULL;
}

// CFont::PrintString return addresses of those texts, found with the rig
// (LCS_DIAG_HUDTIMER=1: COnscreenTimer::AddClock / AddCounter and CMessages::AddBigMessage 0..8).
enum class HudKind { None, Line, Wrapped, Pricedown };
HudKind classify_hud_ra(uint64_t ra_rva) {
    switch (ra_rva) {
    case 0x480908ULL:  // COnscreenTimer clock value ("0:58"), right-justified left of the HUD
    case 0x480a08ULL:  // clock label
    case 0x481080ULL:  // counter value ("7/10")
    case 0x480b44ULL:  // counter label ("Nível")
    case 0x4806d8ULL:  // bar counter label
    case 0x485414ULL:  // CHud::DrawAfterFade big message style 1: the mission title, bottom right
        return HudKind::Line;
    case 0x484e7cULL:  // big message styles 3, 4 and 5: side-mission messages, centred
    case 0x484f54ULL:
    case 0x4851acULL:
    case 0x481efcULL:  // big message style 7: an odd job's line under "Mission over" ("Taxi mission cancelled")
        return HudKind::Wrapped;
    case 0x482614ULL:  // big message style 0 ("Missão cumprida"), Pricedown, centred
    case 0x48273cULL:  // big message style 2 ("Wasted" / "Busted"), Pricedown, centred
        return HudKind::Pricedown;
    default:
        return HudKind::None;
    }
}
float g_letterbox_top_frac = 0.8973f;
uint64_t g_load_bias = 0;
uint64_t g_using_japanese_addr = 0;
uint64_t g_using_russian_addr  = 0;
std::vector<uint32_t> g_jp_met_table;
std::vector<uint32_t> g_ru_met_table;

std::vector<uint32_t> load_font_met_table(const char* rel_path) {
    std::vector<uint32_t> table;
    char resolved[1024]{};
    const char* phys = lcs::vfs::LogicalFS::instance().resolve_bundle_path(
        rel_path, resolved, sizeof(resolved));
    std::string path = (phys && *phys) ? std::string(phys)
                                       : (std::string("assets/ipad/") + rel_path);
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        const std::string fallback = std::string("assets/ipad/") + rel_path;
        if (path != fallback) ifs.open(fallback);
    }
    if (!ifs.is_open()) {
        std::cerr << "  [Subtitles] Failed to load font MET table: " << rel_path << "\n";
        return table;
    }
    std::string line;
    for (int i = 0; i < 3 && std::getline(ifs, line); ++i) {}
    while (std::getline(ifs, line)) {
        const char* p = line.c_str();
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) continue;
        char* endp = nullptr;
        const unsigned long cp = std::strtoul(p, &endp, 10);
        if (endp != p) {
            table.push_back(static_cast<uint32_t>(cp));
        }
    }
    std::cout << "  [Subtitles] Loaded MET table " << rel_path
              << " (" << table.size() << " glyphs).\n";
    return table;
}

bool is_japanese_active() {
    return g_using_japanese_addr &&
           (*reinterpret_cast<const uint8_t*>(g_using_japanese_addr) != 0);
}

bool is_russian_active() {
    return g_using_russian_addr &&
           (*reinterpret_cast<const uint8_t*>(g_using_russian_addr) != 0);
}

// Returns the camera for the game to draw its bars, or 0 not to (display.cutscene_bars).
uint64_t handle_draw_borders(const uint64_t* args) {
    if (!args || !args[0] || !g_load_bias) return args ? args[0] : 0;
    if (!lcs::settings::get().cutscene_bars) return 0;
    const float red = *reinterpret_cast<const float*>(args[0] + 0x154ULL);
    // Exact formula from CCamera::DrawBordersForWideScreen (0x327ff4..0x32801c):
    // top_y_448 = (-red / 100.0f) * 224.0f + 448.0f - 46.0f
    const float top_y_448 = (-red / 100.0f) * 224.0f + 402.0f;
    const float top_frac = std::clamp(top_y_448 / 448.0f, 0.50f, 0.92f);
    std::lock_guard<std::mutex> lk(g_sub_mutex);
    g_letterbox_active = true;
    g_letterbox_top_frac = top_frac;
    return args[0];
}

void patch_bytes(lcs::cpu::DynarmicCore& cpu, uint64_t guest_va, const void* src, size_t sz) {
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
    DWORD old_prot = 0;
    auto* dst = reinterpret_cast<void*>(guest_va);
    VirtualProtect(dst, sz, PAGE_EXECUTE_READWRITE, &old_prot);
    std::memcpy(dst, src, sz);
    VirtualProtect(dst, sz, old_prot, &old_prot);
#else
    std::memcpy(reinterpret_cast<void*>(guest_va), src, sz);
#endif
    cpu.invalidate_cache(guest_va, sz);
}

uint64_t patch_got(lcs::cpu::DynarmicCore& cpu, uint64_t load_bias, uint64_t got_rva, uint64_t target,
                   const lcs::cpu::ElfImage& image, const char* sym) {
    const uint64_t slot_va = load_bias + got_rva;
    uint64_t orig = *reinterpret_cast<const uint64_t*>(slot_va);
    if (!orig && sym) orig = image.find_symbol(sym);
    patch_bytes(cpu, slot_va, &target, sizeof(uint64_t));
    return orig;
}

void append_utf8_cp(std::string& out, uint32_t cp) {
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

uint32_t decode_rockstar_cp(uint16_t code) {
    // Same Rockstar LCS font1.png Latin-1 extended table used in lcs_trainer.cpp
    static constexpr uint32_t kMap[96] = {
        0x00C0,0x00C1,0x00C2,0x00C3,0x00C4,0x00C5,0x00C6,0x00C7,0x00C8,0x00C9,0x00CA,0x00CB,0x00CC,0x00CD,0x00CE,0x00CF,
        0x00D0,0x00D1,0x00D2,0x00D3,0x00D4,0x00D5,0x00D6,0x00D7,0x00D8,0x00D9,0x00DA,0x00DB,0x00DC,0x00DD,0x00DE,0x00DF,
        0x00E0,0x00E1,0x00E2,0x00E3,0x00E4,0x00E5,0x00E6,0x00E7,0x00E8,0x00E9,0x00EA,0x00EB,0x00EC,0x00ED,0x00EE,0x00EF,
        0x00F0,0x00F1,0x00F2,0x00F3,0x00F4,0x00F5,0x00F6,0x00F7,0x00F8,0x00F9,0x00FA,0x00FB,0x00FC,0x00FD,0x00FE,0x00FF,
        0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,
        0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x00A1,0x00BF,0x0020,0x2122,0x0020,0x0020,0x0020,0x0020,0x0020,
    };
    if (code >= 0x80u && code < 0xE0u) {
        return kMap[code - 0x80u];
    }
    if (code == 0x2019u || code == 0x2018u) return '\'';
    if (code == 0x201Cu || code == 0x201Du) return '"';
    if (code == 0x2026u) return '.';
    return code;
}

bool decode_u16_preserve_tags(const uint16_t* u16, std::string& out_utf8, bool& out_has_cjk) {
    out_utf8.clear();
    out_has_cjk = false;
    if (!u16) return false;

    const std::vector<uint32_t>* met_table = nullptr;
    if (is_japanese_active() && !g_jp_met_table.empty()) {
        met_table = &g_jp_met_table;
        out_has_cjk = true;
    } else if (is_russian_active() && !g_ru_met_table.empty()) {
        met_table = &g_ru_met_table;
    }

    for (int i = 0; i < 1024 && u16[i] != 0; ++i) {
        const uint16_t ch = u16[i];
        uint32_t cp = 0;
        if (met_table && ch >= 0x20u && static_cast<size_t>(ch - 0x20u) < met_table->size()) {
            cp = (*met_table)[ch - 0x20u];
        } else if (ch >= 0x3000u) {
            out_has_cjk = true;
            cp = ch;
        } else {
            cp = decode_rockstar_cp(ch);
        }
        if (cp >= 0x3000u) {
            out_has_cjk = true;
        }
        append_utf8_cp(out_utf8, cp);
    }
    return !out_utf8.empty();
}

ImU32 gta_tag_color(char c, ImU32 base_col, bool force_white, uint8_t alpha) {
    if (force_white) {
        return IM_COL32(245, 245, 247, alpha);
    }
    switch (std::tolower(static_cast<unsigned char>(c))) {
        case 'r': return IM_COL32(228, 56, 56, alpha);
        case 'g': return IM_COL32(72, 200, 96, alpha);
        case 'b': return IM_COL32(92, 165, 240, alpha);
        case 'y': return IM_COL32(245, 198, 66, alpha);
        case 'p': return IM_COL32(198, 128, 245, alpha);
        case 'o': return IM_COL32(245, 146, 58, alpha);
        case 'h': return IM_COL32(255, 255, 255, alpha);
        case 'l': return IM_COL32(30, 30, 30, alpha);
        case 'w':
        case 's': return IM_COL32(236, 236, 240, alpha);
        default:  return (base_col & 0x00FFFFFFu) | (static_cast<ImU32>(alpha) << 24);
    }
}

std::vector<ColorSeg> parse_tagged_segments(const std::string& raw, ImU32 base_col, bool force_white, uint8_t alpha) {
    std::vector<ColorSeg> out;
    ImU32 cur_col = force_white ? IM_COL32(245, 245, 247, alpha)
                                : ((base_col & 0x00FFFFFFu) | (static_cast<ImU32>(alpha) << 24));
    std::string buf;
    auto flush_text = [&]() {
        if (!buf.empty()) {
            out.push_back({ColorSeg::Kind::Text, std::move(buf), cur_col});
            buf.clear();
        }
    };
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '~') {
            const size_t close = raw.find('~', i + 1);
            if (close != std::string::npos && close - i <= 4) {
                const std::string tag = raw.substr(i + 1, close - i - 1);
                if (tag == "n" || tag == "N") {
                    flush_text();
                    out.push_back({ColorSeg::Kind::NewLine, {}, cur_col});
                } else if (tag == "X") {
                    flush_text();
                    out.push_back({ColorSeg::Kind::Token, "CROSS", cur_col});
                } else if (tag == "O") {
                    flush_text();
                    out.push_back({ColorSeg::Kind::Token, "CIRCLE", cur_col});
                } else if (tag == "S") {
                    flush_text();
                    out.push_back({ColorSeg::Kind::Token, "SQUARE", cur_col});
                } else if (tag == "T") {
                    flush_text();
                    out.push_back({ColorSeg::Kind::Token, "TRIANGLE", cur_col});
                } else if (tag.size() == 1) {
                    flush_text();
                    cur_col = gta_tag_color(tag[0], base_col, force_white, alpha);
                }
                i = close;
                continue;
            }
        }
        if (raw[i] == ':' && i + 1 < raw.size() && raw[i + 1] == ':') {
            const size_t close = raw.find("::", i + 2);
            if (close != std::string::npos && close > i + 2 && close - (i + 2) <= 24) {
                flush_text();
                out.push_back({ColorSeg::Kind::Token, raw.substr(i + 2, close - (i + 2)), cur_col});
                i = close + 1;
                continue;
            }
        }
        if (raw[i] == '\n') {
            flush_text();
            out.push_back({ColorSeg::Kind::NewLine, {}, cur_col});
            continue;
        }
        buf.push_back(raw[i]);
    }
    flush_text();
    return out;
}

std::vector<ColorSeg> tokenize_words(const std::vector<ColorSeg>& segs) {
    auto utf8_char_len = [](const std::string& txt, size_t idx) -> size_t {
        const unsigned char b = static_cast<unsigned char>(txt[idx]);
        if (b < 0x80u) return 1;
        if ((b & 0xE0u) == 0xC0u) return (idx + 1 < txt.size()) ? 2 : 1;
        if ((b & 0xF0u) == 0xE0u) return (idx + 2 < txt.size()) ? 3 : 1;
        if ((b & 0xF8u) == 0xF0u) return (idx + 3 < txt.size()) ? 4 : 1;
        return 1;
    };
    auto is_break_after_cjk = [&](const std::string& txt, size_t idx, size_t clen) -> bool {
        // Split 3-byte UTF-8 CJK characters (U+3000..U+FFFF: lead byte >= 0xE3)
        // so Japanese sentences without spaces wrap cleanly inside help boxes & subtitles.
        return clen >= 3 && static_cast<unsigned char>(txt[idx]) >= 0xE3u;
    };
    auto is_cjk_trailing_punct = [&](const std::string& txt, size_t idx, size_t clen) -> bool {
        if (clen == 1) {
            const char c = txt[idx];
            return c == '.' || c == ',' || c == '!' || c == '?' || c == ')' || c == ']';
        }
        if (clen == 3 && static_cast<unsigned char>(txt[idx]) == 0xE3u &&
            static_cast<unsigned char>(txt[idx + 1]) == 0x80u) {
            // U+3001 (、), U+3002 (。), U+300D (」), U+300F (』)
            const unsigned char b2 = static_cast<unsigned char>(txt[idx + 2]);
            return b2 == 0x81u || b2 == 0x82u || b2 == 0x8Du || b2 == 0x8Fu;
        }
        if (clen == 3 && static_cast<unsigned char>(txt[idx]) == 0xEFu &&
            static_cast<unsigned char>(txt[idx + 1]) == 0xBCu) {
            // U+FF01 (！), U+FF09 (）), U+FF0C (，), U+FF0E (．), U+FF1F (？)
            const unsigned char b2 = static_cast<unsigned char>(txt[idx + 2]);
            return b2 == 0x81u || b2 == 0x89u || b2 == 0x8Cu || b2 == 0x8Eu || b2 == 0x9Fu;
        }
        return false;
    };

    std::vector<ColorSeg> words;
    for (const auto& s : segs) {
        if (s.kind != ColorSeg::Kind::Text) {
            words.push_back(s);
            continue;
        }
        size_t pos = 0;
        while (pos < s.text.size()) {
            if (s.text[pos] == ' ') {
                size_t end = pos;
                while (end < s.text.size() && s.text[end] == ' ') ++end;
                words.push_back({ColorSeg::Kind::Text, " ", s.color});
                pos = end;
                continue;
            }
            const size_t clen = utf8_char_len(s.text, pos);
            if (is_break_after_cjk(s.text, pos, clen)) {
                size_t end = pos + clen;
                while (end < s.text.size()) {
                    const size_t nlen = utf8_char_len(s.text, end);
                    if (!is_cjk_trailing_punct(s.text, end, nlen)) break;
                    end += nlen;
                }
                words.push_back({ColorSeg::Kind::Text, s.text.substr(pos, end - pos), s.color});
                pos = end;
            } else {
                size_t end = pos;
                while (end < s.text.size() && s.text[end] != ' ') {
                    const size_t nlen = utf8_char_len(s.text, end);
                    if (is_break_after_cjk(s.text, end, nlen)) break;
                    end += nlen;
                }
                if (end == pos) end = pos + clen;
                words.push_back({ColorSeg::Kind::Text, s.text.substr(pos, end - pos), s.color});
                pos = end;
            }
        }
    }
    return words;
}

int active_prompt_platform_for_hud() {
    const int manual = lcs::settings::get().button_prompts;
    if (manual == 2) return 1; // PlayStation
    if (manual == 3) return 0; // Xbox
    if (manual == 4) return 3; // Keyboard & Mouse
    using Dev = lcs::game::PromptDevice;
    const auto dev = lcs::game::LCSPrompts::instance().active_device();
    if (dev == Dev::KeyboardMouse) return 3;
    if (dev == Dev::Xbox) return 0;
    if (dev == Dev::Switch) return 4;
    return 1;
}

// A key as a resolved "=NAME" token. The arrow keys have no Kenney PNG: they are drawn as keycaps
// with an arrow (draw_inline_token).
std::string literal_key_token(int vk) {
    switch (vk) {
    case 37: return "=ARROW_LEFT";
    case 38: return "=ARROW_UP";
    case 39: return "=ARROW_RIGHT";
    case 40: return "=ARROW_DOWN";
    default: return "=" + ui::assets::promptKeyForVk(vk);
    }
}

// The keys a help text's ::TOKEN:: stands for on keyboard when the pad button's usual key is not what
// that sentence asks for (steering is A / D, the bike leans on the lean keys, the camera distance on
// foot is the camera key, the previous radio station is the mouse wheel...). Keyed by the GXT entry,
// so every language gets them. Empty: the usual key (promptKeyForToken).
std::vector<std::string> kb_sentence_keys(const std::string& gxt, const std::string& tok) {
    const auto& b = lcs::input::PCControls::instance().keybinds();
    auto is = [&gxt](std::initializer_list<const char*> keys) {
        for (const char* k : keys) {
            if (gxt == k) return true;
        }
        return false;
    };
    const bool stick = (tok == "BTNLEFTSTICK");
    const bool dupdown = (tok == "BTNDUP" || tok == "BTNDDOWN");
    const bool dleftright = (tok == "BTNDLEFT" || tok == "BTNDRIGHT");
    if (stick && is({"CNTR1"})) {  // move Toni
        return {literal_key_token(b.move_forward), literal_key_token(b.move_left), literal_key_token(b.move_backward),
                literal_key_token(b.move_right)};
    }
    if (stick && is({"CNTR5", "CNTR10"})) return {literal_key_token(b.move_left), literal_key_token(b.move_right)};  // steer
    // the driving lessons, also when they show up before Toni is in the car
    if (tok == "BTNA" && is({"CNTR5"})) return {literal_key_token(b.move_forward)};   // accelerate
    if (tok == "BTNX" && is({"CNTR6"})) return {literal_key_token(b.move_backward)};  // brake / reverse
    if (tok == "BTNR1" && is({"CNTR7"})) return {literal_key_token(b.jump)};          // handbrake
    if (stick && is({"CNTR80"})) return {literal_key_token(b.lean_forward), literal_key_token(b.lean_back)};  // bike lean
    if (dupdown && is({"CNTR14"})) return {literal_key_token(b.camera_mode)};  // camera distance on foot
    if (dupdown && is({"CNTR43"})) return {"=SCROLL"};                          // camera (photo) zoom
    if (dleftright && is({"CNTR23"})) return {"=SCROLL"};                       // cannon aim
    if (is({"CNTR18"})) {  // radio: the wheel steps both ways, the radio key forward
        if (tok == "BTNDLEFT") return {"=SCROLL"};
        if (tok == "BTNDRIGHT") return {literal_key_token(b.radio_next)};
    }
    if (is({"CNTR19"}) && (tok == "BTNL2" || tok == "BTNR2")) return {literal_key_token(b.crouch)};  // look behind
    if (is({"CNTR74", "FEC_HBB"})) return {literal_key_token(b.jump)};          // handbrake: A + X on the pad
    if (is({"CNTR71"})) return {literal_key_token(b.aim)};                      // free aim: R1 + D-pad down
    if (stick) {  // no single key stands for the stick
        return {literal_key_token(b.move_forward), literal_key_token(b.move_left), literal_key_token(b.move_backward),
                literal_key_token(b.move_right)};
    }
    return {};
}

// Texts about something done on foot, which the game can also show inside a vehicle, where the same button has another
// job (R1 aims on foot and is the handbrake in a car).
bool is_on_foot_text(const std::string& gxt) {
    static const char* const kKeys[] = {"CNTR8", "CNTR9", "CNTR14", "CNTR42", "CNTR43", "CNTR44", "CNTR71"};
    return std::any_of(std::begin(kKeys), std::end(kKeys), [&](const char* k) { return gxt == k; });
}

// What a token of the help text `gxt` stands for, when that is not simply its key at this moment. Empty: it is.
std::vector<std::string> sentence_keys(int plat, const std::string& gxt, const std::string& tok) {
    std::vector<std::string> keys;
    if (plat == 3) keys = kb_sentence_keys(gxt, tok);
    if (keys.empty() && is_on_foot_text(gxt)) {
        keys.push_back("=" + ui::assets::promptKeyForToken(plat, tok.c_str(), ui::assets::PromptPlace::OnFoot));
    }
    return keys;
}

bool is_conjunction(const std::string& w) {
    static const char* const kWords[] = {"e", "ou", "and", "or", "y", "o", "et", "und", "oder", "i", "lub",
                                         "\xD0\xB8", "\xD0\xB8\xD0\xBB\xD0\xB8"};  // ru: и, или
    std::string l;
    for (char ch : w) l.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    for (const char* k : kWords) {
        if (l == k) return true;
    }
    return false;
}

// Help box tokens: the per-sentence keyboard keys above, then "[K] or [K]" / "[K] and [K]" for two
// tokens that end up on the same key or button (L2 and R2 both looking behind, the two D-pad buttons
// that are one D-pad icon) shortened to "[K]".
void rewrite_help_prompts(std::vector<ColorSeg>& words, int plat) {
    const std::string gxt = lcs::game::current_help_gxt_key();
    std::vector<ColorSeg> out;
    out.reserve(words.size() + 4);
    for (auto& w : words) {
        if (w.kind == ColorSeg::Kind::Token) {
            std::string tok;
            for (char ch : w.text) {
                if (ch != ' ') tok.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
            }
            const auto keys = sentence_keys(plat, gxt, tok);
            if (!keys.empty()) {
                for (const auto& k : keys) out.push_back({ColorSeg::Kind::Token, k, w.color});
                continue;
            }
        }
        out.push_back(std::move(w));
    }
    words.swap(out);
    for (size_t i = 0; i + 4 < words.size(); ++i) {
        const auto& a = words[i];
        const auto& c = words[i + 2];
        const auto& z = words[i + 4];
        if (a.kind != ColorSeg::Kind::Token || z.kind != ColorSeg::Kind::Token || c.kind != ColorSeg::Kind::Text) continue;
        if (words[i + 1].text != " " || words[i + 3].text != " " || !is_conjunction(c.text)) continue;
        if (ui::assets::promptKeyForToken(plat, a.text.c_str()) != ui::assets::promptKeyForToken(plat, z.text.c_str())) continue;
        words.erase(words.begin() + static_cast<std::ptrdiff_t>(i + 1), words.begin() + static_cast<std::ptrdiff_t>(i + 5));
    }
}

bool arrow_label(const std::string& lbl, int& dir) {
    if (lbl == "ARROW_UP") dir = 0;
    else if (lbl == "ARROW_DOWN") dir = 1;
    else if (lbl == "ARROW_LEFT") dir = 2;
    else if (lbl == "ARROW_RIGHT") dir = 3;
    else return false;
    return true;
}

// Text drawn for a token whose key has no prompt PNG (a rebound key, a pad without icons).
std::string token_fallback_label(const std::string& tok) {
    const std::string key = ui::assets::promptKeyForToken(active_prompt_platform_for_hud(), tok.c_str());
    if (key == "SCROLL") return "WHEEL";
    if (key == "CIRCLE") return "O";
    if (key == "SQUARE") return "[]";
    if (key == "TRIANGLE") return "TRI";
    return key;
}

// Texts CHud puts at a fixed place near the right edge: the area and vehicle names and the mission title. The
// others follow the radar and the clock / weapon block, or are centred.
bool is_right_edge_text(uint64_t ra_rva) {
    return ra_rva == 0x47fd7cULL || ra_rva == 0x480560ULL || ra_rva == 0x48230cULL || ra_rva == 0x485414ULL;
}

float* g_native_text_x = nullptr;  // the x the game's own CFont::PrintString gets, when it is not replaced

uint64_t handle_print_string(const uint64_t* args_in) {
    uint64_t args[4] = {args_in[0], args_in[1], args_in[2], args_in[3]};
    float text_x = 0.0f;
    const uint32_t text_x_bits = static_cast<uint32_t>(args[2]);
    std::memcpy(&text_x, &text_x_bits, sizeof(text_x));
    if (g_load_bias && is_right_edge_text(args[1] - g_load_bias)) {
        const auto& rb = lcs::graphics::RenderBridge::instance();
        const float aspect = static_cast<float>(rb.get_guest_width()) / static_cast<float>(std::max(1u, rb.get_guest_height()));
        text_x -= 640.0f * lcs::game::hud_layout::side_inset(lcs::game::hud_layout::mode(), aspect);
        uint32_t bits = 0;
        std::memcpy(&bits, &text_x, sizeof(bits));
        args[2] = bits;
    }
    if (g_native_text_x) *g_native_text_x = text_x;

    const auto& cfg = lcs::settings::get();
    if (cfg.subtitle_font != 1) {
        return 0; // Original bitmap font
    }

    const uint64_t str_va = args[0];
    const uint64_t ra_va  = args[1];
    if (!str_va || !g_load_bias || ra_va < g_load_bias) {
        return 0;
    }
    const uint64_t ra_rva = ra_va - g_load_bias;

    const bool is_cut  = (ra_rva == kRaHudCutsceneSub) || (ra_rva == kRaFadeCutsceneSub);
    const bool is_sub  = is_cut || (ra_rva == kRaHudGameplaySub) || (ra_rva == kRaFadeGameplaySub);
    const bool is_help = (ra_rva == kRaHelpBox);

    static const bool s_diag_verify = (std::getenv("LCS_DIAG_VERIFY") != nullptr);
    if (s_diag_verify && (is_sub || is_help || (ra_rva >= 0x47db64ULL && ra_rva < 0x485500ULL))) {
        std::string preview_utf8;
        bool preview_cjk = false;
        const uint16_t* u16_dbg = reinterpret_cast<const uint16_t*>(str_va);
        if (u16_dbg && u16_dbg[0]) decode_u16_preserve_tags(u16_dbg, preview_utf8, preview_cjk);
        static std::string s_last_vkey;
        const std::string vkey = std::to_string(ra_rva) + "|" + preview_utf8;
        if (!preview_utf8.empty() && vkey != s_last_vkey && (is_help || preview_utf8.find("::") != std::string::npos || preview_utf8.find("~") != std::string::npos || ra_rva == 0x481480ULL || is_cut)) {
            s_last_vkey = vkey;
            std::cout << "  [VerifySub] ra=0x" << std::hex << ra_rva << std::dec
                      << " is_help=" << is_help << " is_cut=" << is_cut
                      << " cjk=" << preview_cjk
                      << " dev=" << static_cast<int>(lcs::game::LCSPrompts::instance().active_device())
                      << " txt=\"" << preview_utf8 << "\"\n" << std::flush;
        }
    }

    // LCS_DIAG_HUDTEXT=1: every distinct (return address, text) drawn through PrintString,
    // with position and the CFont details block head (finding which HUD element is which).
    // Also on while the F3 panel is open, so a player can record the HUD texts of a mission.
    static const bool s_diag_hud = (std::getenv("LCS_DIAG_HUDTEXT") != nullptr);
    if (s_diag_hud || lcs::ui_diag::is_open()) {
        std::string t;
        bool cjk = false;
        const uint16_t* u = reinterpret_cast<const uint16_t*>(str_va);
        if (u[0]) decode_u16_preserve_tags(u, t, cjk);
        static std::unordered_set<std::string> s_seen;
        const std::string key = std::to_string(ra_rva) + "|" + t.substr(0, 24);
        if (!t.empty() && s_seen.size() < 400 && s_seen.insert(key).second) {
            float fx = 0.0f, fy = 0.0f;
            const uint32_t bx = static_cast<uint32_t>(args[2]), by = static_cast<uint32_t>(args[3]);
            std::memcpy(&fx, &bx, 4);
            std::memcpy(&fy, &by, 4);
            const auto* d = *reinterpret_cast<const uint8_t* const*>(g_load_bias + kGotFontDetailsRva);
            std::cout << "  [HudText] ra=0x" << std::hex << ra_rva << std::dec << " x=" << fx << " y=" << fy;
            if (d) {
                std::cout << " det=";
                for (int i = 0; i < 0x48; i += 4) {
                    uint32_t w;
                    std::memcpy(&w, d + i, 4);
                    std::cout << std::hex << w << std::dec << (i + 4 < 0x48 ? "," : "");
                }
            }
            std::cout << " txt=\"" << t.substr(0, 60) << "\"\n" << std::flush;
            // Also to a file next to lcs.exe (players start it without a console)
            static FILE* s_log = std::fopen("lcs_hudtext.log", "a");
            if (s_log) {
                std::fprintf(s_log, "ra=0x%llx x=%.1f y=%.1f txt=\"%s\"\n",
                             static_cast<unsigned long long>(ra_rva), fx, fy, t.substr(0, 60).c_str());
                std::fflush(s_log);
            }
        }
    }

    if (const HudKind hk = classify_hud_ra(ra_rva); hk != HudKind::None) {
        if (hk == HudKind::Pricedown && !ui::fontPricedown()) return 0;  // no Pricedown Bl.otf: game font
        const uint16_t* hu = reinterpret_cast<const uint16_t*>(str_va);
        const auto* det = *reinterpret_cast<const uint8_t* const*>(g_load_bias + kGotFontDetailsRva);
        if (!hu[0] || !det) return 0;
        HudText ht;
        bool cjk = false;
        if (!decode_u16_preserve_tags(hu, ht.raw_tagged, cjk) || cjk) return 0;  // CJK keeps the game's font
        const uint32_t bx = static_cast<uint32_t>(args[2]), by = static_cast<uint32_t>(args[3]);
        std::memcpy(&ht.x, &bx, 4);
        std::memcpy(&ht.y, &by, 4);
        float scale_x = 1.0f, scale_y = 1.0f, alpha_fade = 255.0f, centre_size = 0.0f, shadow = 0.0f;
        std::memcpy(&scale_x, det + 0x04, 4);
        std::memcpy(&scale_y, det + 0x08, 4);
        std::memcpy(&alpha_fade, det + 0x24, 4);
        std::memcpy(&centre_size, det + 0x30, 4);
        int16_t style = 1, shadow_pos = 0;
        std::memcpy(&style, det + 0x38, 2);
        std::memcpy(&shadow_pos, det + 0x40, 2);
        shadow = static_cast<float>(shadow_pos);
        ht.scale_x = std::clamp(scale_x, 0.1f, 4.0f);
        ht.scale_y = std::clamp(scale_y, 0.1f, 4.0f);
        ht.align = det[0x1a] ? 2 : (det[0x19] ? 1 : 0);
        ht.wrap_w = (hk != HudKind::Line && ht.align == 1) ? centre_size : 0.0f;
        ht.style = style;
        ht.color = IM_COL32(det[0], det[1], det[2], 255);
        const float a_fade = (alpha_fade >= 0.0f && alpha_fade <= 255.0f) ? alpha_fade / 255.0f : 1.0f;
        ht.alpha = static_cast<uint8_t>(std::clamp(det[3] / 255.0f * a_fade, 0.0f, 1.0f) * 255.0f + 0.5f);
        ht.shadow = shadow;
        ht.shadow_color = IM_COL32(det[0x44], det[0x45], det[0x46], det[0x47]);
        ht.ra = ra_rva;
        std::lock_guard<std::mutex> lk(g_sub_mutex);
        if (g_hud_queue.size() < 24) g_hud_queue.push_back(std::move(ht));
        return 1;  // Suppress the native CFont bitmap draw
    }

    if (!is_sub && !is_help) return 0;

    const uint16_t* u16 = reinterpret_cast<const uint16_t*>(str_va);
    if (!u16[0]) return 0;

    float px = 320.0f, py = 397.0f;
    uint32_t xb = static_cast<uint32_t>(args[2]);
    uint32_t yb = static_cast<uint32_t>(args[3]);
    std::memcpy(&px, &xb, sizeof(float));
    std::memcpy(&py, &yb, sizeof(float));

    std::string raw_utf8;
    bool has_cjk = false;
    if (!decode_u16_preserve_tags(u16, raw_utf8, has_cjk)) {
        return 0;
    }

    float alpha = 1.0f;
    float bg_alpha = 0.0f;
    const auto* details_ptr = *reinterpret_cast<const uint8_t* const*>(g_load_bias + kGotFontDetailsRva);
    if (details_ptr) {
        const float alpha_fade = *reinterpret_cast<const float*>(details_ptr + 0x24);
        const uint8_t color_a  = details_ptr[0x03];
        const uint8_t bg_a     = details_ptr[0x2b];
        const uint8_t drop_a   = details_ptr[0x47];
        const float a_col  = color_a / 255.0f;
        const float a_fade = (alpha_fade >= 0.0f && alpha_fade <= 255.0f) ? (alpha_fade / 255.0f) : 1.0f;
        alpha = std::clamp(a_col * a_fade, 0.0f, 1.0f);
        if (is_sub && drop_a > 0 && drop_a < 255) {
            alpha = std::min(alpha, drop_a / 255.0f);
        }
        bg_alpha = bg_a / 255.0f;
    }

    QueuedText qt;
    qt.is_help_box = is_help;
    qt.is_cutscene = is_cut;
    qt.x = px;
    qt.y = py;
    qt.alpha = alpha;
    qt.bg_alpha = bg_alpha;
    qt.raw_tagged = std::move(raw_utf8);

    std::lock_guard<std::mutex> lk(g_sub_mutex);
    if (g_sub_queue.size() < 8) {
        g_sub_queue.push_back(std::move(qt));
    }
    return 1; // Suppress native CFont bitmap draw
}

struct RenderedRun {
    ColorSeg::Kind kind = ColorSeg::Kind::Text;
    std::string text;
    ImU32 color = 0xFFFFFFFFu;
    float width = 0.0f;
    int plat = 1;
};

void layout_wrapped_lines(ImFont* font, float font_size, float max_w,
                        const std::vector<ColorSeg>& tokens,
                        std::vector<std::vector<RenderedRun>>& out_lines) {
    out_lines.clear();
    out_lines.emplace_back();
    float cur_w = 0.0f;
    const int plat = active_prompt_platform_for_hud();
    const float icon_w = font_size * 1.15f;

    for (const auto& t : tokens) {
        if (t.kind == ColorSeg::Kind::NewLine) {
            out_lines.emplace_back();
            cur_w = 0.0f;
            continue;
        }
        if (t.kind == ColorSeg::Kind::Token) {
            const auto& tex = ui::assets::inputPromptTexture(plat, t.text.c_str());
            const std::string lbl = tex.valid() ? std::string() : token_fallback_label(t.text);
            int arrow = 0;
            float w = (tex.valid() || arrow_label(lbl, arrow))
                          ? icon_w
                          : (font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, lbl.c_str()).x + font_size * 0.45f);
            if (cur_w > 0.5f && cur_w + w > max_w) {
                out_lines.emplace_back();
                cur_w = 0.0f;
            }
            out_lines.back().push_back({ColorSeg::Kind::Token, t.text, t.color, w, plat});
            cur_w += w;
            continue;
        }
        const float w = font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, t.text.c_str()).x;
        if (t.text == " " && cur_w < 0.5f) continue; // skip leading space on wrapped line
        if (t.text != " " && cur_w > 0.5f && cur_w + w > max_w) {
            // Trim trailing space on previous line
            if (!out_lines.back().empty() && out_lines.back().back().text == " ") {
                out_lines.back().pop_back();
            }
            out_lines.emplace_back();
            cur_w = 0.0f;
        }
        out_lines.back().push_back({ColorSeg::Kind::Text, t.text, t.color, w, plat});
        cur_w += w;
    }
    while (!out_lines.empty() && out_lines.back().empty()) {
        out_lines.pop_back();
    }
}

void draw_text_with_outline(ImDrawList* dl, ImFont* font, float font_size, ImVec2 pos,
                            const char* text, ImU32 col, uint8_t alpha,
                            float outline_pct, bool drop_shadow) {
    if (drop_shadow) {
        const float sh = std::max(1.2f, font_size * 0.055f);
        dl->AddText(font, font_size, ImVec2(pos.x + sh, pos.y + sh), IM_COL32(0, 0, 0, static_cast<int>(alpha * 0.85f)), text);
    }
    if (outline_pct > 1.0f) {
        const float r = std::max(0.8f, font_size * 0.048f * (outline_pct / 100.0f));
        const ImU32 ocol = IM_COL32(0, 0, 0, alpha);
        // 8 copies around the text; 16 once the ring is wide enough for 8 to show corners
        const int dirs = r > 2.5f ? 16 : 8;
        for (int i = 0; i < dirs; ++i) {
            const float a = 6.2831853f * static_cast<float>(i) / static_cast<float>(dirs);
            dl->AddText(font, font_size, ImVec2(pos.x + std::cos(a) * r, pos.y + std::sin(a) * r), ocol, text);
        }
    }
    dl->AddText(font, font_size, pos, col, text);
}

void draw_inline_token(ImDrawList* dl, ImFont* font, float font_size, ImVec2 pos, float w,
                       const std::string& tok, int plat, uint8_t alpha) {
    const auto& tex = ui::assets::inputPromptTexture(plat, tok.c_str());
    const float h = font_size * 1.04f;
    const float y0 = pos.y + (font_size - h) * 0.5f;
    if (tex.valid()) {
        const float pad = (w - h) * 0.5f;
        dl->AddImage(tex.id, ImVec2(pos.x + pad, y0), ImVec2(pos.x + pad + h, y0 + h),
                     ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, alpha));
        return;
    }
    const std::string lbl = token_fallback_label(tok);
    if (int dir = 0; arrow_label(lbl, dir)) {
        // A keycap like the Kenney ones (white, rounded, dark glyph) with an arrow on it.
        const float pad = (w - h) * 0.5f;
        const ImVec2 p0(pos.x + pad + h * 0.06f, y0 + h * 0.06f), p1(pos.x + pad + h * 0.94f, y0 + h * 0.94f);
        dl->AddRectFilled(p0, p1, IM_COL32(246, 246, 248, alpha), h * 0.16f);
        const ImVec2 c((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f);
        const float r = h * 0.27f;
        const ImU32 ink = IM_COL32(32, 32, 40, alpha);
        static constexpr float kDir[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
        const float dx = kDir[dir][0], dy = kDir[dir][1];
        const ImVec2 tip(c.x + dx * r, c.y + dy * r);
        const ImVec2 base(c.x + dx * r * 0.05f, c.y + dy * r * 0.05f);
        dl->AddTriangleFilled(tip, ImVec2(base.x - dy * r * 0.72f, base.y + dx * r * 0.72f),
                              ImVec2(base.x + dy * r * 0.72f, base.y - dx * r * 0.72f), ink);
        dl->AddLine(ImVec2(c.x - dx * r, c.y - dy * r), base, ink, h * 0.12f);
        return;
    }
    const float tw = font->CalcTextSizeA(font_size * 0.82f, FLT_MAX, 0.0f, lbl.c_str()).x;
    dl->AddRectFilled(ImVec2(pos.x + 1.0f, y0 + 1.0f), ImVec2(pos.x + w - 1.0f, y0 + h - 1.0f),
                      IM_COL32(235, 235, 240, alpha), font_size * 0.16f);
    dl->AddText(font, font_size * 0.82f, ImVec2(pos.x + (w - tw) * 0.5f, pos.y + font_size * 0.09f),
                IM_COL32(14, 14, 18, alpha), lbl.c_str());
}

} // namespace

void install_hooks(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu) {
#if defined(LCS_PLATFORM_WINDOWS) || defined(LCS_PLATFORM_LINUX)
    void* page = VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!page) {
        std::cerr << "  [Subtitles] Failed to allocate RWX hook page.\n";
        return;
    }
    auto* code = static_cast<uint8_t*>(page);
    const uint64_t base_va = reinterpret_cast<uint64_t>(page);
    const uint64_t load_bias = image_game.get_load_bias();
    g_load_bias = load_bias;

    g_using_japanese_addr = image_game.find_symbol("_ZN5CFont21UsingJapaneseLanguageE");
    if (!g_using_japanese_addr) g_using_japanese_addr = load_bias + 0x8ec094ULL;
    g_using_russian_addr = image_game.find_symbol("_ZN5CFont20UsingRussianLanguageE");
    if (!g_using_russian_addr) g_using_russian_addr = load_bias + 0x8ec095ULL;
    g_jp_met_table = load_font_met_table("Textures_Shared/fonts/JapaneseFont.met");
    g_ru_met_table = load_font_met_table("Textures_Shared/fonts/RussianFont.met");

    auto& hle = lcs::cpu::HLEManager::instance();
    const uint64_t hle_print = hle.register_function("__pc_font_print_string", handle_print_string);

    // Note: Do NOT clear g_sub_queue inside CFont::InitPerFrame(), because libGame.so invokes
    // InitPerFrame() multiple times per frame (including after CHud::Draw() at 0x4b057c / 0x5336e0)
    // before SwapBuffers renders the ImGui overlay. main.cpp clears the queue once per host frame.
    const uint64_t orig_print = patch_got(cpu, load_bias, kGotFontPrintStringRva, base_va + 0x100,
                                          image_game, "_ZN5CFont11PrintStringEffPtPi");

    // Stub 1 (+0x100): CFont::PrintString(float x, float y, uint16_t* str, int* p)
    //   0x00: stp x29, x30, [sp, #-48]!   0xa9bd7bfdu
    //   0x04: stp x0,  x1,  [sp, #16]     0xa90107e0u
    //   0x08: stp d0,  d1,  [sp, #32]     0x6d0207e0u
    //   0x0c: mov x1,  x30                0xaa1e03e1u  (args[1] = caller RA; args[0] already str!)
    //   0x10: fmov w2, s0                 0x1e260002u  (args[2] = float x bits)
    //   0x14: fmov w3, s1                 0x1e260023u  (args[3] = float y bits)
    //   0x18: ldr x16, +0x30 -> 0x48      0x58000190u  (lit_hle_print)
    //   0x1c: blr x16                     0xd63f0200u
    //   0x20: cbnz x0, +0x1c -> 0x3c      0xb50000e0u  (if intercepted, skip native PrintString)
    //   0x24: ldp x0,  x1,  [sp, #16]     0xa94107e0u
    //   0x28: ldp d0,  d1,  [sp, #32]     0x6d4207e0u
    //   0x2c: ldr s0, +0x2c -> 0x58       0x1c000160u  (the x the HUD layout asks for)
    //   0x30: ldp x29, x30, [sp], #48     0xa8c37bfdu
    //   0x34: ldr x16, +0x1c -> 0x50      0x580000f0u  (lit_orig_print)
    //   0x38: br  x16                     0xd61f0200u
    //   0x3c: ldp x29, x30, [sp], #48     0xa8c37bfdu
    //   0x40: ret                         0xd65f03c0u
    //   0x48: hle_print
    //   0x50: orig_print
    //   0x58: x
    const uint32_t stub_print[17] = {
        0xa9bd7bfdu, 0xa90107e0u, 0x6d0207e0u, 0xaa1e03e1u,
        0x1e260002u, 0x1e260023u, 0x58000190u, 0xd63f0200u,
        0xb50000e0u, 0xa94107e0u, 0x6d4207e0u, 0x1c000160u,
        0xa8c37bfdu, 0x580000f0u, 0xd61f0200u, 0xa8c37bfdu, 0xd65f03c0u,
    };
    std::memcpy(code + 0x100, stub_print, sizeof(stub_print));
    std::memcpy(code + 0x148, &hle_print, sizeof(uint64_t));
    std::memcpy(code + 0x150, &orig_print, sizeof(uint64_t));
    g_native_text_x = reinterpret_cast<float*>(code + 0x158);

    // Stub 2 (+0x200): CCamera::DrawBordersForWideScreen(CCamera* this [x0])
    const uint64_t hle_borders = hle.register_function("__pc_draw_borders_ws", handle_draw_borders);
    const uint64_t orig_borders = patch_got(cpu, load_bias, kGotDrawBordersRva, base_va + 0x200,
                                            image_game, "_ZN7CCamera24DrawBordersForWideScreenEv");
    const uint32_t stub_borders[10] = {
        0xa9be7bfdu, // 0x00: stp x29, x30, [sp, #-32]!
        0xf9000be0u, // 0x04: str x0, [sp, #16]
        0x58000110u, // 0x08: ldr x16, +0x20 -> 0x28 (hle_borders)
        0xd63f0200u, // 0x0c: blr x16
        0xa8c27bfdu, // 0x10: ldp x29, x30, [sp], #32
        0xb4000060u, // 0x14: cbz x0, +0xc -> 0x20 (no bars)
        0x580000d0u, // 0x18: ldr x16, +0x18 -> 0x30 (orig_borders)
        0xd61f0200u, // 0x1c: br  x16
        0xd65f03c0u, // 0x20: ret
        0xd503201fu, // 0x24: nop
    };
    std::memcpy(code + 0x200, stub_borders, sizeof(stub_borders));
    // The mobile game leaves the bars out on a wide screen; here display.cutscene_bars decides, so its check goes.
    if (const uint64_t check = load_bias + kBordersWideCheckRva; *reinterpret_cast<const uint32_t*>(check) == 0x35000668u) {
        const uint32_t nop = 0xd503201fu;
        patch_bytes(cpu, check, &nop, sizeof(nop));
    } else {
        std::cerr << "  [Subtitles] Unknown DrawBordersForWideScreen: no cutscene bars on a wide screen.\n";
    }
    std::memcpy(code + 0x228, &hle_borders, sizeof(uint64_t));
    std::memcpy(code + 0x230, &orig_borders, sizeof(uint64_t));

    cpu.invalidate_cache(base_va, 0x1000);
    std::cout << "  [Subtitles] CFont Oswald hooks armed.\n";
#else
    (void)image_game; (void)cpu;
#endif
}

std::vector<std::string> help_prompt_keys(int plat, const std::string& gxt, const std::string& token) {
    auto keys = sentence_keys(plat, gxt, token);
    if (keys.empty()) keys.push_back("=" + ui::assets::promptKeyForToken(plat, token.c_str(), ui::assets::PromptPlace::Gameplay));
    return keys;
}

void begin_frame() {
    std::lock_guard<std::mutex> lk(g_sub_mutex);
    g_sub_queue.clear();
    g_hud_queue.clear();
    g_letterbox_active = false;
}

bool has_active_items() {
    if (lcs::settings::get().subtitle_font != 1) return false;
    std::lock_guard<std::mutex> lk(g_sub_mutex);
    return !g_sub_queue.empty() || (!g_debug_help.empty() && std::chrono::steady_clock::now() < g_debug_help_until);
}

bool has_active_hud_items() {
    if (lcs::settings::get().subtitle_font != 1) return false;
    std::lock_guard<std::mutex> lk(g_sub_mutex);
    return !g_hud_queue.empty();
}

bool has_active_help_box() {
    if (lcs::settings::get().subtitle_font != 1) return false;
    std::lock_guard<std::mutex> lk(g_sub_mutex);
    for (const auto& item : g_sub_queue) {
        if (item.is_help_box && item.alpha > 0.05f) return true;
    }
    return false;
}

void draw_overlay(ImDrawList* dl, float display_w, float display_h) {
    if (!dl || display_w <= 0.0f || display_h <= 0.0f) return;
    const auto& cfg = lcs::settings::get();
    if (cfg.subtitle_font != 1) return;

    std::vector<QueuedText> items;
    std::vector<HudText> hud_items;
    bool letterbox_active = false;
    float letterbox_top_frac = 0.8973f;
    {
        std::lock_guard<std::mutex> lk(g_sub_mutex);
        if (!g_debug_help.empty() && std::chrono::steady_clock::now() < g_debug_help_until) {
            QueuedText qt;
            qt.is_help_box = true;
            qt.alpha = 1.0f;
            qt.raw_tagged = g_debug_help;
            g_sub_queue.push_back(std::move(qt));
            if (!g_debug_sub.empty()) {
                QueuedText sub;
                sub.raw_tagged = g_debug_sub;
                g_sub_queue.push_back(std::move(sub));
            }
        }
        if (g_sub_queue.empty() && g_hud_queue.empty()) return;
        items = g_sub_queue;
        hud_items = g_hud_queue;
        letterbox_active = g_letterbox_active;
        letterbox_top_frac = g_letterbox_top_frac;
    }

    ImFont* font = ui::fontOswald();
    if (!font) font = ui::fontSemibold();
    if (!font) return;

    const float aspect = display_w / display_h;
    const float safe_w = std::min(display_w, display_h * (16.0f / 9.0f));
    const float safe_x = (display_w - safe_w) * 0.5f;
    const float base_h = display_h / 720.0f;
    const int hud_mode = lcs::game::hud_layout::mode();
    const float hud_stretch = aspect / lcs::game::hud_layout::width_aspect(hud_mode, aspect);

    const float size_mul = std::clamp(cfg.subtitle_size, 80, 150) / 100.0f;
    const float outline_pct = static_cast<float>(std::clamp(cfg.subtitle_outline, 0, 100));
    const bool drop_shadow = (cfg.subtitle_shadow != 0);
    const int bg_pct = std::clamp(cfg.subtitle_background, 0, 100);
    const bool force_white = (cfg.subtitle_colour != 0);

    // CHud texts (timers, counters, mission title, side-mission messages) where the game puts them
    const float vx = display_w / 640.0f, vy = display_h / 448.0f;
    float timer_label_col = FLT_MAX;  // right edge of the timer labels' column (virtual x)
    for (const auto& h : hud_items) {
        if (h.alpha != 0 && h.align == 2 && is_timer_label_ra(h.ra)) timer_label_col = std::min(timer_label_col, h.x);
    }
    for (const auto& h : hud_items) {
        if (h.alpha == 0) continue;
        // Oswald (Pricedown for style 2) at the bitmap font's glyph height; style 0, the title
        // font, is larger
        const bool pricedown = (h.style == 2 && ui::fontPricedown());
        ImFont* hf = pricedown ? ui::fontPricedown() : font;
        // Pricedown as the game draws it (measured against the bitmap font with LCS_DIAG_HUDTIMER=2):
        // capitals 11 * scale_y virtual pixels tall, their top at the text's y, and 1.23 times wider
        // than Pricedown Bl's own proportions at scale_x / scale_y = 1 / 1.8.
        const float px_per_scale = h.style == 2 ? 22.0f : (h.style == 0 ? 22.0f : 17.5f);
        const float font_sz = std::max(10.0f, h.scale_y * px_per_scale * vy);
        const float stretch = hud_stretch * (pricedown ? std::clamp(2.215f * h.scale_x / h.scale_y, 0.5f, 3.0f) : 1.0f);
        const float max_w = h.wrap_w > 0.0f ? h.wrap_w * vx / hud_stretch : FLT_MAX;
        const ImU32 base = (h.color & 0x00FFFFFFu) | (static_cast<ImU32>(h.alpha) << IM_COL32_A_SHIFT);
        const auto words = tokenize_words(parse_tagged_segments(h.raw_tagged, base, false, h.alpha));
        std::vector<std::vector<RenderedRun>> lines;
        layout_wrapped_lines(hf, font_sz, max_w, words, lines);
        const float sh = h.shadow * vy;
        const uint8_t sh_a = static_cast<uint8_t>(((h.shadow_color >> IM_COL32_A_SHIFT) & 0xFFu) * (h.alpha / 255.0f));
        const ImU32 sh_col = (h.shadow_color & 0x00FFFFFFu) | (static_cast<ImU32>(sh_a) << IM_COL32_A_SHIFT);
        float cy = h.y * vy + font_sz * (pricedown ? -0.268f : 0.12f);
        for (const auto& ln : lines) {
            float lw = 0.0f;
            for (const auto& r : ln) lw += r.width;
            const float hx = (h.align == 2 && is_timer_label_ra(h.ra) && timer_label_col < FLT_MAX) ? timer_label_col : h.x;
            const float lws = lw * stretch;
            float cx = hx * vx - (h.align == 2 ? lws : h.align == 1 ? lws * 0.5f : 0.0f);
            const float line_x0 = cx;
            const int vtx0 = dl->VtxBuffer.Size;
            for (const auto& r : ln) {
                if (r.kind == ColorSeg::Kind::Token) {
                    draw_inline_token(dl, hf, font_sz, ImVec2(cx, cy), r.width, r.text, r.plat, h.alpha);
                } else {
                    if (sh > 0.0f && sh_a > 0) dl->AddText(hf, font_sz, ImVec2(cx + sh, cy + sh), sh_col, r.text.c_str());
                    // (the Pricedown bitmap glyphs carry a thin black rim, about 5% of the capitals)
                    draw_text_with_outline(dl, hf, font_sz, ImVec2(cx, cy), r.text.c_str(), r.color, h.alpha,
                                           h.style == 2 ? 55.0f : outline_pct * 0.5f, false);  // Pricedown: the bitmap's thin rim
                }
                cx += r.width;
            }
            if (stretch != 1.0f) {
                for (int v = vtx0; v < dl->VtxBuffer.Size; ++v) {
                    dl->VtxBuffer[v].pos.x = line_x0 + (dl->VtxBuffer[v].pos.x - line_x0) * stretch;
                }
            }
            cy += font_sz * (pricedown ? 0.80f : 1.12f);
        }
    }

    for (const auto& item : items) {
        if (item.alpha <= 0.01f) continue;
        const uint8_t alpha = static_cast<uint8_t>(std::clamp(item.alpha, 0.0f, 1.0f) * 255.0f + 0.5f);

        if (item.is_help_box) {
            const float font_sz = std::max(14.0f, 22.0f * base_h * std::min(size_mul, 1.15f));
            const float pad_x = 16.0f * base_h;
            const float pad_y = 12.0f * base_h;
            const float max_w = std::min(safe_w * 0.36f, 430.0f * base_h);

            const auto segs = parse_tagged_segments(item.raw_tagged, IM_COL32(236, 236, 240, alpha), false, alpha);
            auto words = tokenize_words(segs);
            rewrite_help_prompts(words, active_prompt_platform_for_hud());
            std::vector<std::vector<RenderedRun>> lines;
            layout_wrapped_lines(font, font_sz, max_w - pad_x * 2.0f, words, lines);
            if (lines.empty()) continue;

            float actual_w = 0.0f;
            for (const auto& ln : lines) {
                float lw = 0.0f;
                for (const auto& r : ln) lw += r.width;
                actual_w = std::max(actual_w, lw);
            }
            const float line_h = font_sz * 1.24f;
            const float box_w = actual_w + pad_x * 2.0f;
            const float box_h = static_cast<float>(lines.size()) * line_h + pad_y * 2.0f;

            // Keep HelpBox inside the safe top-left HUD margin (or wide left edge with generous safe margin)
            const float bx = (hud_mode == 1 ? display_w * lcs::game::hud_layout::side_inset(hud_mode, aspect) : safe_x * 0.25f) + 28.0f * base_h;
            const float by = 24.0f * base_h;
            const float box_alpha_f = (item.bg_alpha > 0.05f ? item.bg_alpha : 0.78f) * (alpha / 255.0f);
            const uint8_t box_a = static_cast<uint8_t>(std::clamp(box_alpha_f, 0.0f, 0.92f) * 255.0f + 0.5f);

            dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + box_w, by + box_h),
                              IM_COL32(8, 8, 12, box_a), 0.0f);
            dl->AddRect(ImVec2(bx, by), ImVec2(bx + box_w, by + box_h),
                        IM_COL32(255, 255, 255, static_cast<int>(box_a * 0.18f)), 0.0f, 0, 1.0f);

            float cy = by + pad_y;
            for (const auto& ln : lines) {
                float cx = bx + pad_x;
                for (const auto& r : ln) {
                    if (r.kind == ColorSeg::Kind::Token) {
                        draw_inline_token(dl, font, font_sz, ImVec2(cx, cy), r.width, r.text, r.plat, alpha);
                    } else {
                        draw_text_with_outline(dl, font, font_sz, ImVec2(cx, cy), r.text.c_str(),
                                               r.color, alpha, outline_pct * 0.65f, drop_shadow);
                    }
                    cx += r.width;
                }
                cy += line_h;
            }
            continue;
        }

        // Subtitle (bottom-centered in 16:9 safe frame)
        const float font_sz = std::max(16.0f, 30.0f * base_h * size_mul);
        const float max_w = std::min(safe_w * 0.80f, display_w - 48.0f * base_h);
        const auto segs = parse_tagged_segments(item.raw_tagged, IM_COL32(236, 236, 240, alpha), force_white, alpha);
        const auto words = tokenize_words(segs);
        std::vector<std::vector<RenderedRun>> lines;
        layout_wrapped_lines(font, font_sz, max_w, words, lines);
        if (lines.empty()) continue;

        const float line_h = font_sz * 1.18f;
        const float total_h = static_cast<float>(lines.size()) * line_h;
        // Anchor above Rockstar's widescreen letterbox bars whenever black bars are active in cutscenes.
        float bottom_anchor = item.is_cutscene ? (display_h * 0.875f) : (display_h * 0.910f);
        if (letterbox_active) {
            bottom_anchor = std::min(bottom_anchor, display_h * letterbox_top_frac - 14.0f * base_h);
        }
        float cy = bottom_anchor - total_h;
        const float center_x = (aspect > 1.85f) ? (safe_x + safe_w * 0.5f) : (display_w * 0.5f);

        for (const auto& ln : lines) {
            float lw = 0.0f;
            for (const auto& r : ln) lw += r.width;
            const float lx = center_x - lw * 0.5f;

            if (bg_pct > 0) {
                const uint8_t bga = static_cast<uint8_t>((bg_pct / 100.0f) * alpha * 0.88f);
                const float pad_x = 12.0f * base_h;
                const float pad_y = 2.0f * base_h;
                dl->AddRectFilled(ImVec2(lx - pad_x, cy - pad_y),
                                  ImVec2(lx + lw + pad_x, cy + line_h + pad_y),
                                  IM_COL32(6, 6, 10, bga), 0.0f);
            }

            float cx = lx;
            for (const auto& r : ln) {
                if (r.kind == ColorSeg::Kind::Token) {
                    draw_inline_token(dl, font, font_sz, ImVec2(cx, cy), r.width, r.text, r.plat, alpha);
                } else {
                    draw_text_with_outline(dl, font, font_sz, ImVec2(cx, cy), r.text.c_str(),
                                           r.color, alpha, outline_pct, drop_shadow);
                }
                cx += r.width;
            }
            cy += line_h;
        }
    }
}

void append_decoded_u16_char(uint16_t ch, int lang, std::string& out) {
    uint32_t cp = ch;
    if (lang == 6 && ch >= 0x20u && (ch - 0x20u) < g_jp_met_table.size()) {
        const uint32_t mapped = g_jp_met_table[ch - 0x20u];
        if (mapped != 0u) cp = mapped;
    } else if (lang == 5 && ch >= 0x20u && (ch - 0x20u) < g_ru_met_table.size()) {
        const uint32_t mapped = g_ru_met_table[ch - 0x20u];
        if (mapped != 0u) cp = mapped;
    } else if (ch >= 0x80u && ch < 0xE0u) {
        static constexpr uint32_t kRockstarMap[96] = {
            0x00C0,0x00C1,0x00C2,0x00C3,0x00C4,0x00C5,0x00C6,0x00C7,0x00C8,0x00C9,0x00CA,0x00CB,0x00CC,0x00CD,0x00CE,0x00CF,
            0x00D0,0x00D1,0x00D2,0x00D3,0x00D4,0x00D5,0x00D6,0x00D7,0x00D8,0x00D9,0x00DA,0x00DB,0x00DC,0x00DD,0x00DE,0x00DF,
            0x00E0,0x00E1,0x00E2,0x00E3,0x00E4,0x00E5,0x00E6,0x00E7,0x00E8,0x00E9,0x00EA,0x00EB,0x00EC,0x00ED,0x00EE,0x00EF,
            0x00F0,0x00F1,0x00F2,0x00F3,0x00F4,0x00F5,0x00F6,0x00F7,0x00F8,0x00F9,0x00FA,0x00FB,0x00FC,0x00FD,0x00FE,0x00FF,
            0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,
            0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x0020,0x00A1,0x00BF,0x0020,0x2122,0x0020,0x0020,0x0020,0x0020,0x0020,
        };
        cp = kRockstarMap[ch - 0x80u];
    }
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

void debug_queue_text(const uint16_t* text, std::string& slot) {
    if (!text || !text[0]) return;
    std::string raw;
    bool cjk = false;
    if (!decode_u16_preserve_tags(text, raw, cjk)) return;
    std::lock_guard<std::mutex> lk(g_sub_mutex);
    slot = std::move(raw);
    g_debug_help_until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
}

void debug_queue_help(const uint16_t* text) { debug_queue_text(text, g_debug_help); }
void debug_queue_subtitle(const uint16_t* text) { debug_queue_text(text, g_debug_sub); }

} // namespace lcs::subtitles
