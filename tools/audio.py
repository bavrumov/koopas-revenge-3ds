"""audio.py: the movie's sounds, converted for the 3DS.

usage: tools/py tools/audio.py orig/sharekoopa1.swf

MP3 sounds (the music) become mono Ogg Vorbis, which the 3DS decodes while it
plays (stb_vorbis). Nellymoser sounds (the effects) are put in a minimal FLV
container, which is the only way ffmpeg reads them, and decoded to 16-bit PCM.
Writes romfs/sounds.pak and romfs/sounds.idx (one line per sound:
id offset length rate samples is_music). Needs ffmpeg and oggenc (vorbis-tools).
"""
import os
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from swf import SWF  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RATES = [5512, 11025, 22050, 44100]


def flv_nellymoser(data, rate_bits, stereo):
    out = bytearray(b'FLV\x01\x04\x00\x00\x00\x09')
    out += struct.pack('>I', 0)
    flags = (6 << 4) | (rate_bits << 2) | (1 << 1) | (1 if stereo else 0)
    rate = RATES[rate_bits]
    chunk = 256  # four 64-byte Nellymoser frames
    ts = 0.0
    for i in range(0, len(data), chunk):
        payload = bytes([flags]) + data[i:i + chunk]
        size = len(payload)
        hdr = bytes([8]) + struct.pack('>I', size)[1:] + struct.pack('>I', int(ts))[1:] + bytes([(int(ts) >> 24) & 255]) + b'\0\0\0'
        out += hdr + payload
        out += struct.pack('>I', size + 11)
        ts += (len(data[i:i + chunk]) // 64) * 256 * 1000.0 / rate
    return bytes(out)


def ffmpeg(args):
    subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y'] + args, check=True)


def main():
    swf = SWF(sys.argv[1])
    pak = bytearray()
    idx = []
    with tempfile.TemporaryDirectory() as tmp:
        for cid, c in sorted(swf.chars.items()):
            if c['kind'] != 'sound':
                continue
            rate = RATES[c['rate']]
            if c['format'] == 2:  # MP3: SeekSamples, then frames
                src = os.path.join(tmp, '%d.mp3' % cid)
                open(src, 'wb').write(c['data'][2:])
                wav = os.path.join(tmp, '%d.wav' % cid)
                dst = os.path.join(tmp, '%d.ogg' % cid)
                ffmpeg(['-i', src, '-ac', '1', '-ar', str(max(rate, 11025)), wav])
                subprocess.run(['oggenc', '--quiet', '-q', '2', '-o', dst, wav], check=True)
                blob = open(dst, 'rb').read()
                idx.append((cid, len(pak), len(blob), max(rate, 11025), c['samples'], 1))
            elif c['format'] == 6:
                src = os.path.join(tmp, '%d.flv' % cid)
                open(src, 'wb').write(flv_nellymoser(c['data'], c['rate'], c['stereo']))
                dst = os.path.join(tmp, '%d.raw' % cid)
                ffmpeg(['-i', src, '-ac', '1', '-ar', str(rate), '-f', 's16le', dst])
                blob = open(dst, 'rb').read()[:c['samples'] * 2]
                idx.append((cid, len(pak), len(blob), rate, len(blob) // 2, 0))
            elif c['format'] in (0, 3):  # raw PCM
                bits16 = c['bits16']
                d = c['data']
                if not bits16:
                    d = bytes(b for x in d for b in struct.pack('<h', (x - 128) << 8))
                blob = d
                idx.append((cid, len(pak), len(blob), rate, len(blob) // 2, 0))
            else:
                print('sound %d: format %d not handled' % (cid, c['format']), file=sys.stderr)
                continue
            pak.extend(blob)
            while len(pak) % 4:
                pak.append(0)
    os.makedirs(os.path.join(ROOT, 'romfs'), exist_ok=True)
    open(os.path.join(ROOT, 'romfs', 'sounds.pak'), 'wb').write(pak)
    with open(os.path.join(ROOT, 'romfs', 'sounds.idx'), 'w') as f:
        for e in idx:
            f.write('%d %d %d %d %d %d\n' % e)
    print('%d sounds, %.1f MB' % (len(idx), len(pak) / 1e6))


if __name__ == '__main__':
    main()
