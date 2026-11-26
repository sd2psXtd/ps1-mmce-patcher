#!/usr/bin/env python3
"""Convert monitor VRAM dumps (vram-<frame>.raw, 1024x512 16-bit) to PNG.

Usage: vram2png.py RUN_DIR [--half]  -> RUN_DIR/vram-<frame>.png
16-bit view only: 24-bit (MDEC video) areas look striped but recognisable."""
import pathlib
import struct
import sys
import zlib


def png(path, w, h, rows):
    def chunk(t, b):
        return struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b))
    path.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                     chunk(b'IDAT', zlib.compress(b''.join(rows), 6)) + chunk(b'IEND', b''))


def main():
    d = pathlib.Path(sys.argv[1])
    step = 2 if '--half' in sys.argv else 1
    for raw in sorted(d.glob('vram-*.raw')):
        data = raw.read_bytes()
        if len(data) < 1024 * 512 * 2:
            continue
        rows = []
        for y in range(0, 512, step):
            r = bytearray(b'\0')
            base = y * 2048
            for x in range(0, 1024, step):
                v = data[base + 2 * x] | data[base + 2 * x + 1] << 8
                r += bytes(((v & 31) << 3, ((v >> 5) & 31) << 3, ((v >> 10) & 31) << 3))
            rows.append(bytes(r))
        png(raw.with_suffix('.png'), 1024 // step, 512 // step, rows)
        if '--text' in sys.argv:   # launcher message screen, full resolution
            rows = []
            for y in range(256, 512):
                r = bytearray(b'\0')
                for x in range(0, 320):
                    v = data[y * 2048 + 2 * x] | data[y * 2048 + 2 * x + 1] << 8
                    r += bytes(((v & 31) << 3, ((v >> 5) & 31) << 3, ((v >> 10) & 31) << 3))
                rows.append(bytes(r))
            png(raw.with_name(raw.stem + '-text.png'), 320, 256, rows)
        raw.unlink()
        print(raw.with_suffix('.png'))


if __name__ == '__main__':
    main()
