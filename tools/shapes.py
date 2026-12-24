"""shapes.py: rasterize SWF shapes and morph shapes with cairo.

render(shape, k, chars) -> (cairo.ImageSurface, ox, oy), where k is output pixels per
stage pixel and (ox, oy) is the shape-space position (twips) of the image's top-left
pixel. Fills are rebuilt from the edge records as Flash does: an edge with fill0 on
its left is reversed, edges are linked into closed contours per fill, and each
style-table "layer" draws its fills, then its lines.
"""
import math
import os
import zlib

import cairocffi as cairo

GRAD = 16384.0  # gradient square half-size in twips


def edges_of(records):
    """Flattens shape records into layers: [{'fills', 'lines', 'edges': [(f0, f1, ln, seg)]}]
    with seg = ((x0, y0), None|(cx, cy), (x1, y1)) in twips."""
    layers = []
    cur = {'fills': None, 'lines': None, 'edges': []}
    layers.append(cur)
    x = y = 0
    f0 = f1 = ln = 0
    for rec in records:
        if isinstance(rec, dict):
            if 'fills' in rec:
                cur = {'fills': rec['fills'], 'lines': rec['lines'], 'edges': []}
                layers.append(cur)
                f0 = f1 = ln = 0
            if 'move' in rec:
                x, y = rec['move']
            if 'fill0' in rec:
                f0 = rec['fill0']
            if 'fill1' in rec:
                f1 = rec['fill1']
            if 'line' in rec:
                ln = rec['line']
        elif rec[0] == 'line':
            nx, ny = x + rec[1], y + rec[2]
            cur['edges'].append((f0, f1, ln, ((x, y), None, (nx, ny))))
            x, y = nx, ny
        else:
            cx, cy = x + rec[1], y + rec[2]
            nx, ny = cx + rec[3], cy + rec[4]
            cur['edges'].append((f0, f1, ln, ((x, y), (cx, cy), (nx, ny))))
            x, y = nx, ny
    return layers


def reverse(seg):
    a, c, b = seg
    return (b, c, a)


def link(segs):
    """Joins directed segments into closed contours (lists of segments)."""
    by_start = {}
    for i, s in enumerate(segs):
        by_start.setdefault(s[0], []).append(i)
    used = [False] * len(segs)
    contours = []
    for i in range(len(segs)):
        if used[i]:
            continue
        used[i] = True
        cont = [segs[i]]
        start = segs[i][0]
        end = segs[i][2]
        while end != start:
            nxt = None
            for j in by_start.get(end, ()):
                if not used[j]:
                    nxt = j
                    break
            if nxt is None:
                break
            used[nxt] = True
            cont.append(segs[nxt])
            end = segs[nxt][2]
        contours.append(cont)
    return contours


def path(ctx, contours, close=True):
    for cont in contours:
        (x0, y0), _, _ = cont[0]
        ctx.move_to(x0, y0)
        px, py = x0, y0
        for a, c, b in cont:
            if a != (px, py):
                ctx.move_to(*a)
            if c is None:
                ctx.line_to(*b)
            else:
                # quadratic -> cubic
                ax, ay = a
                cx, cy = c
                bx, by = b
                ctx.curve_to(ax + 2 / 3 * (cx - ax), ay + 2 / 3 * (cy - ay),
                             bx + 2 / 3 * (cx - bx), by + 2 / 3 * (cy - by), bx, by)
            px, py = b
        if close:
            ctx.close_path()


def rgba(c):
    return (c[0] / 255, c[1] / 255, c[2] / 255, c[3] / 255)


def cmatrix(m):
    a, b, c, d, tx, ty = m
    return cairo.Matrix(a, b, c, d, tx, ty)


_bitmaps = {}


def bitmap_surface(ch):
    key = ch['id']
    if key in _bitmaps:
        return _bitmaps[key]
    if ch['kind'] != 'bitmap' or ch['format'] != 5:
        raise ValueError('unsupported bitmap %r' % ch.get('format'))
    raw = zlib.decompress(ch['raw'])
    w, h = ch['w'], ch['h']
    surf = cairo.ImageSurface(cairo.FORMAT_ARGB32, w, h)
    buf = surf.get_data()
    stride = surf.get_stride()
    for yy in range(h):
        for xx in range(w):
            p = (yy * w + xx) * 4
            a = raw[p]
            r_, g_, b_ = raw[p + 1], raw[p + 2], raw[p + 3]
            if ch['tag'] == 20:
                a = 255
            q = yy * stride + xx * 4
            # cairo ARGB32 is native-endian premultiplied: B G R A in memory on little-endian
            buf[q:q + 4] = bytes((b_ * a // 255, g_ * a // 255, r_ * a // 255, a))
    surf.mark_dirty()
    _bitmaps[key] = surf
    return surf


def set_fill(ctx, f, chars):
    t = f['type']
    if t == 0:
        ctx.set_source_rgba(*rgba(f['color']))
        return
    if t in (0x10, 0x12, 0x13):
        if t == 0x10:
            pat = cairo.LinearGradient(-GRAD, 0, GRAD, 0)
        else:
            fx = f.get('focal', 0.0) * GRAD
            pat = cairo.RadialGradient(fx, 0, 0, 0, 0, GRAD)
        for ratio, col in f['stops']:
            pat.add_color_stop_rgba(ratio / 255, *rgba(col))
        pat.set_extend({0: cairo.EXTEND_PAD, 1: cairo.EXTEND_REFLECT, 2: cairo.EXTEND_REPEAT}.get(f['spread'], cairo.EXTEND_PAD))
        m = cmatrix(f['matrix'])
        try:
            m.invert()
        except cairo.Error:
            ctx.set_source_rgba(*rgba(f['stops'][-1][1]))
            return
        pat.set_matrix(m)
        ctx.set_source(pat)
        return
    # bitmap fill; the matrix maps bitmap pixels to twips
    ch = chars.get(f['bitmap'])
    if ch is None:
        ctx.set_source_rgba(0, 0, 0, 0)
        return
    pat = cairo.SurfacePattern(bitmap_surface(ch))
    pat.set_extend(cairo.EXTEND_REPEAT if t in (0x40, 0x42) else cairo.EXTEND_PAD)
    pat.set_filter(cairo.FILTER_GOOD if t in (0x40, 0x41) else cairo.FILTER_NEAREST)
    m = cmatrix(f['matrix'])
    m.invert()
    pat.set_matrix(m)
    ctx.set_source(pat)


def draw_layers(ctx, layers, top_fills, top_lines, chars, k):
    fills, lines = top_fills, top_lines
    for layer in layers:
        if layer['fills'] is not None:
            fills, lines = layer['fills'], layer['lines']
        per_fill = {}
        per_line = {}
        for f0, f1, ln, seg in layer['edges']:
            if f1:
                per_fill.setdefault(f1, []).append(seg)
            if f0:
                per_fill.setdefault(f0, []).append(reverse(seg))
            if ln:
                per_line.setdefault(ln, []).append(seg)
        ctx.set_fill_rule(cairo.FILL_RULE_EVEN_ODD)
        for idx in sorted(per_fill):
            if idx - 1 >= len(fills):
                continue
            ctx.new_path()
            path(ctx, link(per_fill[idx]))
            set_fill(ctx, fills[idx - 1], chars)
            ctx.fill()
        for idx in sorted(per_line):
            if idx - 1 >= len(lines):
                continue
            ls = lines[idx - 1]
            ctx.new_path()
            # strokes join where edges meet end to start
            path(ctx, link(per_line[idx]), close=False)
            w = ls['width']
            # Flash draws hairlines and thin lines at least one pixel wide
            ctx.set_line_width(max(w, 20.0 / k))
            ctx.set_line_cap(cairo.LINE_CAP_ROUND)
            ctx.set_line_join(cairo.LINE_JOIN_ROUND)
            ctx.set_source_rgba(*rgba(ls['color']))
            ctx.stroke()


def lerp(a, b, t):
    return a + (b - a) * t


def lerp_col(a, b, t):
    return tuple(int(round(lerp(a[i], b[i], t))) for i in range(4))


def lerp_m(a, b, t):
    return tuple(lerp(a[i], b[i], t) for i in range(6))


def morph_at(m, ratio):
    """A plain shape (records and styles) for a morph shape at ratio 0..65535."""
    t = ratio / 65535.0
    fills = []
    for f in m['fills']:
        g = {'type': f['type']}
        if f['type'] == 0:
            g['color'] = lerp_col(f['color'], f['color2'], t)
        elif f['type'] in (0x10, 0x12, 0x13):
            g['matrix'] = lerp_m(f['matrix'], f['matrix2'], t)
            g['spread'] = f['spread']
            g['interp'] = f['interp']
            g['stops'] = [(int(round(lerp(s1, s2, t))), lerp_col(c1, c2, t)) for s1, c1, s2, c2 in f['stops']]
        else:
            g['bitmap'] = f['bitmap']
            g['matrix'] = lerp_m(f['matrix'], f['matrix2'], t)
        fills.append(g)
    lines = [{'width': lerp(l['width'], l['width2'], t), 'color': lerp_col(l['color'], l['color2'], t)}
             for l in m['lines']]
    # walk both edge lists together; a line facing a curve becomes a curve
    s_edges = []
    x = y = 0
    styles = []
    for rec in m['start']:
        if isinstance(rec, dict):
            styles.append((len(s_edges), rec))
            if 'move' in rec:
                x, y = rec['move']
        else:
            s_edges.append(_abs_edge(rec, x, y))
            x, y = s_edges[-1][2]
    e_edges = []
    x = y = 0
    for rec in m['end']:
        if isinstance(rec, dict):
            if 'move' in rec:
                x, y = rec['move']
                e_edges.append(('move', (x, y)))
        else:
            e = _abs_edge(rec, x, y)
            e_edges.append(e)
            x, y = e[2]
    e_only = [e for e in e_edges if e[0] != 'move']
    out = []
    si = 0
    style_iter = iter(styles)
    nxt = next(style_iter, None)
    cx = cy = 0
    for i, s in enumerate(s_edges):
        while nxt is not None and nxt[0] == i:
            rec = dict(nxt[1])
            if i < len(e_only) and 'move' in rec:
                a0 = s[0]
                a1 = e_only[i][0]
                rec['move'] = (lerp(a0[0], a1[0], t), lerp(a0[1], a1[1], t))
            out.append(rec)
            nxt = next(style_iter, None)
        e = e_only[i] if i < len(e_only) else s
        a = (lerp(s[0][0], e[0][0], t), lerp(s[0][1], e[0][1], t))
        b = (lerp(s[2][0], e[2][0], t), lerp(s[2][1], e[2][1], t))
        sc = s[1] if s[1] is not None else ((s[0][0] + s[2][0]) / 2, (s[0][1] + s[2][1]) / 2)
        ec = e[1] if e[1] is not None else ((e[0][0] + e[2][0]) / 2, (e[0][1] + e[2][1]) / 2)
        if s[1] is None and e[1] is None:
            out.append(('line', b[0] - a[0], b[1] - a[1]))
        else:
            c = (lerp(sc[0], ec[0], t), lerp(sc[1], ec[1], t))
            out.append(('curve', c[0] - a[0], c[1] - a[1], b[0] - c[0], b[1] - c[1]))
        si += 1
    # Morph style records carry no 'fills' table; give the shape its tables up front
    b1, b2 = m['bounds'], m['bounds2']
    bounds = tuple(lerp(b1[i], b2[i], t) for i in range(4))
    return {'kind': 'shape', 'id': m['id'], 'bounds': bounds, 'fills': fills, 'lines': lines,
            'records': out}


def _abs_edge(rec, x, y):
    if rec[0] == 'line':
        return ((x, y), None, (x + rec[1], y + rec[2]))
    cx, cy = x + rec[1], y + rec[2]
    return ((x, y), (cx, cy), (cx + rec[3], cy + rec[4]))


def render(shape, k, chars, pad=2):
    """Rasterizes `shape` at k output pixels per stage pixel."""
    xmin, xmax, ymin, ymax = shape['bounds']
    s = k / 20.0  # output pixels per twip
    w = max(1, int(math.ceil((xmax - xmin) * s)) + 2 * pad)
    h = max(1, int(math.ceil((ymax - ymin) * s)) + 2 * pad)
    ox = xmin - pad / s
    oy = ymin - pad / s
    surf = cairo.ImageSurface(cairo.FORMAT_ARGB32, w, h)
    ctx = cairo.Context(surf)
    ctx.set_antialias(cairo.ANTIALIAS_GOOD)
    ctx.scale(s, s)
    ctx.translate(-ox, -oy)
    layers = edges_of(shape['records'])
    draw_layers(ctx, layers, shape['fills'], shape['lines'], chars, k)
    surf.flush()
    return surf, ox, oy


def to_rgba_bytes(surf):
    """Premultiplied RGBA8 bytes, row-major, from a cairo ARGB32 surface."""
    w, h, stride = surf.get_width(), surf.get_height(), surf.get_stride()
    buf = bytes(surf.get_data())
    out = bytearray(w * h * 4)
    for y in range(h):
        row = buf[y * stride:y * stride + w * 4]
        o = y * w * 4
        out[o + 0:o + w * 4:4] = row[2::4]
        out[o + 1:o + w * 4:4] = row[1::4]
        out[o + 2:o + w * 4:4] = row[0::4]
        out[o + 3:o + w * 4:4] = row[3::4]
    return bytes(out)


if __name__ == '__main__':
    import sys
    sys.path.insert(0, os.path.dirname(__file__))
    from swf import SWF
    swf = SWF(sys.argv[1])
    out = sys.argv[2]
    os.makedirs(out, exist_ok=True)
    ids = [int(a) for a in sys.argv[3:]]
    for cid in ids:
        c = swf.chars[cid]
        if c['kind'] == 'morph':
            for r in (0, 32768, 65535):
                surf, _, _ = render(morph_at(c, r), 1.0, swf.chars)
                surf.write_to_png(os.path.join(out, '%d_%d.png' % (cid, r)))
        else:
            surf, ox, oy = render(c, 1.0, swf.chars)
            surf.write_to_png(os.path.join(out, '%d.png' % cid))
