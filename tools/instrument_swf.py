"""instrument_swf.py: a copy of the movie that traces the game's state every frame.

usage: tools/py tools/instrument_swf.py IN.swf OUT.swf [--order] LABEL [LABEL...]

On each labelled root frame (PRACTICE, W1L1, ...) an empty clip is placed
whose onClipEvent(enterFrame) does

    _root.tk = _root.tk + 1;
    trace("T" + _root.tk + " y " + _root.player._y + " j " + _root.jump._currentframe
          + " lx " + _root.level._x);

With --order it also traces from inside the game, to show the order clips run
in: every frame of the jump clip (sprite 539) logs "J<frame> y <player._y>",
and every ground hitbox (the clips inside sprite 475) logs "G<depth> y ..." when
the koopa's feet touch it.

Run the copy in a reference player (Ruffle) and, recompiled, in this port: both
execute the same bytecode, so the two traces can be compared tick by tick. The
clip is placed last on its frame, so it is the newest clip there and runs first
each tick: each line is the state left by the previous tick.
"""
import struct
import sys
import zlib

TRACE_CHAR = 4000
TRACE_DEPTH = 2000      # under the runtime's 2048 goto-planning limit; the game uses up to 1341

# what is traced: (label, path); path is a chain of members from _root
FIELDS = [
    (' y ', ('player', '_y')),
    (' j ', ('jump', '_currentframe')),
    (' lx ', ('level', '_x')),
]


def push_str(s):
    b = b'\x00' + s.encode('latin-1') + b'\x00'
    return b'\x96' + struct.pack('<H', len(b)) + b


def push_int(n):
    b = b'\x07' + struct.pack('<i', n)
    return b'\x96' + struct.pack('<H', len(b)) + b


GETVAR, GETMEMBER, SETMEMBER, ADD2, TRACE, END = b'\x1c', b'\x4e', b'\x4f', b'\x47', b'\x26', b'\x00'


def get_path(path):
    out = push_str('_root') + GETVAR
    for p in path:
        out += push_str(p) + GETMEMBER
    return out


def tracer_bytecode():
    code = push_str('_root') + GETVAR + push_str('tk')
    code += get_path(('tk',)) + push_int(1) + ADD2 + SETMEMBER
    code += push_str('T') + get_path(('tk',)) + ADD2
    for label, path in FIELDS:
        code += push_str(label) + ADD2 + get_path(path) + ADD2
    code += TRACE + END
    return code


JUMP_SPRITE = 539
GROUND_SPRITE = 475
NOT, IF, CALLMETHOD, GETPROP = b'\x12', b'\x9d', b'\x52', b'\x22'


def push_this():
    return push_str('this') + GETVAR


def jump_frame_trace():
    code = push_str('J') + push_this() + push_str('_currentframe') + GETMEMBER + ADD2
    code += push_str(' y ') + ADD2 + get_path(('player', '_y')) + ADD2 + TRACE
    return code + END


def ground_trace_bytecode():
    # if (_root.player.feet.hitTest(this)) trace("G" + this._name + " y " + _root.player._y);
    body = push_str('G') + push_this() + push_str('_name') + GETMEMBER + ADD2
    body += push_str(' y ') + ADD2 + get_path(('player', '_y')) + ADD2 + TRACE
    cond = push_this() + push_int(1) + get_path(('player', 'feet')) + push_str('hitTest') + CALLMETHOD + NOT
    cond += IF + struct.pack('<H', 2) + struct.pack('<h', len(body))
    return cond + body + END


def _place2_actions_offset(body, ver):
    """Offset of the clip actions in a PlaceObject2 body (or None)."""
    sys.path.insert(0, __import__('os').path.dirname(__file__))
    from swf import Reader
    r = Reader(body, 0, len(body))
    fl = r.u8()
    if not fl & 0x80:
        return None
    r.u16()
    if fl & 2: r.u16()
    if fl & 4: r.matrix()
    if fl & 8: r.cxform(True)
    if fl & 16: r.u16()
    if fl & 32: r.cstr()
    if fl & 64: r.u16()
    return r.p


def add_enterframe(body, ver, actions):
    """A PlaceObject2 body with one more onClipEvent(enterFrame)."""
    off = _place2_actions_offset(body, ver)
    if off is None:
        return body
    ENTER_FRAME = 0x00000002
    allf = struct.unpack_from('<I', body, off + 2)[0] | ENTER_FRAME
    rec = struct.pack('<II', ENTER_FRAME, len(actions)) + actions
    return body[:off + 2] + struct.pack('<I', allf) + body[off + 6:-4] + rec + body[-4:]


def rewrite_sprite(body, ver):
    """A DefineSprite body with the --order traces added."""
    sid = struct.unpack_from('<H', body, 0)[0]
    out = bytearray(body[:4])
    pos = 4
    while pos < len(body):
        hdr = struct.unpack_from('<H', body, pos)[0]
        code, ln = hdr >> 6, hdr & 0x3f
        pos += 2
        if ln == 0x3f:
            ln = struct.unpack_from('<I', body, pos)[0]
            pos += 4
        tb = body[pos:pos + ln]
        pos += ln
        if sid == JUMP_SPRITE and code == 1:
            out += tag(12, jump_frame_trace())
        if sid == GROUND_SPRITE and code == 26:
            tb = add_enterframe(tb, ver, ground_trace_bytecode())
        out += tag(code, tb)
        if code == 0:
            break
    return bytes(out)


def tag(code, body):
    if len(body) < 0x3f and code not in (26,):
        return struct.pack('<H', (code << 6) | len(body)) + body
    return struct.pack('<HI', (code << 6) | 0x3f, len(body)) + body


def tracer_tags():
    sprite = struct.pack('<HH', TRACE_CHAR, 1) + tag(1, b'') + tag(0, b'')
    actions = tracer_bytecode()
    ENTER_FRAME = 0x00000002            # SWF 6 clip event flags, first byte: enterFrame
    clip = struct.pack('<HI', 0, ENTER_FRAME)
    clip += struct.pack('<II', ENTER_FRAME, len(actions)) + actions
    clip += struct.pack('<I', 0)
    place = bytes([0x80 | 0x02]) + struct.pack('<HH', TRACE_DEPTH, TRACE_CHAR) + clip
    return tag(39, sprite) + tag(26, place)


def main():
    args = sys.argv[1:]
    order = '--order' in args
    args = [a for a in args if a != '--order']
    src, dst, labels = args[0], args[1], set(args[2:])
    data = open(src, 'rb').read()
    sig, ver = data[:3], data[3]
    if sig == b'CWS':
        body = zlib.decompress(data[8:])
    elif sig == b'FWS':
        body = data[8:]
    else:
        raise SystemExit('unsupported SWF signature %r' % sig)
    nbits = body[0] >> 3
    rect_len = (5 + 4 * nbits + 7) // 8
    pos = rect_len + 4
    out = bytearray(body[:pos])
    frame = 1
    frame_tags = []
    done = set()
    while pos < len(body):
        hdr = struct.unpack_from('<H', body, pos)[0]
        code, ln = hdr >> 6, hdr & 0x3f
        start = pos
        pos += 2
        if ln == 0x3f:
            ln = struct.unpack_from('<I', body, pos)[0]
            pos += 4
        tbody = body[pos:pos + ln]
        pos += ln
        raw = body[start:pos]
        if order and code == 39:
            raw = tag(39, rewrite_sprite(tbody, ver))
        if code == 43:      # FrameLabel
            frame_tags.append(tbody.split(b'\x00')[0].decode('latin-1'))
        if code == 1:       # ShowFrame: the end of this root frame
            hit = [l for l in frame_tags if l in labels]
            if hit:
                out += tracer_tags()
                done.update(hit)
            frame_tags = []
            frame += 1
        out += raw
        if code == 0:
            break
    missing = labels - done
    if missing:
        raise SystemExit('labels not found: %s' % ', '.join(sorted(missing)))
    full = b'FWS' + bytes([ver]) + struct.pack('<I', 8 + len(out)) + bytes(out)
    open(dst, 'wb').write(full)
    print('%s: tracer on %s' % (dst, ', '.join(sorted(done))))


if __name__ == '__main__':
    main()
