"""make_qr.py: meta/qr_cia.png, a QR code that FBI's "Remote Install > Scan QR Code"
reads to download and install the latest release's .cia.

usage: tools/py tools/make_qr.py OWNER/REPO
"""
import os
import sys

import qrcode

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    repo = sys.argv[1]
    url = 'https://github.com/%s/releases/latest/download/koopas_revenge_3ds.cia' % repo
    img = qrcode.make(url, box_size=6, border=2)
    out = os.path.join(ROOT, 'meta', 'qr_cia.png')
    img.save(out)
    print(out, '->', url)


if __name__ == '__main__':
    main()
