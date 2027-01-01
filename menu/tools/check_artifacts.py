#!/usr/bin/env python3
"""Check PS-X headers, RAM reservations, embedded loader and MIPS-I code."""
import pathlib
import struct
import sys


def elf(path):
    data = path.read_bytes()
    assert data[:7] == b'\x7fELF\x01\x01\x01', f'{path}: expected ELF32 little endian'
    header = struct.unpack_from('<16sHHIIIIIHHHHHH', data)
    assert header[2] == 8 and header[7] & 0xf0000000 == 0, f'{path}: expected MIPS-I'
    sections = [struct.unpack_from('<10I', data, header[6] + i * header[11])
                for i in range(header[12])]
    names = sections[header[13]]
    strings = data[names[4]:names[4] + names[5]]
    symbols = {}
    for section in sections:
        if section[1] != 2:
            continue
        linked = sections[section[6]]
        symnames = data[linked[4]:linked[4] + linked[5]]
        for offset in range(section[4], section[4] + section[5], section[9]):
            name, value, _, _, _, _ = struct.unpack_from('<IIIBBH', data, offset)
            symbols[symnames[name:].split(b'\0', 1)[0].decode()] = value
    for section in sections:
        name = strings[section[0]:].split(b'\0', 1)[0]
        if section[2] & 4:
            assert section[5] % 4 == 0
            for offset in range(section[4], section[4] + section[5], 4):
                word, = struct.unpack_from('<I', data, offset)
                opcode, function, rt = word >> 26, word & 63, word >> 16 & 31
                allowed = opcode in {2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
                                     16, 18, 32, 33, 34, 35, 36, 37, 38, 40, 41, 42, 43, 46, 50, 58}
                if opcode == 0:
                    allowed = function in {0, 2, 3, 4, 6, 7, 8, 9, 12, 13, 16, 17, 18,
                                           19, 24, 25, 26, 27, 32, 33, 34, 35, 36, 37, 38, 39, 42, 43}
                elif opcode == 1:
                    allowed = rt in {0, 1, 16, 17}
                assert allowed, f'{path}: non-MIPS-I instruction {word:08x} at {name!r}+{offset-section[4]:x}'
    return header[4], symbols


def executable(path, raw, entry, address, limit):
    data = path.read_bytes()
    binary = raw.read_bytes()
    assert data[:8] == b'PS-X EXE' and len(data) % 2048 == 0
    pc, _, load, size = struct.unpack_from('<4I', data, 0x10)
    assert pc == entry and load == address and size % 2048 == 0
    assert len(data) == size + 2048 and load + len(binary) <= limit
    assert data[2048:2048 + len(binary)] == binary
    assert not any(data[2048 + len(binary):]), 'nonzero EXE padding'
    return len(data)


def main():
    build = pathlib.Path(sys.argv[1])
    entry, symbols = elf(build / 'mmce-launcher.elf')
    assert entry == 0x80010000
    assert symbols['__bss_end'] < 0x801bb000, 'overlaps the RAM of the patcher that is started from it'
    loader = build / 'exe-loader'
    loader_entry, _ = elf(loader / 'mmce-loader.elf')
    assert loader_entry == 0x801f1000
    raw = (build / 'mmce-launcher.bin').read_bytes()
    begin, end = symbols['app_loader_begin'], symbols['app_loader_end']
    assert raw[begin - entry:end - entry] == (loader / 'mmce-loader.bin').read_bytes()
    size = executable(build / 'mmce-launcher.exe', build / 'mmce-launcher.bin', entry, entry, 0x801bb000)
    data, a, b = (build / 'mmce-launcher.exe').read_bytes(), 0, 0
    for word in struct.unpack_from('<%dI' % (size // 4 - 512), data, 2048):
        a = (a + word) & 0xffffffff
        b = (b + a) & 0xffffffff
    assert data[0x7f0:0x800] == b'EXE-SUM1' + struct.pack('<2I', a, b), 'checksum for the boot card'
    executable(loader / 'mmce-loader.exe', loader / 'mmce-loader.bin', loader_entry, loader_entry, 0x801f8000)
    print(f'Artifacts passed: MIPS-I code, embedded EXE loader, RAM reservations, PS-X headers; launcher EXE {size} bytes, '
          f'RAM up to {symbols["__bss_end"]:#x}')


if __name__ == '__main__':
    main()
