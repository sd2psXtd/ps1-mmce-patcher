#!/usr/bin/env python3
"""Build the relocatable MMCE resident payload for the generic launcher.

The libcd replacement (libcd/: hooks.c, sdk_services.c, disc_services.c,
packet_worker.c) runs over this project's MMCE transport (mmce_pipe.c), with
the MMCE definitions of the ps1-mmce library.
The payload is linked twice at different bases with --emit-relocs; the
extracted relocation table must transform image A into image B exactly.

Outputs (in --out): payload.bin (linked at LINK_A), payload.json, and
payload_blob.h for the launcher: bytes, relocations, entry offsets per libcd
name, and configuration symbol offsets.
"""
import argparse
import array
import hashlib
import json
import os
import pathlib
import re
import struct
import subprocess
import sys
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'tools'))
from toolchain import llvm_bin, lld  # noqa: E402
import peephole  # noqa: E402
LLVM = llvm_bin()
LLD = lld()

PV2 = pathlib.Path(__file__).resolve().parents[1]
ROOT = PV2.parent
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
HERE = pathlib.Path(__file__).resolve().parent
LIBCD = HERE / 'libcd'                       # libcd replacement (from the Crash 2 PoC)
COMMON = HERE.parent / 'common'
SDK = ROOT / 'ps1-mmce' / 'src'              # MMCE client library headers
LINK_A, LINK_B = 0x80100000, 0x80134564   # B - A deliberately not 64 KiB aligned

# The libcd names each variant serves come from PV2_STUB declarations in the
# C sources (pv2_stub.h), collected by stub_declarations() from the same
# preprocessed code that is compiled: 'full' = PoC base + control modules,
# PoC disc module and the v2 state/callback wrappers (v2_sdk.c); 'stream'
# adds the PoC streaming (forked as v2_stream.c) and the VBlank worker.
# Smallest first: the launcher uses the first variant implementing every
# name the game calls. (name, v2_sdk state wrappers, PoC disc module)
# 'core' (PoC base) and 'state' (+ v2_sdk) are no longer shipped: with the
# stream variant all blobs no longer fit the launcher image, and a game that
# needed only them pays <= 1.5 KiB more resident on 'full' (chunks are placed
# per need). They stay buildable for comparison.
VARIANTS = [('full', True, True, False), ('stream', True, True, True)]
CONFIG = ['mmce_config', 'pv2_session', 'mmce_read_impl', 'pv2_base_impl', 'pv2_file_step', 'pv2_sector_step',
          'pv2_burst_base', 'pv2_burst_step', 'pv2_burst_last', 'pv2_redirect_step', 'pv2_redirect', 'pv2_load_exec', 'pv2_load', 'pv2_exec',
          'cd_idle_poll_thunk', 'pv2_reset_callback', 'pv2_back', 'pv2_notes', 'pv2_sync_callback', 'pv2_card_state']
DISC_CONFIG = ['cd_disc_config', 'pv2_subq_find']
STREAM_CONFIG = ['cd_stream_config', 'pv2_irq', 'mmce_game_gp', 'cd_overlay_check', 'cd_stream_audio', 'cd_stream_mdec', 'cd_stream_pace',
                 'cd_stream_sound', 'cd_stream_music', 'cd_stream_skip', 'pv2_tick_call', 'pv2_change_tick', 'cd_read_whole'] + (
                 THREADS := ['pv2_thread_tick', 'pv2_invoke_call', 'pv2_threads'])
DEFINES = os.environ.get('PV2_PAYLOAD_DEFINES', '').split()
if {'-DPV2_DEBUG', '-DPV2_DBG_PAD'} & set(DEFINES) and '-DPV2_STATS' not in DEFINES:
    DEFINES.append('-DPV2_STATS')   # statistics blocks (mmce_pipe.c, v2_disc.c)
# Stream variant: the CdRead machinery the VBlank tick reaches through
# pv2_read_hooks (registered by cd_read / cd_read_sync, mmce_pipe.c).
READ_HOOKS = ['pv2_read_hooks', 'cd_worker_pump', 'cd_dispatch_completion', 'pv2_read_end_check']
# PoC entry points wrapped by v2_sdk.c (renamed only in PoC translation units).
RENAMES = ['cd_init', 'cd_control', 'cd_control_f', 'cd_control_b']
# Wrapped by mmce_pipe.c in every variant (VSync idle pumping).
IDLE_RENAMES = ['cd_read_sync', 'cd_read']
R_TYPES = {'R_MIPS_32': 1, 'R_MIPS_26': 2, 'R_MIPS_HI16': 3, 'R_MIPS_LO16': 4}


def run(*args, **kw):
    return subprocess.run([str(a) for a in args], check=True, **kw)


STUB_MARK = re.compile(r'@pv2_stub\s+(\w+)\s+"(\w+)"\s+(\d+)\s*@')


def stub_declarations(compiled):
    """libcd name -> symbol from the PV2_STUB declarations (pv2_stub.h) of the
    given translation units, preprocessed exactly as compiled. A name served
    by two symbols takes the higher priority; a tie stops the build."""
    best = {}
    for source, flags in compiled:
        text = subprocess.run([str(LLVM / 'clang'), *[f for f in flags if f != '-flto'], '-DPV2_STUB_SCAN',
                               '-E', '-P', str(source)], check=True, capture_output=True, text=True).stdout
        for name, symbol, prio in STUB_MARK.findall(text):
            prio = int(prio)
            have = best.get(name)
            if have and have[0] == symbol:
                best[name] = (symbol, max(prio, have[1]), have[2])
            elif have and have[1] == prio:
                raise SystemExit('stub %s: %s (%s) and %s (%s) at the same priority' % (
                    name, have[0], have[2], symbol, source.name))
            elif not have or prio > have[1]:
                best[name] = (symbol, prio, source.name)
    names = set(re.findall(r'PV2_LIBCD_(\w+) = \d+', (HERE.parent / 'families/libcd_names.h').read_text()))
    unknown = sorted(set(best) - names)
    if unknown:
        raise SystemExit('PV2_STUB names that are not libcd names: %s' % ', '.join(unknown))
    return {n: best[n][0] for n in sorted(best)}


# Every hundred bytes cost a few games with little free RAM a hook. Together 9% smaller: the first two fill more
# branch delay slots, the next three more load delay slots; the others keep the code generator from
# copying code to save a jump or a register in a loop.
LLC_SMALL = ['-disable-mips-df-succbb-search=false', '-disable-mips-df-forward-search=false',
             '-enable-post-misched=true', '-misched-postra=true', '-misched-postra-direction=bottomup',
             '-disable-machine-licm', '-disable-machine-sink', '-disable-phi-elim-edge-splitting',
             '-disable-block-placement', '-enable-tail-merge=true', '-tail-merge-size=2',
             '-tail-merge-threshold=1000', '-mips-tail-calls']


def compile_lto(out, poll_bytes, state, disc, stream=False):
    flags = ['--target=mipsel-none-elf', '-march=mips1', '-mno-check-zero-division', '-mabi=32',
             '-msoft-float', '-mno-abicalls', '-fno-pic', '-fno-pie', '-G0', '-Oz', '-ffreestanding',
             '-fno-builtin', '-ffunction-sections', '-fdata-sections', '-fno-stack-protector',
             '-Wall', '-Wextra', '-Werror', '-flto', '-DMMCE_EXTRA_SDK',
             *DEFINES,
             '-DMMCE_READ_POLL_BYTES=%d' % poll_bytes, '-I' + str(SDK), '-I' + str(HERE), '-I' + str(LIBCD)]
    # Transport: mmce_pipe.c (pipeline-with-ACK only).
    sources = [LIBCD / 'hooks.c', COMMON / 'memory.c', LIBCD / 'sdk_services.c']
    renames = ['-D%s=poc_%s' % (n, n) for n in IDLE_RENAMES]
    if disc:
        flags.append('-DMMCE_DISC_SERVICES')
        sources.append(LIBCD / 'disc_services.c')
    if state:
        renames += ['-D%s=poc_%s' % (n, n) for n in RENAMES + (['cd_search_file'] if disc else [])]
    config = CONFIG + (DISC_CONFIG if disc else []) + (STREAM_CONFIG if stream else [])
    if stream:
        flags += ['-DMMCE_STREAM', '-DMMCE_PACKET_WORKER', '-DMMCE_BIOS_IRQ_WORKER']
        sources.append(LIBCD / 'packet_worker.c')
        renames.append('-Dmmce_baud=pv2_worker_baud')   # mmce_pipe.c alias of pv2_session.baud
    compiled = []   # (source, flags) of every C translation unit, for the stub scan
    objs = []
    for name in sources:
        obj = out / (name.stem + '.o')
        # packet_worker.c's install/attach are wrapped by mmce_pipe.c (which also
        # claims the libetc VSyncCallbacks slot): renamed where defined only.
        own = ['-Dcd_worker_install=poc_cd_worker_install', '-Dcd_worker_attach=poc_cd_worker_attach'] \
            if name.name == 'packet_worker.c' else []
        run(LLVM / 'clang', *flags, *renames, *own, '-c', name, '-o', obj)
        objs.append(obj)
        compiled.append((name, flags + renames + own))
    v2 = [HERE / 'mmce_pipe.c'] + ([HERE / 'v2_disc.c'] if disc else []) + \
        ([HERE / 'v2_stream.c', HERE / 'v2_driver.c'] if stream else []) + ([HERE / 'v2_sdk.c'] if state else [])
    for name in v2:
        obj = out / (name.stem + '.o')
        run(LLVM / 'clang', *flags, '-c', name, '-o', obj)
        objs.append(obj)
        compiled.append((name, flags))
    hooks = stub_declarations(compiled)
    # idle_poll.S thunk (not LTO): it references cd_idle_poll.
    asm = [('idle', HERE / 'v2_idle.S'), ('back', HERE / 'v2_back.S'), ('burst', HERE / 'burst_rx.S')] + \
        ([('worker', LIBCD / 'packet_worker.S'), ('irq', pathlib.Path(__file__).parent / 'v2_irq.S')] if stream else [])
    # asm (not LTO) references: idle thunk -> cd_idle_poll; worker stubs -> mmce_game_gp
    public = sorted((set(hooks.values()) | set(config) | {'cd_state', 'cd_idle_poll', 'pv2_back_load', 'pv2_load_program', 'pv2_notes'} |
                     ({'mmce_game_gp', 'pv2_irq_tick', 'pv2_irq', 'pv2_thread_work', 'pv2_thread_before', 'pv2_thread_after', 'pv2_main_stack', 'pv2_main_s7'} | set(READ_HOOKS) if stream else set())) -
                    {'cd_idle_poll_thunk', 'pv2_back', 'pv2_load_exec', 'pv2_card_state', 'pv2_tick_call', *THREADS[:2]})
    run(LLVM / 'llvm-link', *objs, '-o', out / 'payload-linked.bc')
    run(LLVM / 'opt', '-passes=internalize,globaldce,default<O2>',
        '-internalize-public-api-list=' + ','.join(public), out / 'payload-linked.bc',
        '-o', out / 'payload-optimized.bc')
    run(LLVM / 'llc', '-mtriple=mipsel-none-elf', '-mcpu=mips1', '-float-abi=soft',
        '-mno-check-zero-division', '-mips-ssection-threshold=0', '-mgpopt=false',
        '-relocation-model=static', '-function-sections', '-data-sections', '-filetype=asm', '-O=2',
        *LLC_SMALL,
        out / 'payload-optimized.bc', '-o', out / 'payload-llc.s')
    (out / 'payload-lto.s').write_text(peephole.optimise(load_delays((out / 'payload-llc.s').read_text())))
    run(LLVM / 'llvm-mc', '-triple=mipsel-none-elf', '-mcpu=mips1', '-mattr=+soft-float', '-filetype=obj',
        out / 'payload-lto.s', '-o', out / 'payload-lto.o')
    asm_objs = []
    for tag, src in asm:
        o = out / (tag + '.o')
        run(LLVM / 'clang', *[f for f in flags if f != '-flto'], '-c', src, '-o', o)
        asm_objs.append(o)
    run(LLD, '-m', 'elf32ltsmip', '-r', out / 'payload-lto.o', *asm_objs, '-o', out / 'payload-all.o')
    return out / 'payload-all.o', public + ['cd_idle_poll_thunk', 'pv2_back', 'pv2_load_exec', 'pv2_card_state'] + ['pv2_tick_call', *THREADS[:2]] * stream, hooks, config


def load_delays(text):
    """llc moves a load from the start of a branch's target into the delay slot and forgets that the word after
    it still sees the old register: a nop goes there. tools/verify_isa.py checks the linked result."""
    lines = text.split('\n')
    code = [i for i, l in enumerate(lines) if re.match(r'\t[a-z]', l)]
    labels = {l[:-1].split(':')[0]: i for i, l in enumerate(lines) if re.match(r'[$\w.]+:', l)}
    after = lambda i: next((k for k in code if k > i), None)
    nops = set()
    for branch, slot in zip(code, code[1:]):
        load = re.match(r'\tl(?:w|h|hu|b|bu|wl|wr)\t(\$\w+),', lines[slot])
        jump = re.match(r'\t(b\w*|j)\t(?:.*, *)?([$\w.]+)\s*(?:#.*)?$', lines[branch])
        if not load or not jump or jump[2] not in labels: continue
        for at in {after(labels[jump[2]])} | ({after(slot)} if jump[1] not in ('b', 'j') else set()):
            if at and re.search(re.escape(load[1]) + r'\b', lines[at]): nops.add(at)
    return '\n'.join('\tnop\n' + l if i in nops else l for i, l in enumerate(lines))


def link(out, obj, public, base, tag):
    script = out / ('payload-%s.ld' % tag)
    script.write_text('''OUTPUT_ARCH(mips)
ENTRY(cd_init)
SECTIONS {
 . = 0x%08x;
 .payload : {
  __payload_start = .;
  *(.text*) *(.rodata*) *(.data*) *(.sdata*) *(.bss*) *(.sbss*) *(COMMON)
  . = ALIGN(4);
  __payload_end = .;
 }
 /DISCARD/ : { *(.MIPS.abiflags) *(.reginfo) *(.comment) *(.pdr) *(.mdebug*) *(.eh_frame*) *(.llvm_addrsig) }
}
''' % base)
    elf = out / ('payload-%s.elf' % tag)
    run(LLD, '-m', 'elf32ltsmip', '-T', script, '--gc-sections', '--emit-relocs',
        *('--undefined=' + p for p in public), obj, '-o', elf)
    raw = out / ('payload-%s.bin' % tag)
    run(LLVM / 'llvm-objcopy', '-O', 'binary', '--only-section=.payload', elf, raw)
    nm = subprocess.check_output([str(LLVM / 'llvm-nm'), '--defined-only', str(elf)], text=True)
    syms = {f[2]: int(f[0], 16) for f in (l.split() for l in nm.splitlines()) if len(f) == 3}
    rels = subprocess.check_output([str(LLVM / 'llvm-readelf'), '-r', '--wide', str(elf)], text=True)
    return elf, raw.read_bytes(), syms, rels


def parse_relocs(text):
    """Rows (offset, type name, symbol key) in section order."""
    rows = []
    for line in text.splitlines():
        m = re.match(r'^([0-9a-f]{8})\s+[0-9a-f]+\s+(R_MIPS_\w+)\s+([0-9a-f]{8})\s*(.*)$', line.strip())
        if m:
            rows.append((int(m[1], 16), m[2], (m[3], m[4].strip())))
    return rows


def build_table(image, base, rows):
    """Turn emitted relocations into (type, offset, target_rel, pair) entries."""
    word = lambda off: struct.unpack_from('<I', image, off)[0]
    entries, pending_hi = [], {}
    for off_abs, rtype, key in rows:
        off = off_abs - base
        if rtype == 'R_MIPS_PC16' or rtype == 'R_MIPS_NONE':
            continue
        if rtype not in R_TYPES:
            raise SystemExit('unsupported relocation %s at %#x' % (rtype, off_abs))
        if not 0 <= off <= len(image) - 4:
            raise SystemExit('relocation outside payload at %#x' % off_abs)
        w = word(off)
        if rtype == 'R_MIPS_32':
            entries.append([1, off, w - base, 0])
        elif rtype == 'R_MIPS_26':
            target = ((off_abs + 4) & 0xf0000000) | ((w & 0x03ffffff) << 2)
            entries.append([2, off, target - base, 0])
        elif rtype == 'R_MIPS_HI16':
            entries.append([3, off, None, 0])
            pending_hi.setdefault(key, []).append(len(entries) - 1)
        else:  # LO16: pair with every pending HI16 of the same symbol
            his = pending_hi.get(key)
            if not his:
                raise SystemExit('LO16 without preceding HI16 at %#x' % off_abs)
            lo = w & 0xffff
            hi_index = his[-1]
            hi = word(entries[hi_index][1]) & 0xffff
            target = ((hi << 16) + ((lo ^ 0x8000) - 0x8000)) & 0xffffffff
            for h in his:
                if entries[h][2] is None:
                    entries[h][2] = target - base
            pending_hi[key] = [hi_index]
            entries.append([4, off, target - base, hi_index])
    for e in entries:
        if e[2] is None:
            raise SystemExit('HI16 without LO16 at payload offset %#x' % e[1])
        if not 0 <= e[2] <= len(image):
            raise SystemExit('relocation target outside payload: %r' % e)
    return entries


def apply(image, entries, delta, base):
    """Reference implementation of the guest relocator (payload_reloc.c)."""
    out = bytearray(image)
    new_hi = {}
    for i, (kind, off, target, pair) in enumerate(entries):
        t = (base + target + delta) & 0xffffffff
        w = struct.unpack_from('<I', out, off)[0]
        if kind == 1:
            w = t
        elif kind == 2:
            pc = base + delta + off
            if (pc + 4) & 0xf0000000 != t & 0xf0000000:
                raise ValueError('J/JAL segment')
            w = (w & 0xfc000000) | ((t >> 2) & 0x03ffffff)
        elif kind == 3:
            new_hi[i] = ((t + 0x8000) >> 16) & 0xffff
            w = (w & 0xffff0000) | new_hi[i]
        else:
            lo = (t - (new_hi[pair] << 16)) & 0xffffffff
            if not (lo < 0x8000 or lo >= 0xffff8000):
                raise ValueError('LO16 out of range')
            w = (w & 0xffff0000) | (lo & 0xffff)
        struct.pack_into('<I', out, off, w)
    return bytes(out)


def build_variant(out, poll_bytes, name, state, disc, stream):
    import chunked
    out = out / name
    out.mkdir(parents=True, exist_ok=True)
    obj, public, hooks, config = compile_lto(out, poll_bytes, state, disc, stream)
    sections = chunked.input_sections(obj)
    elf_a = chunked.link(LLD, obj, public, sections, chunked.layout(sections, LINK_A, False), out / 'payload-a.elf')
    elf_b = chunked.link(LLD, obj, public, sections, chunked.layout(sections, LINK_B, True), out / 'payload-b.elf')
    run(sys.executable, HERE.parent / 'tools/verify_isa.py', out / 'payload-a.elf')
    idx_a, ch_a = chunked.chunk_map(elf_a, len(sections))
    idx_b, ch_b = chunked.chunk_map(elf_b, len(sections))
    if set(ch_a) != set(ch_b):
        raise SystemExit('layouts kept different chunks')
    entries = chunked.relocations(elf_a, idx_a, ch_a)
    moved = chunked.apply(ch_a, entries, {c: ch_b[c][0] for c in ch_b})
    bad = [c for c in ch_b if bytes(moved[c]) != ch_b[c][1]]
    if bad:
        raise SystemExit('per-chunk relocation does not reproduce scattered link: chunks %r' % bad[:8])
    # Compact chunk numbering in layout-A address order; blob = layout A.
    order = sorted(ch_a, key=lambda c: ch_a[c][0])
    num = {c: i for i, c in enumerate(order)}
    blob = bytearray()
    table = []
    for c in order:
        addr, data = ch_a[c]
        if addr - LINK_A != len(blob):
            blob += bytes(addr - LINK_A - len(blob))
        table.append((len(blob), len(data), sections[c]['align'], int(not sections[c]['name'].startswith(('.text', '.rodata')))))
        blob += data
    entries = [[k, num[c], off, num[tc], toff, pair] for k, c, off, tc, toff, pair in entries]
    refs = chunked.symbol_refs(elf_a, idx_a, ch_a, set(hooks.values()) | set(config))
    if set(config) - set(refs): raise SystemExit('payload %s: the launcher needs %s' % (name, sorted(set(config) - set(refs))))
    refs = {n: (num[c], o) for n, (c, o) in refs.items()}
    debug = chunked.symbol_refs(elf_a, idx_a, ch_a, {'cd_state'} | ({'pv2_idle_stats'} if '-DPV2_STATS' in DEFINES else set()))
    debug = {n: (num[c], o) for n, (c, o) in debug.items()}
    size = sum(t[1] for t in table)
    meta = dict(variant=name, link_base=LINK_A, size=size, blob=len(blob), relocations=len(entries),
                sha256=hashlib.sha256(bytes(blob)).hexdigest(), hooks=hooks,
                chunks=[dict(size=t[1], align=t[2], name=sections[c]['name']) for t, c in zip(table, order)],
                edges=sorted({(e[1], e[3]) for e in entries if e[1] != e[3]}),
                refs=refs, debug=debug)
    (out / 'payload.bin').write_bytes(bytes(blob))
    (out / 'payload.json').write_text(json.dumps(meta, indent=1) + '\n')
    # Host test data: layout B addresses and expected chunk bytes (in table order).
    (out / 'scatter-b.json').write_text(json.dumps([ch_b[c][0] for c in order]) + '\n')
    (out / 'scatter-b.bin').write_bytes(b''.join(ch_b[c][1] for c in order))
    p = 'pv2_%s' % name
    h = ['#ifndef PV2_PAYLOAD_EXTERNAL',
         'static const uint8_t %s_bytes[%d] __attribute__((aligned(4))) = {' % (p, len(blob))]
    for i in range(0, len(blob), 16):
        h.append('    ' + ', '.join('0x%02x' % b for b in blob[i:i + 16]) + ',')
    h += ['};', '#endif']
    limit = int(re.search(r'PV2_MAX_CHUNKS = (\d+)', (pathlib.Path(__file__).resolve().parents[1] / 'payload_reloc.h').read_text()).group(1))
    if len(table) > limit:
        raise SystemExit('payload %s: %d chunks exceed PV2_MAX_CHUNKS %d' % (name, len(table), limit))
    h.append('static struct pv2_chunk %s_chunks[%d] = {' % (p, len(table)))
    first = [sum(1 for e in entries if e[1] < c) for c in range(len(table))]
    if any(a[1] > b[1] for a, b in zip(entries, entries[1:])) or len(entries) >= 1 << 13:
        raise SystemExit('relocations are not in chunk order')
    needs = meta['edges']   # in chunk order
    first_need = [sum(1 for e in needs if e[0] < c) for c in range(len(table))]
    if any(not (t[0] < 1 << 17 and t[1] < 1 << 15 and t[2] < 1 << 6) for t in table) or len(needs) >= 1 << 12:
        raise SystemExit('chunk does not fit the packed table')
    h.extend('    {0x%xu, %du, %du, %du, %du, %du},' % (o, n, f, g, al, d) for (o, n, al, d), f, g in zip(table, first, first_need))
    h.append('};')
    h.append('static const uint8_t %s_needs[%d] = {' % (p, len(needs)))
    h.extend('    ' + ', '.join('%d' % b for a, b in needs[i:i + 24]) + ',' for i in range(0, len(needs), 24))
    h.append('};')
    relocs = bytearray()   # struct pv2_reloc; in the payload file behind the variant's bytes
    h.append('#ifndef PV2_PAYLOAD_EXTERNAL')
    h.append('static const struct pv2_reloc %s_relocs[%d] = {' % (p, len(entries)))
    for k, c, off, tc, toff, pair in entries:
        hc, hoff = entries[pair][3:5] if k == 4 else (0, 0)
        if not (0 <= off < 0x2000 and not off & 3 and 1 <= k <= 4 and tc < 512 and hc < 512 and -0x8000 <= toff < 0x8000 and
                -0x8000 <= hoff < 0x8000 and (k != 4 or entries[pair][1] == c and entries[pair][0] == 3)):
            raise SystemExit('relocation does not fit the packed table: %r' % ((k, c, off, tc, toff, pair),))
        h.append('    {%du, %du, %du, %du, %d, %d},' % (off // 4, k - 1, tc, hc, toff, hoff))
        relocs += struct.pack('<Ihh', off // 4 | (k - 1) << 11 | tc << 13 | hc << 22, toff, hoff)
    h += ['};', '#endif']
    h.append('static const struct pv2_payload_hook %s_hooks[%d] = {' % (p, len(hooks)))
    h.extend('    {PV2_LIBCD_%s, {%d, %du}},' % ((n,) + tuple(refs[s])) for n, s in sorted(hooks.items()))
    h.append('};')
    none = '{0xffffu, 0u}'
    cfg = lambda n: '{%d, %du}' % refs[n] if n in refs else none
    config_fields = ['mmce_config', 'pv2_session', 'cd_disc_config', 'mmce_read_impl',
                                   'pv2_base_impl', 'pv2_file_step', 'pv2_sector_step', 'pv2_redirect_step',
                                   'pv2_redirect', 'pv2_load_exec', 'pv2_load', 'pv2_exec', 'cd_idle_poll_thunk',
                                   'cd_stream_config', 'pv2_irq', 'pv2_reset_callback', 'mmce_game_gp', 'pv2_subq_find',
                                   'pv2_burst_base', 'pv2_burst_step', 'pv2_burst_last', 'pv2_back', 'pv2_notes', 'cd_overlay_check',
                                   'cd_stream_audio', 'cd_stream_mdec', 'cd_stream_pace', 'cd_stream_sound', 'cd_stream_music', 'cd_stream_skip',
                                   'pv2_tick_call', 'pv2_change_tick', 'cd_read_whole', 'pv2_sync_callback', *THREADS, 'pv2_card_state']
    desc = '    {"%s", PV2_BYTES(%s_bytes), @FILE_OFFSET@u, %s_chunks, %d, PV2_BYTES(%s_relocs), @RELOC_OFFSET@u, %d, %s_needs, %d, %s_hooks, %d, %s},' % (
        name, p, p, len(table), p, len(entries), p, len(needs), p, len(hooks),
        ', '.join(cfg(n) for n in config_fields))
    print('payload %-4s %d bytes in %d chunks, %d relocations, verified against scattered link' % (
        name, size, len(table), len(entries)))
    return h, desc, meta, bytes(blob), bytes(relocs)


def build_starter(out):
    """Module starter blob (starter.c), position independent: linked at two
    addresses, its absolute jumps rewritten as branches, and both equal."""
    d = out / 'starter'; d.mkdir(parents=True, exist_ok=True)
    limit = int(re.search(r'#define PV2_STARTER_MAX (\d+)', (HERE / 'starter.h').read_text()).group(1))
    run(LLVM / 'clang', '--target=mipsel-none-elf', '-march=mips1', '-mabi=32', '-msoft-float', '-mno-abicalls',
        '-fno-pic', '-G0', '-Oz', '-ffreestanding', '-fno-builtin', '-ffunction-sections', '-fdata-sections',
        '-Wall', '-Wextra', '-Werror', '-I' + str(HERE), '-c', HERE / 'starter.c', '-o', d / 'starter.o')
    blobs = []
    for base in (LINK_A, LINK_B & ~15):   # (sections are aligned to 16)
        (d / 'starter.ld').write_text('''SECTIONS {
  . = 0x%08x;
  .text : { *(.text.start) *(.text*) }
  .data : { *(.data*) *(.sdata*) *(.bss*) *(.sbss*) *(.rodata*) }
  ASSERT(SIZEOF(.data) == 0, "the module starter has data of its own")
  /DISCARD/ : { *(.MIPS.abiflags) *(.reginfo) *(.comment) *(.pdr) *(.mdebug*) *(.eh_frame*) *(.llvm_addrsig) }
}
''' % base)
        run(LLD, '-m', 'elf32ltsmip', '-e', 'pv2_starter', '-T', d / 'starter.ld', d / 'starter.o', '-o', d / 'starter.elf')
        run(sys.executable, PV2 / 'tools/verify_isa.py', d / 'starter.elf')
        run(LLVM / 'llvm-objcopy', '-O', 'binary', d / 'starter.elf', d / 'starter.bin')
        words = array.array('I', (d / 'starter.bin').read_bytes())
        for i, w in enumerate(words):
            if w >> 26 in (2, 3):   # j, jal: b, bal
                off = (((w & 0x3ffffff) << 2 | (base & 0xf0000000)) - (base + 4 * i + 4)) >> 2
                if not (-i - 1 <= off < len(words) - i):
                    raise SystemExit('module starter: jump out of the blob')
                words[i] = (0x10000000 if w >> 26 == 2 else 0x04110000) | off & 0xffff
        blobs.append(words.tobytes())
    if blobs[0] != blobs[1]:
        raise SystemExit('module starter: not position independent')
    if len(blobs[0]) > limit:
        raise SystemExit('module starter: %d bytes, at most %d' % (len(blobs[0]), limit))
    print('module starter %d bytes' % len(blobs[0]))
    return blobs[0]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--out', default=str(pathlib.Path(__file__).parent / 'build'))
    ap.add_argument('--poll-bytes', type=int, default=1024)
    a = ap.parse_args()
    out = pathlib.Path(a.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    body, descs, metas = [], [], {}
    # PV2PAYLD.BIN: every variant's bytes, 4-aligned, and its relocations, in table order. The
    # launcher keeps only the chunk tables and reads the needed chunks
    # from this file on the SD card (verified by size + SHA-256 first).
    payload_file = bytearray()
    for name, state, disc, stream in VARIANTS:
        h, d, m, blob, relocs = build_variant(out, a.poll_bytes, name, state, disc, stream)
        payload_file += bytes(-len(payload_file) % 4)
        d = d.replace('@FILE_OFFSET@', '0x%x' % len(payload_file))
        m['file_offset'] = len(payload_file)
        payload_file += blob
        payload_file += bytes(-len(payload_file) % 4)
        d = d.replace('@RELOC_OFFSET@', '0x%x' % len(payload_file))
        payload_file += relocs
        body += h
        descs.append(d)
        metas[name] = m
    starter = build_starter(out)
    payload_file += bytes(-len(payload_file) % 4)
    starter_offset = len(payload_file)
    payload_file += starter
    (out / 'PV2PAYLD.BIN').write_bytes(bytes(payload_file))
    assert len(payload_file) % 4 == 0
    def file_sum(at, end):   # sum_words, launcher/patch.c
        a, b = 0x5056, end - at
        for (w,) in struct.iter_unpack('<I', bytes(payload_file[at:end])):
            a = ((a << 5 | a >> 27) + w) & 0xffffffff
            b = (b << 7 | b >> 25) & 0xffffffff ^ a
        return '{0x%08xu, 0x%08xu}' % (a, b)
    parts = [m['file_offset'] for m in metas.values()] + [starter_offset, len(payload_file)]
    head = ['/* Generated by payload/build.py. Do not edit. Variants are',
            ' * ordered smallest first; the launcher uses the first that implements',
            ' * every called name. A config ref with chunk 0xffff is absent. */',
            '#include <stdint.h>',
            '#ifdef PV2_PAYLOAD_EXTERNAL',
            '#define PV2_BYTES(x) 0',
            '#else',
            '#define PV2_BYTES(x) x',
            '#endif',
            '#define PV2_PAYLOAD_VARIANTS %d' % len(descs),
            '#define PV2_PAYLOAD_FILE_SIZE %du' % len(payload_file),
            '#define PV2_PAYLOAD_FILE_SUM ' + file_sum(0, len(payload_file)),
            '/* Its parts: the variants in their order, the module starter. */',
            '#define PV2_PAYLOAD_PARTS {%s}' % ', '.join('%du' % at for at in parts),
            '#define PV2_PAYLOAD_PART_SUMS {%s}' % ', '.join(file_sum(*ends) for ends in zip(parts, parts[1:])),
            '#define PV2_STARTER_FILE_OFFSET 0x%xu' % starter_offset, '#define PV2_STARTER_SIZE %du' % len(starter)]
    tail = ['static const struct pv2_payload pv2_payloads[PV2_PAYLOAD_VARIANTS] = {'] + descs + ['};']
    (out / 'payload_blob.h').write_text('\n'.join(head + body + tail) + '\n')
    (out / 'payload.json').write_text(json.dumps(dict(variants=metas, sources={
        str(p.relative_to(PV2)): hashlib.sha256(p.read_bytes()).hexdigest()
        for p in [LIBCD / 'hooks.c', LIBCD / 'sdk_services.c', LIBCD / 'disc_services.c',
                  pathlib.Path(__file__).parent / 'v2_sdk.c', pathlib.Path(__file__).parent / 'mmce_pipe.c', HERE / 'burst_rx.S',
                  pathlib.Path(__file__).parent / 'v2_disc.c',
                  COMMON / 'memory.c']}), indent=1) + '\n')


if __name__ == '__main__':
    main()
