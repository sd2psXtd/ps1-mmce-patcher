#!/usr/bin/env python3
"""Makes a card folder to try the launcher and the app with: samples.py FOLDER.
The discs are made here (a few sectors with a SYSTEM.CNF and a program that does nothing), the covers are patterns."""
import math, pathlib, struct, sys
ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT.parent / 'ps1-mmce/tools')]
import mmce_disc

GAMES = [('Alpha Circuit (Europe)', 'SCES_900.01'), ('Beacon of Mirrors (USA)', 'SCUS_900.02'), ('Cloud Harvest (USA) (Rev 1)', 'SLUS_900.03'),
         ('Deep Lantern (USA) (Disc 1)', 'SLUS_900.04'), ('Deep Lantern (USA) (Disc 2)', 'SLUS_900.05'), ('Deep Lantern (USA) (Disc 3)', 'SLUS_900.06'),
         ('Ember Coast - The Long Journey Back to the Lighthouse (Europe) (En,Fr,De,Es,It)', 'SLES_900.07'), ('Faded Kingdom (Japan)', 'SLPS_900.08'),
         ('Glass Orchard (USA)', 'SLUS_900.09'), ('Höhenflug (Germany)', 'SLES_900.10'), ('Iron Meadow (USA)', 'SLUS_900.11'), ('Jade Runner (Europe)', 'SLES_900.12'),
         ('Kestrel Valley (USA)', 'SLUS_900.13'), ('Lunar Tennis (Japan)', 'SLPM_900.14'), ('Mosaic Racer (USA)', 'SLUS_900.15'), ('Night Ferry (Europe)', 'SLES_900.16')]


def exe():
    head = bytearray(2048)
    head[:8] = b'PS-X EXE'
    struct.pack_into('<IIII', head, 0x10, 0x80010000, 0, 0x80010000, 2048)
    struct.pack_into('<II', head, 0x30, 0x801ffff0, 0)
    return bytes(head) + struct.pack('<II', 0x1000ffff, 0) + bytes(2040)          # loops


def disc(folder, name, code):
    """GAME.cue + GAME.bin, MODE2/2352, form 1, without error correction codes (nothing here looks at them)."""
    cnf = ('BOOT = cdrom:\\%s;1\r\nTCB = 4\r\nEVENT = 10\r\nSTACK = 801FFFF0\r\n' % code).encode()
    program, sectors = exe(), {}
    entries = [(b'\0', 22, 2048, 2), (b'\1', 22, 2048, 2), (code.encode() + b';1', 24, len(program), 0), (b'SYSTEM.CNF;1', 23, len(cnf), 0)]
    def record(n, lba, size, flags):
        r = struct.pack('<BBI', 33 + len(n) + (1 - len(n) % 2), 0, lba) + struct.pack('>I', lba) + struct.pack('<I', size) + struct.pack('>I', size) + \
            bytes(7) + bytes((flags, 0, 0)) + struct.pack('<H', 1) + struct.pack('>H', 1) + bytes((len(n),)) + n
        return r + bytes(r[0] - len(r))
    pvd = bytearray(2048)
    pvd[:8] = b'\1CD001\1\0'; pvd[8:40] = b'PLAYSTATION'.ljust(32); pvd[40:72] = b'SAMPLE'.ljust(32)
    struct.pack_into('<I', pvd, 80, 200); struct.pack_into('>I', pvd, 84, 200)
    pvd[156:190] = record(b'\0', 22, 2048, 2)[:34]
    sectors[16] = bytes(pvd); sectors[17] = b'\xffCD001\1'; sectors[22] = b''.join(record(*e) for e in entries); sectors[23] = cnf
    for k in range(0, len(program), 2048): sectors[24 + k // 2048] = program[k:k + 2048]
    with open(folder / (name + '.bin'), 'wb') as f:
        for lba in range(200):
            m, s = divmod(lba + 150, 4500); s, fr = divmod(s, 75)
            bcd = lambda v: v // 10 * 16 + v % 10
            f.write(b'\0' + b'\xff' * 10 + b'\0' + bytes((bcd(m), bcd(s), bcd(fr), 2)) + bytes((0, 0, 8, 0)) * 2 + sectors.get(lba, b'').ljust(2048, b'\0') + bytes(280))
    (folder / (name + '.cue')).write_text('FILE "%s.bin" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n' % name, encoding='latin-1')
    return folder / (name + '.cue')


def cover(k, w=176, h=112):
    """A cover blob (docs/FILES.md) with rings and a slope of colours."""
    pal = b''.join(struct.pack('<H', max(1, r | g << 5 | b << 10)) for r, g, b in
                   ((int(15.5 + 15 * math.sin(i / 40 + k)), int(15.5 + 15 * math.sin(i / 55 + 2 * k)), int(15.5 + 15 * math.sin(i / 70 + 3 * k))) for i in range(256)))
    px = bytes(int(math.hypot((x - w / 2) * 0.625, y - h * (0.3 + k % 5 / 10)) * (2 + k % 3)) + y & 255 for y in range(h) for x in range(w))
    return b'MCV1' + struct.pack('<HH', w, h) + bytes(8) + pal + px


def background():
    """Hills in the evening."""
    w, h = 512, 240
    pal = [min(31, 3 + i // 9) | min(31, 1 + i // 14) << 5 | max(2, 14 - i // 16) << 10 for i in range(128)] + [(i // 24) | (1 + i // 14) << 5 | (3 + i // 12) << 10 for i in range(128)]
    px = bytearray()
    for y in range(h):
        for x in range(w):
            hill = next((k for k in (2, 1, 0) if y > 100 + 38 * k + (22 - 4 * k) * math.sin(x / (46 + 17 * k) + 2 * k)), None)
            px.append(min(127, y * 127 // 170) if hill is None else 128 + 110 - 40 * hill)
    data = struct.pack('<256H', *pal) + bytes(px); total = 0x811c9dc5
    for v in data: total = (total ^ v) * 0x01000193 & 0xffffffff
    return b'MCV1' + struct.pack('<HHI4x', w, h, total) + data


def memory_card(saves):
    """128 KiB; saves: (code, title, blocks, pictures, deleted)."""
    card = bytearray(131072); block = 1
    def seal(sector):
        at = sector * 128; x = 0
        for v in card[at:at + 127]: x ^= v
        card[at + 127] = x
    card[0:2] = card[63 * 128:63 * 128 + 2] = b'MC'
    for s in range(1, 36):
        if s < 16: card[s * 128] = 0xa0; card[s * 128 + 8:s * 128 + 10] = b'\xff\xff'
        else: card[s * 128:s * 128 + 4] = card[s * 128 + 8:s * 128 + 12] = b'\xff' * 4
    wide = lambda c: bytes((0x82, ord(c) - 48 + 0x4f)) if c.isdigit() else bytes((0x82, ord(c) - 65 + 0x60)) if c.isupper() else \
        bytes((0x82, ord(c) - 97 + 0x81)) if c.islower() else {' ': b'\x81\x40', '-': b'\x81\x7c', ':': b'\x81\x46', '/': b'\x81\x5e'}[c]
    for k, (code, title, blocks, pictures, deleted) in enumerate(saves):
        for i in range(blocks):
            at = (block + i) * 128
            card[at] = (0xa0 if deleted else 0x50) + (1 if i == 0 else 3 if i + 1 == blocks else 2)
            if i == 0: struct.pack_into('<I', card, at + 4, blocks * 8192); card[at + 10:at + 10 + len(code)] = code.encode()
            struct.pack_into('<H', card, at + 8, block + i if i + 1 < blocks else 0xffff)
            data = (block + i) * 8192
            for n in range(0, 8192, 128): card[data + n:data + n + 128] = bytes((k * 16 + i + n // 128 + z) & 255 for z in range(128))
        data = block * 8192
        card[data:data + 128] = (b'SC' + bytes((0x10 + pictures, blocks)) + b''.join(map(wide, title))).ljust(128, b'\0')
        card[data + 96:data + 128] = b''.join(struct.pack('<H', 0 if c == 0 else (min(31, c * (1 + k % 3)) | min(31, c * (2 + k // 3 % 3)) << 5 | min(31, 31 - c * (k % 2)) << 10)) for c in range(16))
        for p in range(pictures):
            px = [0 if math.hypot(x - 7.5, y - 7.5) > 7.6 else 1 + int(math.hypot(x - 7.5 + 3 * math.sin(p * 2 + k), y - 7.5) * 1.7) % 15 for y in range(16) for x in range(16)]
            card[data + 128 * (p + 1):data + 128 * (p + 2)] = bytes(px[i] | px[i + 1] << 4 for i in range(0, 256, 2))
        block += blocks
    for s in (*range(36), 63): seal(s)
    return bytes(card)


ONE = [('BASLUS-90003CLOUD01', 'Cloud Harvest - Farm 3', 1, 2, 0), ('BASLUS-90004LANTERN', 'DEEP LANTERN SAVE DATA 01', 3, 3, 0), ('BESLES-90007COAST', 'Ember Coast: Chapter 12', 2, 1, 0),
       ('BASLUS-90015RACE', 'Mosaic Racer Garage', 1, 1, 1), ('BISLPS-90008', 'Faded Kingdom', 1, 3, 0)]
TWO = [('BASLUS-90003CLOUD01', 'Cloud Harvest - Farm 1', 1, 2, 0), ('BASCUS-90002MIRROR', 'Beacon of Mirrors', 2, 3, 0)] + [('BESCES-90001T%02d' % n, 'Alpha Circuit Track %d' % n, 1, 1 + n % 3, 0) for n in range(9)]


def main():
    root = pathlib.Path(sys.argv[1]); work = root.parent / 'samples-work'; work.mkdir(parents=True, exist_ok=True)
    for k, (name, code) in enumerate(GAMES):
        folder = root / 'PS1-Games' / (name.split(' (Disc')[0] if k % 2 or 'Disc' in name else ''); folder.mkdir(parents=True, exist_ok=True)
        out = folder / (name + '.mmcd')
        mmce_disc.pack(disc(work, name, code), out)
        if k % 4 != 2:
            with open(out, 'r+b') as f: mmce_disc.put_blob(f, 'XCOV', cover(k))
    cards = root / 'MemoryCards/1'; cards.mkdir(parents=True, exist_ok=True); (cards / '1.mcd').write_bytes(memory_card(ONE)); (work / 'slot2.mcd').write_bytes(memory_card(TWO))
    scenes = root / 'MMCE-LAUNCHER/BACKGROUNDS'; scenes.mkdir(parents=True, exist_ok=True); (scenes / 'Evening.mcv').write_bytes(background())
    (scenes / 'Broken.mcv').write_bytes(background()[:-9] + b'broken it')         # its checksum is wrong: never shown
    (root / 'Homebrew').mkdir(exist_ok=True); (root / 'Homebrew/Hello.exe').write_bytes(exe())
    for n in ('PS1-Games/.hidden', 'Music', 'Photos'): (root / n).mkdir(exist_ok=True)
    (root / 'Music/notes.txt').write_text('nothing to start here\n')


if __name__ == '__main__':
    main()
