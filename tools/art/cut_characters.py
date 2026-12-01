"""Cuts the characters out of the official LCS artworks for the pause menu's confirmation screens.

Input:  "Upscaled LCS Artworks/" (the user's own upscaled artworks, not in git)
Output: launcher/assets/characters/art_<name>.png (gitignored, read by src/ui/imgui_overlay.cpp)

Not stdlib-only: segmentation needs rembg (BiRefNet), so run it from a throwaway venv, e.g.
    python -m venv %TEMP%/rembg_env
    %TEMP%/rembg_env/Scripts/python -m pip install "rembg[cpu]" scipy
    %TEMP%/rembg_env/Scripts/python tools/art/cut_characters.py [names...]
The first run downloads the model (~220 MB) to ~/.rembg. Each cut-out keeps the largest connected
piece of the mask (plus pieces at least a quarter of its size), is trimmed and scaled to <= 1600 px
high. Toni comes from launcher/assets/mainmenu/toni_main.png instead (see load_character_art).
"""
import os
import sys

import numpy as np
from PIL import Image
from rembg import new_session, remove
from scipy import ndimage

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
SRC = os.path.join(ROOT, 'Upscaled LCS Artworks')
DST = os.path.join(ROOT, 'launcher', 'assets', 'characters')
JOBS = {
    '20_upscayl_4x_realesrgan-x4plus-anime.png': 'maria',
    '2370_gtalcs_upscayl_4x_realesrgan-x4plus-anime.png': 'mcray',
    'Artwork-JaneHopper-GTALCS_upscayl_4x_realesrgan-x4plus-anime.png': 'hopper',
    'Bouncer-GTALCS-Artwork_upscayl_4x_realesrgan-x4plus-anime.png': 'bouncer',
    'MickeyHamfists-Artwork_upscayl_4x_realesrgan-x4plus-anime.png': 'mickey',
    'ToshikoKasen-Artwork_upscayl_4x_realesrgan-x4plus-anime.png': 'toshiko',
    'VincenzoCilli-Artwork_upscayl_4x_realesrgan-x4plus-anime.png': 'vincenzo',
    'gtalcs_giovanni_casa.png': 'casa',
    'gtalcs_upscayl.png': 'yakuza',
}


def largest_pieces(img):
    a = np.array(img)
    alpha = a[:, :, 3]
    mask = (alpha > 96).astype(np.uint8)
    labels, n = ndimage.label(mask, structure=np.ones((3, 3)))
    if n > 1:
        areas = ndimage.sum(mask, labels, index=np.arange(1, n + 1))
        keep = np.isin(labels, np.nonzero(areas >= 0.25 * areas.max())[0] + 1)
        keep = ndimage.binary_dilation(keep, structure=np.ones((5, 5)))
        a[:, :, 3] = (alpha * keep).astype(np.uint8)
    return Image.fromarray(a)


def main():
    only = set(sys.argv[1:])
    session = new_session(os.environ.get('CUT_MODEL', 'birefnet-general-lite'))
    os.makedirs(DST, exist_ok=True)
    for src, name in JOBS.items():
        if only and name not in only:
            continue
        path = os.path.join(SRC, src)
        if not os.path.exists(path):
            print('missing', src)
            continue
        img = Image.open(path).convert('RGB')
        scale = min(1.0, 2048.0 / max(img.size))
        if scale < 1.0:
            img = img.resize((round(img.width * scale), round(img.height * scale)), Image.LANCZOS)
        out = largest_pieces(remove(img, session=session, post_process_mask=True))
        bbox = out.getchannel('A').point(lambda v: 255 if v > 12 else 0).getbbox()
        if bbox:
            out = out.crop(bbox)
        if out.height > 1600:
            out = out.resize((round(out.width * 1600 / out.height), 1600), Image.LANCZOS)
        out.save(os.path.join(DST, 'art_' + name + '.png'), optimize=True)
        print(name, out.size, flush=True)


if __name__ == '__main__':
    main()
