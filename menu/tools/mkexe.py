"""Wrap the launcher's MIPS-I image in a sector-aligned PS-X executable."""
from pathlib import Path
import struct
import sys
raw = Path(sys.argv[1]).read_bytes()
size = (len(raw) + 2047) & ~2047
assert size < 0x1ab000
header = bytearray(2048)
header[:8] = b'PS-X EXE'
struct.pack_into('<IIII', header, 0x10, 0x80010000, 0, 0x80010000, size)
struct.pack_into('<II', header, 0x30, 0x801fff00, 0)
# What the companion app tells the launcher and its version from (app/companion/launcher.py).
version = Path(sys.argv[3]).read_text().strip().encode('ascii')
header[0x4c:0x59] = b'MMCE LAUNCHER'
header[0x60:0x60 + len(version)] = version
# With this checksum the boot card needs to read the launcher only once (ps1-exe-loader, src/psx_exe.h).
body = raw + bytes(size - len(raw))
a = b = 0
for word in struct.unpack('<%dI' % (size // 4), body):
    a = (a + word) & 0xffffffff
    b = (b + a) & 0xffffffff
struct.pack_into('<8s2I', header, 0x7f0, b'EXE-SUM1', a, b)
Path(sys.argv[2]).write_bytes(header + body)
print(f'MMCE Launcher {version.decode()}: {len(raw)} bytes, {size + 2048} byte PS-X EXE')
