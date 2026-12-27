"""gen.py: recompile the SWF into C tables, C scripts and a shape pack.

usage: tools/py tools/gen.py orig/sharekoopa1.swf [--no-images]

Writes:
  source/gen/movie.c     characters, timelines, placements, buttons, texts, images
  source/gen/scripts.c   every AVM1 blob translated to a C function
  romfs/shapes.pak       the shapes, rasterized at the largest scale they are drawn
                         at on the 3DS (stage * 0.6), zlib-compressed RGBA8
  build/gen_report.txt   sizes and anything the translator did not handle
"""
import html
import math
import os
import re
import struct
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from swf import SWF  # noqa: E402
from avm1 import decode, UNDEF, NULL, Reg, PROPS  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCREEN_SCALE = 0.6          # stage pixels -> top screen pixels
MAX_SCALE = 2.0             # never rasterize bigger than 2x the base scale
MAX_TEX = 1024              # GPU texture limit
TILE = 256                  # bigger images are cut in tiles of this size
EVBITS = {'load': 1, 'enterFrame': 2, 'rollOver': 4, 'unload': 8}

report = []


class Strings:
    def __init__(self):
        self.idx = {'': 0}
        self.lst = ['']

    def __call__(self, s):
        if s is None:
            return 0
        if s not in self.idx:
            self.idx[s] = len(self.lst)
            self.lst.append(s)
        return self.idx[s]


def c_str(s):
    out = '"'
    for ch in s.encode('latin-1', 'replace'):
        if ch in (0x22, 0x5c):
            out += '\\' + chr(ch)
        elif 0x20 <= ch < 0x7f:
            out += chr(ch)
        else:
            out += '\\%03o' % ch
    return out + '"'


def c_num(x):
    if isinstance(x, bool):
        return '1' if x else '0'
    x = float(x)
    if math.isnan(x):
        return '(0.0/0.0)'
    if math.isinf(x):
        return '(1.0/0.0)' if x > 0 else '(-1.0/0.0)'
    r = repr(x)
    return r


# ------------------------------------------------------------------ scripts

class ScriptTable:
    def __init__(self, strings):
        self.S = strings
        self.funcs = []     # C source per script
        self.unhandled = {}

    def add(self, code, where):
        idx = len(self.funcs)
        self.funcs.append(self.translate(code, idx, where))
        return idx

    def translate(self, code, idx, where):
        ops = decode(code)
        targets = set()
        for op in ops:
            if op.name in ('If', 'Jump'):
                targets.add(op.args[0])
        lines = ['/* %s */' % (where,), 'static void s%d(Vm *vm)' % idx, '{']
        S = self.S
        end_off = len(code)
        for op in ops:
            if op.off in targets:
                lines.append('L%x:;' % op.off)
            n = op.name
            if n == 'Push':
                for v in op.args:
                    if isinstance(v, Reg):
                        lines.append('    vm_push_reg(vm, %d);' % v)
                    elif v is UNDEF:
                        lines.append('    vm_push_undef(vm);')
                    elif v is NULL:
                        lines.append('    vm_push_null(vm);')
                    elif isinstance(v, bool):
                        lines.append('    vm_push_bool(vm, %d);' % v)
                    elif isinstance(v, str):
                        lines.append('    vm_push_str(vm, %d); /* %s */' % (S(v), v.replace('*/', '* /')[:40]))
                    elif isinstance(v, (int, float)):
                        lines.append('    vm_push_num(vm, %s);' % c_num(v))
                    else:
                        lines.append('    vm_unimpl(vm, "push %s");' % type(v).__name__)
            elif n == 'ConstantPool':
                pass
            elif n == 'If':
                lines.append('    if (vm_pop_bool(vm)) goto L%x;' % op.args[0])
            elif n == 'Jump':
                lines.append('    goto L%x;' % op.args[0])
            elif n == 'End':
                lines.append('    return;')
            elif n == 'StoreRegister':
                lines.append('    vm_store_reg(vm, %d);' % op.args[0])
            elif n == 'GotoFrame':
                lines.append('    vm_GotoFrame(vm, %d);' % op.args[0])
            elif n == 'GoToLabel':
                lines.append('    vm_GoToLabel(vm, %d); /* %s */' % (S(op.args[0]), op.args[0]))
            elif n == 'SetTarget':
                lines.append('    vm_SetTarget(vm, %d);' % S(op.args[0]))
            elif n == 'GotoFrame2':
                lines.append('    vm_GotoFrame2(vm, %d, %d);' % (op.args[0], op.args[1]))
            elif n in ('GetVariable', 'SetVariable', 'GetMember', 'SetMember', 'CallMethod',
                       'GetProperty', 'SetProperty', 'Pop', 'Not', 'Equals2', 'Less2', 'Greater',
                       'Add2', 'Subtract', 'Multiply', 'Divide', 'Modulo', 'Increment',
                       'Decrement', 'ToInteger', 'RandomNumber', 'StopSounds', 'Play', 'Stop',
                       'NextFrame', 'PrevFrame', 'Trace'):
                lines.append('    vm_%s(vm);' % n)
            elif n == 'Equals':
                lines.append('    vm_Equals2(vm);')
            elif n == 'Less':
                lines.append('    vm_Less2(vm);')
            elif n == 'Add':
                lines.append('    vm_Add2(vm);')
            else:
                self.unhandled[n] = self.unhandled.get(n, 0) + 1
                lines.append('    vm_unimpl(vm, "%s");' % n)
        # branches may point at the end of the blob
        for t in sorted(targets):
            if t >= end_off:
                lines.append('L%x:;' % t)
        lines.append('}')
        return '\n'.join(lines)


# ------------------------------------------------------------------ solid edges

PAD = 2     # shapes.render's transparent border, in pixels


_PARTIAL = re.compile(rb'[\x01-\xfe]')


def seal_seams(rgba, w, h):
    """cairo fills a shape's fills one by one, each antialiased, so where
    two meet inside the shape their edge pixels add up to less than opaque
    (conflation): a faint see-through line along every join, which Flash,
    rasterizing all of a shape's edges in one pass, never draws. A pixel
    not quite opaque with opaque pixels close on both sides (left and right,
    or above and below) is such a join: make it opaque, its colour the
    blend the two fills gave it (unpremultiplied)."""
    a = bytes(rgba[3::4])
    out = None
    for y in range(h):
        r = a[y * w:(y + 1) * w]
        for m in _PARTIAL.finditer(r):
            x = m.start()
            i = y * w + x

            def opaque(j):
                return a[j] >= 250
            hz = 2 <= x < w - 2 and (opaque(i - 1) or opaque(i - 2)) and (opaque(i + 1) or opaque(i + 2))
            vt = 2 <= y < h - 2 and (opaque(i - w) or opaque(i - 2 * w)) and (opaque(i + w) or opaque(i + 2 * w))
            if not (hz or vt):
                continue
            if out is None:
                out = bytearray(rgba)
            al = a[i]
            o = i * 4
            for c in range(3):
                out[o + c] = min(255, (out[o + c] * 255 + al // 2) // al)
            out[o + 3] = 255
    return bytes(out) if out is not None else rgba


def solid_edges(rgba, w, h):
    """Levels are walls of shapes that meet edge to edge (World 2's ground
    is one square, scaled to each block), and backgrounds are strips laid
    side by side. Drawn at 0.6x their edges fall between pixels, and
    filtering blends each one's edge pixel with the transparent border:
    what is behind shows through as a line that Flash, drawing them on
    whole pixels, never had. Where a side of the image is one straight,
    solid edge, copy its last solid pixel out over the edge and the border,
    and inset the image to the edge's exact position, so the edge is drawn
    whole and filtering blends it only with itself. Other sides keep their
    antialiased border.

    A straight edge, seen from the right side: past it nothing is drawn;
    the column before the partial one is solid in every row (corners
    aside); the partial column has the same coverage in every row, which
    puts the edge that far into it (a fill often stops short of its bounds,
    and the edge rarely falls on a pixel). Returns the new bytes and the
    insets (left, top, right, bottom), fractional pixels."""
    if w <= 2 * PAD + 2 or h <= 2 * PAD + 2:
        return rgba, (0, 0, 0, 0)
    a = memoryview(rgba)[3::4]

    def col(x, lo, hi):
        return a[lo * w + x:hi * w:w]

    def row(y, lo, hi):
        return a[y * w + lo:y * w + hi]

    def side(line, n, m):
        """line(i) -> alphas across the edge's interior; i from the image's
        side inwards, n of them. Returns (edge pixel index, inset) or None."""
        def empty(ln):       # nothing, or a speck (a stray bit of the art)
            return sum(1 for v in ln if v) * 10 < len(ln)
        i = 0
        while i < n and empty(line(i)):
            i += 1
        if i == 0 or i + 1 >= n:
            return None      # drawn up to the image's side, or empty
        part, inner = line(i), line(i + 1)
        rows = [k for k, v in enumerate(inner) if v >= 250]
        if len(rows) * 2 < len(inner) or max(inner) < 192:
            return None      # mostly not solid along this side (a curve)
        cov = [part[k] for k in rows]
        if max(cov) - min(cov) > 64:
            return None      # not straight: a slant of a quarter pixel at most
        mean = sum(cov) / len(cov)
        if mean >= 250:
            return i, float(i)
        return i + 1, i + 1 - mean / 255.0

    lo_y, hi_y = PAD + 1, h - PAD - 1          # rows away from the corners
    lo_x, hi_x = PAD + 1, w - PAD - 1
    L = side(lambda i: col(i, lo_y, hi_y), w // 2, 0)
    R = side(lambda i: col(w - 1 - i, lo_y, hi_y), w // 2, 0)
    T = side(lambda i: row(i, lo_x, hi_x), h // 2, 0)
    B = side(lambda i: row(h - 1 - i, lo_x, hi_x), h // 2, 0)
    if not (L or R or T or B):
        return rgba, (0, 0, 0, 0)
    out = bytearray(rgba)
    stride = w * 4
    for y in range(h):
        o = y * stride
        if L:
            sx = L[0]
            out[o:o + sx * 4] = out[o + sx * 4:o + sx * 4 + 4] * sx
        if R:
            sx = w - 1 - R[0]
            out[o + (sx + 1) * 4:o + stride] = out[o + sx * 4:o + (sx + 1) * 4] * (w - sx - 1)
    if T:
        sy = T[0]
        src = out[sy * stride:(sy + 1) * stride]
        for y in range(sy):
            out[y * stride:(y + 1) * stride] = src
    if B:
        sy = h - 1 - B[0]
        src = out[sy * stride:(sy + 1) * stride]
        for y in range(sy + 1, h):
            out[y * stride:(y + 1) * stride] = src
    return bytes(out), (L[1] if L else 0, T[1] if T else 0, R[1] if R else 0, B[1] if B else 0)


# ------------------------------------------------------------------ scale analysis

def mat_scale(m):
    a, b, c, d = m[0], m[1], m[2], m[3]
    return max(math.hypot(a, b), math.hypot(c, d))


def timelines(swf):
    yield 0, swf.frames
    for cid, c in sorted(swf.chars.items()):
        if c['kind'] == 'sprite':
            yield cid, c['frames']


def placements(swf):
    """Yields (parent id, char id, matrix, op) for every placement and move, with the
    character known for moves (from the earlier placement at that depth)."""
    for tid, frames in timelines(swf):
        at = {}
        for f in frames:
            for op in f['ops']:
                if op['op'] == 'remove':
                    at.pop(op['depth'], None)
                    continue
                if 'char' in op:
                    at[op['depth']] = (op['char'], op.get('matrix', (1, 0, 0, 1, 0, 0)))
                if op['depth'] not in at:
                    continue
                ch, m = at[op['depth']]
                if 'matrix' in op:
                    m = op['matrix']
                    at[op['depth']] = (ch, m)
                yield tid, ch, m, op
    for cid, c in sorted(swf.chars.items()):
        if c['kind'] == 'button':
            for r in c['records']:
                yield cid, r['char'], r['matrix'], r


def max_scales(swf):
    scale = {0: 1.0}
    edges = list(placements(swf))
    for _ in range(12):
        changed = False
        for parent, ch, m, op in edges:
            if parent not in scale:
                continue
            s = scale[parent] * mat_scale(m)
            if s > scale.get(ch, 0) + 1e-6:
                scale[ch] = s
                changed = True
        if not changed:
            break
    return scale


def morph_ratios(swf):
    used = {}
    for parent, ch, m, op in placements(swf):
        c = swf.chars.get(ch)
        if c and c['kind'] == 'morph':
            used.setdefault(ch, set()).add(op.get('ratio', 0))
    return used


# ------------------------------------------------------------------ text

def html_to_text(s):
    s = re.sub(r'(?i)<br\s*/?>', '\n', s)
    s = re.sub(r'(?i)</p>', '\n', s)
    s = re.sub(r'<[^>]*>', '', s)
    s = html.unescape(s)
    return s.rstrip('\n')


FONTS = {'_sans': 0, '_serif': 1, '_typewriter': 2}


# ------------------------------------------------------------------ main

def main():
    swf_path = sys.argv[1]
    no_images = '--no-images' in sys.argv
    swf = SWF(swf_path)
    S = Strings()
    scripts = ScriptTable(S)

    matrices = [(1, 0, 0, 1, 0, 0)]
    mat_idx = {matrices[0]: 0}
    cxforms = [((256, 256, 256, 256), (0, 0, 0, 0))]
    cx_idx = {cxforms[0]: 0}

    def M(m):
        key = tuple(m[:4]) + (m[4] / 20.0, m[5] / 20.0)
        if key not in mat_idx:
            mat_idx[key] = len(matrices)
            matrices.append(key)
        return mat_idx[key]

    def CX(c):
        if c not in cx_idx:
            cx_idx[c] = len(cxforms)
            cxforms.append(c)
        return cx_idx[c]

    events, ops, frames, frame_actions, sound_starts, sprites = [], [], [], [], [], []
    fonts = {cid: c for cid, c in swf.chars.items() if c['kind'] == 'font'}

    def emit_timeline(tid, tframes):
        first = len(frames)
        for fi, f in enumerate(tframes):
            op_first = len(ops)
            for op in f['ops']:
                if op['op'] == 'remove':
                    ops.append(dict(type='OP_REMOVE', flags=0, depth=op['depth']))
                    continue
                fl = []
                o = dict(type='OP_MOVE' if op['move'] else 'OP_PLACE', depth=op['depth'])
                if 'char' in op:
                    fl.append('PF_CHAR')
                    o['ch'] = op['char']
                if 'matrix' in op:
                    fl.append('PF_MATRIX')
                    o['matrix'] = M(op['matrix'])
                if 'cxform' in op:
                    fl.append('PF_CXFORM')
                    o['cxform'] = CX(op['cxform'])
                if 'ratio' in op:
                    fl.append('PF_RATIO')
                    o['ratio'] = op['ratio']
                if 'name' in op:
                    fl.append('PF_NAME')
                    o['name'] = S(op['name'])
                if 'clipdepth' in op:
                    fl.append('PF_CLIP')
                    o['clipdepth'] = op['clipdepth']
                if op.get('events'):
                    o['ev_first'] = len(events)
                    for ev in op['events']:
                        mask = 0
                        for e in ev['events']:
                            if e in EVBITS:
                                mask |= EVBITS[e]
                            else:
                                report.append('clip event %s ignored (%s frame %d)' % (e, tid, fi + 1))
                        sidx = scripts.add(ev['code'], '%s frame %d depth %d %s' % (
                            'root' if tid == 0 else 'sprite %d' % tid, fi + 1, op['depth'], '/'.join(ev['events'])))
                        events.append((mask, sidx))
                    o['ev_count'] = len(op['events'])
                o['flags'] = '|'.join(fl) or '0'
                ops.append(o)
            act_first = len(frame_actions)
            for k, a in enumerate(f['actions']):
                frame_actions.append(scripts.add(a, '%s frame %d action %d' % (
                    'root' if tid == 0 else 'sprite %d' % tid, fi + 1, k)))
            snd_first = len(sound_starts)
            for snd in f['sounds']:
                info = snd['info']
                sound_starts.append((snd['sound'], int(info['stop']), int(info['nomultiple']), info.get('loops', 1)))
            frames.append(dict(op_first=op_first, op_count=len(ops) - op_first, label=S(f['label']),
                               act_first=act_first, act_count=len(frame_actions) - act_first,
                               snd_first=snd_first, snd_count=len(sound_starts) - snd_first))
        sprites.append((first, len(tframes)))

    chars = {}  # id -> (kind, idx)
    emit_timeline(0, swf.frames)
    for cid, c in sorted(swf.chars.items()):
        if c['kind'] == 'sprite':
            chars[cid] = ('CH_SPRITE', len(sprites))
            emit_timeline(cid, c['frames'])

    # buttons
    brecs, bacts, buttons = [], [], []
    for cid, c in sorted(swf.chars.items()):
        if c['kind'] != 'button':
            continue
        chars[cid] = ('CH_BUTTON', len(buttons))
        rf = len(brecs)
        for r in c['records']:
            brecs.append((r['states'], r['char'], r['depth'], M(r['matrix']), CX(r['cxform'])))
        af = len(bacts)
        for k, a in enumerate(c['actions']):
            bacts.append((a['cond'], scripts.add(a['code'], 'button %d cond %#x' % (cid, a['cond']))))
        buttons.append((rf, len(brecs) - rf, af, len(bacts) - af))

    # texts
    texts = []
    for cid, c in sorted(swf.chars.items()):
        if c['kind'] != 'edittext':
            continue
        chars[cid] = ('CH_TEXT', len(texts))
        font = fonts.get(c.get('font'))
        fkind = FONTS.get(font['name'] if font else '_sans', 0)
        flags = []
        if c['multiline']:
            flags.append('TF_MULTILINE')
        if c['wordwrap']:
            flags.append('TF_WORDWRAP')
        if c['html']:
            flags.append('TF_HTML')
        if c['border']:
            flags.append('TF_BORDER')
        if font and font['bold']:
            flags.append('TF_BOLD')
        txt = c.get('text', '')
        if c['html']:
            txt = html_to_text(txt)
        col = c.get('color', (0, 0, 0, 255))
        texts.append(dict(bounds=c['bounds'], font=fkind, flags='|'.join(flags) or '0',
                          align=c.get('align', 0), height=c.get('height', 240),
                          color=(col[0] << 24) | (col[1] << 16) | (col[2] << 8) | col[3],
                          leading=c.get('leading', 0), var=S(c['var']) if c['var'] else 0,
                          text=S(txt)))

    # shapes, morphs and their images
    scales = max_scales(swf)
    ratios = morph_ratios(swf)
    images, shapes, morph_states, morphs = [], [], [], []
    pak = bytearray()
    total_px = 0
    if not no_images:
        from shapes import render, morph_at, to_rgba_bytes

    def add_image_set(shape_def, k):
        nonlocal total_px
        first = len(images)
        if no_images:
            return first, 0
        surf, ox, oy = render(shape_def, k, swf.chars)
        w, h = surf.get_width(), surf.get_height()
        rgba, edge = solid_edges(seal_seams(to_rgba_bytes(surf), w, h), w, h)
        total_px += w * h
        px = 1.0 / k
        # images over TILE are cut in TILE-square tiles, so that only the tiles
        # on screen are drawn and uploaded. Neighbours overlap by 2 pixels and
        # each draws its inner part (insets), so filtering leaves no seams.
        # A shape's solid outer edges (see solid_edges) are inset by the pad too.
        el, et, er, eb = edge
        if w <= TILE and h <= TILE:
            xs, ys = [(0, w, el, er)], [(0, h, et, eb)]
        else:
            def cuts(n, e0, e1):
                out, p = [], 0
                while True:
                    end = min(n, p + TILE)
                    lo = e0 if p == 0 else 1
                    hi = e1 if end == n else 1
                    out.append((p, end - p, lo, hi))
                    if end == n:
                        return out
                    p = end - 2
            xs, ys = cuts(w, el, er), cuts(h, et, eb)
        for ty, th, it, ib in ys:
            for tx, tw, il, ir in xs:
                rows = b''.join(rgba[((ty + y) * w + tx) * 4:((ty + y) * w + tx + tw) * 4] for y in range(th))
                if not any(rows[3::4]):
                    continue    # fully transparent tile
                z = zlib.compress(rows, 9)
                images.append((tw, th, ox / 20.0 + tx * px, oy / 20.0 + ty * px, px, len(pak), len(z), il, it, ir, ib))
                pak.extend(z)
        return first, len(images) - first

    def kscale(cid):
        s = scales.get(cid, 1.0)
        return SCREEN_SCALE * min(max(s, 0.25), MAX_SCALE)

    nshapes = sum(1 for c in swf.chars.values() if c['kind'] in ('shape', 'morph'))
    done = 0
    for cid, c in sorted(swf.chars.items()):
        if c['kind'] == 'shape':
            chars[cid] = ('CH_SHAPE', len(shapes))
            f, n = add_image_set(c, kscale(cid))
            shapes.append((c['bounds'], f, n))
        elif c['kind'] == 'morph':
            chars[cid] = ('CH_MORPH', len(morphs))
            sf = len(morph_states)
            for r in sorted(ratios.get(cid, {0})):
                st = morph_at(c, r) if not no_images else {'bounds': c['bounds']}
                f, n = add_image_set(st, kscale(cid))
                morph_states.append((r, len(shapes)))
                shapes.append((tuple(int(v) for v in st['bounds']), f, n))
            morphs.append((c['bounds'], sf, len(morph_states) - sf))
        else:
            continue
        done += 1
        if done % 50 == 0:
            print('shapes %d/%d' % (done, nshapes), file=sys.stderr)

    # fonts: one atlas per (face, bold, screen pixel size) the text fields need
    fonts_out, glyphs_out = [], []
    need = set()
    for cid, c in sorted(swf.chars.items()):
        if c['kind'] != 'edittext':
            continue
        t = texts[chars[cid][1]]
        bold = 'TF_BOLD' in t['flags']
        sc = min(max(scales.get(cid, 1.0), 0.25), MAX_SCALE)
        px = int(round(t['height'] / 20.0 * SCREEN_SCALE * sc))
        need.add((t['font'], bold, max(6, min(px, 64))))
        # the same size at the base scale, for text shown unscaled elsewhere
        need.add((t['font'], bold, max(6, min(int(round(t['height'] / 20.0 * SCREEN_SCALE)), 64))))
    # the port's own screens (sans, regular and bold)
    for px in (10, 11, 13, 16, 22):
        need.add((0, False, px))
        need.add((0, True, px))
    if not no_images:
        from fonts import bake, CHARS
        for face, bold, px in sorted(need):
            rgba, fw, fh, asc, desc, gl = bake(face, bold, px)
            z = zlib.compress(rgba, 9)
            img = len(images)
            images.append((fw, fh, 0.0, 0.0, 1.0, len(pak), len(z)))
            pak.extend(z)
            fonts_out.append((face, int(bold), px, img, asc, desc, len(glyphs_out)))
            for c in CHARS:
                glyphs_out.append(gl[c])

    # sounds (romfs/sounds.pak, made by tools/audio.py)
    sounds = []
    snd_index = {}
    idx_path = os.path.join(ROOT, 'romfs', 'sounds.idx')
    if os.path.exists(idx_path):
        for line in open(idx_path):
            sid, off, ln, rate, samples, music = (int(x) for x in line.split())
            snd_index[sid] = (off, ln, rate, samples, music)
    for cid, c in sorted(swf.chars.items()):
        if c['kind'] == 'sound':
            chars[cid] = ('CH_SOUND', len(sounds))
            sounds.append(snd_index.get(cid, (0, 0, 11025, 0, 0)))

    # ------------------------------------------------------------ write movie.c
    os.makedirs(os.path.join(ROOT, 'source', 'gen'), exist_ok=True)
    o = []
    w = o.append
    w('/* Generated by tools/gen.py from the original SWF. Do not edit. */')
    w('#include "../runtime/flash.h"\n')
    w('const float g_stage_w = %s, g_stage_h = %s, g_fps = %s;' % (swf.width, swf.height, swf.fps))
    bg = swf.bg
    w('const uint32_t g_bgcolor = 0x%02x%02x%02xffu;\n' % (bg[0], bg[1], bg[2]))
    maxid = max(swf.chars) + 1
    w('const int g_nchars = %d;' % maxid)
    w('const FlChar g_chars[%d] = {' % maxid)
    for cid in sorted(chars):
        w('    [%d] = {%s, %d},' % (cid, chars[cid][0], chars[cid][1]))
    w('};\n')
    w('const FlMatrix g_matrices[] = {')
    for m in matrices:
        w('    {%sf, %sf, %sf, %sf, %sf, %sf},' % tuple(repr(float(x)) for x in m))
    w('};\n')
    w('const FlCxform g_cxforms[] = {')
    for mul, add in cxforms:
        w('    {{%d, %d, %d, %d}, {%d, %d, %d, %d}},' % (tuple(mul) + tuple(add)))
    w('};\n')
    w('const FlEvent g_events[] = {')
    for mask, sidx in events or [(0, 0)]:
        w('    {%d, %d},' % (mask, sidx))
    w('};\n')
    w('const FlOp g_ops[] = {')
    for op in ops:
        w('    {%s, %s, %d, %d, %d, %d, %d, %d, %d, %d, %d},' % (
            op['type'], op.get('flags', '0'), op['depth'], op.get('ch', 0), op.get('ratio', 0),
            op.get('clipdepth', 0), op.get('name', 0), op.get('matrix', 0), op.get('cxform', 0),
            op.get('ev_first', 0), op.get('ev_count', 0)))
    w('};\n')
    w('const FlFrame g_frames[] = {')
    for f in frames:
        w('    {%(op_first)d, %(op_count)d, %(label)d, %(act_first)d, %(act_count)d, %(snd_first)d, %(snd_count)d},' % f)
    w('};\n')
    w('const uint16_t g_frame_actions[] = {%s};\n' % ', '.join(str(x) for x in frame_actions or [0]))
    w('const FlSoundStart g_sound_starts[] = {')
    for s in sound_starts or [(0, 0, 0, 0)]:
        w('    {%d, %d, %d, %d},' % s)
    w('};\n')
    w('const FlSprite g_sprites[] = {')
    for f, n in sprites:
        w('    {%d, %d},' % (f, n))
    w('};\n')
    w('const FlButtonRec g_button_recs[] = {')
    for r in brecs or [(0, 0, 0, 0, 0)]:
        w('    {%d, %d, %d, %d, %d},' % r)
    w('};\n')
    w('const FlButtonAct g_button_acts[] = {')
    for a in bacts or [(0, 0)]:
        w('    {%d, %d},' % a)
    w('};\n')
    w('const FlButton g_buttons[] = {')
    for b in buttons or [(0, 0, 0, 0)]:
        w('    {%d, %d, %d, %d},' % b)
    w('};\n')
    w('const FlText g_texts[] = {')
    for t in texts:
        b = t['bounds']
        w('    {{%d, %d, %d, %d}, %d, %s, %d, %d, 0x%08xu, %d, %d, %d},' % (
            b[0], b[1], b[2], b[3], t['font'], t['flags'], t['align'], t['height'], t['color'],
            t['leading'], t['var'], t['text']))
    w('};\n')
    w('const int g_nimages = %d;' % len(images))
    w('const FlImage g_images[] = {')
    for im in images or [(0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0)]:
        im = tuple(im) + (0,) * (11 - len(im))   # font atlases have no insets
        w('    {%d, %d, %sf, %sf, %sf, %d, %d, %sf, %sf, %sf, %sf},' % (
            im[0], im[1], repr(float(im[2])), repr(float(im[3])), repr(float(im[4])), im[5], im[6],
            repr(float(im[7])), repr(float(im[8])), repr(float(im[9])), repr(float(im[10]))))
    w('};\n')
    w('const FlShape g_shapes[] = {')
    for b, f, n in shapes:
        w('    {{%d, %d, %d, %d}, %d, %d},' % (b[0], b[1], b[2], b[3], f, n))
    w('};\n')
    w('const FlMorphState g_morph_states[] = {')
    for r, s in morph_states or [(0, 0)]:
        w('    {%d, %d},' % (r, s))
    w('};\n')
    w('const FlMorph g_morphs[] = {')
    for b, f, n in morphs or [((0, 0, 0, 0), 0, 0)]:
        w('    {{%d, %d, %d, %d}, %d, %d},' % (b[0], b[1], b[2], b[3], f, n))
    w('};\n')
    w('const FlSound g_sounds[] = {')
    for off, ln, rate, samples, music in sounds or [(0, 0, 0, 0, 0)]:
        w('    {%d, %d, %d, %d, %d},' % (off, ln, rate, samples, music))
    w('};\n')
    w('const int g_nfonts = %d;' % len(fonts_out))
    w('const FlFont g_fonts[] = {')
    for f in fonts_out or [(0, 0, 0, 0, 0, 0, 0)]:
        w('    {%d, %d, %d, %d, %d, %d, %d},' % f)
    w('};\n')
    w('const FlGlyph g_glyphs[] = {')
    for x, y, gw, gh, l, t, adv in glyphs_out or [(0, 0, 0, 0, 0, 0, 0)]:
        w('    {%d, %d, %d, %d, %d, %d, %sf},' % (x, y, gw, gh, l, t, repr(float(adv))))
    w('};\n')
    w('const int g_nstrings = %d;' % len(S.lst))
    w('const char *const g_strings[] = {')
    for s in S.lst:
        w('    %s,' % c_str(s))
    w('};')
    open(os.path.join(ROOT, 'source', 'gen', 'movie.c'), 'w').write('\n'.join(o) + '\n')

    so = ['/* Generated by tools/gen.py: the movie\'s AVM1 bytecode, recompiled. Do not edit. */',
          '#include "../runtime/flash.h"', '']
    so.extend(scripts.funcs)
    so.append('')
    so.append('const int g_nscripts = %d;' % len(scripts.funcs))
    so.append('const FlScript g_scripts[] = {')
    for i in range(len(scripts.funcs)):
        so.append('    s%d,' % i)
    so.append('};')
    open(os.path.join(ROOT, 'source', 'gen', 'scripts.c'), 'w').write('\n'.join(so) + '\n')

    if not no_images:
        os.makedirs(os.path.join(ROOT, 'romfs'), exist_ok=True)
        open(os.path.join(ROOT, 'romfs', 'shapes.pak'), 'wb').write(pak)

    os.makedirs(os.path.join(ROOT, 'build'), exist_ok=True)
    rep = ['scripts: %d' % len(scripts.funcs), 'ops: %d' % len(ops), 'frames: %d' % len(frames),
           'images: %d, %.2f Mpx, pak %.1f MB' % (len(images), total_px / 1e6, len(pak) / 1e6),
           'morph states: %d' % len(morph_states), 'strings: %d' % len(S.lst),
           'unhandled ops: %r' % scripts.unhandled] + report
    open(os.path.join(ROOT, 'build', 'gen_report.txt'), 'w').write('\n'.join(rep) + '\n')
    print('\n'.join(rep[:8]))


if __name__ == '__main__':
    main()
