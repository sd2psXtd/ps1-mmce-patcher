"""Chunked (scatterable) payload linking and relocation tables.

Every allocatable input section of the LTO object becomes one chunk. The
payload is linked twice by the real linker: layout A (contiguous, the blob
shipped to the PS1) and layout B (chunks reordered with gaps). The emitted
relocations of A, attributed to their *target chunk* via the relocation
symbol's section, must reproduce every chunk of B exactly when each chunk is
moved independently. That proves the table is valid for any scatter.
"""
import pathlib
import struct
import subprocess

SHT_PROGBITS, SHT_SYMTAB, SHT_NOBITS, SHT_REL = 1, 2, 8, 9
SHF_ALLOC = 2
R_32, R_26, R_HI16, R_LO16, R_PC16, R_NONE = 2, 4, 5, 6, 10, 0
KIND = {R_32: 1, R_26: 2, R_HI16: 3, R_LO16: 4}


class Elf:
    def __init__(self, data):
        self.data = data
        shoff, = struct.unpack_from('<I', data, 0x20)
        shentsize, shnum, shstrndx = struct.unpack_from('<HHH', data, 0x2e)
        raw = [struct.unpack_from('<10I', data, shoff + i * shentsize) for i in range(shnum)]
        strtab = raw[shstrndx]
        def name(off, table):
            end = data.index(b'\0', table[4] + off)
            return data[table[4] + off:end].decode()
        self.sections = []
        for r in raw:
            self.sections.append(dict(name=name(r[0], strtab), type=r[1], flags=r[2], addr=r[3],
                                      offset=r[4], size=r[5], link=r[6], info=r[7], align=r[8]))
        self.symbols = []
        for s in self.sections:
            if s['type'] == SHT_SYMTAB:
                st = self.sections[s['link']]
                for i in range(s['size'] // 16):
                    nm, value, size, info, other, shndx = struct.unpack_from('<IIIBBH', data, s['offset'] + 16 * i)
                    end = data.index(b'\0', st['offset'] + nm)
                    self.symbols.append(dict(name=data[st['offset'] + nm:end].decode(), value=value,
                                             size=size, type=info & 15, shndx=shndx))

    def contents(self, s):
        if s['type'] == SHT_NOBITS:
            return bytes(s['size'])
        return self.data[s['offset']:s['offset'] + s['size']]


def input_sections(obj):
    elf = Elf(pathlib.Path(obj).read_bytes())
    out, seen = [], set()
    for s in elf.sections:
        if not s['flags'] & SHF_ALLOC or not s['size'] or s['name'].startswith(('.MIPS', '.reginfo', '.pdr')):
            continue
        if s['name'] in seen:
            raise SystemExit('duplicate input section name ' + s['name'])
        seen.add(s['name'])
        out.append(dict(name=s['name'], size=s['size'], align=max(4, s['align'])))
    return out


def layout(sections, base, scatter):
    order = list(range(len(sections)))
    if scatter:
        order = order[::2][::-1] + order[1::2]     # deterministic shuffle
    addr, at = {}, base
    for k, i in enumerate(order):
        a = sections[i]['align']
        at = (at + a - 1) & ~(a - 1)
        addr[i] = at
        at += sections[i]['size'] + (0x10 + 0x40 * (k % 3) if scatter else 0)
    return addr


def link(lld, obj, public, sections, addr, path):
    lines = ['OUTPUT_ARCH(mips)', 'ENTRY(cd_init)', 'SECTIONS {']
    # Script order must follow addresses: lld assigns file offsets in script
    # order, and a backwards location counter corrupts the output file.
    for i in sorted(range(len(sections)), key=lambda k: addr[k]):
        lines.append(' .c%d 0x%08x : { *(%s) }' % (i, addr[i], sections[i]['name']))
    # lld always synthesises a MIPS .got; the payload never uses $gp, so park
    # it beyond every chunk (it is not part of the shipped payload).
    lines.append(' .got 0x%08x : { *(.got) }' % ((max(addr.values()) + 0x20000) & ~0xffff))
    lines.append(' /DISCARD/ : { *(.MIPS.abiflags) *(.reginfo) *(.comment) *(.pdr) *(.mdebug*) '
                 '*(.eh_frame*) *(.llvm_addrsig) }')
    lines.append('}')
    script = path.with_suffix('.ld')
    script.write_text('\n'.join(lines) + '\n')
    subprocess.run([str(lld), '-m', 'elf32ltsmip', '-T', str(script), '--gc-sections', '--emit-relocs',
                    *('--undefined=' + p for p in public), str(obj), '-o', str(path)],
                   check=True)
    return Elf(path.read_bytes())


def chunk_map(elf, count):
    """output section index -> chunk number, and chunk -> (addr, bytes)."""
    by_index, chunks = {}, {}
    for idx, s in enumerate(elf.sections):
        if s['name'].startswith('.c') and s['name'][2:].isdigit() and s['flags'] & SHF_ALLOC:
            c = int(s['name'][2:])
            by_index[idx] = c
            chunks[c] = (s['addr'], elf.contents(s))
    return by_index, chunks


def relocations(elf, by_index, chunks):
    """Entries [kind, chunk, field_off, target_chunk, target_off, pair].

    LO16 targets are computed from the relocation symbol's final address plus
    the small signed addend implied by the low half. The assembler puts every
    HI16 record right before one of a LO16 with the same target (REL: it holds
    the rest of the addend), so a HI16 takes the target of the next LO16 record
    of its symbol; each LO16 pairs with the nearest preceding HI16 of its own
    target. Inconsistent cases fail the build.
    """
    rows = []
    for s in elf.sections:
        if s['type'] != SHT_REL or s['info'] not in by_index:
            continue
        chunk = by_index[s['info']]
        for i in range(s['size'] // 8):
            r_offset, r_info = struct.unpack_from('<II', elf.data, s['offset'] + 8 * i)
            rows.append((chunk, r_offset, r_info & 0xff, r_info >> 8))
    entries, his, los = [], [], []
    for chunk, r_offset, rtype, sym in rows:
        if rtype == R_NONE:
            continue
        base, data = chunks[chunk]
        target_sec = elf.symbols[sym]['shndx']
        if rtype == R_PC16:
            if by_index.get(target_sec) != chunk:
                raise SystemExit('cross-chunk PC16 branch in chunk %d' % chunk)
            continue
        if rtype not in KIND:
            raise SystemExit('unsupported relocation type %d' % rtype)
        if target_sec not in by_index:
            raise SystemExit('relocation to non-chunk symbol %r' % elf.symbols[sym]['name'])
        tc = by_index[target_sec]
        off = r_offset - base
        w, = struct.unpack_from('<I', data, off)
        if rtype == R_32:
            entries.append([1, chunk, off, tc, w - chunks[tc][0], 0])
        elif rtype == R_26:
            t = ((r_offset + 4) & 0xf0000000) | ((w & 0x03ffffff) << 2)
            entries.append([2, chunk, off, tc, t - chunks[tc][0], 0])
        elif rtype == R_LO16:
            value = elf.symbols[sym]['value']
            delta = (((w & 0xffff) - (value & 0xffff)) ^ 0x8000) - 0x8000 & 0xffffffff
            delta = delta - 0x100000000 if delta & 0x80000000 else delta
            t = (value + delta) & 0xffffffff
            entries.append([4, chunk, off, tc, t - chunks[tc][0], None])
            los.append((len(entries) - 1, chunk, sym, r_offset, t))
        else:
            entries.append([3, chunk, off, tc, None, 0])
            his.append((len(entries) - 1, chunk, sym, r_offset, (w & 0xffff)))
    target = {}
    for h, chunk, sym, at, hi in his:
        t = next((t for l, c, sy, _, t in los if l > h and c == chunk and sy == sym), None)
        if t is None or ((t + 0x8000) >> 16) & 0xffff != hi:
            raise SystemExit('HI16 at %#x has no consistent LO16' % at)
        target[h] = t
        entries[h][4] = t - chunks[entries[h][3]][0]
    for l, chunk, sym, at, t in los:
        cands = [(hat, h) for h, c, sy, hat, hi in his if c == chunk and sy == sym and target[h] == t]
        if not cands:
            raise SystemExit('LO16 at %#x has no HI16 of its target' % at)
        before = [x for x in cands if x[0] < at]
        entries[l][5] = (max(before) if before else min(cands))[1]
    return entries


def apply(chunks_a, entries, addr):
    """Reference of payload_reloc.c: move every chunk to addr[c]."""
    out = {c: bytearray(b) for c, (_, b) in chunks_a.items()}
    # Pass 1: every HI16's new high half (a LO16 may pair with a later HI16).
    new_hi = {i: (((addr[tc] + toff) & 0xffffffff) + 0x8000 >> 16) & 0xffff
              for i, (kind, c, off, tc, toff, pair) in enumerate(entries) if kind == 3}
    for i, (kind, c, off, tc, toff, pair) in enumerate(entries):
        t = (addr[tc] + toff) & 0xffffffff
        w, = struct.unpack_from('<I', out[c], off)
        if kind == 1:
            w = t
        elif kind == 2:
            if (addr[c] + off + 4) & 0xf0000000 != t & 0xf0000000:
                raise ValueError('segment')
            w = (w & 0xfc000000) | ((t >> 2) & 0x03ffffff)
        elif kind == 3:
            w = (w & 0xffff0000) | new_hi[i]
        else:
            lo = (t - (new_hi[pair] << 16)) & 0xffffffff
            if not (lo < 0x8000 or lo >= 0xffff8000):
                raise ValueError('LO16 range')
            w = (w & 0xffff0000) | (lo & 0xffff)
        struct.pack_into('<I', out[c], off, w)
    return out


def symbol_refs(elf, by_index, chunks, names):
    refs = {}
    for s in elf.symbols:
        if s['name'] in names and s['shndx'] in by_index:
            c = by_index[s['shndx']]
            refs[s['name']] = (c, s['value'] - chunks[c][0])
    missing = set(names) - set(refs)
    if missing:
        raise SystemExit('symbols not in chunks: ' + ', '.join(sorted(missing)))
    return refs
