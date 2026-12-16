#!/usr/bin/env python3
"""Generate LCS launcher Steam & icon assets from official LCS artwork already in the repo.

Replaces remaining VCS placeholder art:
  - launcher/assets/grid.png   (600x900 RGB, Steam vertical capsule)
  - launcher/assets/hero.png   (1920x620 RGB, Steam hero banner)
  - launcher/assets/icone.png  (512x512 RGBA, launcher / Steam icon)
  - launcher/launcher.ico      (multi-size Windows icon: 16..256)
"""

from pathlib import Path
import sys
from PIL import Image, ImageChops, ImageDraw, ImageEnhance, ImageFilter

ROOT = Path(__file__).resolve().parents[2]
ASSETS = ROOT / "launcher" / "assets"

# Crimson-dusk palette matching launcher/ui/theme.h
CRIMSON_TOP = (24, 10, 18)
CRIMSON_MID = (128, 22, 42)
CRIMSON_BOT = (14, 9, 14)


def vertical_gradient(w: int, h: int, top: tuple[int, int, int], mid: tuple[int, int, int], bot: tuple[int, int, int], mid_y: float = 0.52) -> Image.Image:
    grad = Image.new("RGB", (1, h))
    px = grad.load()
    split = max(1, int(h * mid_y))
    for y in range(h):
        if y <= split:
            t = y / split
            c = tuple(int(top[i] + (mid[i] - top[i]) * t) for i in range(3))
        else:
            t = (y - split) / max(1, h - 1 - split)
            c = tuple(int(mid[i] + (bot[i] - mid[i]) * t) for i in range(3))
        px[0, y] = c
    return grad.resize((w, h), Image.Resampling.BILINEAR)


def cover_crop(img: Image.Image, w: int, h: int, anchor_y: float = 0.5) -> Image.Image:
    scale = max(w / img.width, h / img.height)
    nw, nh = int(round(img.width * scale)), int(round(img.height * scale))
    resized = img.resize((nw, nh), Image.Resampling.LANCZOS)
    x0 = (nw - w) // 2
    y0 = int(round((nh - h) * anchor_y))
    return resized.crop((x0, y0, x0 + w, y0 + h))


def add_drop_shadow(fg: Image.Image, offset: tuple[int, int], radius: int, opacity: float) -> Image.Image:
    pad = radius * 3 + max(abs(offset[0]), abs(offset[1]))
    canvas = Image.new("RGBA", (fg.width + pad * 2, fg.height + pad * 2), (0, 0, 0, 0))
    alpha = fg.getchannel("A")
    shadow = Image.new("RGBA", fg.size, (0, 0, 0, int(255 * opacity)))
    shadow.putalpha(alpha)
    canvas.paste(shadow, (pad + offset[0], pad + offset[1]), shadow)
    canvas = canvas.filter(ImageFilter.GaussianBlur(radius))
    canvas.alpha_composite(fg, (pad, pad))
    return canvas


def compose_backdrop(_unused: Image.Image | None, w: int, h: int, anchor_y: float = 0.55) -> Image.Image:
    # Crimson-dusk Liberty City twilight sky + procedural skyline silhouette (no palm trees).
    bg = vertical_gradient(w, h, (16, 8, 16), (138, 24, 46), (18, 9, 14), mid_y=0.58).convert("RGBA")

    # Warm dusk glow near the horizon
    glow = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    gdraw = ImageDraw.Draw(glow)
    cx, cy = int(w * 0.42), int(h * 0.62)
    rx, ry = int(w * 0.55), int(h * 0.30)
    gdraw.ellipse((cx - rx, cy - ry, cx + rx, cy + ry), fill=(215, 62, 54, 95))
    glow = glow.filter(ImageFilter.GaussianBlur(max(24, w // 14)))
    bg.alpha_composite(glow)

    # Subtle urban skyline silhouette along the horizon
    sky = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    sdraw = ImageDraw.Draw(sky)
    horizon = int(h * 0.80)

    # Deterministic tower profile (normalized x, width, height)
    towers = [
        (0.00, 0.08, 0.22), (0.07, 0.06, 0.34), (0.12, 0.09, 0.26), (0.20, 0.05, 0.42),
        (0.24, 0.07, 0.31), (0.30, 0.06, 0.48), (0.35, 0.08, 0.36), (0.42, 0.05, 0.52),
        (0.46, 0.07, 0.39), (0.52, 0.09, 0.29), (0.60, 0.06, 0.44), (0.65, 0.08, 0.33),
        (0.72, 0.06, 0.46), (0.77, 0.09, 0.28), (0.85, 0.07, 0.38), (0.91, 0.10, 0.25),
    ]
    # Distant misty layer
    for nx, nw, nh in towers:
        x0 = int((nx - 0.02) * w)
        x1 = int((nx + nw + 0.01) * w)
        y0 = int(horizon - nh * h * 0.72)
        sdraw.rectangle((x0, y0, x1, h), fill=(36, 12, 22, 165))
    # Foreground dark skyline + spire
    for idx, (nx, nw, nh) in enumerate(towers):
        x0 = int(nx * w)
        x1 = int((nx + nw) * w)
        y0 = int(horizon - nh * h * 0.58)
        sdraw.rectangle((x0, y0, x1, h), fill=(15, 8, 13, 240))
        if idx in (5, 7, 12):
            mx = (x0 + x1) // 2
            sdraw.rectangle((mx - max(1, w // 400), y0 - int(h * 0.07), mx + max(1, w // 400), y0), fill=(15, 8, 13, 240))
        # Subtle warm lit windows
        step_x = max(6, (x1 - x0) // 4)
        step_y = max(8, h // 48)
        for wx in range(x0 + 4, x1 - 4, step_x):
            for wy in range(y0 + 8, horizon - 4, step_y):
                if ((wx * 13 + wy * 7 + idx * 31) % 11) == 0:
                    sdraw.rectangle((wx, wy, wx + max(2, step_x // 3), wy + max(2, step_y // 3)), fill=(245, 178, 110, 120))

    bg.alpha_composite(sky)

    # Bottom dark vignette so foreground pops cleanly
    vig = Image.new("RGBA", (1, h), (0, 0, 0, 0))
    vpx = vig.load()
    for y in range(h):
        t = max(0.0, (y / h - 0.50) / 0.50)
        vpx[0, y] = (8, 5, 10, int(215 * t * t))
    bg.alpha_composite(vig.resize((w, h), Image.Resampling.BILINEAR))
    return bg


def crop_tight(img: Image.Image) -> Image.Image:
    box = img.getbbox()
    return img.crop(box) if box else img


def build_grid(backdrop: Image.Image, toni: Image.Image, logo: Image.Image) -> Image.Image:
    w, h = 600, 900
    canvas = compose_backdrop(backdrop, w, h, anchor_y=0.50)

    # Toni portrait anchored to bottom center-right
    th = int(h * 0.72)
    tw = int(round(toni.width * (th / toni.height)))
    toni_r = toni.resize((tw, th), Image.Resampling.LANCZOS)
    canvas.alpha_composite(toni_r, ((w - tw) // 2 + 28, h - th + 12))

    # Bottom gradient scrim behind logo
    scrim = Image.new("RGBA", (1, h), (0, 0, 0, 0))
    spx = scrim.load()
    for y in range(h):
        t = max(0.0, (y / h - 0.58) / 0.42)
        spx[0, y] = (10, 6, 12, int(225 * (t ** 1.4)))
    canvas.alpha_composite(scrim.resize((w, h), Image.Resampling.BILINEAR))

    # LCS logo anchored near bottom
    lw = int(w * 0.86)
    lh = int(round(logo.height * (lw / logo.width)))
    logo_r = logo.resize((lw, lh), Image.Resampling.LANCZOS)
    logo_sh = add_drop_shadow(logo_r, (0, 8), radius=10, opacity=0.72)
    lx = (w - logo_sh.width) // 2
    ly = h - logo_r.height - 46 - (logo_sh.height - logo_r.height) // 2
    canvas.alpha_composite(logo_sh, (lx, ly))
    return canvas.convert("RGB")


def build_hero(backdrop: Image.Image, toni: Image.Image, logo: Image.Image) -> Image.Image:
    w, h = 1920, 620
    canvas = compose_backdrop(backdrop, w, h, anchor_y=0.58)

    # Left-side directional crimson-dark gradient for logo readability
    lgrad = Image.new("RGBA", (w, 1), (0, 0, 0, 0))
    lpx = lgrad.load()
    for x in range(w):
        t = max(0.0, 1.0 - (x / (w * 0.58)))
        lpx[x, 0] = (12, 6, 12, int(185 * (t ** 1.3)))
    canvas.alpha_composite(lgrad.resize((w, h), Image.Resampling.BILINEAR))

    # Toni on the right side
    th = int(h * 1.06)
    tw = int(round(toni.width * (th / toni.height)))
    toni_r = toni.resize((tw, th), Image.Resampling.LANCZOS)
    canvas.alpha_composite(toni_r, (w - tw - 110, h - th + 30))

    # LCS logo on the left-center
    lh = int(h * 0.68)
    lw = int(round(logo.width * (lh / logo.height)))
    logo_r = logo.resize((lw, lh), Image.Resampling.LANCZOS)
    logo_sh = add_drop_shadow(logo_r, (0, 10), radius=14, opacity=0.72)
    lx = 135 - (logo_sh.width - logo_r.width) // 2
    ly = (h - logo_sh.height) // 2
    canvas.alpha_composite(logo_sh, (lx, ly))
    return canvas.convert("RGB")


def build_icon(backdrop: Image.Image, logo: Image.Image) -> Image.Image:
    size = 512
    bg = compose_backdrop(backdrop, size, size, anchor_y=0.50)

    # Rounded square badge mask
    mask = Image.new("L", (size, size), 0)
    draw = ImageDraw.Draw(mask)
    draw.rounded_rectangle((16, 16, size - 17, size - 17), radius=92, fill=255)

    out = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    out.paste(bg, (0, 0), mask)

    # Crisp crimson border accent
    border = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    bdraw = ImageDraw.Draw(border)
    bdraw.rounded_rectangle((16, 16, size - 17, size - 17), radius=92, outline=(218, 52, 78, 220), width=10)
    out.alpha_composite(border)

    # Centered LCS logo
    lw = int(size * 0.80)
    lh = int(round(logo.height * (lw / logo.width)))
    logo_r = logo.resize((lw, lh), Image.Resampling.LANCZOS)
    logo_sh = add_drop_shadow(logo_r, (0, 6), radius=8, opacity=0.78)
    out.alpha_composite(logo_sh, ((size - logo_sh.width) // 2, (size - logo_sh.height) // 2))
    return out


def verify_outputs() -> None:
    expected = {
        ASSETS / "grid.png": ((600, 900), "RGB"),
        ASSETS / "hero.png": ((1920, 620), "RGB"),
        ASSETS / "icone.png": ((512, 512), "RGBA"),
    }
    for path, (size, mode) in expected.items():
        assert path.is_file(), f"Missing {path}"
        with Image.open(path) as im:
            assert im.size == size, f"{path}: expected {size}, got {im.size}"
            assert im.mode == mode, f"{path}: expected {mode}, got {im.mode}"
            extrema = im.convert("RGB").getextrema()
            assert any(hi - lo > 40 for lo, hi in extrema), f"{path}: image appears blank/flat"

    ico_path = ROOT / "launcher" / "launcher.ico"
    assert ico_path.is_file(), f"Missing {ico_path}"
    with Image.open(ico_path) as ico:
        sizes = set(ico.info.get("sizes", set()))
        for req in [(16, 16), (32, 32), (48, 48), (256, 256)]:
            assert req in sizes, f"{ico_path}: missing size {req} (got {sorted(sizes)})"
    print("[gen_launcher_assets] All 4 assets verified OK.")


def main() -> int:
    if "--verify" in sys.argv:
        verify_outputs()
        return 0

    toni = crop_tight(Image.open(ASSETS / "toni.png").convert("RGBA"))
    logo = crop_tight(Image.open(ASSETS / "logo.png").convert("RGBA"))

    grid = build_grid(None, toni, logo)
    hero = build_hero(None, toni, logo)
    icon = build_icon(None, logo)

    grid.save(ASSETS / "grid.png", optimize=True)
    hero.save(ASSETS / "hero.png", optimize=True)
    icon.save(ASSETS / "icone.png", optimize=True)
    icon.save(
        ROOT / "launcher" / "launcher.ico",
        format="ICO",
        sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)],
    )
    verify_outputs()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
