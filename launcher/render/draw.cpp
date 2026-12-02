#include "draw.h"

#include "core/png.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <vector>

namespace render
{
    DrawList draw;
    ImageAtlas imageAtlas;

    namespace
    {
        // Where each image comes from, first found wins. Paths are relative to the repository root. The project's
        // logo (Franken'Liberty) and Toni's art ship in launcher/assets; the player's copy (assets/ipad/..., set up by
        // the launcher) and the author's local art (launcher/assets/mainmenu, characters: gitignored) stand in.
        enum class Treat
        {
            None,
            Whiten,  // a glyph: every pixel white, alpha kept
            Skyline, // dark buildings on a lighter sky -> a white mask, alpha on the buildings; the top half only
        };
        struct Slot
        {
            ImageId id;
            std::vector<std::string> candidates;
            int dstX, dstY, maxW, maxH; // the atlas region; the image keeps its aspect inside it
            bool trim = false;          // cropped to its opaque pixels (a figure on a big transparent canvas)
            bool feather = false;       // a side the figure is cut along fades out (it stands mid-screen)
            Treat treat = Treat::None;
        };

        // the button prompts the game menu uses, by family folder (launcher/assets/prompts/<family>/)
        const std::vector<std::pair<std::string, std::string>> &promptFiles()
        {
            static const std::vector<std::pair<std::string, std::string>> k = [] {
                std::vector<std::pair<std::string, std::string>> out;
                const char *xbox[] = {"xbox_button_view_outline", "xbox_button_menu_outline", "xbox_lt_outline", "xbox_lb_outline",
                                      "xbox_rt_outline", "xbox_rb_outline", "xbox_dpad_none", "xbox_ls_outline", "xbox_rs_outline",
                                      "xbox_stick_l_press", "xbox_stick_r_press", "xbox_button_a_outline", "xbox_button_b_outline",
                                      "xbox_button_x_outline", "xbox_button_y_outline"};
                const char *ps[] = {"playstation5_touchpad_outline", "playstation5_button_options_outline",
                                    "playstation3_button_select_outline", "playstation3_button_start_outline",
                                    "playstation_trigger_l1_outline", "playstation_trigger_l2_outline",
                                    "playstation_trigger_r1_outline", "playstation_trigger_r2_outline", "playstation_dpad_none",
                                    "playstation_stick_l", "playstation_stick_r", "playstation_button_l3_outline",
                                    "playstation_button_r3_outline", "playstation_button_cross_outline",
                                    "playstation_button_circle_outline", "playstation_button_square_outline",
                                    "playstation_button_triangle_outline"};
                const char *sw[] = {"switch_button_minus", "switch_button_plus", "switch_button_l", "switch_button_zl",
                                    "switch_button_r", "switch_button_zr", "switch_dpad", "switch_stick_l", "switch_stick_r",
                                    "switch_stick_l_press", "switch_stick_r_press", "switch_button_a", "switch_button_b",
                                    "switch_button_x", "switch_button_y"};
                const char *kb[] = {"keyboard_m", "keyboard_r", "keyboard_shift", "keyboard_w", "keyboard_a", "keyboard_s",
                                    "keyboard_d", "keyboard_f", "keyboard_c", "keyboard_h", "keyboard_q", "keyboard_e",
                                    "keyboard_v", "keyboard_x", "keyboard_space", "keyboard_escape", "keyboard_enter",
                                    "keyboard_tab", "keyboard_backspace", "mouse_left", "mouse_right", "mouse_scroll", "mouse_move"};
                for (const char *f : xbox)
                    out.push_back({"xbox", f});
                for (const char *f : ps)
                    out.push_back({"ps", f});
                for (const char *f : sw)
                    out.push_back({"switch", f});
                for (const char *f : kb)
                    out.push_back({"kb_mouse", f});
                return out;
            }();
            return k;
        }

        // Home's picture: launcher/assets/home_bg.png, or another one to try (LCS_LAUNCHER_BG_FILE, from the repository)
        std::string homeArtFile()
        {
            const char *e = std::getenv("LCS_LAUNCHER_BG_FILE");
            return e && *e ? std::string(e) : std::string("launcher/assets/home_bg.png");
        }

        const std::vector<Slot> &slots()
        {
            static const std::vector<Slot> k = [] {
                std::vector<Slot> v = {
                {ImageId::GameLogo,
                 {"launcher/assets/logo.png", "launcher/assets/mainmenu/lcs_logo.png",
                  "assets/ipad/Textures_Shared/menu/menu_LCSLogo.png"},
                 2, 1332, 730, 712, true},
                {ImageId::BrandLogo, {"launcher/assets/minha_logo.png"}, 738, 1332, 640, 280},
                {ImageId::GameIcon, {"launcher/launcher.png"}, 1384, 1332, 256, 256},
                {ImageId::SteamLogo, {"launcher/assets/steam.png"}, 1644, 1332, 256, 256},
                {ImageId::ControllerPs2, {"launcher/assets/controllers/ps2.png"}, 2, 2050, 640, 480},
                {ImageId::ControllerXbox, {"launcher/assets/controllers/xbox.png"}, 650, 2050, 640, 480},
                {ImageId::ControllerPs4, {"launcher/assets/controllers/ps4.png"}, 1300, 2050, 640, 480},
                {ImageId::ControllerPs5, {"launcher/assets/controllers/ps5.png"}, 2, 2540, 640, 480},
                {ImageId::ControllerSwitch, {"launcher/assets/controllers/switch.png"}, 650, 2540, 640, 480},
                {ImageId::ControllerKbMouse, {"launcher/assets/controllers/kb_mouse.png"}, 1300, 2540, 640, 480},
                {ImageId::HomeArt, {homeArtFile()}, 2, 3030, 1600, 900},
                {ImageId::Character,
                 {"launcher/assets/toni.png", "launcher/assets/mainmenu/toni_main.png",
                  "launcher/assets/characters/art_toni.png", "assets/ipad/Textures_Shared/menu/menu_sub_1.png"},
                 2, 2, 1100, 1320, true, true},
                {ImageId::Skyline, {"assets/ipad/Textures_Shared/menu/Sub_menu_background.png"}, 2, 3936, 1024, 256, false,
                 false, Treat::Skyline},
                };
                // the glyphs: 96 px cells in rows of ten beside the skyline
                const char *glyphs[] = {"StartGame", "Load", "Save", "ResumeGame", "Display2", "Settings", "Help", "Controls",
                                        "Audio", "Language", "Stats", "Brief", "Quit", "Delete", "Menu"};
                for (int i = 0; i < 15; ++i)
                    v.push_back({ImageId(int(ImageId::GlyphStart) + i),
                                 {std::string("assets/ipad/Textures_Shared/menu/menu_") + glyphs[i] + ".png"},
                                 1040 + (i % 10) * 98, 3936 + (i / 10) * 98, 96, 96, false, false, Treat::Whiten});
                // the prompts: 64 px cells in rows of thirty
                const auto &files = promptFiles();
                for (size_t i = 0; i < files.size() && int(ImageId::PromptFirst) + int(i) <= int(ImageId::PromptLast); ++i)
                    v.push_back({ImageId(int(ImageId::PromptFirst) + int(i)),
                                 {"launcher/assets/prompts/" + files[i].first + "/" + files[i].second + ".png"},
                                 2 + int(i % 30) * 66, 4196 + int(i / 30) * 66, 64, 64});
                return v;
            }();
            return k;
        }

        std::vector<uint8_t> g_skylineAlpha;
        int g_skylineW = 0, g_skylineH = 0;

        std::filesystem::path g_root;
        bool g_cutLeft[int(ImageId::Count)] = {};
        double g_lastRefresh = 0;

        // LCS_LAUNCHER_ART=ipad uses only the player's copy for the logo and Toni, =none nothing (the wordmark, the
        // bare scene): the fallbacks, for screenshots
        bool candidateAllowed(const std::string &c)
        {
            static const std::string mode = [] {
                const char *e = std::getenv("LCS_LAUNCHER_ART");
                return std::string(e ? e : "");
            }();
            const bool art = c == "launcher/assets/logo.png" || c == "launcher/assets/toni.png" ||
                             c.starts_with("launcher/assets/mainmenu/") || c.starts_with("launcher/assets/characters/");
            if (mode == "ipad")
                return !art;
            if (mode == "scene") // no Toni: the whole backdrop
                return c.find("toni") == std::string::npos && c.find("art_toni") == std::string::npos &&
                       c.find("menu_sub_1") == std::string::npos;
            if (mode == "none")
                return !art && !c.starts_with("assets/");
            return true;
        }

        // the first candidate that exists, empty when none
        std::filesystem::path findCandidate(const Slot &s)
        {
            std::error_code ec;
            for (const std::string &c : s.candidates)
                if (candidateAllowed(c) && std::filesystem::is_regular_file(g_root / c, ec))
                    return g_root / c;
            return {};
        }

        void cropToOpaque(std::vector<uint8_t> &raw, int &w, int &h)
        {
            int x0 = w, y0 = h, x1 = -1, y1 = -1;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    if (raw[(size_t(y) * w + x) * 4 + 3] > 12)
                    {
                        x0 = std::min(x0, x);
                        x1 = std::max(x1, x);
                        y0 = std::min(y0, y);
                        y1 = std::max(y1, y);
                    }
            if (x1 < x0 || (x0 == 0 && y0 == 0 && x1 == w - 1 && y1 == h - 1))
                return;
            const int cw = x1 - x0 + 1, ch = y1 - y0 + 1;
            std::vector<uint8_t> out(size_t(cw) * ch * 4);
            for (int y = 0; y < ch; ++y)
                std::memcpy(&out[size_t(y) * cw * 4], &raw[(size_t(y + y0) * w + x0) * 4], size_t(cw) * 4);
            raw.swap(out);
            w = cw;
            h = ch;
        }

        // is the figure cut along this column (more than 3 % of it opaque)?
        bool cutColumn(const std::vector<uint8_t> &raw, int w, int h, int x)
        {
            int opaque = 0;
            for (int y = 0; y < h; ++y)
                opaque += raw[(size_t(y) * w + x) * 4 + 3] > 128;
            return opaque * 33 > h;
        }

        // a cut side fades over its outer 14 %: the figure stands mid-screen, not against a frame
        void featherSide(std::vector<uint8_t> &raw, int w, int h, bool left)
        {
            const int band = std::max(1, int(w * 0.14f));
            for (int y = 0; y < h; ++y)
                for (int k = 0; k < band; ++k)
                {
                    const int x = left ? k : w - 1 - k;
                    const float t = float(k) / float(band);
                    const float g = t * t * (3 - 2 * t);
                    uint8_t &a = raw[(size_t(y) * w + x) * 4 + 3];
                    a = uint8_t(float(a) * g);
                }
        }

        bool loadSlot(const Slot &s)
        {
            ImageEntry &e = imageAtlas.entries[static_cast<int>(s.id)];
            e = ImageEntry{};
            const std::filesystem::path path = findCandidate(s);
            int srcW = 0, srcH = 0;
            std::vector<uint8_t> raw;
            if (path.empty() || !core::readPng(path, srcW, srcH, raw))
                return false;
            if (s.treat == Treat::Whiten)
                for (size_t i = 0; i < raw.size(); i += 4)
                {
                    // white, and what is drawn dark inside the glyph (the "?" in its disc) cut out
                    const int lum = (raw[i] * 3 + raw[i + 1] * 6 + raw[i + 2]) / 10;
                    raw[i + 3] = uint8_t(raw[i + 3] * std::clamp((lum - 40) * 255 / 120, 0, 255) / 255);
                    raw[i] = raw[i + 1] = raw[i + 2] = 255;
                }
            else if (s.treat == Treat::Skyline)
            {
                // as the game menu: the buildings are darker than the sky; keep the top half (the city against the sky)
                srcH = std::max(1, srcH / 2);
                raw.resize(size_t(srcW) * srcH * 4);
                for (size_t i = 0; i < raw.size(); i += 4)
                {
                    const int lum = (raw[i] + raw[i + 1] + raw[i + 2]) / 3;
                    raw[i + 3] = uint8_t(std::clamp((30 - lum) * 255 / 7, 0, 255));
                    raw[i] = raw[i + 1] = raw[i + 2] = 255;
                }
                g_skylineW = srcW;
                g_skylineH = srcH;
                g_skylineAlpha.resize(size_t(srcW) * srcH);
                for (size_t i = 0; i < g_skylineAlpha.size(); ++i)
                    g_skylineAlpha[i] = raw[i * 4 + 3];
            }
            if (s.trim)
                cropToOpaque(raw, srcW, srcH);
            g_cutLeft[int(s.id)] = false;
            if (s.feather)
            {
                const bool left = cutColumn(raw, srcW, srcH, 0), right = cutColumn(raw, srcW, srcH, srcW - 1);
                if (left)
                    featherSide(raw, srcW, srcH, true);
                if (right)
                    featherSide(raw, srcW, srcH, false);
                g_cutLeft[int(s.id)] = left;
            }
            // the region keeps the image's aspect
            const float scale = std::min(float(s.maxW) / float(srcW), float(s.maxH) / float(srcH));
            const int dstW = std::max(1, int(float(srcW) * std::min(scale, 1.0f) + 0.5f));
            const int dstH = std::max(1, int(float(srcH) * std::min(scale, 1.0f) + 0.5f));
            std::vector<uint8_t> resized(static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4);
            core::resizeRgba(raw.data(), srcW, srcH, resized.data(), dstW, dstH);

            // Premultiply alpha for clean GPU linear filtering & premultiplied blending
            for (size_t i = 0; i < resized.size(); i += 4)
            {
                const uint32_t a = resized[i + 3];
                resized[i + 0] = static_cast<uint8_t>((resized[i + 0] * a + 127) / 255);
                resized[i + 1] = static_cast<uint8_t>((resized[i + 1] * a + 127) / 255);
                resized[i + 2] = static_cast<uint8_t>((resized[i + 2] * a + 127) / 255);
            }

            // Copy into atlas with 1px clamped edge padding
            const int atlasW = imageAtlas.width, atlasH = imageAtlas.height;
            for (int y = -1; y <= dstH; ++y)
            {
                const int sy = std::clamp(y, 0, dstH - 1);
                const int ay = s.dstY + y;
                if (ay < 0 || ay >= atlasH)
                    continue;
                for (int x = -1; x <= dstW; ++x)
                {
                    const int sx = std::clamp(x, 0, dstW - 1);
                    const int ax = s.dstX + x;
                    if (ax < 0 || ax >= atlasW)
                        continue;
                    std::memcpy(&imageAtlas.pixels[(static_cast<size_t>(ay) * atlasW + ax) * 4],
                                &resized[(static_cast<size_t>(sy) * dstW + sx) * 4], 4);
                }
            }
            e.uv[0] = (static_cast<float>(s.dstX) + 0.5f) / static_cast<float>(atlasW);
            e.uv[1] = (static_cast<float>(s.dstY) + 0.5f) / static_cast<float>(atlasH);
            e.uv[2] = (static_cast<float>(s.dstX + dstW) - 0.5f) / static_cast<float>(atlasW);
            e.uv[3] = (static_cast<float>(s.dstY + dstH) - 0.5f) / static_cast<float>(atlasH);
            e.width = srcW;
            e.height = srcH;
            e.aspect = srcH > 0 ? static_cast<float>(srcW) / static_cast<float>(srcH) : 1.0f;
            e.valid = true;
            return true;
        }
    }

    bool imagesInit(const std::filesystem::path &assetsDir)
    {
        constexpr int kAtlasW = 2048;
        constexpr int kAtlasH = 4416;
        imageAtlas.width = kAtlasW;
        imageAtlas.height = kAtlasH;
        imageAtlas.pixels.assign(static_cast<size_t>(kAtlasW) * static_cast<size_t>(kAtlasH) * 4, 0);
        // assetsDir is <root>/launcher/assets (or <root>/assets in a flat layout)
        g_root = assetsDir.parent_path().filename() == "launcher" ? assetsDir.parent_path().parent_path()
                                                                   : assetsDir.parent_path();
        bool anyLoaded = false;
        for (const Slot &s : slots())
            anyLoaded |= loadSlot(s);
        ++imageAtlas.generation;
        return anyLoaded;
    }

    bool imagesRefresh()
    {
        const double now = double(std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::steady_clock::now().time_since_epoch()).count()) / 1000.0;
        if (g_root.empty() || now - g_lastRefresh < 2.0)
            return false;
        g_lastRefresh = now;
        bool changed = false;
        for (const Slot &s : slots())
            if (!imageAtlas.entries[static_cast<int>(s.id)].valid && !findCandidate(s).empty())
                changed |= loadSlot(s);
        if (changed)
            ++imageAtlas.generation;
        return changed;
    }

    bool imageCutLeft(ImageId id) { return g_cutLeft[int(id)]; }

    float imageAlphaAt(ImageId id, float u, float v)
    {
        if (id != ImageId::Skyline || g_skylineAlpha.empty() || u < 0 || u >= 1 || v < 0 || v >= 1)
            return 0.0f;
        const int x = std::clamp(int(u * float(g_skylineW)), 0, g_skylineW - 1);
        const int y = std::clamp(int(v * float(g_skylineH)), 0, g_skylineH - 1);
        return float(g_skylineAlpha[size_t(y) * g_skylineW + x]) / 255.0f;
    }

    ImageId promptImage(std::string_view file)
    {
        const auto &files = promptFiles();
        for (size_t i = 0; i < files.size(); ++i)
            if (file == files[i].second + ".png" || file == files[i].second)
            {
                const ImageId id = ImageId(int(ImageId::PromptFirst) + int(i));
                return imageInfo(id).valid ? id : ImageId::Count;
            }
        return ImageId::Count;
    }

    const ImageEntry &imageInfo(ImageId id)
    {
        const int idx = static_cast<int>(id);
        if (idx >= 0 && idx < static_cast<int>(ImageId::Count))
            return imageAtlas.entries[idx];
        return imageAtlas.entries[0];
    }

    namespace
    {
        std::vector<Instance> &target() { return draw.layer == Layer::Overlay ? draw.overlay : draw.instances; }

        // a new instance with the current clip, offset and opacity applied; null when clipped away entirely
        Instance *add(Kind kind, Rect r, float grow)
        {
            r.x += draw.dx;
            r.y += draw.dy;
            if (r.right() + grow <= draw.clip[0] || r.bottom() + grow <= draw.clip[1] || r.x - grow >= draw.clip[2] ||
                r.y - grow >= draw.clip[3] || draw.opacity <= 0.0f)
                return nullptr;
            Instance &i = target().emplace_back();
            std::memset(&i, 0, sizeof(i));
            i.rect[0] = r.x;
            i.rect[1] = r.y;
            i.rect[2] = r.right();
            i.rect[3] = r.bottom();
            std::memcpy(i.clip, draw.clip, sizeof(i.clip));
            i.kind = kind;
            return &i;
        }

        Color faded(Color c) { return draw.opacity >= 1.0f ? c : core::fade(c, draw.opacity); }
    }

    void beginFrame(float width, float height)
    {
        draw.instances.clear();
        draw.overlay.clear();
        draw.layer = Layer::Base;
        draw.width = width;
        draw.height = height;
        draw.clip[0] = draw.clip[1] = 0;
        draw.clip[2] = width;
        draw.clip[3] = height;
        draw.opacity = 1;
        draw.dx = draw.dy = 0;
        draw.clipStack.clear();
        draw.opacityStack.clear();
        draw.offsetStack.clear();
    }

    void endFrame()
    {
        draw.instances.insert(draw.instances.end(), draw.overlay.begin(), draw.overlay.end());
        draw.overlay.clear();
    }

    Layer setLayer(Layer layer)
    {
        const Layer previous = draw.layer;
        draw.layer = layer;
        return previous;
    }

    void pushClip(Rect r)
    {
        draw.clipStack.push_back({draw.clip[0], draw.clip[1], draw.clip[2], draw.clip[3]});
        r.x += draw.dx;
        r.y += draw.dy;
        draw.clip[0] = std::max(draw.clip[0], r.x);
        draw.clip[1] = std::max(draw.clip[1], r.y);
        draw.clip[2] = std::min(draw.clip[2], r.right());
        draw.clip[3] = std::min(draw.clip[3], r.bottom());
    }

    void pushClipAbsolute(Rect r)
    {
        draw.clipStack.push_back({draw.clip[0], draw.clip[1], draw.clip[2], draw.clip[3]});
        draw.clip[0] = r.x;
        draw.clip[1] = r.y;
        draw.clip[2] = r.right();
        draw.clip[3] = r.bottom();
    }

    void popClip()
    {
        if (draw.clipStack.empty())
            return;
        const auto c = draw.clipStack.back();
        draw.clipStack.pop_back();
        std::memcpy(draw.clip, c.data(), sizeof(draw.clip));
    }

    Rect currentClip()
    {
        return {draw.clip[0] - draw.dx, draw.clip[1] - draw.dy, std::max(draw.clip[2] - draw.clip[0], 0.0f),
                std::max(draw.clip[3] - draw.clip[1], 0.0f)};
    }

    void pushOpacity(float opacity)
    {
        draw.opacityStack.push_back(draw.opacity);
        draw.opacity *= core::clamp01(opacity);
    }

    void popOpacity()
    {
        if (draw.opacityStack.empty())
            return;
        draw.opacity = draw.opacityStack.back();
        draw.opacityStack.pop_back();
    }

    void pushOffset(float dx, float dy)
    {
        draw.offsetStack.emplace_back(draw.dx, draw.dy);
        draw.dx += dx;
        draw.dy += dy;
    }

    void popOffset()
    {
        if (draw.offsetStack.empty())
            return;
        draw.dx = draw.offsetStack.back().first;
        draw.dy = draw.offsetStack.back().second;
        draw.offsetStack.pop_back();
    }

    void rectEx(Rect r, Color from, Color to, Corners radius, Color border, float borderWidth, Gradient direction)
    {
        if (r.w <= 0 || r.h <= 0)
            return;
        Instance *i = add(kRect, r, 1);
        if (!i)
            return;
        i->radii[0] = radius.tl;
        i->radii[1] = radius.tr;
        i->radii[2] = radius.br;
        i->radii[3] = radius.bl;
        i->color0 = faded(from);
        i->color1 = faded(to);
        i->border = faded(border);
        i->params[0] = borderWidth;
        i->params[3] = direction == Gradient::Horizontal ? 1.0f : 0.0f;
    }

    void rect(Rect r, Color fill, Corners radius) { rectEx(r, fill, fill, radius, 0, 0); }

    void gradient(Rect r, Color from, Color to, Corners radius, Gradient direction)
    {
        rectEx(r, from, to, radius, 0, 0, direction);
    }

    void outline(Rect r, Color border, float width, Corners radius) { rectEx(r, 0, 0, radius, border, width); }

    void shadow(Rect r, Color color, float sigma, float radius)
    {
        Instance *i = add(kShadow, r, 3 * sigma + 1);
        if (!i)
            return;
        i->radii[0] = i->radii[1] = i->radii[2] = i->radii[3] = radius;
        i->color0 = faded(color);
        i->params[1] = sigma;
    }

    void line(float x0, float y0, float x1, float y1, float thickness, Color color)
    {
        const float pad = thickness * 0.5f + 1;
        const Rect bounds{std::min(x0, x1) - pad, std::min(y0, y1) - pad, std::fabs(x1 - x0) + 2 * pad,
                          std::fabs(y1 - y0) + 2 * pad};
        Instance *i = add(kLine, bounds, 0);
        if (!i)
            return;
        i->uv[0] = x0 + draw.dx;
        i->uv[1] = y0 + draw.dy;
        i->uv[2] = x1 + draw.dx;
        i->uv[3] = y1 + draw.dy;
        i->color0 = faded(color);
        i->params[2] = thickness;
    }

    void arc(float cx, float cy, float radius, float thickness, float start, float sweep, Color color)
    {
        if (sweep <= 0)
            return;
        const float outer = radius + thickness * 0.5f + 1;
        Instance *i = add(kArc, {cx - outer, cy - outer, outer * 2, outer * 2}, 0);
        if (!i)
            return;
        i->uv[0] = start;
        i->uv[1] = std::min(sweep, 2 * core::kPi);
        i->uv[2] = radius;
        i->uv[3] = thickness;
        i->color0 = faded(color);
    }

    void quad(const float corners[8], Color color)
    {
        float x0 = corners[0], y0 = corners[1], x1 = corners[0], y1 = corners[1];
        for (int k = 1; k < 4; ++k)
        {
            x0 = std::min(x0, corners[k * 2]);
            x1 = std::max(x1, corners[k * 2]);
            y0 = std::min(y0, corners[k * 2 + 1]);
            y1 = std::max(y1, corners[k * 2 + 1]);
        }
        Instance *i = add(kQuad, {x0, y0, x1 - x0, y1 - y0}, 1);
        if (!i)
            return;
        float *slots[4] = {&i->uv[0], &i->uv[2], &i->radii[0], &i->radii[2]};
        for (int k = 0; k < 4; ++k)
        {
            slots[k][0] = corners[k * 2] + draw.dx;
            slots[k][1] = corners[k * 2 + 1] + draw.dy;
        }
        i->color0 = faded(color);
    }

    void circle(float cx, float cy, float radius, Color color)
    {
        rect({cx - radius, cy - radius, radius * 2, radius * 2}, color, radius);
    }

    void glyph(Rect r, const float uv[4], Color color, float blur)
    {
        Instance *i = add(kGlyph, r, blur > 0 ? blur + 1 : 0);
        if (!i)
            return;
        std::memcpy(i->uv, uv, sizeof(i->uv));
        i->color0 = faded(color);
        i->params[1] = std::max(blur, 0.0f);
    }

    void image(Rect r, ImageId id, Corners radius, Color tint, Color border, float borderWidth)
    {
        if (r.w <= 0 || r.h <= 0)
            return;
        const ImageEntry &e = imageInfo(id);
        if (!e.valid)
            return;
        Instance *i = add(kImage, r, 1);
        if (!i)
            return;
        std::memcpy(i->uv, e.uv, sizeof(i->uv));
        i->radii[0] = radius.tl;
        i->radii[1] = radius.tr;
        i->radii[2] = radius.br;
        i->radii[3] = radius.bl;
        i->color0 = faded(tint);
        i->border = faded(border);
        i->params[0] = borderWidth;
    }

    void imageFlippedV(Rect r, ImageId id, Color tint)
    {
        if (r.w <= 0 || r.h <= 0)
            return;
        const ImageEntry &e = imageInfo(id);
        if (!e.valid)
            return;
        Instance *i = add(kImage, r, 1);
        if (!i)
            return;
        i->uv[0] = e.uv[0];
        i->uv[1] = e.uv[3];
        i->uv[2] = e.uv[2];
        i->uv[3] = e.uv[1];
        i->radii[0] = i->radii[1] = i->radii[2] = i->radii[3] = 0;
        i->color0 = faded(tint);
        i->border = 0;
        i->params[0] = 0;
    }

    void imageCover(Rect r, ImageId id, Corners radius, Color tint)
    {
        if (r.w <= 0 || r.h <= 0)
            return;
        const ImageEntry &e = imageInfo(id);
        if (!e.valid)
            return;
        Instance *i = add(kImage, r, 1);
        if (!i)
            return;
        float u0 = e.uv[0], v0 = e.uv[1], u1 = e.uv[2], v1 = e.uv[3];
        const float boxAspect = r.w / r.h;
        if (boxAspect > e.aspect)
        {
            // Box is wider than image: crop top/bottom slightly
            const float keep = e.aspect / boxAspect;
            const float span = v1 - v0;
            const float trim = span * (1.0f - keep) * 0.4f; // bias slightly towards top of image
            v0 += trim;
            v1 -= span * (1.0f - keep) - trim;
        }
        else if (boxAspect < e.aspect)
        {
            // Box is taller than image: crop left/right
            const float keep = boxAspect / e.aspect;
            const float span = u1 - u0;
            const float trim = span * (1.0f - keep) * 0.5f;
            u0 += trim;
            u1 -= trim;
        }
        i->uv[0] = u0;
        i->uv[1] = v0;
        i->uv[2] = u1;
        i->uv[3] = v1;
        i->radii[0] = radius.tl;
        i->radii[1] = radius.tr;
        i->radii[2] = radius.br;
        i->radii[3] = radius.bl;
        i->color0 = faded(tint);
    }
}
