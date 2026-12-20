# Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
# SPDX-License-Identifier: GPL-3.0-or-later
"""Export only the three viewer frames from the isolated documentation test."""
import hashlib
import json
from pathlib import Path
import struct
import zlib

ROOT = Path(__file__).resolve().parents[1]
WIDTH, HEIGHT = 1280, 720
CAPTIONS = {
    'terminal': 'Foot showing the private Wayland and X11 displays and viewer shortcuts.',
    'menu': 'The window menu open over the title bar of the remote terminal.',
    'x11': 'The X11 application xeyes running alongside the Wayland terminal.',
}


def chunk(kind, data):
    return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))


def png(frame):
    header = f'P6\n{WIDTH} {HEIGHT}\n255\n'.encode()
    stride = WIDTH * 3
    if not frame.startswith(header) or len(frame) != len(header) + HEIGHT * stride:
        raise ValueError('expected a complete 1280x720 RGB viewer frame')
    rows = b''.join(b'\0' + frame[i:i+stride] for i in range(len(header), len(frame), stride))
    fields = struct.pack('>2I5B', WIDTH, HEIGHT, 8, 2, 0, 0, 0)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', fields) +
            chunk(b'IDAT', zlib.compress(rows, 9)) + chunk(b'IEND', b''))


def export(source, output, version):
    output.mkdir(parents=True, exist_ok=True)
    images = []
    for name, alt in CAPTIONS.items():
        data = png((source / (name + '.ppm')).read_bytes())
        filename = 'plan-b-remote-' + name + '.png'
        (output / filename).write_bytes(data)
        images.append(dict(file=filename, alt=alt, width=WIDTH, height=HEIGHT,
                           sha256=hashlib.sha256(data).hexdigest()))
    if len({item['sha256'] for item in images}) != len(images):
        raise ValueError('duplicate viewer frames')
    (output / 'screenshots.json').write_text(
        json.dumps(dict(version=version, images=images), indent=2) + '\n')


if __name__ == '__main__':
    build = Path((ROOT / 'build/last-deps.txt').read_text().strip())
    export(build / 'reconnect-evidence/bundled_foot', ROOT / 'build/release',
           (ROOT / 'VERSION').read_text().strip())
