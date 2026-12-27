#!/usr/bin/env python3
"""The fonts of the game menu, one bit a pixel: mkfont.py ASSETS > src/font_data.inc
unscii-8 (public domain) and Spleen 6x12 (BSD, assets/spleen-LICENSE.txt), as CODE:ROWS in hexadecimal, ISO 8859-1."""
import pathlib, sys
# 12 x 8, as wide as high on the screen. In the order of S_CROSS and so on (src/video.h).
SYMBOLS = '''
##........##
.##......##.
..###..###..
....####....
....####....
..###..###..
.##......##.
##........##

...######...
.###....###.
##........##
##........##
##........##
##........##
.###....###.
...######...

############
##........##
##........##
##........##
##........##
##........##
##........##
############

.....##.....
....####....
...##..##...
...##..##...
..##....##..
.##......##.
##........##
############

.....##.....
.....##.....
############
..########..
...######...
..###..###..
.##......##.
............

......##....
....####....
..######....
########....
..######....
....####....
......##....
............

....##......
....####....
....######..
....########
....######..
....####....
....##......
............
'''.strip().split('\n\n')


def table(path, height):
    rows = {}
    for line in path.read_text().split():
        code, bits = line.split(':')
        rows[int(code, 16)] = bytes.fromhex(bits)
    assert all(len(r) == height for r in rows.values()), path
    return [rows.get(c, bytes(height)) for c in range(32, 256)]


def main():
    assets = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else 'menu/assets')
    print('/* Made by tools/mkfont.py. */')
    for name, file, height in (('small', 'unscii-8.hex', 8), ('large', 'spleen-6x12.hex', 12)):
        print('static const uint8_t %s_font[224][%d] = {' % (name, height))
        for r in table(assets / file, height): print('{%s},' % ','.join(map(str, r)))
        print('};')
    print('static const uint16_t symbols[%d][8] = {' % len(SYMBOLS))
    for s in SYMBOLS: print('{%s},' % ','.join(str(int(r.replace('#', '1').replace('.', '0'), 2)) for r in s.split()))
    print('};')


if __name__ == '__main__':
    main()
