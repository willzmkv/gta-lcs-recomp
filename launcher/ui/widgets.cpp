#include "widgets.h"

#include "model/sound.h"
#include "render/draw.h"
#include "ui/theme.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace ui
{
    using namespace render;
    using core::fade;
    using core::mix;
    using core::rgb;
    using core::withAlpha;

    namespace
    {
        // the label's baseline that centres the text's cap height in r
        float centredBaseline(Font font, float size, const Rect &r)
        {
            const FontMetrics m = metrics(font, size);
            return std::floor(r.cy() + (m.ascent - m.descent) * 0.5f + 0.5f);
        }

        void focusRing(const Rect &r, float amount, float radius)
        {
            if (amount <= 0.01f)
                return;
            const float g = px(3);
            outline({r.x - g, r.y - g, r.w + 2 * g, r.h + 2 * g}, withAlpha(theme::kPink, 0.85f * amount), px(2),
                    radius + g);
        }

        struct ScrollState
        {
            float pos = 0, target = 0, content = 0;
            Rect view;
            float bar = 0;          // scrollbar visibility 0..1
            double lastScroll = -10;
            bool dragging = false;
            float dragMouse = 0, dragPos = 0;
            bool stick = true;      // at the end: a log follows it
            bool toEnd = false;
            uint64_t frame = 0;
        };
        std::unordered_map<Id, ScrollState> g_scrolls;
    }

    // ---- text -----------------------------------------------------------------------------------------------------

    void label(Font font, float size, Rect r, Color color, std::string_view text, Align align)
    {
        const std::string shown = ellipsize(font, size, text, r.w);
        const float w = measure(font, size, shown);
        const float x = align == Align::Left ? r.x : align == Align::Centre ? r.cx() - w * 0.5f : r.right() - w;
        drawText(font, size, x, centredBaseline(font, size, r), color, shown);
    }

    float paragraphHeight(Font font, float size, float width, std::string_view text, float lineHeight)
    {
        if (text.empty())
            return 0;
        return float(wrap(font, size, text, width).size()) * std::ceil(size * lineHeight);
    }

    float paragraph(Font font, float size, Rect r, Color color, std::string_view text, float lineHeight)
    {
        if (text.empty())
            return 0;
        const float step = std::ceil(size * lineHeight);
        const FontMetrics m = metrics(font, size);
        float y = r.y;
        for (const std::string &line : wrap(font, size, text, r.w))
        {
            drawText(font, size, r.x, y + std::floor((step + m.ascent - m.descent) * 0.5f), color, line);
            y += step;
        }
        return y - r.y;
    }

    void eyebrow(float x, float y, Color color, std::string_view text)
    {
        // small capitals with a little tracking: one glyph at a time
        const float size = px(theme::kEyebrow);
        float pen = x;
        for (size_t at = 0; at < text.size();)
        {
            const size_t start = at;
            nextCodepoint(text, at);
            pen = drawText(kFontSemibold, size, pen, y + metrics(kFontSemibold, size).ascent, color,
                           text.substr(start, at - start)) + px(1.1f);
        }
    }

    // ---- controls -------------------------------------------------------------------------------------------------

    // what a label shows: the text before "##" (what follows only tells widgets with the same text apart)
    std::string_view shownText(std::string_view label) { return label.substr(0, label.find("##")); }

    namespace
    {
        // a button's badge: small capitals on solid pink
        constexpr float kBadgeText = 10.5f;
        float badgeWidth(std::string_view badge)
        {
            return badge.empty() ? 0 : std::ceil(measure(kFontSemibold, px(kBadgeText), badge) + px(14));
        }
        void drawBadge(float x, float cy, std::string_view badge)
        {
            const Rect r{x, std::round(cy - px(9)), badgeWidth(badge), px(18)};
            rect(r, theme::kPink, r.h * 0.5f);
            drawText(kFontSemibold, px(kBadgeText), r.x + px(7), centredBaseline(kFontSemibold, px(kBadgeText), r), theme::kOnPink, badge);
        }
    }

    namespace
    {
        // a button's words: the default face is the game menus' (Oswald capitals, a touch larger); an explicit face as asked
        struct ButtonFace
        {
            Font font;
            float size;
            std::string text;
        };
        ButtonFace buttonFace(std::string_view label, float size, Font font)
        {
            const std::string_view text = shownText(label);
            const float s = size > 0 ? size : px(theme::kBody);
            if (font == kFontSemibold)
                return {kFontDisplay, s * 1.12f, upper(text)};
            return {font, s, std::string(text)};
        }
    }

    float buttonWidth(std::string_view label, char32_t icon, float size, Font font, std::string_view badge)
    {
        const ButtonFace f = buttonFace(label, size, font);
        const float s = size > 0 ? size : px(theme::kBody);
        return std::ceil(measure(f.font, f.size, f.text) + px(36) + (icon ? s + px(10) : 0) +
                         (badge.empty() ? 0 : badgeWidth(badge) + px(10)));
    }

    bool button(std::string_view label, Rect r, ButtonStyle style, char32_t icon, bool enabled, float size, Font font,
                std::string_view badge)
    {
        const Interaction in = interact(id(label), r, true, enabled);
        const ButtonFace face = buttonFace(label, size, font);
        Widget &w = *in.w;
        const float s = size > 0 ? size : px(theme::kBody);
        const float radius = std::min(px(theme::kRadiusSmall), r.h * 0.5f);
        Rect box = r.scaled(1.0f - 0.025f * w.press);
        render::pushOpacity(enabled ? 1.0f : 0.45f);
        Color textColor = theme::kText;
        switch (style)
        {
        case ButtonStyle::Primary:
            shadow(box.offset(0, px(3)), theme::shade(0.45f + 0.15f * w.hover), px(10), radius);
            rect(box, mix(theme::kPink, theme::kPinkHi, w.hover), radius);
            textColor = theme::kOnPink;
            break;
        case ButtonStyle::Secondary:
            // the game menus' row: dark, the white selection when hovered
            rect(box, theme::ink(0.07f), radius);
            if (w.hover > 0.01f)
                gradient(box, theme::ink(0.97f * w.hover), theme::ink(0.34f * w.hover), radius, Gradient::Horizontal);
            textColor = mix(theme::kText, theme::selectionText(), w.hover);
            break;
        case ButtonStyle::Ghost:
            rect(box, theme::ink(0.06f * w.hover + 0.04f * w.press), radius);
            textColor = mix(theme::kDim, theme::kText, w.hover);
            break;
        case ButtonStyle::Danger:
            rectEx(box, mix(theme::kDangerFill, theme::kDangerFillHi, w.hover), mix(theme::kDangerFill, theme::kDangerFillHi, w.hover), radius,
                   withAlpha(theme::kRed, 0.35f), hairline());
            textColor = mix(theme::kDangerText, theme::kText, 0.6f * w.hover);
            break;
        }
        const float textW = measure(face.font, face.size, face.text);
        const float iconW = icon ? s + px(10) : 0;
        const float badgeW = badge.empty() ? 0 : badgeWidth(badge) + px(10);
        float x = std::floor(box.cx() - (textW + iconW + badgeW) * 0.5f);
        if (icon)
        {
            ui::icon(icon, s * 0.95f, x + s * 0.5f, box.cy(), textColor);
            x += iconW;
        }
        drawText(face.font, face.size, x, centredBaseline(face.font, face.size, box), textColor, face.text);
        if (!badge.empty())
            drawBadge(x + textW + px(10), box.cy(), badge);
        render::popOpacity();
        focusRing(r, w.focus, radius);
        return in.clicked && enabled;
    }

    bool iconButton(std::string_view idLabel, char32_t icon, Rect r, std::string_view tip, bool enabled, float iconSize)
    {
        const Interaction in = interact(id(idLabel), r, true, enabled);
        Widget &w = *in.w;
        const float radius = std::min(px(theme::kRadiusSmall), r.h * 0.5f);
        rect(r.scaled(1.0f - 0.06f * w.press), theme::ink(0.08f * w.hover + 0.05f * w.press), radius);
        const Color c = enabled ? mix(theme::kDim, theme::kText, w.hover) : theme::kFaint;
        drawIcon(kFontIcons, iconSize > 0 ? iconSize : px(15), r.cx(), r.cy(), c, icon);
        focusRing(r, w.focus, radius);
        tooltip(id(idLabel), r, tip);
        return in.clicked && enabled;
    }

    bool segmented(std::string_view idLabel, Rect r, const std::vector<std::string> &options, int &selected, bool enabled)
    {
        pushId(idLabel);
        Widget &w = widget(id("#track"));
        const int n = int(options.size());
        const float seg = r.w / float(std::max(n, 1));
        if (w.fresh)
            w.spring.snap(float(selected));
        spring(w.spring, float(selected), 420, 0.82f);
        const float radius = px(theme::kRadiusSmall + 1);
        render::pushOpacity(enabled ? 1.0f : 0.5f);
        rectEx(r, theme::kBase, theme::kBase, radius, theme::ink(0.06f), hairline());
        // the thumb slides on a spring to the chosen segment
        const Rect thumb = Rect{r.x + w.spring.value * seg, r.y, seg, r.h}.inset(px(3));
        shadow(thumb.offset(0, px(2)), theme::shade(0.67f), px(6), radius - px(3));
        rectEx(thumb, theme::kSurfaceTop, theme::kSurfaceHi, radius - px(3), theme::ink(0.08f), hairline());
        bool changed = false;
        for (int i = 0; i < n; ++i)
        {
            const Rect cell{r.x + float(i) * seg, r.y, seg, r.h};
            const Interaction in = interact(id(options[size_t(i)]), cell, true, enabled);
            if (in.clicked && selected != i)
            {
                selected = i;
                changed = true;
            }
            const float near = core::clamp01(1.0f - std::fabs(w.spring.value - float(i)));
            const Color c = mix(mix(theme::kFaint, theme::kDim, in.w->hover), theme::kText, near);
            label(kFontSemibold, px(theme::kSmall), cell.inset(px(8), 0), c, options[size_t(i)], Align::Centre);
            focusRing(cell.inset(px(2)), in.w->focus, radius);
        }
        render::popOpacity();
        popId();
        return changed;
    }

    bool toggle(std::string_view idLabel, Rect r, bool &value, bool enabled)
    {
        const Interaction in = interact(id(idLabel), r, true, enabled);
        Widget &w = *in.w;
        if (in.clicked)
            value = !value;
        if (w.fresh)
            w.spring.snap(value ? 1.0f : 0.0f);
        spring(w.spring, value ? 1.0f : 0.0f, 500, 0.7f);
        const float t = core::clamp01(w.spring.value);
        const Rect track = centred(r, px(38), px(22)).offset(r.w * 0.5f - px(19), 0);
        rectEx(track, mix(theme::kSurfaceTop, theme::kPink, t), mix(theme::kSurfaceTop, theme::kPinkHi, t), track.h * 0.5f,
               theme::ink(0.08f * (1 - t)), hairline());
        const float knob = px(16) * (1.0f + 0.12f * w.press);
        const float kx = track.x + px(3) + knob * 0.5f + w.spring.value * (track.w - px(6) - knob);
        shadow({kx - knob * 0.5f, track.cy() - knob * 0.5f + px(1), knob, knob}, theme::shade(0.67f), px(3), knob * 0.5f);
        circle(kx, track.cy(), knob * 0.5f, mix(theme::kDim, rgb(0xFFFFFF), std::max(t, w.hover * 0.5f)));
        focusRing(track, w.focus, track.h * 0.5f);
        return in.clicked;
    }

    bool choiceRow(std::string_view idLabel, Rect r, std::string_view title, std::string_view detail, bool selected,
                   bool enabled)
    {
        const Interaction in = interact(id(idLabel), r, true, enabled);
        Widget &w = *in.w;
        if (w.fresh)
            w.spring.snap(selected ? 1.0f : 0.0f);
        spring(w.spring, selected ? 1.0f : 0.0f, 520, 0.6f);
        rect(r, theme::ink(0.035f * w.hover + 0.03f * core::clamp01(w.spring.value)), px(10));
        const float cx = r.x + px(22), cy = r.y + r.h * 0.5f;
        const float ring = px(9);
        outline({cx - ring, cy - ring, ring * 2, ring * 2}, mix(theme::kFaint, theme::kPink, core::clamp01(w.spring.value)),
                px(1.6f), ring);
        const float dot = px(4.5f) * std::max(0.0f, w.spring.value);
        if (dot > 0.2f)
            circle(cx, cy, dot, theme::kPink);
        const float tx = r.x + px(44);
        if (detail.empty())
            label(kFontBody, px(theme::kBody), {tx, r.y, r.right() - tx - px(12), r.h}, theme::kText, title);
        else
        {
            label(kFontSemibold, px(theme::kBody), {tx, r.y + r.h * 0.5f - px(19), r.right() - tx - px(12), px(20)},
                  theme::kText, title);
            label(kFontBody, px(theme::kSmall), {tx, r.y + r.h * 0.5f + px(1), r.right() - tx - px(12), px(18)},
                  theme::kDim, detail);
        }
        focusRing(r, w.focus, px(10));
        return in.clicked && enabled;
    }

    // Upper case for the display face (Oswald): ASCII and Latin-1 letters (the PT-BR accents), the rest as is
    std::string upper(std::string_view text)
    {
        std::string out;
        out.reserve(text.size());
        for (size_t i = 0; i < text.size(); ++i)
        {
            const unsigned char c = static_cast<unsigned char>(text[i]);
            if (c >= 'a' && c <= 'z')
                out.push_back(char(c - 32));
            else if (c == 0xC3 && i + 1 < text.size())
            {
                unsigned char n = static_cast<unsigned char>(text[i + 1]);
                if (n >= 0xA0 && n <= 0xBE && n != 0xB7) // à..þ except ÷
                    n = static_cast<unsigned char>(n - 0x20);
                out.push_back(char(c));
                out.push_back(char(n));
                ++i;
            }
            else
                out.push_back(char(c));
        }
        return out;
    }

    // JOGAR: the one crimson block on the page, its label in the game menus' Oswald
    void icon(char32_t glyph, float size, float cx, float cy, Color color)
    {
        using namespace theme::icon;
        ImageId id = ImageId::Count;
        switch (glyph)
        {
        case kPlayFilled: id = ImageId::GlyphStart; break;
        case kFolder:
        case kOpenFile:
        case kOpen: id = ImageId::GlyphLoad; break;
        case kCrossedTools:
        case kRepair: id = ImageId::GlyphSave; break;
        case kSync:
        case kRefresh: id = ImageId::GlyphResume; break;
        case kChip: id = ImageId::GlyphDisplay; break;
        case kSettings: id = ImageId::GlyphSettings; break;
        case kInfo: id = ImageId::GlyphHelp; break;
        default: break;
        }
        if (id != ImageId::Count && imageInfo(id).valid)
        {
            const float s = size * 1.18f; // the glyphs sit inside their square with a margin
            image({std::round(cx - s * 0.5f), std::round(cy - s * 0.5f), s, s}, id, {}, color);
            return;
        }
        drawIcon(kFontIcons, size, cx, cy, color, glyph);
    }

    bool playGameButton(std::string_view label, Rect r, char32_t icon, bool enabled)
    {
        const Interaction in = interact(id(label), r, true, enabled);
        const std::string text = upper(shownText(label));
        Widget &w = *in.w;

        const float radius = px(3.0f);
        const float lift = (w.hover - w.press) * px(1.5f);
        const Rect box = r.scaled(1.0f - 0.03f * w.press).offset(0, -lift);

        render::pushOpacity(enabled ? 1.0f : 0.50f);
        shadow(box.offset(0, px(6)), theme::shade(0.70f), px(14), radius);
        rect(box, mix(theme::kPink, theme::kPinkHi, w.hover), radius);
        gradient({box.x, box.y, box.w, box.h * 0.55f}, rgb(0xFFFFFF, 26), rgb(0xFFFFFF, 0), {radius, radius, 0, 0});

        const float fontSize = px(23.0f);
        const float iconSize = px(19.0f);
        const float gap = px(12.0f);
        const float textW = measure(kFontDisplay, fontSize, text);
        const float totalW = (icon ? iconSize + gap : 0.0f) + textW;
        float x = std::floor(box.cx() - totalW * 0.5f);
        if (icon)
        {
            ui::icon(icon, iconSize, x + iconSize * 0.5f, box.cy(), theme::kOnPink);
            x += iconSize + gap;
        }
        drawText(kFontDisplay, fontSize, x, centredBaseline(kFontDisplay, fontSize, box), theme::kOnPink, text);
        render::popOpacity();
        focusRing(r, w.focus, radius);

        if (in.clicked && enabled)
        {
            sound::play(sound::Sfx::Play);
            return true;
        }
        return false;
    }

    // The Home's action stack, as the game's pause hub: a dark row; hovered, the menus' white selection with dark ink
    bool rockstarButton(std::string_view idLabel, Rect r, char32_t icon, std::string_view line1,
                        std::string_view line2, bool enabled)
    {
        const Interaction in = interact(id(idLabel), r, true, enabled);
        Widget &w = *in.w;
        const float lift = (w.hover - w.press) * px(1.0f);
        const Rect box = r.scaled(1.0f - 0.02f * w.press).offset(0, -lift);

        render::pushOpacity(enabled ? 1.0f : 0.48f);
        shadow(box.offset(0, px(4)), theme::shade(0.55f), px(10), 0);
        rect(box, withAlpha(theme::kBase, 0.86f));
        if (w.hover > 0.01f)
            gradient(box, theme::ink(0.97f * w.hover), theme::ink(0.34f * w.hover), {}, Gradient::Horizontal);
        rect({box.x, box.bottom() - 1, box.w, 1}, theme::ink(0.10f * (1.0f - w.hover)));

        const Color fgCol = mix(theme::kDim, theme::selectionText(), w.hover);
        const float iconCx = box.x + px(30);
        if (icon == theme::icon::kSteam)
        {
            const float steamSz = px(21.0f);
            image({iconCx - steamSz * 0.5f, box.cy() - steamSz * 0.5f, steamSz, steamSz}, ImageId::SteamLogo, {}, fgCol);
        }
        else
            ui::icon(icon, px(20), iconCx, box.cy(), fgCol);

        // one line, upper case: "SELECIONAR JOGO"
        std::string text = upper(line1);
        if (!line2.empty())
            text += " " + upper(line2);
        const float textX = box.x + px(54);
        label(kFontDisplay, px(15.5f), {textX, box.y, box.right() - textX - px(10), box.h}, fgCol, text, Align::Left);
        render::popOpacity();
        focusRing(r, w.focus, 0);

        if (in.clicked && enabled)
        {
            sound::play(sound::Sfx::Nav);
            return true;
        }
        return false;
    }

    bool sliderInt(std::string_view idLabel, Rect r, int &value, int minVal, int maxVal, int step,
                   std::string_view suffix, bool enabled)
    {
        const Id wid = id(idLabel);
        const float valW = px(68);
        const Rect trackHit{r.x, r.y, std::max(px(40), r.w - valW - px(8)), r.h};
        const Interaction in = interact(wid, trackHit, true, enabled);
        Widget &w = *in.w;

        bool changed = false;
        const int span = std::max(1, maxVal - minVal);
        if (enabled && (in.pressed || (w.value == 1 && platform::input.down[platform::kMouseLeft])))
        {
            w.value = 1;
            const float pad = px(8);
            const float t = core::clamp01((platform::input.mouseX - (trackHit.x + pad)) / std::max(1.0f, trackHit.w - 2 * pad));
            int raw = minVal + int(std::round(t * float(span)));
            if (step > 1)
                raw = minVal + ((raw - minVal + step / 2) / step) * step;
            raw = std::clamp(raw, minVal, maxVal);
            if (raw != value)
            {
                value = raw;
                changed = true;
            }
        }
        else if (!platform::input.down[platform::kMouseLeft])
        {
            w.value = 0;
        }

        const float frac = core::clamp01(float(value - minVal) / float(span));
        if (w.fresh)
            w.t = frac;
        animate(w.t, frac, 18.0f);

        render::pushOpacity(enabled ? 1.0f : 0.45f);
        const float trackH = px(6);
        const Rect track{trackHit.x + px(8), trackHit.cy() - trackH * 0.5f, trackHit.w - px(16), trackH};
        rect(track, rgb(0xFFFFFF, 28), trackH * 0.5f);
        const float fillW = std::max(trackH, track.w * core::clamp01(w.t));
        if (w.t > 0.005f)
            gradient({track.x, track.y, fillW, track.h}, theme::kPink, theme::kPinkHi, trackH * 0.5f, Gradient::Horizontal);

        const float knobX = track.x + track.w * core::clamp01(w.t);
        const float knobR = px(7.5f) + px(1.5f) * std::max(w.hover, float(w.value));
        shadow({knobX - knobR, track.cy() - knobR + px(1), knobR * 2, knobR * 2}, rgb(0x000000, 140), px(4), knobR);
        circle(knobX, track.cy(), knobR, rgb(0xFFFFFF));
        circle(knobX, track.cy(), knobR * 0.45f, theme::kPink);

        std::string valText = std::to_string(value);
        if (!suffix.empty())
            valText += std::string(suffix);
        label(kFontSemibold, px(12.5f), {trackHit.right() + px(6), r.y, valW, r.h}, theme::kText, valText, Align::Right);
        render::popOpacity();
        focusRing(trackHit, w.focus, px(6));
        return changed;
    }

    void perfBadge(Rect r, PerfImpact impact, std::string_view text)
    {
        Color col = theme::kTeal;
        switch (impact)
        {
        case PerfImpact::Zero:
        case PerfImpact::Low: col = theme::kTeal; break;
        case PerfImpact::Medium: col = theme::kAmber; break;
        case PerfImpact::High: col = theme::kRed; break;
        case PerfImpact::Extreme: col = theme::kPinkHi; break;
        }
        rectEx(r, withAlpha(col, 0.14f), withAlpha(col, 0.10f), r.h * 0.5f, withAlpha(col, 0.38f), hairline());
        circle(r.x + px(10), r.cy(), px(3.2f), col);
        label(kFontSemibold, px(10.5f), {r.x + px(18), r.y, r.w - px(24), r.h}, col, text, Align::Left);
    }

    // ---- the game menus' rows, sub-tabs, slider and switch; the build log --------------------------------------
    // (the "vc" names are historical)

    namespace
    {
        void drawVcChevron(float cx, float cy, bool rightDir, Color col, float scale = 1.0f)
        {
            const float dx = px(4.0f) * scale * (rightDir ? 1.0f : -1.0f);
            const float dy = px(6.5f) * scale;
            const float thick = px(2.0f);
            line(cx - dx, cy - dy, cx + dx, cy, thick, col);
            line(cx + dx, cy, cx - dx, cy + dy, thick, col);
        }

        // a row as the game's settings draw them: a hairline under it; hovered or held, the white selection fading to
        // translucent (dark ink on it, rowInk)
        void drawVcRowStripe(Rect r, int rowIndex, float hover, float press)
        {
            (void)rowIndex;
            const float sel = core::clamp01(hover * 0.9f + press * 0.1f);
            rect({r.x, r.bottom() - 1, r.w, 1}, theme::ink(0.10f * (1.0f - sel)));
            if (sel > 0.01f)
                gradient(r, theme::ink(0.97f * sel), theme::ink(0.34f * sel), {}, Gradient::Horizontal);
        }

        // the ink on a row: white, dark on the selection
        Color rowInk(float hover) { return mix(theme::kText, theme::selectionText(), core::clamp01(hover)); }
        Color rowInkDim(float hover) { return mix(theme::kDim, theme::selectionText(), core::clamp01(hover)); }

        // a chip slanted as the game's tab chips: a parallelogram leaning right
        void slantQuad(Rect r, float lean, Color c)
        {
            const float q[8] = {r.x + lean, r.y, r.right(), r.y, r.right() - lean, r.bottom(), r.x, r.bottom()};
            quad(q, c);
        }
        void slantOutline(Rect r, float lean, Color c, float t)
        {
            line(r.x + lean, r.y, r.right(), r.y, t, c);
            line(r.right(), r.y, r.right() - lean, r.bottom(), t, c);
            line(r.right() - lean, r.bottom(), r.x, r.bottom(), t, c);
            line(r.x, r.bottom(), r.x + lean, r.y, t, c);
        }
    }

    // the game's slider: a thin track, crimson filled up to a white marker
    void vcSliderTrack(Rect track, float t, float pressed, float s)
    {
        const Rect thin{track.x, track.cy() - px(2.5f) * s, track.w, px(5) * s};
        rect(thin, theme::ink(0.16f));
        const float fillW = thin.w * core::clamp01(t);
        if (fillW > 0.5f)
            rect({thin.x, thin.y, fillW, thin.h}, mix(theme::kPink, theme::kPinkHi, pressed));
        const float kx = thin.x + fillW;
        const float kh = px(16) * s * (1.0f + 0.1f * pressed);
        shadow({kx - px(1.5f) * s, track.cy() - kh * 0.5f + px(1), px(3) * s, kh}, theme::shade(0.5f), px(2), 0);
        rect({kx - px(1.5f) * s, track.cy() - kh * 0.5f, px(3) * s, kh}, rgb(0xFFFFFF));
    }

    // the game's switch: a crimson pill when on, a white knob
    void vcToggleSwitch(Rect togR, float t, float hover, float s)
    {
        const float radius = togR.h * 0.5f;
        rect(togR, mix(mix(theme::ink(0.22f), theme::ink(0.30f), hover), mix(theme::kPink, theme::kPinkHi, hover), t), radius);
        const float pad = px(3) * s;
        const float knob = togR.h - pad * 2;
        const float kx = togR.x + pad + t * (togR.w - pad * 2 - knob);
        shadow({kx, togR.y + pad + px(1) * s, knob, knob}, theme::shade(0.5f), px(2) * s, knob * 0.5f);
        circle(kx + knob * 0.5f, togR.cy(), knob * 0.5f, rgb(0xFFFFFF));
    }

    // a sub-tab: one of the game's slanted chips - white with dark ink when chosen, outlined otherwise
    bool vcSubTab(std::string_view idLabel, Rect r, std::string_view text, bool active)
    {
        const Interaction in = interact(id(idLabel), r, true);
        Widget &w = *in.w;
        if (w.fresh)
            w.t = active ? 1.0f : 0.0f;
        animate(w.t, active ? 1.0f : 0.0f, 18.0f);

        const float lean = std::min(px(10.0f), r.h * 0.28f);
        const Rect chip = r.inset(px(3), px(5)).scaled(1.0f - 0.03f * w.press);
        if (w.t < 0.99f)
        {
            slantQuad(chip, lean, theme::ink(0.10f * w.hover));
            slantOutline(chip, lean, theme::ink(0.28f + 0.2f * w.hover), hairline());
        }
        if (w.t > 0.01f)
            slantQuad(chip, lean, withAlpha(theme::current.ink, w.t * core::alphaOf(theme::current.ink)));

        const Color textCol = mix(mix(theme::kDim, theme::kText, w.hover), theme::selectionText(), w.t);
        const std::string caps = upper(text);
        const Rect textR = chip.inset(lean * 0.5f + px(6), 0);
        float fontSize = (r.w < px(135.0f)) ? px(12.5f) : px(14.0f);
        while (fontSize > px(10.5f) && measure(kFontDisplay, fontSize, caps) > textR.w)
            fontSize -= px(0.5f);
        label(kFontDisplay, fontSize, textR, textCol, caps, Align::Centre);
        focusRing(r, w.focus, px(2));

        if (in.clicked)
        {
            sound::play(sound::Sfx::Nav);
            return true;
        }
        return false;
    }

    bool vcCycleRow(std::string_view idLabel, Rect r, int rowIndex, std::string_view title,
                    const std::vector<std::string> &options, int &selected, bool *hoveredOut, bool enabled)
    {
        pushId(idLabel);
        const Interaction rowIn = interact(id("#row"), r, false, enabled);
        const float rightAreaW = std::min(px(280), r.w * 0.46f);
        const Rect ctrlR{r.right() - rightAreaW - px(14), r.y, rightAreaW, r.h};
        const Rect prevHit{ctrlR.x, ctrlR.y, px(44), ctrlR.h};
        const Rect nextHit{ctrlR.right() - px(44), ctrlR.y, px(44), ctrlR.h};
        const Rect valHit{prevHit.right(), ctrlR.y, nextHit.x - prevHit.right(), ctrlR.h};

        const Interaction prevIn = interact(id("#prev"), prevHit, true, enabled);
        const Interaction nextIn = interact(id("#next"), nextHit, false, enabled);
        const Interaction valIn = interact(id("#val"), valHit, false, enabled);

        const float hover = std::max({rowIn.w->hover, prevIn.w->hover, nextIn.w->hover, valIn.w->hover});
        const float press = std::max({prevIn.w->press, nextIn.w->press, valIn.w->press});
        if (hoveredOut && hover > 0.1f)
            *hoveredOut = true;

        render::pushOpacity(enabled ? 1.0f : 0.48f);
        drawVcRowStripe(r, rowIndex, hover, press);

        const Color tealText = rowInk(hover);
        label(kFontBody, px(15.0f), {r.x + px(20), r.y, ctrlR.x - r.x - px(28), r.h}, tealText, title, Align::Left);

        const int n = std::max(1, int(options.size()));
        selected = std::clamp(selected, 0, n - 1);
        bool changed = false;
        if (enabled && (prevIn.clicked || (prevIn.w->focus > 0.5f && platform::input.key(platform::kKeyLeft))))
        {
            selected = (selected - 1 + n) % n;
            changed = true;
        }
        else if (enabled && (nextIn.clicked || valIn.clicked ||
                             (prevIn.w->focus > 0.5f && platform::input.key(platform::kKeyRight))))
        {
            selected = (selected + 1) % n;
            changed = true;
        }

        if (changed)
            sound::play(sound::Sfx::Nav);

        const Color prevCol = mix(rowInkDim(hover), theme::kPink, prevIn.w->hover);
        const Color nextCol = mix(rowInkDim(hover), theme::kPink, nextIn.w->hover);
        drawVcChevron(prevHit.cx(), prevHit.cy(), false, prevCol, 1.0f - 0.08f * prevIn.w->press);
        drawVcChevron(nextHit.cx(), nextHit.cy(), true, nextCol, 1.0f - 0.08f * nextIn.w->press);

        const std::string_view shownVal = options.empty() ? std::string_view("-") : std::string_view(options[size_t(selected)]);
        label(kFontBody, px(15.0f), valHit.inset(px(4), 0), tealText, shownVal, Align::Centre);

        render::popOpacity();
        focusRing(ctrlR.inset(px(2)), prevIn.w->focus, px(4));
        popId();
        return changed;
    }

    bool vcToggleRow(std::string_view idLabel, Rect r, int rowIndex, std::string_view title, int &value,
                     bool *hoveredOut, bool enabled)
    {
        pushId(idLabel);
        const Interaction in = interact(id("#row"), r, true, enabled);
        Widget &w = *in.w;
        if (hoveredOut && w.hover > 0.1f)
            *hoveredOut = true;
        bool changed = false;
        if (enabled && (in.clicked || (w.focus > 0.5f && (platform::input.key(platform::kKeyLeft) ||
                                                          platform::input.key(platform::kKeyRight)))))
        {
            value = value ? 0 : 1;
            changed = true;
            sound::play(sound::Sfx::Nav);
        }
        if (w.fresh)
            w.spring.snap(value ? 1.0f : 0.0f);
        spring(w.spring, value ? 1.0f : 0.0f, 520, 0.72f);

        render::pushOpacity(enabled ? 1.0f : 0.48f);
        drawVcRowStripe(r, rowIndex, w.hover, w.press);
        const float togW = px(52), togH = px(26);
        const Rect togR{r.right() - px(20) - togW, std::floor(r.cy() - togH * 0.5f), togW, togH};
        label(kFontBody, px(15.0f), {r.x + px(20), r.y, togR.x - r.x - px(28), r.h}, rowInk(w.hover), title, Align::Left);
        vcToggleSwitch(togR, core::clamp01(w.spring.value), w.hover);
        render::popOpacity();
        focusRing(r.inset(px(2)), w.focus, px(4));
        popId();
        return changed;
    }

    bool vcKeyRow(std::string_view idLabel, Rect r, int rowIndex, std::string_view title, std::string_view keyName,
                  bool waiting, bool *hoveredOut)
    {
        pushId(idLabel);
        const Interaction in = interact(id("#row"), r, true, true);
        Widget &w = *in.w;
        if (hoveredOut && w.hover > 0.1f)
            *hoveredOut = true;
        const bool clicked = in.clicked || (w.focus > 0.5f && platform::input.key(platform::kKeyEnter));
        drawVcRowStripe(r, rowIndex, w.hover, w.press);
        const float keyW = std::min(px(260), r.w * 0.42f);
        label(kFontBody, px(15.0f), {r.x + px(20), r.y, r.w - keyW - px(48), r.h}, rowInk(w.hover), title, Align::Left);
        label(kFontSemibold, px(14.5f), {r.right() - px(20) - keyW, r.y, keyW, r.h},
              waiting ? theme::kPink : rowInk(w.hover), keyName, Align::Right);
        focusRing(r.inset(px(2)), w.focus, px(4));
        popId();
        return clicked;
    }

    void vcSectionRow(Rect r, std::string_view title)
    {
        const float textH = px(24);
        const Rect textR{r.x + px(4), r.bottom() - textH - px(12), r.w - px(8), textH};
        label(kFontDisplay, px(17.0f), textR, theme::kText, upper(title), Align::Left);
        gradient({textR.x, r.bottom() - px(6), r.w * 0.6f, px(2)}, theme::kPink, withAlpha(theme::kPink, 0), {},
                 Gradient::Horizontal);
    }

    bool vcSliderRow(std::string_view idLabel, Rect r, int rowIndex, std::string_view title, int &value, int minVal,
                     int maxVal, int step, std::string_view suffix, bool *hoveredOut, bool enabled)
    {
        pushId(idLabel);
        const Interaction rowIn = interact(id("#row"), r, false, enabled);

        const float rightAreaW = std::min(px(300), r.w * 0.48f);
        const float valW = px(64);
        const float stepBtnW = px(28);
        const Rect ctrlR{r.right() - rightAreaW - px(14), r.y, rightAreaW, r.h};
        const Rect decHit{ctrlR.x, ctrlR.y, stepBtnW, ctrlR.h};
        const Rect trackHit{decHit.right(), ctrlR.y, ctrlR.w - valW - stepBtnW * 2 - px(4), ctrlR.h};
        const Rect incHit{trackHit.right(), ctrlR.y, stepBtnW, ctrlR.h};

        const Interaction decIn = interact(id("#dec"), decHit, false, enabled);
        const Interaction in = interact(id("#track"), trackHit, true, enabled);
        const Interaction incIn = interact(id("#inc"), incHit, false, enabled);
        Widget &w = *in.w;

        bool changed = false;
        const int span = std::max(1, maxVal - minVal);
        const int effStep = std::max(1, step);
        if (enabled && (in.pressed || in.held || (w.value == 1 && platform::input.down[platform::kMouseLeft])))
        {
            w.value = 1;
            const float pad = px(10);
            const float localMouseX = platform::input.mouseX - render::draw.dx;
            const float t = core::clamp01((localMouseX - (trackHit.x + pad)) / std::max(1.0f, trackHit.w - 2 * pad));
            int raw = minVal + int(std::round(t * float(span)));
            if (effStep > 1)
                raw = minVal + ((raw - minVal + effStep / 2) / effStep) * effStep;
            raw = std::clamp(raw, minVal, maxVal);
            if (raw != value)
            {
                value = raw;
                changed = true;
            }
        }
        else if (!platform::input.down[platform::kMouseLeft])
        {
            w.value = 0;
        }

        if (enabled && (decIn.clicked || (w.focus > 0.5f && platform::input.key(platform::kKeyLeft))))
        {
            const int nextVal = std::clamp(value - effStep, minVal, maxVal);
            if (nextVal != value)
            {
                value = nextVal;
                changed = true;
            }
        }
        else if (enabled && (incIn.clicked || (w.focus > 0.5f && platform::input.key(platform::kKeyRight))))
        {
            const int nextVal = std::clamp(value + effStep, minVal, maxVal);
            if (nextVal != value)
            {
                value = nextVal;
                changed = true;
            }
        }

        const float hover = std::max({rowIn.w->hover, in.w->hover, decIn.w->hover, incIn.w->hover, float(w.value)});
        if (hoveredOut && hover > 0.1f)
            *hoveredOut = true;

        const float frac = core::clamp01(float(value - minVal) / float(span));
        if (w.fresh)
            w.t = frac;
        animate(w.t, frac, 20.0f);

        render::pushOpacity(enabled ? 1.0f : 0.48f);
        drawVcRowStripe(r, rowIndex, hover, float(w.value));

        const Color tealText = rowInk(hover);
        label(kFontBody, px(15.0f), {r.x + px(20), r.y, ctrlR.x - r.x - px(28), r.h}, tealText, title, Align::Left);

        drawVcChevron(decHit.cx(), decHit.cy(), false, mix(rowInkDim(hover), theme::kPink, decIn.w->hover), 0.85f);
        drawVcChevron(incHit.cx(), incHit.cy(), true, mix(rowInkDim(hover), theme::kPink, incIn.w->hover), 0.85f);

        const float trackH = px(8);
        const Rect track{trackHit.x + px(10), trackHit.cy() - trackH * 0.5f, trackHit.w - px(20), trackH};
        vcSliderTrack(track, w.t, float(w.value));

        std::string valText = std::to_string(value);
        if (!suffix.empty())
            valText += std::string(suffix);
        label(kFontBody, px(14.0f), {incHit.right() + px(2), r.y, valW - px(6), r.h},
              mix(tealText, theme::kPink, float(w.value)), valText, Align::Right);

        render::popOpacity();
        focusRing(trackHit, w.focus, px(4));
        popId();
        return changed;
    }

    bool vcModRow(std::string_view idLabel, Rect r, int rowIndex, bool &modEnabled, std::string_view title,
                  int &sliderValue, int minVal, int maxVal, int step, std::string_view suffix,
                  bool *hoveredOut, bool enabled)
    {
        pushId(idLabel);
        const Interaction rowIn = interact(id("#row"), r, false, enabled);

        // 1. Left: Graphical Toggle Switch matching reference (uploaded_media_1794748945526.png)
        // Pill-shaped track + sliding square white beveled knob
        const float togW = px(52);
        const float togH = px(26);
        const Rect togR{r.x + px(18), std::floor(r.cy() - togH * 0.5f), togW, togH};
        const Interaction togIn = interact(id("#toggle"), togR, true, enabled);
        Widget &tw = *togIn.w;

        // 2. Right: High-contrast Vice City Pink Slider [ <  ===◎===  >  Value ]
        const float rightAreaW = std::min(px(275), r.w * 0.42f);
        const float valW = px(58);
        const float stepBtnW = px(24);
        const Rect ctrlR{r.right() - rightAreaW - px(12), r.y, rightAreaW, r.h};
        const Rect decHit{ctrlR.x, ctrlR.y, stepBtnW, ctrlR.h};
        const Rect trackHit{decHit.right(), ctrlR.y, ctrlR.w - valW - stepBtnW * 2 - px(4), ctrlR.h};
        const Rect incHit{trackHit.right(), ctrlR.y, stepBtnW, ctrlR.h};

        const bool sliderActive = enabled && modEnabled;
        const Interaction decIn = interact(id("#dec"), decHit, false, sliderActive);
        const Interaction slIn = interact(id("#slider"), trackHit, true, sliderActive);
        const Interaction incIn = interact(id("#inc"), incHit, false, sliderActive);
        Widget &sw = *slIn.w;

        bool changed = false;
        if (enabled && togIn.clicked)
        {
            modEnabled = !modEnabled;
            sound::play(sound::Sfx::Nav);
            changed = true;
        }

        const int span = std::max(1, maxVal - minVal);
        const int effStep = std::max(1, step);
        if (sliderActive && (slIn.pressed || slIn.held || (sw.value == 1 && platform::input.down[platform::kMouseLeft])))
        {
            sw.value = 1;
            const float pad = px(10);
            const float localMouseX = platform::input.mouseX - render::draw.dx;
            const float t = core::clamp01((localMouseX - (trackHit.x + pad)) / std::max(1.0f, trackHit.w - 2 * pad));
            int raw = minVal + int(std::round(t * float(span)));
            if (effStep > 1)
                raw = minVal + ((raw - minVal + effStep / 2) / effStep) * effStep;
            raw = std::clamp(raw, minVal, maxVal);
            if (raw != sliderValue)
            {
                sliderValue = raw;
                changed = true;
            }
        }
        else if (!platform::input.down[platform::kMouseLeft])
        {
            sw.value = 0;
        }

        if (sliderActive && (decIn.clicked || (sw.focus > 0.5f && platform::input.key(platform::kKeyLeft))))
        {
            const int nextVal = std::clamp(sliderValue - effStep, minVal, maxVal);
            if (nextVal != sliderValue)
            {
                sliderValue = nextVal;
                changed = true;
            }
        }
        else if (sliderActive && (incIn.clicked || (sw.focus > 0.5f && platform::input.key(platform::kKeyRight))))
        {
            const int nextVal = std::clamp(sliderValue + effStep, minVal, maxVal);
            if (nextVal != sliderValue)
            {
                sliderValue = nextVal;
                changed = true;
            }
        }

        const float hover = std::max({rowIn.w->hover, togIn.w->hover, slIn.w->hover, decIn.w->hover, incIn.w->hover, float(sw.value)});
        if (hoveredOut && hover > 0.1f)
            *hoveredOut = true;

        // Animate slider knob
        const float frac = core::clamp01(float(sliderValue - minVal) / float(span));
        if (sw.fresh)
            sw.t = frac;
        animate(sw.t, frac, 20.0f);

        // Animate toggle switch knob with snappy spring
        if (tw.fresh)
            tw.spring.snap(modEnabled ? 1.0f : 0.0f);
        spring(tw.spring, modEnabled ? 1.0f : 0.0f, 520, 0.72f);
        const float togT = core::clamp01(tw.spring.value);

        render::pushOpacity(enabled ? 1.0f : 0.48f);
        drawVcRowStripe(r, rowIndex, hover, std::max(togIn.w->press, float(sw.value)));

        // --- DRAW GRAPHICAL TOGGLE SWITCH (Reference: uploaded_media_1794748945526.png) ---
        vcToggleSwitch(togR, togT, togIn.w->hover);

        const Color tealText = rowInk(hover);
        const float titleX = togR.right() + px(18);
        label(kFontBody, px(15.0f), {titleX, r.y, ctrlR.x - titleX - px(14), r.h}, tealText, title, Align::Left);

        render::pushOpacity(modEnabled ? 1.0f : 0.42f);
        drawVcChevron(decHit.cx(), decHit.cy(), false, mix(rowInkDim(hover), theme::kPink, decIn.w->hover), 0.80f);
        drawVcChevron(incHit.cx(), incHit.cy(), true, mix(rowInkDim(hover), theme::kPink, incIn.w->hover), 0.80f);

        const float trackH = px(8);
        const Rect track{trackHit.x + px(13), trackHit.cy() - trackH * 0.5f, trackHit.w - px(26), trackH};
        vcSliderTrack(track, sw.t, float(sw.value));

        std::string valText = std::to_string(sliderValue);
        if (!suffix.empty())
            valText += std::string(suffix);
        label(kFontBody, px(14.0f), {incHit.right() + px(2), r.y, valW - px(6), r.h},
              mix(tealText, theme::kPink, float(sw.value)), valText, Align::Right);
        render::popOpacity();

        render::popOpacity();
        focusRing(togR, tw.focus, togR.h * 0.5f); // the switch's pill
        focusRing(trackHit, sw.focus, px(2));
        popId();
        return changed;
    }

    bool vcActionRow(std::string_view idLabel, Rect r, int rowIndex, std::string_view title,
                     std::string_view rightText, Color rightColor, bool *hoveredOut, bool enabled)
    {
        const Interaction in = interact(id(idLabel), r, true, enabled);
        Widget &w = *in.w;
        if (hoveredOut && w.hover > 0.1f)
            *hoveredOut = true;

        render::pushOpacity(enabled ? 1.0f : 0.48f);
        drawVcRowStripe(r, rowIndex, w.hover, w.press);

        const Color tealText = rowInk(w.hover);
        label(kFontBody, px(15.0f), {r.x + px(20), r.y, r.w * 0.58f, r.h}, tealText, title, Align::Left);

        if (!rightText.empty())
        {
            const Color rc = rightColor ? mix(rightColor, theme::selectionText(), w.hover) : rowInkDim(w.hover);
            label(kFontBody, px(14.0f), {r.x + r.w * 0.52f, r.y, r.w * 0.48f - px(20), r.h}, rc, rightText, Align::Right);
        }
        render::popOpacity();
        focusRing(r.inset(px(2)), w.focus, px(4));

        if (in.clicked && enabled)
        {
            sound::play(sound::Sfx::Nav);
            return true;
        }
        return false;
    }

    // The build's log on Home: a dark panel under a crimson rule, the status in Oswald, the tools' own lines in mono
    // (the name is historical)
    void c64TerminalView(Id wid, Rect r, const std::deque<std::string> &lines, std::string_view statusRight,
                         float progress01, bool finished, bool *closeClicked)
    {
        shadow(r.offset(0, px(6)), theme::shade(0.75f), px(16), px(3));
        rectEx(r, withAlpha(theme::kLogFill, 0.96f), withAlpha(theme::kLogFill, 0.96f), px(3), theme::ink(0.10f), hairline());

        const Rect screen = r.inset(px(16), px(10));
        const Rect hdr{screen.x, screen.y, screen.w, px(26)};
        label(kFontDisplay, px(15.0f), {hdr.x, hdr.y, hdr.w - px(40), hdr.h}, theme::kText, upper(statusRight), Align::Left);
        if (closeClicked)
        {
            const Rect closeR{hdr.right() - px(28), hdr.y, px(28), hdr.h};
            const Interaction closeIn = interact(wid ^ 0xC64C64ull, closeR, true);
            rect(closeR, theme::ink(0.10f * closeIn.w->hover), px(3));
            drawIcon(kFontIcons, px(11), closeR.cx(), closeR.cy(), mix(theme::kDim, theme::kText, closeIn.w->hover), theme::icon::kClose);
            if (closeIn.clicked)
            {
                *closeClicked = true;
                sound::play(sound::Sfx::Back);
            }
        }
        // the rule under the header: crimson as the game's, filling with the progress
        const float ruleY = hdr.bottom() + px(4);
        rect({screen.x, ruleY, screen.w, px(2)}, theme::ink(0.12f));
        const float shown = finished ? 1.0f : core::clamp01(progress01);
        if (shown > 0.002f)
            rect({screen.x, ruleY, screen.w * shown, px(2)}, theme::kPink);

        const float lineStep = std::ceil(px(16.0f));
        const float rawViewH = std::max(lineStep * 2.0f, screen.bottom() - ruleY - px(10));
        const float snappedViewH = std::floor(rawViewH / lineStep) * lineStep;
        const Rect view{screen.x, ruleY + px(8), screen.w, snappedViewH};
        const float pos = beginScroll(wid, view, true);
        const FontMetrics m = metrics(kFontMono, px(11.5f));
        const size_t totalRows = lines.size();
        const size_t first = size_t(std::max(0.0f, std::floor(pos / lineStep)));
        const size_t last = std::min(totalRows, first + size_t(view.h / lineStep) + 2);
        const size_t fits = size_t(view.w / std::max(1.0f, measure(kFontMono, px(11.5f), "M"))) + 2;
        for (size_t i = first; i < last; ++i)
        {
            const float y = view.y + float(i) * lineStep;
            const float base = y + std::floor((lineStep + m.ascent - m.descent) * 0.5f);
            const std::string &line = lines[i];
            const bool isErr = line.find("error") != std::string::npos || line.find("ERROR") != std::string::npos ||
                               line.find("FAILED") != std::string::npos;
            const bool isTag = line.rfind("[", 0) == 0;
            const Color c = isErr ? theme::kRed : isTag ? theme::kText : theme::kDim;
            drawText(kFontMono, px(11.5f), view.x, base, c, std::string_view(line).substr(0, std::min(line.size(), fits * 2)));
        }
        endScroll(wid, view.y + float(totalRows) * lineStep);
    }

    // ---- surfaces and marks ---------------------------------------------------------------------------------------

    void card(Rect r, Color fill, Color edge)
    {
        if (!fill)
            fill = withAlpha(theme::kBase, 0.95f);
        shadow(r.offset(0, px(6)), theme::shade(0.45f), px(16), 0);
        rect(r, fill);
        rect({r.x, r.y, r.w, px(2)}, edge ? edge : theme::kPink);
    }

    float pillWidth(std::string_view text) { return std::ceil(measure(kFontDisplay, px(13.0f), upper(text)) + px(26)); }

    void pill(Rect r, std::string_view text, Color color)
    {
        const float lean = r.h * 0.30f;
        const float q[8] = {r.x + lean, r.y, r.right(), r.y, r.right() - lean, r.bottom(), r.x, r.bottom()};
        quad(q, withAlpha(color, 0.18f));
        label(kFontDisplay, px(13.0f), r, color, upper(text), Align::Centre);
    }

    void spinner(float cx, float cy, float radius, Color color, float thickness)
    {
        // a head that chases its tail: the arc grows and shrinks while it turns
        const float t = float(std::fmod(state.time, 1000.0));
        const float sweep = core::kPi * (0.35f + 0.55f * (0.5f + 0.5f * std::sin(t * 2.6f)));
        const float start = t * 5.2f + 0.6f * std::sin(t * 2.6f);
        arc(cx, cy, radius, thickness, start, sweep, color);
        keepAnimating();
    }

    void checkMark(float cx, float cy, float size, Color color, float thickness, float progress)
    {
        // two strokes drawn in order: the short one down, then the long one up
        const float ax = cx - size * 0.42f, ay = cy + size * 0.02f;
        const float bx = cx - size * 0.12f, by = cy + size * 0.30f;
        const float ex = cx + size * 0.44f, ey = cy - size * 0.30f;
        const float l1 = std::hypot(bx - ax, by - ay), l2 = std::hypot(ex - bx, ey - by);
        const float drawn = core::clamp01(progress) * (l1 + l2);
        if (drawn <= 0)
            return;
        const float f1 = std::min(drawn / l1, 1.0f);
        line(ax, ay, ax + (bx - ax) * f1, ay + (by - ay) * f1, thickness, color);
        if (drawn > l1)
        {
            const float f2 = std::min((drawn - l1) / l2, 1.0f);
            line(bx, by, bx + (ex - bx) * f2, by + (ey - by) * f2, thickness, color);
        }
    }

    void crossMark(float cx, float cy, float size, Color color, float thickness, float progress)
    {
        const float h = size * 0.32f;
        const float p1 = core::clamp01(progress * 2), p2 = core::clamp01(progress * 2 - 1);
        line(cx - h, cy - h, cx - h + 2 * h * p1, cy - h + 2 * h * p1, thickness, color);
        if (p2 > 0)
            line(cx + h, cy - h, cx + h - 2 * h * p2, cy - h + 2 * h * p2, thickness, color);
    }

    namespace
    {
        void drawStatus(Status status, float cx, float cy, float r, float appear, int number)
        {
            if (appear <= 0.01f)
                return;
            const float pop = core::easeOutBack(appear);
            const float rr = r * (0.6f + 0.4f * pop);
            render::pushOpacity(core::clamp01(appear * 1.6f));
            switch (status)
            {
            case Status::Checking:
                arc(cx, cy, rr - px(1), px(1.5f), 0, 2 * core::kPi, withAlpha(theme::kFaint, 0.35f));
                spinner(cx, cy, rr - px(1), theme::kDim, px(1.8f));
                break;
            case Status::Running:
                circle(cx, cy, rr, withAlpha(theme::kPink, 0.14f));
                spinner(cx, cy, rr - px(1), theme::kPink, px(2));
                break;
            case Status::Good:
                circle(cx, cy, rr, withAlpha(theme::kTeal, 0.16f));
                checkMark(cx, cy, rr * 1.15f, theme::kTeal, px(2), core::clamp01((appear - 0.15f) / 0.85f));
                break;
            case Status::Warning:
                circle(cx, cy, rr, withAlpha(theme::kAmber, 0.16f));
                line(cx, cy - rr * 0.42f, cx, cy + rr * 0.08f, px(2.2f), theme::kAmber);
                circle(cx, cy + rr * 0.40f, px(1.4f), theme::kAmber);
                break;
            case Status::Failed:
                circle(cx, cy, rr, withAlpha(theme::kRed, 0.16f));
                crossMark(cx, cy, rr * 1.2f, theme::kRed, px(2), core::clamp01((appear - 0.15f) / 0.85f));
                break;
            case Status::Missing:
            {
                arc(cx, cy, rr - px(1), px(1.5f), 0, 2 * core::kPi, theme::kFaint);
                if (number > 0)
                {
                    const std::string n = std::to_string(number);
                    const float s = r * 0.95f;
                    const float w = measure(kFontSemibold, s, n);
                    const FontMetrics m = metrics(kFontSemibold, s);
                    drawText(kFontSemibold, s, cx - w * 0.5f, std::floor(cy + (m.ascent - m.descent) * 0.5f), theme::kDim, n);
                }
                break;
            }
            }
            render::popOpacity();
        }
    }

    void statusBadge(Id wid, float cx, float cy, float radius, Status status, int number)
    {
        Widget &w = widget(wid);
        const int s = int(status);
        if (w.fresh || w.value < 0)
        {
            w.value = s;
            w.previous = -1;
            w.t = 1;
        }
        else if (w.value != s)
        {
            w.previous = w.value;
            w.value = s;
            w.t = 0;
        }
        // linear time for the morph, eased inside drawStatus
        if (w.t < 1)
        {
            w.t = state.motion > 0 ? std::min(1.0f, w.t + state.dt / 0.45f) : 1.0f;
            keepAnimating();
        }
        if (w.previous >= 0 && w.t < 1)
            drawStatus(Status(w.previous), cx, cy, radius, 1.0f - core::clamp01(w.t * 2.2f), number);
        drawStatus(status, cx, cy, radius, w.previous >= 0 ? w.t : 1.0f, number);
    }

    void progressBar(Id wid, Rect r, float value, Color from, Color to)
    {
        Widget &w = widget(wid);
        const float radius = r.h * 0.5f;
        rect(r, theme::ink(0.06f), radius);
        const float t = float(state.time);
        if (value < 0)
        {
            // indeterminate: a band slides across and back
            const float phase = float(std::fmod(t / 1.5, 1.0));
            const float e = core::easeInOutCubic(phase);
            const float bw = r.w * 0.32f;
            const float x = r.x - bw + e * (r.w + bw);
            pushClip(r);
            gradient({x, r.y, bw, r.h}, withAlpha(from, 0.0f), from, radius, Gradient::Horizontal);
            gradient({x + bw * 0.5f, r.y, bw * 0.5f, r.h}, from, to, radius, Gradient::Horizontal);
            popClip();
            keepAnimating();
            w.t = 0;
            return;
        }
        if (w.fresh)
            w.t = value;
        animate(w.t, core::clamp01(value), 6);
        const float fw = std::max(r.h, r.w * w.t);
        if (w.t <= 0.0005f)
            return;
        const Rect fill{r.x, r.y, fw, r.h};
        shadow(fill.offset(0, px(1)), withAlpha(from, 0.35f), px(6), radius);
        gradient(fill, from, to, radius, Gradient::Horizontal);
        // a sheen travels along the filled part every couple of seconds
        const float period = 2.4f;
        const float phase = float(std::fmod(t, double(period))) / period;
        const float sw = std::max(px(60), fw * 0.25f);
        const float sx = fill.x - sw + phase * 1.6f * (fw + sw);
        pushClip(fill);
        gradient({sx, r.y, sw * 0.5f, r.h}, rgb(0xFFFFFF, 0), rgb(0xFFFFFF, 70), 0, Gradient::Horizontal);
        gradient({sx + sw * 0.5f, r.y, sw * 0.5f, r.h}, rgb(0xFFFFFF, 70), rgb(0xFFFFFF, 0), 0, Gradient::Horizontal);
        popClip();
        keepAnimating();
    }

    float rollingNumber(Id wid, Font font, float size, float x, float baseline, Color color, int value)
    {
        Widget &w = widget(wid);
        if (w.fresh)
            w.t = float(value);
        animate(w.t, float(value), 4.5f); // unhurried: a change of one takes about half a second to settle
        const float v = std::max(0.0f, w.t);
        const int shownMax = std::max(value, int(std::ceil(v)));
        int digits = 1;
        for (int n = shownMax; n >= 10; n /= 10)
            ++digits;
        const FontMetrics m = metrics(font, size);
        // digits are cap height tall: the strip steps a little more than that, and the clip hides the rest
        const float cap = m.capHeight > 0 ? m.capHeight : m.ascent * 0.7f;
        const float step = std::ceil(cap * 1.35f);
        float digitW = 0;
        for (char c = '0'; c <= '9'; ++c)
            digitW = std::max(digitW, measure(font, size, std::string(1, c)));
        // A digit leaving rises, blurs and fades; the one arriving comes up from below out of a blur into focus. The
        // fades do the edges; the clip (with room for the blur) only keeps the strip's far digits out.
        const float maxBlur = cap * 0.16f;
        pushClip({x - maxBlur - px(2), baseline - cap - cap * 0.5f, digitW * float(digits) + 2 * maxBlur + px(4), cap * 2.4f});
        for (int i = 0; i < digits; ++i)
        {
            const float place = std::pow(10.0f, float(digits - 1 - i));
            const float base = std::floor(v / place);
            const float rem = v - base * place;
            // an odometer: a digit turns only while the ones below it roll over from 9
            const float carry = rem > place - 1 ? rem - (place - 1) : 0;
            const float pos = std::fmod(base, 10.0f) + carry;
            const int d0 = int(std::floor(pos)) % 10;
            const float frac = pos - std::floor(pos);
            const float dx = x + float(i) * digitW;
            const bool leading = i < digits - 1 && v < place; // a digit the number has not reached yet
            const float alpha = leading ? core::clamp01(v / place) : 1.0f;
            const std::string a(1, char('0' + d0)), b(1, char('0' + (d0 + 1) % 10));
            const float ca = (digitW - measure(font, size, a)) * 0.5f, cb = (digitW - measure(font, size, b)) * 0.5f;
            // smooth in, smooth out: the blur and the fade lead a little at both ends of the move
            const float s = frac * frac * (3 - 2 * frac);
            // the one leaving is gone before the motion's slow tail, so no ghost lingers above
            drawText(font, size, dx + ca, baseline - frac * step, fade(color, alpha * (1 - s) * (1 - s)), a, maxBlur * std::sqrt(frac));
            if (frac > 0.001f)
                drawText(font, size, dx + cb, baseline + (1 - frac) * step, fade(color, alpha * s), b, maxBlur * std::sqrt(1 - frac));
        }
        popClip();
        return digitW * float(digits);
    }

    // ---- scrolling ------------------------------------------------------------------------------------------------

    float beginScroll(Id wid, Rect view, bool followEnd)
    {
        ScrollState &s = g_scrolls[wid];
        if (s.frame + 1 < state.frame)
        {
            s = ScrollState();
        }
        s.frame = state.frame;
        s.view = view;
        const float maxScroll = std::max(0.0f, s.content - view.h);
        const platform::Input &in = platform::input;
        if (in.wheel != 0 && mouseOver(view) && maxScroll > 0)
        {
            s.target -= in.wheel * px(72);
            s.lastScroll = state.wall;
        }
        if (s.toEnd)
        {
            s.target = maxScroll;
            s.toEnd = false;
        }
        if (followEnd && s.stick && !s.dragging && in.wheel == 0)
            s.target = maxScroll; // following the end while it is there
        s.target = std::clamp(s.target, 0.0f, maxScroll);
        if (state.motion <= 0)
            s.pos = s.target;
        else
            animate(s.pos, s.target, 18);
        s.stick = followEnd && s.target >= maxScroll - px(2);
        pushClip(view);
        pushOffset(0, -std::round(s.pos));
        return s.pos;
    }

    void endScroll(Id wid, float contentBottom)
    {
        ScrollState &s = g_scrolls[wid];
        popOffset();
        popClip();
        s.content = contentBottom - s.view.y;
        const float maxScroll = std::max(0.0f, s.content - s.view.h);
        if (maxScroll <= 0)
            return;
        // the scrollbar: shown while hovering the area or just after scrolling
        const float thumbH = std::max(px(28), s.view.h * s.view.h / s.content);
        const float y = s.view.y + (s.pos / maxScroll) * (s.view.h - thumbH);
        const Rect thumb{s.view.right() - px(7), y, px(4), thumbH};
        const Interaction in = interact(wid ^ 0x5C5C5C5Cull, thumb.inset(-px(4), 0), false);
        if (in.pressed)
        {
            s.dragging = true;
            s.dragMouse = platform::input.mouseY;
            s.dragPos = s.target;
        }
        if (!platform::input.down[platform::kMouseLeft])
            s.dragging = false;
        if (s.dragging)
        {
            s.target = std::clamp(s.dragPos + (platform::input.mouseY - s.dragMouse) * maxScroll / (s.view.h - thumbH), 0.0f, maxScroll);
            s.pos = s.target;
            s.lastScroll = state.wall;
        }
        const bool show = mouseOver(s.view) || s.dragging || state.wall - s.lastScroll < 1.0;
        if (state.wall - s.lastScroll < 1.0)
            wakeAt(s.lastScroll + 1.0);
        animate(s.bar, show ? 1.0f : 0.0f, show ? 16.0f : 5.0f);
        if (s.bar > 0.01f)
            rect(thumb.inset(-in.w->hover * px(1), 0), theme::ink((0.16f + 0.14f * in.w->hover) * s.bar), px(2) + in.w->hover * px(1));
    }

    void scrollToEnd(Id wid) { g_scrolls[wid].toEnd = true; }

    bool scrolledToEnd(Id wid)
    {
        auto it = g_scrolls.find(wid);
        return it == g_scrolls.end() || it->second.stick;
    }

    void logView(Id wid, Rect r, const std::deque<std::string> &lines)
    {
        rectEx(r, theme::kLogFill, theme::kLogFill, px(10), theme::ink(0.05f), hairline());
        const Rect view = r.inset(px(14), px(10));
        const float size = px(12.5f);
        const float step = std::ceil(px(19));
        const float pos = beginScroll(wid, view, true);
        const FontMetrics m = metrics(kFontMono, size);
        const size_t first = size_t(std::max(0.0f, std::floor(pos / step)));
        const size_t last = std::min(lines.size(), first + size_t(view.h / step) + 2);
        for (size_t i = first; i < last; ++i)
        {
            const float y = view.y + float(i) * step;
            const std::string &line = lines[i];
            // the tools' own tags a little brighter, errors red
            const bool error = line.find("error") != std::string::npos || line.find("ERROR") != std::string::npos ||
                               line.find("FAILED") != std::string::npos;
            const Color c = error ? theme::kRed : line.rfind("[", 0) == 0 ? theme::kDim : theme::kFaint;
            // monospace: only the characters that fit are drawn (the clip takes the last one's overhang)
            const size_t fits = size_t(view.w / std::max(1.0f, measure(kFontMono, size, "M"))) + 2;
            drawText(kFontMono, size, view.x, y + std::floor((step + m.ascent - m.descent) * 0.5f), c,
                     std::string_view(line).substr(0, std::min(line.size(), fits * 2)));
        }
        endScroll(wid, view.y + float(lines.size()) * step);
    }
}
