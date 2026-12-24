"""swf.py: a reader for the SWF 6 features A Koopa's Revenge uses.

Parses the header, the root timeline and every DefineSprite timeline (frames as
lists of display-list operations), shapes and morph shapes (as edge records with
their fill and line styles), buttons, edit texts, fonts, sounds, labels and the
AVM1 bytecode of frame actions, clip events and button actions.

usage: swf.py <file.swf>      prints a summary of what the file holds
"""
import struct
import sys
import zlib


class Bits:
    """Big-endian bit reader over a bytes object."""

    def __init__(self, data, pos=0):
        self.d = data
        self.pos = pos * 8

    def ub(self, n):
        v = 0
        for _ in range(n):
            byte = self.d[self.pos >> 3]
            v = (v << 1) | ((byte >> (7 - (self.pos & 7))) & 1)
            self.pos += 1
        return v

    def sb(self, n):
        if n == 0:
            return 0
        v = self.ub(n)
        if v & (1 << (n - 1)):
            v -= 1 << n
        return v

    def fb(self, n):
        return self.sb(n) / 65536.0

    def align(self):
        self.pos = (self.pos + 7) & ~7

    @property
    def byte(self):
        self.align()
        return self.pos >> 3


class Reader:
    def __init__(self, data, pos=0, end=None):
        self.d = data
        self.p = pos
        self.end = len(data) if end is None else end

    def u8(self):
        v = self.d[self.p]
        self.p += 1
        return v

    def u16(self):
        v = struct.unpack_from('<H', self.d, self.p)[0]
        self.p += 2
        return v

    def s16(self):
        v = struct.unpack_from('<h', self.d, self.p)[0]
        self.p += 2
        return v

    def u32(self):
        v = struct.unpack_from('<I', self.d, self.p)[0]
        self.p += 4
        return v

    def f32(self):
        v = struct.unpack_from('<f', self.d, self.p)[0]
        self.p += 4
        return v

    def f64(self):
        # AVM1 doubles are stored as two little-endian words, high word first
        hi = self.d[self.p:self.p + 4]
        lo = self.d[self.p + 4:self.p + 8]
        self.p += 8
        return struct.unpack('<d', lo + hi)[0]

    def bytes(self, n):
        v = self.d[self.p:self.p + n]
        self.p += n
        return v

    def cstr(self):
        e = self.d.index(b'\0', self.p)
        v = self.d[self.p:e].decode('latin-1')
        self.p = e + 1
        return v

    def rect(self):
        b = Bits(self.d, self.p)
        n = b.ub(5)
        r = (b.sb(n), b.sb(n), b.sb(n), b.sb(n))  # xmin xmax ymin ymax (twips)
        self.p = b.byte
        return r

    def matrix(self):
        b = Bits(self.d, self.p)
        a, d = 1.0, 1.0
        bb, c = 0.0, 0.0
        if b.ub(1):
            n = b.ub(5)
            a, d = b.fb(n), b.fb(n)
        if b.ub(1):
            n = b.ub(5)
            bb, c = b.fb(n), b.fb(n)
        n = b.ub(5)
        tx, ty = b.sb(n), b.sb(n)
        self.p = b.byte
        # x' = a*x + c*y + tx ; y' = b*x + d*y + ty (tx, ty in twips)
        return (a, bb, c, d, tx, ty)

    def cxform(self, alpha):
        b = Bits(self.d, self.p)
        has_add, has_mul = b.ub(1), b.ub(1)
        n = b.ub(4)
        cnt = 4 if alpha else 3
        mul = [256] * 4
        add = [0] * 4
        if has_mul:
            for i in range(cnt):
                mul[i] = b.sb(n)
        if has_add:
            for i in range(cnt):
                add[i] = b.sb(n)
        self.p = b.byte
        return (tuple(mul), tuple(add))

    def rgb(self):
        return (self.u8(), self.u8(), self.u8(), 255)

    def rgba(self):
        return (self.u8(), self.u8(), self.u8(), self.u8())


TAG_NAMES = {
    0: 'End', 1: 'ShowFrame', 2: 'DefineShape', 4: 'PlaceObject', 5: 'RemoveObject',
    6: 'DefineBits', 7: 'DefineButton', 8: 'JPEGTables', 9: 'SetBackgroundColor',
    10: 'DefineFont', 11: 'DefineText', 12: 'DoAction', 13: 'DefineFontInfo',
    14: 'DefineSound', 15: 'StartSound', 18: 'SoundStreamHead', 19: 'SoundStreamBlock',
    20: 'DefineBitsLossless', 21: 'DefineBitsJPEG2', 22: 'DefineShape2', 24: 'Protect',
    26: 'PlaceObject2', 28: 'RemoveObject2', 32: 'DefineShape3', 33: 'DefineText2',
    34: 'DefineButton2', 35: 'DefineBitsJPEG3', 36: 'DefineBitsLossless2',
    37: 'DefineEditText', 39: 'DefineSprite', 43: 'FrameLabel', 45: 'SoundStreamHead2',
    46: 'DefineMorphShape', 48: 'DefineFont2', 56: 'ExportAssets', 59: 'DoInitAction',
    62: 'DefineFontInfo2',
}

# clip event flags (SWF 6: 32 bits)
CLIP_EVENTS = [
    'keyUp', 'keyDown', 'mouseUp', 'mouseDown', 'mouseMove', 'unload', 'enterFrame', 'load',
    'dragOver', 'rollOut', 'rollOver', 'releaseOutside', 'release', 'press', 'initialize', 'data',
    '_', '_', '_', '_', '_', 'construct', 'keyPress', 'dragOut',
]


def tags(data, pos, end):
    r = Reader(data, pos, end)
    while r.p < end:
        h = r.u16()
        code, ln = h >> 6, h & 63
        if ln == 63:
            ln = r.u32()
        start = r.p
        r.p += ln
        yield code, start, ln
        if code == 0:
            break


# ---------------------------------------------------------------- shapes

def read_fillstyles(r, ver, morph=False):
    n = r.u8()
    if n == 0xff and ver >= 2:
        n = r.u16()
    out = []
    for _ in range(n):
        out.append(read_fill(r, ver, morph))
    return out


def read_fill(r, ver, morph):
    t = r.u8()
    f = {'type': t}
    col = (lambda: r.rgba()) if (ver >= 3 or morph) else (lambda: r.rgb())
    if t == 0x00:
        if morph:
            f['color'], f['color2'] = col(), col()
        else:
            f['color'] = col()
    elif t in (0x10, 0x12, 0x13):
        f['matrix'] = r.matrix()
        if morph:
            f['matrix2'] = r.matrix()
        b = r.u8()
        n = b & 15
        f['spread'] = b >> 6
        f['interp'] = (b >> 4) & 3
        stops = []
        for _ in range(n):
            if morph:
                s1, c1, s2, c2 = r.u8(), col(), r.u8(), col()
                stops.append((s1, c1, s2, c2))
            else:
                stops.append((r.u8(), col()))
        f['stops'] = stops
        if t == 0x13:
            f['focal'] = r.s16() / 256.0
    elif t in (0x40, 0x41, 0x42, 0x43):
        f['bitmap'] = r.u16()
        f['matrix'] = r.matrix()
        if morph:
            f['matrix2'] = r.matrix()
    else:
        raise ValueError('fill type %#x' % t)
    return f


def read_linestyles(r, ver, morph=False):
    n = r.u8()
    if n == 0xff:
        n = r.u16()
    out = []
    for _ in range(n):
        if morph:
            w1, w2 = r.u16(), r.u16()
            out.append({'width': w1, 'width2': w2, 'color': r.rgba(), 'color2': r.rgba()})
        else:
            w = r.u16()
            out.append({'width': w, 'color': r.rgba() if ver >= 3 else r.rgb()})
    return out


def read_shape_records(r, ver, fills, lines, morph=False):
    """Returns a list of records. Style changes carry their new style tables, so a
    record's fill/line indices always refer to the table current at that point.
    Edge records: ('line', dx, dy) / ('curve', cdx, cdy, adx, ady) in twips.
    """
    b = Bits(r.d, r.p)
    nfb, nlb = b.ub(4), b.ub(4)
    recs = []
    while True:
        if b.ub(1):  # edge
            if b.ub(1):  # straight
                n = b.ub(4) + 2
                if b.ub(1):
                    dx, dy = b.sb(n), b.sb(n)
                elif b.ub(1):
                    dx, dy = 0, b.sb(n)
                else:
                    dx, dy = b.sb(n), 0
                recs.append(('line', dx, dy))
            else:
                n = b.ub(4) + 2
                recs.append(('curve', b.sb(n), b.sb(n), b.sb(n), b.sb(n)))
        else:
            flags = b.ub(5)
            if flags == 0:
                break
            rec = {'type': 'style'}
            if flags & 1:
                n = b.ub(5)
                rec['move'] = (b.sb(n), b.sb(n))
            if flags & 2:
                rec['fill0'] = b.ub(nfb)
            if flags & 4:
                rec['fill1'] = b.ub(nfb)
            if flags & 8:
                rec['line'] = b.ub(nlb)
            if flags & 16 and not morph:
                r.p = b.byte
                rec['fills'] = read_fillstyles(r, ver)
                rec['lines'] = read_linestyles(r, ver)
                b = Bits(r.d, r.p)
                nfb, nlb = b.ub(4), b.ub(4)
            recs.append(rec)
    r.p = b.byte
    return recs


def parse_shape(data, pos, ln, code):
    ver = {2: 1, 22: 2, 32: 3, 83: 4}[code]
    r = Reader(data, pos, pos + ln)
    cid = r.u16()
    bounds = r.rect()
    if ver == 4:
        r.rect()
        r.u8()
    fills = read_fillstyles(r, ver)
    lines = read_linestyles(r, ver)
    recs = read_shape_records(r, ver, fills, lines)
    return {'kind': 'shape', 'id': cid, 'ver': ver, 'bounds': bounds,
            'fills': fills, 'lines': lines, 'records': recs}


def parse_morph(data, pos, ln):
    r = Reader(data, pos, pos + ln)
    cid = r.u16()
    b1 = r.rect()
    b2 = r.rect()
    off = r.u32()
    end_pos = r.p + off
    fills = read_fillstyles(r, 3, morph=True)
    lines = read_linestyles(r, 3, morph=True)
    start = read_shape_records(r, 3, fills, lines, morph=True)
    r.p = end_pos
    end = read_shape_records(r, 3, fills, lines, morph=True)
    return {'kind': 'morph', 'id': cid, 'bounds': b1, 'bounds2': b2,
            'fills': fills, 'lines': lines, 'start': start, 'end': end}


# ---------------------------------------------------------------- display list

def parse_place2(data, pos, ln, ver):
    r = Reader(data, pos, pos + ln)
    fl = r.u8()
    p = {'op': 'place', 'depth': r.u16(), 'move': bool(fl & 1)}
    if fl & 2:
        p['char'] = r.u16()
    if fl & 4:
        p['matrix'] = r.matrix()
    if fl & 8:
        p['cxform'] = r.cxform(True)
    if fl & 16:
        p['ratio'] = r.u16()
    if fl & 32:
        p['name'] = r.cstr()
    if fl & 64:
        p['clipdepth'] = r.u16()
    if fl & 128:
        r.u16()
        r.u32() if ver >= 6 else r.u16()
        evs = []
        while True:
            flags = r.u32() if ver >= 6 else r.u16()
            if flags == 0:
                break
            size = r.u32()
            key = None
            if flags & (1 << _ev_bit(22)):  # keyPress
                key = r.u8()
                size -= 1
            names = [CLIP_EVENTS[i] for i in range(len(CLIP_EVENTS)) if flags & (1 << _ev_bit(i))]
            code = r.bytes(size)
            evs.append({'events': names, 'key': key, 'code': code})
        p['events'] = evs
    return p


def _ev_bit(i):
    # The flags word is read little-endian, with the first byte's bit 7 = keyUp.
    # CLIP_EVENTS lists events in stream bit order: byte 0 bits 7..0, byte 1 bits 7..0, ...
    byte, bit = divmod(i, 8)
    return byte * 8 + (7 - bit)


def parse_timeline(data, pos, end, ver, chars, labels_out=None):
    """Returns frames: a list of {'ops': [...], 'actions': [bytes], 'label': str|None,
    'sounds': [...]}."""
    frames = []
    cur = {'ops': [], 'actions': [], 'label': None, 'sounds': []}
    for code, p, ln in tags(data, pos, end):
        if code == 1:
            frames.append(cur)
            cur = {'ops': [], 'actions': [], 'label': None, 'sounds': []}
        elif code == 26:
            cur['ops'].append(parse_place2(data, p, ln, ver))
        elif code == 4:
            r = Reader(data, p, p + ln)
            op = {'op': 'place', 'char': r.u16(), 'depth': r.u16(), 'move': False}
            op['matrix'] = r.matrix()
            if r.p < p + ln:
                op['cxform'] = r.cxform(False)
            cur['ops'].append(op)
        elif code == 28:
            cur['ops'].append({'op': 'remove', 'depth': struct.unpack_from('<H', data, p)[0]})
        elif code == 5:
            cur['ops'].append({'op': 'remove', 'depth': struct.unpack_from('<H', data, p + 2)[0]})
        elif code == 12:
            cur['actions'].append(data[p:p + ln])
        elif code == 43:
            r = Reader(data, p, p + ln)
            cur['label'] = r.cstr()
        elif code == 15:
            r = Reader(data, p, p + ln)
            sid = r.u16()
            cur['sounds'].append({'sound': sid, 'info': parse_soundinfo(r)})
        elif code == 0:
            break
        elif chars is not None:
            parse_definition(data, code, p, ln, ver, chars)
    return frames


def parse_soundinfo(r):
    fl = r.u8()
    info = {'stop': bool(fl & 32), 'nomultiple': bool(fl & 16)}
    if fl & 1:
        info['in'] = r.u32()
    if fl & 2:
        info['out'] = r.u32()
    if fl & 4:
        info['loops'] = r.u16()
    if fl & 8:
        n = r.u8()
        info['envelope'] = [(r.u32(), r.u16(), r.u16()) for _ in range(n)]
    return info


def parse_button2(data, pos, ln):
    r = Reader(data, pos, pos + ln)
    cid = r.u16()
    menu = r.u8() & 1
    off_pos = r.p
    off = r.u16()
    records = []
    while True:
        fl = r.u8()
        if fl == 0:
            break
        rec = {'states': fl & 15, 'char': r.u16(), 'depth': r.u16(), 'matrix': r.matrix(),
               'cxform': r.cxform(True)}
        # states: 1 up, 2 over, 4 down, 8 hit test
        records.append(rec)
    actions = []
    if off:
        r.p = off_pos + off
        while True:
            size = r.u16()
            cond = r.u16()
            start = r.p
            end = start + size - 4 if size else pos + ln
            actions.append({'cond': cond, 'code': data[start:end]})
            if size == 0:
                break
            r.p = start + size - 4
    return {'kind': 'button', 'id': cid, 'menu': menu, 'records': records, 'actions': actions}


BUTTON_CONDS = [  # bit -> name (low byte first in the u16)
    (0x0001, 'idleToOverUp'), (0x0002, 'overUpToIdle'), (0x0004, 'overUpToOverDown'),
    (0x0008, 'overDownToOverUp'), (0x0010, 'overDownToOutDown'), (0x0020, 'outDownToOverDown'),
    (0x0040, 'outDownToIdle'), (0x0080, 'idleToOverDown'), (0x0100, 'overDownToIdle'),
]


def parse_edittext(data, pos, ln):
    r = Reader(data, pos, pos + ln)
    cid = r.u16()
    bounds = r.rect()
    f1, f2 = r.u8(), r.u8()
    e = {'kind': 'edittext', 'id': cid, 'bounds': bounds,
         'wordwrap': bool(f1 & 64), 'multiline': bool(f1 & 32), 'password': bool(f1 & 16),
         'readonly': bool(f1 & 8), 'noselect': bool(f2 & 16), 'border': bool(f2 & 8),
         'html': bool(f2 & 2), 'outlines': bool(f2 & 1), 'autosize': bool(f2 & 64)}
    if f1 & 1:
        e['font'] = r.u16()
        e['height'] = r.u16()
    if f1 & 4:
        e['color'] = r.rgba()
    if f1 & 2:
        e['maxlen'] = r.u16()
    if f2 & 32:
        e['align'] = r.u8()
        e['lmargin'], e['rmargin'], e['indent'], e['leading'] = r.u16(), r.u16(), r.u16(), r.s16()
    e['var'] = r.cstr()
    if f1 & 128:
        e['text'] = r.cstr()
    return e


def parse_font2(data, pos, ln):
    r = Reader(data, pos, pos + ln)
    cid = r.u16()
    fl = r.u8()
    r.u8()  # language
    name = r.bytes(r.u8()).decode('latin-1').rstrip('\0')
    n = r.u16()
    wide_off = fl & 8
    base = r.p
    offs = [r.u32() if wide_off else r.u16() for _ in range(n)]
    code_off = r.u32() if wide_off else r.u16()
    glyphs = []
    for i in range(n):
        gr = Reader(data, base + offs[i], pos + ln)
        glyphs.append(read_shape_records(gr, 1, [], []))
    r.p = base + code_off
    codes = [r.u16() if fl & 4 else r.u8() for _ in range(n)]
    font = {'kind': 'font', 'id': cid, 'name': name, 'glyphs': glyphs, 'codes': codes,
            'bold': bool(fl & 1), 'italic': bool(fl & 2)}
    if fl & 128:
        font['ascent'], font['descent'], font['leading'] = r.s16(), r.s16(), r.s16()
        font['advances'] = [r.s16() for _ in range(n)]
        font['gbounds'] = [r.rect() for _ in range(n)]
    return font


def parse_definition(data, code, p, ln, ver, chars):
    if code in (2, 22, 32, 83):
        s = parse_shape(data, p, ln, code)
        chars[s['id']] = s
    elif code == 46:
        m = parse_morph(data, p, ln)
        chars[m['id']] = m
    elif code == 39:
        r = Reader(data, p, p + ln)
        cid = r.u16()
        nframes = r.u16()
        frames = parse_timeline(data, r.p, p + ln, ver, None)
        chars[cid] = {'kind': 'sprite', 'id': cid, 'nframes': nframes, 'frames': frames}
    elif code == 34:
        b = parse_button2(data, p, ln)
        chars[b['id']] = b
    elif code == 37:
        e = parse_edittext(data, p, ln)
        chars[e['id']] = e
    elif code == 48:
        f = parse_font2(data, p, ln)
        chars[f['id']] = f
    elif code == 14:
        r = Reader(data, p, p + ln)
        sid = r.u16()
        fl = r.u8()
        cnt = r.u32()
        chars[sid] = {'kind': 'sound', 'id': sid, 'format': fl >> 4, 'rate': (fl >> 2) & 3,
                      'bits16': bool(fl & 2), 'stereo': bool(fl & 1), 'samples': cnt,
                      'data': data[r.p:p + ln]}
    elif code in (20, 36):
        r = Reader(data, p, p + ln)
        cid = r.u16()
        chars[cid] = {'kind': 'bitmap', 'id': cid, 'tag': code, 'format': r.u8(),
                      'w': r.u16(), 'h': r.u16(), 'raw': data[r.p:p + ln]}
    elif code in (6, 21, 35):
        cid = struct.unpack_from('<H', data, p)[0]
        chars[cid] = {'kind': 'jpeg', 'id': cid, 'tag': code, 'raw': data[p + 2:p + ln]}
    elif code == 56:
        r = Reader(data, p, p + ln)
        for _ in range(r.u16()):
            cid = r.u16()
            chars.setdefault('_exports', {})[r.cstr()] = cid
    elif code == 9:
        chars['_bg'] = Reader(data, p).rgb()
    elif code == 45 or code == 18:
        chars['_stream'] = data[p:p + ln]


class SWF:
    def __init__(self, path):
        raw = open(path, 'rb').read()
        sig = raw[:3]
        self.version = raw[3]
        if sig == b'CWS':
            body = zlib.decompress(raw[8:])
        elif sig == b'FWS':
            body = raw[8:]
        else:
            raise ValueError('not a SWF')
        data = b'\0' * 8 + body
        r = Reader(data, 8)
        self.stage = r.rect()
        self.fps = r.u16() / 256.0
        self.nframes = r.u16()
        self.chars = {}
        self.frames = parse_timeline(data, r.p, len(data), self.version, self.chars)
        self.bg = self.chars.pop('_bg', (255, 255, 255, 255))
        self.exports = self.chars.pop('_exports', {})
        self.stream = self.chars.pop('_stream', None)

    @property
    def width(self):
        return (self.stage[1] - self.stage[0]) / 20

    @property
    def height(self):
        return (self.stage[3] - self.stage[2]) / 20


def main():
    s = SWF(sys.argv[1])
    from collections import Counter
    kinds = Counter(c['kind'] for c in s.chars.values())
    print(f'SWF {s.version}  {s.width:g}x{s.height:g}  {s.fps:g} fps  {s.nframes} frames  bg {s.bg}')
    print('characters:', dict(kinds))
    print('exports:', s.exports)
    labels = [(i + 1, f['label']) for i, f in enumerate(s.frames) if f['label']]
    print('root labels:', labels)


if __name__ == '__main__':
    main()
