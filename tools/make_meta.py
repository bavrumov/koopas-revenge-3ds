"""make_meta.py: the HOME Menu icon (48x48) and banner (256x128) from the movie's art.

usage: tools/py tools/make_meta.py orig/sharekoopa1.swf
Writes meta/icon.png, meta/banner.png and meta/banner.wav (the menu theme's
first seconds, faded out). Needs ffmpeg for the sound.
"""
import os
import subprocess
import sys
import tempfile

from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from swf import SWF  # noqa: E402
from shapes import render, to_rgba_bytes  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KOOPA = 58      # the koopa on the title screen
LOGO = 60       # the title screen's "A Koopa's Revenge" logo


def shape_image(swf, cid, k):
    surf, _, _ = render(swf.chars[cid], k, swf.chars)
    w, h = surf.get_width(), surf.get_height()
    im = Image.frombytes('RGBA', (w, h), to_rgba_bytes(surf))
    # premultiplied -> straight alpha
    px = im.load()
    for y in range(h):
        for x in range(w):
            r, g, b, a = px[x, y]
            if 0 < a < 255:
                px[x, y] = (min(255, r * 255 // a), min(255, g * 255 // a), min(255, b * 255 // a), a)
    return im.crop(im.getbbox())


def fit(im, size, pad):
    w, h = im.size
    s = min((size[0] - 2 * pad) / w, (size[1] - 2 * pad) / h)
    im = im.resize((max(1, int(w * s)), max(1, int(h * s))), Image.LANCZOS)
    out = Image.new('RGBA', size, (0, 0, 0, 0))
    out.alpha_composite(im, ((size[0] - im.width) // 2, (size[1] - im.height) // 2))
    return out


def split_words(im):
    """Cut the one-line logo at its widest empty column: "A Koopa's" | "Revenge"."""
    a = im.split()[3]
    w, h = im.size
    used = [a.crop((x, 0, x + 1, h)).getbbox() is not None for x in range(w)]
    best, x = (0, 0, 0), 0
    while x < w:
        if used[x]:
            x += 1
            continue
        s = x
        while x < w and not used[x]:
            x += 1
        if s > 0 and x < w and x - s > best[0]:
            best = (x - s, s, x)
    _, s, e = best
    left, right = im.crop((0, 0, s, h)), im.crop((e, 0, w, h))
    return left.crop(left.getbbox()), right.crop(right.getbbox())


def title_image(swf, width):
    """The logo as two lines, each scaled to fill width."""
    top, bottom = split_words(shape_image(swf, LOGO, 2.0))
    top = top.resize((width, round(top.height * width / top.width)), Image.LANCZOS)
    bottom = bottom.resize((width, round(bottom.height * width / bottom.width)), Image.LANCZOS)
    gap = 6
    out = Image.new('RGBA', (width, top.height + gap + bottom.height), (0, 0, 0, 0))
    out.alpha_composite(top, ((width - top.width) // 2, 0))
    out.alpha_composite(bottom, ((width - bottom.width) // 2, top.height + gap))
    return out


def main():
    swf = SWF(sys.argv[1])
    meta = os.path.join(ROOT, 'meta')
    os.makedirs(meta, exist_ok=True)
    koopa = shape_image(swf, KOOPA, 2.0)
    icon = Image.new('RGBA', (48, 48), (196, 30, 30, 255))
    icon.alpha_composite(fit(koopa, (48, 48), 2))
    icon.save(os.path.join(meta, 'icon.png'))

    banner = Image.new('RGBA', (256, 128), (0, 0, 0, 0))
    banner.alpha_composite(fit(koopa, (110, 128), 4), (146, 0))
    banner.alpha_composite(fit(title_image(swf, 150), (152, 128), 4), (0, 0))
    banner.save(os.path.join(meta, 'banner.png'))

    ogg_idx = os.path.join(ROOT, 'romfs', 'sounds.idx')
    if os.path.exists(ogg_idx):
        sid, off, ln = None, 0, 0
        for line in open(ogg_idx):
            a = [int(x) for x in line.split()]
            if a[0] == 19:      # the menu theme
                sid, off, ln = a[0], a[1], a[2]
        if sid:
            data = open(os.path.join(ROOT, 'romfs', 'sounds.pak'), 'rb').read()[off:off + ln]
            with tempfile.TemporaryDirectory() as tmp:
                src = os.path.join(tmp, 'm.ogg')
                open(src, 'wb').write(data)
                subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y', '-i', src, '-t', '3',
                                '-af', 'afade=t=out:st=2.2:d=0.8', '-ar', '22050', '-ac', '2', '-sample_fmt', 's16',
                                os.path.join(meta, 'banner.wav')], check=True)
    print('meta/icon.png, meta/banner.png, meta/banner.wav')


if __name__ == '__main__':
    main()
