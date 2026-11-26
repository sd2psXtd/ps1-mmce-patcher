"""Python mirror of idle_detect.c (structural Psy-Q libetc VSync wait match),
for the test harness. Returns (hook, function, counter) or None; raises
ValueError when several candidates exist (the launcher refuses those).
Like idle_detect.c it stores no instruction words, only hashes of them."""
import struct

FIXED_AT = (0x00, 0x0c, 0x10, 0x14, 0x18, 0x1c, 0x20, 0x24, 0x28, 0x2c, 0x30, 0x34, 0x38, 0x3c, 0x40, 0x44)
LOW16_MASKED = {0x0c, 0x10, 0x1c, 0x40}
FIXED_HASH, SETUP_HASHES, TAIL_HASH = 0xd5a1ec59, (0x45918ce1, 0xf05f5f24), 0x050e9405


def _fnv(words, h=0x811c9dc5):
    for w in words:
        for k in range(4):
            h = ((h ^ ((w >> (8 * k)) & 0xff)) * 0x01000193) & 0xffffffff
    return h


def _branch(pc, w):
    off = w & 0xffff
    return (pc + 4 + ((off - 0x10000 if off & 0x8000 else off) << 2)) & 0xffffffff


def find(text, base):
    size = len(text) & ~3
    get = lambda o: struct.unpack_from('<I', text, o)[0]
    found = []
    for off in range(0, size - 0x48 + 1, 4):
        if get(off) & 0xffff0000 != 0x27bd0000:          # addiu sp,sp,imm prologue
            continue
        if _fnv(get(off + a) & (0xffff0000 if a in LOW16_MASKED else 0xffffffff) for a in FIXED_AT) != FIXED_HASH:
            continue
        if _fnv((get(off + 4), get(off + 8))) not in SETUP_HASHES:
            continue
        start, lui, lw = base + off, get(off + 0x0c), get(off + 0x10)
        lo = lw & 0xffff
        counter = ((lui << 16) + (lo - 0x10000 if lo & 0x8000 else lo)) & 0xffffffff
        if not 0x80000000 <= counter < 0x80200000 or counter & 3:
            continue
        check, exit_ = _branch(start + 0x40, get(off + 0x40)), _branch(start + 0x1c, get(off + 0x1c))
        if check <= start + 0x44 or check + 24 > base + size or check > start + 0x100:
            continue
        c = check - base
        if (get(c), get(c + 4), get(c + 8)) != (lui, lw, 0) or \
                _branch(check + 16, get(c + 16)) != start + 0x28 or get(c + 20):
            continue
        if exit_ != check + 24 or exit_ + 4 > base + size:
            continue
        if _fnv((get(c + 12), get(c + 16) & 0xffff0000, get(exit_ - base))) != TAIL_HASH:
            continue
        found.append((start + 0x28, start, counter))
    if len(found) > 1:
        raise ValueError('several VSync wait candidates')
    return found[0] if found else None
