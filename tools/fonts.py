"""fonts.py: glyph atlases for the movie's device fonts.

The SWF's text fields use Flash device fonts (_sans, _serif, _typewriter) with no
outlines in the file. They are drawn with the Liberation fonts, which share the
metrics of the Windows fonts Flash used for them (Arial, Times New Roman,
Courier New). Each (face, bold, pixel size) the movie needs becomes one atlas of
printable Latin-1 glyphs, white with coverage in alpha (premultiplied).
"""
import os

from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
FILES = {
    (0, False): 'LiberationSans-Regular.ttf', (0, True): 'LiberationSans-Bold.ttf',
    (1, False): 'LiberationSerif-Regular.ttf', (1, True): 'LiberationSerif-Bold.ttf',
    (2, False): 'LiberationMono-Regular.ttf', (2, True): 'LiberationMono-Bold.ttf',
}
CHARS = [c for c in range(32, 256) if c < 127 or c >= 160]


def _pack(boxes, W):
    x = y = 1
    row = 0
    place = {}
    for c in CHARS:
        l, t, r, b, adv = boxes[c]
        w, h = max(0, r - l) + 2, max(0, b - t) + 2
        if x + w > W:
            x = 1
            y += row + 1
            row = 0
        place[c] = (x, y, w, h)
        x += w + 1
        row = max(row, h)
    return place, y + row + 1


def bake(face, bold, px):
    """Returns (rgba bytes, w, h, ascent, descent, glyphs) where glyphs maps a char
    code to (x, y, w, h, left, top, advance): atlas rect, offset from the pen
    position on the baseline, advance (all pixels)."""
    font = ImageFont.truetype(os.path.join(HERE, 'fonts', FILES[(face, bold)]), px)
    ascent, descent = font.getmetrics()
    boxes = {}
    for c in CHARS:
        ch = chr(c)
        l, t, r, b = font.getbbox(ch, anchor='ls')
        adv = font.getlength(ch)
        boxes[c] = (l, t, r, b, adv)
    # shelf packing, at the width that gives the smallest power-of-two texture
    # no taller than 1024 (the 3DS GPU's limit on either side)
    best = None
    for W in (256, 512, 1024):
        place, H = _pack(boxes, W)
        H2 = 8
        while H2 < H:
            H2 *= 2
        if H2 <= 1024 and (best is None or W * H2 < best[0] * best[2]):
            best = (W, place, H2)
    if best is None:
        raise ValueError('font %s %s %dpx does not fit a 1024x1024 atlas' % (face, bold, px))
    W, place, H2 = best
    img = Image.new('L', (W, H2), 0)
    d = ImageDraw.Draw(img)
    glyphs = {}
    for c in CHARS:
        l, t, r, b, adv = boxes[c]
        x, y, w, h = place[c]
        # pen so that the glyph box starts one pixel inside its cell
        d.text((x + 1 - l, y + 1 - t), chr(c), font=font, fill=255, anchor='ls')
        glyphs[c] = (x, y, w, h, l - 1, t - 1, adv)
    a = img.tobytes()
    rgba = bytearray(W * H2 * 4)
    rgba[0::4] = a
    rgba[1::4] = a
    rgba[2::4] = a
    rgba[3::4] = a
    return bytes(rgba), W, H2, ascent, descent, glyphs
