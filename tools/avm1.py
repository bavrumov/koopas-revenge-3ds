"""avm1.py: AVM1 (ActionScript 1/2 bytecode) disassembler.

decode(code) -> list of Op(offset, name, args, size). Branch targets are absolute
offsets within the same code blob. DefineFunction bodies are kept inline (the op
carries 'body_len'); the code generator turns them into separate functions.

usage: avm1.py <file.swf>    prints opcode and built-in usage over every script
"""
import struct
import sys
from collections import namedtuple

Op = namedtuple('Op', 'off name args size')

NAMES = {
    0x00: 'End', 0x04: 'NextFrame', 0x05: 'PrevFrame', 0x06: 'Play', 0x07: 'Stop',
    0x08: 'ToggleQuality', 0x09: 'StopSounds', 0x0A: 'Add', 0x0B: 'Subtract', 0x0C: 'Multiply',
    0x0D: 'Divide', 0x0E: 'Equals', 0x0F: 'Less', 0x10: 'And', 0x11: 'Or', 0x12: 'Not',
    0x13: 'StringEquals', 0x14: 'StringLength', 0x15: 'StringExtract', 0x17: 'Pop',
    0x18: 'ToInteger', 0x1C: 'GetVariable', 0x1D: 'SetVariable', 0x20: 'SetTarget2',
    0x21: 'StringAdd', 0x22: 'GetProperty', 0x23: 'SetProperty', 0x24: 'CloneSprite',
    0x25: 'RemoveSprite', 0x26: 'Trace', 0x27: 'StartDrag', 0x28: 'EndDrag', 0x29: 'StringLess',
    0x2A: 'Throw', 0x2B: 'CastOp', 0x2C: 'ImplementsOp', 0x30: 'RandomNumber',
    0x31: 'MBStringLength', 0x32: 'CharToAscii', 0x33: 'AsciiToChar', 0x34: 'GetTime',
    0x35: 'MBStringExtract', 0x36: 'MBCharToAscii', 0x37: 'MBAsciiToChar', 0x3A: 'Delete',
    0x3B: 'Delete2', 0x3C: 'DefineLocal', 0x3D: 'CallFunction', 0x3E: 'Return', 0x3F: 'Modulo',
    0x40: 'NewObject', 0x41: 'DefineLocal2', 0x42: 'InitArray', 0x43: 'InitObject',
    0x44: 'TypeOf', 0x45: 'TargetPath', 0x46: 'Enumerate', 0x47: 'Add2', 0x48: 'Less2',
    0x49: 'Equals2', 0x4A: 'ToNumber', 0x4B: 'ToString', 0x4C: 'PushDuplicate',
    0x4D: 'StackSwap', 0x4E: 'GetMember', 0x4F: 'SetMember', 0x50: 'Increment',
    0x51: 'Decrement', 0x52: 'CallMethod', 0x53: 'NewMethod', 0x54: 'InstanceOf',
    0x55: 'Enumerate2', 0x60: 'BitAnd', 0x61: 'BitOr', 0x62: 'BitXor', 0x63: 'BitLShift',
    0x64: 'BitRShift', 0x65: 'BitURShift', 0x66: 'StrictEquals', 0x67: 'Greater',
    0x68: 'StringGreater', 0x69: 'Extends',
    0x81: 'GotoFrame', 0x83: 'GetURL', 0x87: 'StoreRegister', 0x88: 'ConstantPool',
    0x8A: 'WaitForFrame', 0x8B: 'SetTarget', 0x8C: 'GoToLabel', 0x8D: 'WaitForFrame2',
    0x8E: 'DefineFunction2', 0x8F: 'Try', 0x94: 'With', 0x96: 'Push', 0x99: 'Jump',
    0x9A: 'GetURL2', 0x9B: 'DefineFunction', 0x9D: 'If', 0x9E: 'Call', 0x9F: 'GotoFrame2',
}

# GetProperty/SetProperty indices
PROPS = ['_x', '_y', '_xscale', '_yscale', '_currentframe', '_totalframes', '_alpha',
         '_visible', '_width', '_height', '_rotation', '_target', '_framesloaded', '_name',
         '_droptarget', '_url', '_highquality', '_focusrect', '_soundbuftime', '_quality',
         '_xmouse', '_ymouse']


class Undefined:
    def __repr__(self):
        return 'undefined'


class Null:
    def __repr__(self):
        return 'null'


UNDEF = Undefined()
NULL = Null()


class Reg(int):
    def __repr__(self):
        return 'r%d' % self


class CPool(int):
    pass


def decode(code, base=0):
    ops = []
    p = 0
    pool = []
    n = len(code)
    while p < n:
        op = code[p]
        off = p
        if op == 0:
            ops.append(Op(off + base, 'End', (), 1))
            p += 1
            continue
        if op < 0x80:
            ops.append(Op(off + base, NAMES.get(op, 'Op%02X' % op), (), 1))
            p += 1
            continue
        ln = struct.unpack_from('<H', code, p + 1)[0]
        a = p + 3
        e = a + ln
        name = NAMES.get(op, 'Op%02X' % op)
        args = ()
        if op == 0x96:  # Push
            vals = []
            q = a
            while q < e:
                t = code[q]
                q += 1
                if t == 0:
                    z = code.index(b'\0', q)
                    vals.append(code[q:z].decode('latin-1'))
                    q = z + 1
                elif t == 1:
                    vals.append(struct.unpack_from('<f', code, q)[0])
                    q += 4
                elif t == 2:
                    vals.append(NULL)
                elif t == 3:
                    vals.append(UNDEF)
                elif t == 4:
                    vals.append(Reg(code[q]))
                    q += 1
                elif t == 5:
                    vals.append(bool(code[q]))
                    q += 1
                elif t == 6:
                    hi, lo = code[q:q + 4], code[q + 4:q + 8]
                    vals.append(struct.unpack('<d', lo + hi)[0])
                    q += 8
                elif t == 7:
                    vals.append(struct.unpack_from('<i', code, q)[0])
                    q += 4
                elif t == 8:
                    vals.append(pool[code[q]] if code[q] < len(pool) else CPool(code[q]))
                    q += 1
                elif t == 9:
                    i = struct.unpack_from('<H', code, q)[0]
                    vals.append(pool[i] if i < len(pool) else CPool(i))
                    q += 2
                else:
                    raise ValueError('push type %d' % t)
            args = tuple(vals)
        elif op == 0x88:
            cnt = struct.unpack_from('<H', code, a)[0]
            q = a + 2
            pool = []
            for _ in range(cnt):
                z = code.index(b'\0', q)
                pool.append(code[q:z].decode('latin-1'))
                q = z + 1
            args = tuple(pool)
        elif op in (0x99, 0x9D):
            rel = struct.unpack_from('<h', code, a)[0]
            args = (e + rel + base,)
        elif op == 0x81:
            args = (struct.unpack_from('<H', code, a)[0],)
        elif op == 0x8C or op == 0x8B:
            args = (code[a:code.index(b'\0', a)].decode('latin-1'),)
        elif op == 0x83:
            z = code.index(b'\0', a)
            z2 = code.index(b'\0', z + 1)
            args = (code[a:z].decode('latin-1'), code[z + 1:z2].decode('latin-1'))
        elif op == 0x9F:
            fl = code[a]
            args = (bool(fl & 1), struct.unpack_from('<H', code, a + 1)[0] if fl & 2 else 0)
        elif op == 0x87:
            args = (code[a],)
        elif op == 0x9A:
            args = (code[a],)
        elif op == 0x8A:
            args = (struct.unpack_from('<H', code, a)[0], code[a + 2])
        elif op == 0x8D:
            args = (code[a],)
        elif op == 0x9B:
            z = code.index(b'\0', a)
            fname = code[a:z].decode('latin-1')
            q = z + 1
            cnt = struct.unpack_from('<H', code, q)[0]
            q += 2
            params = []
            for _ in range(cnt):
                z = code.index(b'\0', q)
                params.append(code[q:z].decode('latin-1'))
                q = z + 1
            body = struct.unpack_from('<H', code, q)[0]
            args = (fname, tuple(params), body)
        elif op == 0x94:
            args = (struct.unpack_from('<H', code, a)[0],)
        else:
            args = (code[a:e],)
        ops.append(Op(off + base, name, args, e - off))
        p = e
    return ops


def all_scripts(swf):
    """Yields (where, kind, code) for every AVM1 blob in the movie."""
    for i, f in enumerate(swf.frames):
        for k, a in enumerate(f['actions']):
            yield ('root', i + 1, k), 'frame', a
        for op in f['ops']:
            for ev in op.get('events', ()):
                yield ('root', i + 1, op['depth'], tuple(ev['events'])), 'clip', ev['code']
    for cid, c in sorted(swf.chars.items()):
        if c['kind'] == 'sprite':
            for i, f in enumerate(c['frames']):
                for k, a in enumerate(f['actions']):
                    yield (cid, i + 1, k), 'frame', a
                for op in f['ops']:
                    for ev in op.get('events', ()):
                        yield (cid, i + 1, op['depth'], tuple(ev['events'])), 'clip', ev['code']
        elif c['kind'] == 'button':
            for k, a in enumerate(c['actions']):
                yield (cid, 'button', a['cond']), 'button', a['code']


def main():
    sys.path.insert(0, __import__('os').path.dirname(__file__))
    from swf import SWF
    from collections import Counter
    s = SWF(sys.argv[1])
    ops = Counter()
    strings = Counter()
    events = Counter()
    nblobs = 0
    for where, kind, code in all_scripts(s):
        nblobs += 1
        if kind == 'clip':
            events.update(where[3])
        for op in decode(code):
            ops[op.name] += 1
            if op.name == 'Push':
                for v in op.args:
                    if isinstance(v, str):
                        strings[v] += 1
    print(nblobs, 'scripts')
    print('ops:', sorted(ops.items(), key=lambda kv: -kv[1]))
    print('events:', dict(events))
    print('strings:', sorted(strings.items(), key=lambda kv: -kv[1]))


if __name__ == '__main__':
    main()
