"""verify_isa.py ELF : is the code of a linked ELF32 safe on the PS1's R3000A?
Every function (STT_FUNC with a size) is checked for
  - instructions MIPS I does not have (e.g. TEQ of Clang's divide checks);
  - load delays: the instruction after a load still sees the old register. "After" is
    where execution goes: for a load in a delay slot the branch target, the next word if the
    branch may fall through, the callee's first word. After a return (jr) or an indirect call it
    is unknown (the game's code for a hook), so a load there is always refused;
  - a multiplication or division in one of the two instructions after MFHI or MFLO spoils the value."""
import pathlib, struct, sys

LOADS = {0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26}   # lb lh lwl lw lbu lhu lwr


def unsupported(w):
    op = w >> 26; fn = w & 63
    return op in (0x1c, 0x1f, 0x30, 0x38) or 0x14 <= op <= 0x17 or \
        (op == 0 and fn in (0x0a, 0x0b, 0x0f, 0x30, 0x31, 0x32, 0x33, 0x34, 0x36))


def sources(w):
    """Registers an instruction reads."""
    op, rs, rt, fn = w >> 26, w >> 21 & 31, w >> 16 & 31, w & 63
    if op == 0:
        return {rt} if fn in (0, 2, 3) else set() if fn in (0x0c, 0x0d, 0x10, 0x12) else {rs} if fn in (8, 9, 0x11, 0x13) else {rs, rt}
    if op in (2, 3, 0x0f): return set()
    if op in (4, 5, 0x22, 0x26, 0x28, 0x29, 0x2a, 0x2b, 0x2e): return {rs, rt}
    if op in (0x10, 0x12): return {rt} if rs in (4, 6) else set()
    return {rs}


def after(words, a):
    """Where execution goes after the word at a; None: unknown."""
    p = words.get(a - 4, 0); op, fn = p >> 26, p & 63
    if op == 0 and fn in (8, 9): return None
    if op in (2, 3): return [(a & 0xf0000000) | (p & 0x3ffffff) << 2]
    if op in (1, 4, 5, 6, 7):
        target = a + ((p & 0xffff ^ 0x8000) - 0x8000) * 4
        return [target] if op == 4 and not p >> 16 & 0x3ff else [target, a + 4]
    return [a + 4]


def check(words, names):
    faults = []
    for a, w in words.items():
        if unsupported(w): faults.append((a, w, 'is not a MIPS I instruction'))
        if w >> 26 == 0 and w & 63 in (0x10, 0x12):
            for n in after(words, a) or []:
                for m in [n] + (after(words, n) or []):
                    use = words.get(m, 0)
                    if use >> 26 == 0 and (use & 63) in (0x11, 0x13, 0x18, 0x19, 0x1a, 0x1b): faults.append((a, w, 'HI/LO overwritten at %08x' % m))
        rt = w >> 16 & 31
        if w >> 26 not in LOADS or not rt: continue
        where = after(words, a)
        if where is None: faults.append((a, w, 'loads in the delay slot of a jump to an unknown place')); continue
        for n in where:
            use = words.get(n)
            if use is None: faults.append((a, w, 'loads before code that is not here: %08x' % n)); continue
            if {w >> 26, use >> 26} == {0x22, 0x26}: continue   # lwl/lwr merge without a delay
            if rt in sources(use): faults.append((a, w, 'loads $%d, used too early at %08x' % (rt, n)))
    return ['%s+%x: %08x %s' % (*names(a), w, why) for a, w, why in faults]


def functions(path):
    b = pathlib.Path(path).read_bytes(); assert b[:6] == b'\x7fELF\x01\x01'
    shoff = struct.unpack_from('<I', b, 32)[0]; shentsize, shnum = struct.unpack_from('<HH', b, 46)
    sections = [struct.unpack_from('<10I', b, shoff + i * shentsize) for i in range(shnum)]
    words, labels = {}, []
    for s in sections:
        if s[1] != 2: continue
        strings = sections[s[6]]
        for off in range(s[4], s[4] + s[5], s[9]):
            name, value, size, info, other, index = struct.unpack_from('<IIIBBH', b, off)
            if info & 15 != 2 or not size or index >= len(sections): continue
            start = sections[index][4] + value - sections[index][3]
            at = strings[4] + name
            labels.append((value, value + size, b[at:b.index(b'\0', at)].decode()))
            for i in range(0, size & ~3, 4): words[value + i] = struct.unpack_from('<I', b, start + i)[0]
    return words, lambda a: next(((n, a - lo) for lo, hi, n in labels if lo <= a < hi), ('?', a))


def self_test():
    assert unsupported(0x002001f4)
    name = lambda a: ('t', a)
    lw, use, nop = 0x8c820000, 0x00401821, 0          # lw $2,0($4); move $3,$2
    ok = lambda *w: not check({4 * i: x for i, x in enumerate(w)}, name)
    assert ok(lw, nop, use) and not ok(lw, use)
    assert not ok(0x10000002, lw, nop, use) and ok(0x10000002, lw, use, nop)            # b +2: its target counts, not the next word
    assert not ok(0x14600002, lw, use, nop) and not ok(0x14600002, lw, nop, use)        # bne: both do
    assert not ok(0x1012, nop, 0x00850018) and ok(0x1012, nop, nop, 0x00850018)          # mflo; mult
    assert not ok(0x0c000003, lw, nop, use) and not ok(0x03e00008, lw, nop, nop)        # jal, jr ra


if __name__ == '__main__':
    self_test()
    words, names = functions(sys.argv[1])
    faults = check(words, names)
    if faults: raise SystemExit('%s:\n  ' % sys.argv[1] + '\n  '.join(faults[:20]))
    print(f'{sys.argv[1]}: checked {len(words)} function instructions (MIPS I, load delays)')
