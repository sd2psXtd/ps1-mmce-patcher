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
import hashlib
import json
import os
import pathlib
import re
import struct
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
HERE = pathlib.Path(__file__).resolve().parent
LIBCD = HERE / 'libcd'                       # libcd replacement (from the Crash 2 PoC)
COMMON = HERE.parent / 'common'
SDK = ROOT / 'ps1-mmce' / 'src'              # MMCE client library headers
LLVM = pathlib.Path(os.environ.get('LLVM_BIN', '/opt/homebrew/opt/llvm/bin'))
LLD = os.environ.get('LLD', '~/.rustup/toolchains/stable-aarch64-apple-darwin/lib/rustlib/'
                            'aarch64-apple-darwin/bin/gcc-ld/ld.lld')
LINK_A, LINK_B = 0x80100000, 0x80134564   # B - A deliberately not 64 KiB aligned

# libcd public name -> implementation symbol. The 'core' variant is the PoC
# base + control modules unchanged; 'full' adds the PoC disc module and the
# v2 state/callback wrappers (v2_sdk.c). The launcher picks the smallest
# variant that implements every name the game actually calls.
CORE_HOOKS = ['CdInit', 'CdSetDebug', 'CdControl', 'CdControlF', 'CdControlB', 'CdSync', 'CdDataSync',
              'CdIntToPos', 'CdPosToInt', 'CdRead', 'CdReadSync', 'CdStatus']
HOOKS = {
    'CdInit': 'cd_init', 'CdSetDebug': 'cd_debug', 'CdControl': 'cd_control',
    'CdControlF': 'cd_control_f', 'CdControlB': 'cd_control_b', 'CdSync': 'cd_sync',
    'CdDataSync': 'cd_data_sync', 'CdIntToPos': 'cd_lba_to_pos', 'CdPosToInt': 'cd_pos_to_lba',
    'CdRead': 'cd_read', 'CdReadSync': 'cd_read_sync', 'CdStatus': 'cd_status',
    # PoC disc module (configured by the launcher from the CUE).
    'CdSearchFile': 'cd_search_file', 'CdGetToc': 'cd_get_toc', 'CdDiskReady': 'cd_disk_ready',
    'CdMix': 'cd_mix', 'CdReadFile': 'pv2_cd_read_file', 'CdGetDiskType': 'pv2_cd_get_disk_type',
    # patcher_v2/payload/v2_sdk.c
    'CdMode': 'pv2_cd_mode', 'CdLastCom': 'pv2_cd_last_com', 'CdLastPos': 'pv2_cd_last_pos',
    'CdFlush': 'pv2_cd_flush', 'CdReset': 'pv2_cd_reset', 'CdSyncCallback': 'pv2_cd_sync_callback',
    'CdReadyCallback': 'pv2_cd_ready_callback', 'CdDataCallback': 'pv2_cd_data_callback', 'CdComstr': 'pv2_cd_comstr', 'CdIntstr': 'pv2_cd_intstr', 'CdPlay': 'pv2_cd_play',
}
DISC_HOOKS = ['CdSearchFile', 'CdGetToc', 'CdDiskReady', 'CdMix', 'CdReadFile', 'CdGetDiskType']
# 'stream' variant: PoC streaming (forked as v2_stream.c) + PoC VBlank worker.
STREAM_HOOKS = {'CdReady': 'cd_ready', 'CdGetSector': 'cd_get_sector', 'CdGetSector2': 'cd_get_sector2',
                'CdReadCallback': 'cd_read_callback', 'CdReadyCallback': 'cd_ready_callback',
                'CdDataCallback': 'cd_data_callback', 'dma_execute': 'pv2_dma_execute'}
STATE_HOOKS = ([] if 'PV2_NO_SILENT_CDDA' in os.environ.get('PV2_PAYLOAD_DEFINES', '') else ['CdPlay']) + ['CdMode', 'CdLastCom', 'CdLastPos', 'CdFlush', 'CdReset', 'CdSyncCallback', 'CdReadyCallback',
               'CdDataCallback', 'CdComstr', 'CdIntstr']
# Smallest first: the launcher uses the first variant implementing every
# name the game calls. (name, v2_sdk state wrappers, PoC disc module)
# 'core' (PoC base) and 'state' (+ v2_sdk) are no longer shipped: with the
# stream variant all blobs no longer fit the launcher image, and a game that
# needed only them pays <= 1.5 KiB more resident on 'full' (chunks are placed
# per need). They stay buildable for comparison.
VARIANTS = [('full', True, True, False), ('stream', True, True, True)]
CONFIG = ['mmce_config', 'pv2_session', 'mmce_read_impl', 'pv2_base_impl', 'pv2_file_step', 'pv2_sector_step',
          'pv2_redirect_step', 'pv2_redirect', 'pv2_load_exec', 'pv2_bios_cd_init',
          'cd_idle_poll_thunk', 'pv2_reset_callback', 'cd_disc_config', 'cd_stream_config', 'pv2_irq']
RETURN_EXEC = ['pv2_exec_returning', 'pv2_exc_entry', 'pv2_exec_manifest'] if '-DPV2_TEST_RETURN_EXEC' in os.environ.get('PV2_PAYLOAD_DEFINES', '').split() else []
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


def compile_lto(out, poll_bytes, state, disc, stream=False):
    flags = ['--target=mipsel-none-elf', '-march=mips1', '-mno-check-zero-division', '-mabi=32',
             '-msoft-float', '-mno-abicalls', '-fno-pic', '-fno-pie', '-G0', '-Oz', '-ffreestanding',
             '-fno-builtin', '-ffunction-sections', '-fdata-sections', '-fno-stack-protector',
             '-Wall', '-Wextra', '-Werror', '-DMC_LINK_LOADER', '-flto', '-DMMCE_EXTRA_SDK',
             *os.environ.get('PV2_PAYLOAD_DEFINES', '').split(),
             '-DMMCE_READ_POLL_BYTES=%d' % poll_bytes, '-I' + str(SDK), '-I' + str(HERE), '-I' + str(LIBCD)]
    # Transport: mmce_pipe.c (pipeline-with-ACK only).
    sources = [LIBCD / 'hooks.c', COMMON / 'memory.c', LIBCD / 'sdk_services.c']
    renames = ['-D%s=poc_%s' % (n, n) for n in IDLE_RENAMES]
    names = list(CORE_HOOKS)
    if disc:
        flags.append('-DMMCE_DISC_SERVICES')
        sources.append(LIBCD / 'disc_services.c')
        names += DISC_HOOKS
    if state:
        renames += ['-D%s=poc_%s' % (n, n) for n in RENAMES + (['cd_search_file'] if disc else [])]
        names += STATE_HOOKS
    hooks = {n: HOOKS[n] for n in names}
    config = (CONFIG[:13] if disc else CONFIG[:12]) + ['pv2_image_info']
    if stream:
        flags += ['-DMMCE_STREAM', '-DMMCE_PACKET_WORKER', '-DMMCE_BIOS_IRQ_WORKER']
        sources.append(LIBCD / 'packet_worker.c')
        renames.append('-Dmmce_baud=pv2_worker_baud')   # mmce_pipe.c alias of pv2_session.baud

        hooks.update(STREAM_HOOKS)
        config = CONFIG + ['mmce_game_gp', 'pv2_image_info'] + RETURN_EXEC
    objs = []
    for name in sources:
        obj = out / (name.stem + '.o')
        # packet_worker.c's install/attach are wrapped by mmce_pipe.c (which also
        # claims the libetc VSyncCallbacks slot): renamed where defined only.
        own = ['-Dcd_worker_install=poc_cd_worker_install', '-Dcd_worker_attach=poc_cd_worker_attach'] \
            if name.name == 'packet_worker.c' else []
        run(LLVM / 'clang', *flags, *renames, *own, '-c', name, '-o', obj)
        objs.append(obj)
    obj = out / 'mmce_pipe.o'
    run(LLVM / 'clang', *flags, '-c', HERE / 'mmce_pipe.c',
        '-o', obj)
    objs.append(obj)
    if disc:
        obj = out / 'v2_disc.o'
        run(LLVM / 'clang', *flags, '-c', HERE / 'v2_disc.c', '-o', obj)
        objs.append(obj)
    if stream:
        obj = out / 'v2_stream.o'
        run(LLVM / 'clang', *flags, '-c', HERE / 'v2_stream.c', '-o', obj)
        objs.append(obj)
    if state:
        obj = out / 'v2_sdk.o'
        run(LLVM / 'clang', *flags, '-c', pathlib.Path(__file__).parent / 'v2_sdk.c', '-o', obj)
        objs.append(obj)
    # idle_poll.S thunk (not LTO): it references read_remaining and cd_idle_poll.
    asm = [('idle', pathlib.Path(__file__).parent / 'v2_idle.S')] + \
        ([('worker', LIBCD / 'packet_worker.S'), ('irq', pathlib.Path(__file__).parent / 'v2_irq.S')] if stream else [])
    # asm (not LTO) references: idle thunk -> cd_idle_poll; worker stubs -> mmce_game_gp
    public = sorted((set(hooks.values()) | set(config) | {'read_remaining', 'cd_idle_poll'} |
                     ({'mmce_game_gp', 'pv2_irq_tick', 'pv2_irq'} | set(READ_HOOKS) if stream else set())) -
                    {'cd_idle_poll_thunk'})
    run(LLVM / 'llvm-link', *objs, '-o', out / 'payload-linked.bc')
    run(LLVM / 'opt', '-passes=internalize,globaldce,default<O2>',
        '-internalize-public-api-list=' + ','.join(public), out / 'payload-linked.bc',
        '-o', out / 'payload-optimized.bc')
    run(LLVM / 'llc', '-mtriple=mipsel-none-elf', '-mcpu=mips1', '-float-abi=soft',
        '-mno-check-zero-division', '-mips-ssection-threshold=0', '-mgpopt=false',
        '-relocation-model=static', '-function-sections', '-data-sections', '-filetype=obj', '-O=2',
        out / 'payload-optimized.bc', '-o', out / 'payload-lto.o')
    asm_objs = []
    for tag, src in asm:
        o = out / (tag + '.o')
        run(LLVM / 'clang', *[f for f in flags if f != '-flto'], '-c', src, '-o', o)
        asm_objs.append(o)
    run(LLD, '-m', 'elf32ltsmip', '-r', out / 'payload-lto.o', *asm_objs, '-o', out / 'payload-all.o')
    return out / 'payload-all.o', public + ['cd_idle_poll_thunk'], hooks, config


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
        table.append((len(blob), len(data), sections[c]['align']))
        blob += data
    entries = [[k, num[c], off, num[tc], toff, pair] for k, c, off, tc, toff, pair in entries]
    refs = chunked.symbol_refs(elf_a, idx_a, ch_a, set(hooks.values()) | set(config))
    refs = {n: (num[c], o) for n, (c, o) in refs.items()}
    debug = chunked.symbol_refs(elf_a, idx_a, ch_a, {'current_lba', 'pv2_idle_stats'}) if True else {}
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
    h.append('static const struct pv2_chunk %s_chunks[%d] = {' % (p, len(table)))
    h.extend('    {0x%xu, %du, %du},' % t for t in table)
    h.append('};')
    h.append('static const struct pv2_reloc %s_relocs[%d] = {' % (p, len(entries)))
    for k, c, off, tc, toff, pair in entries:
        if not (0 <= off < 0x10000 and -0x8000 <= toff < 0x8000 and c < 256 and tc < 256 and pair < 0x2000
                and 1 <= k <= 4):
            raise SystemExit('relocation does not fit the packed table: %r' % ((k, c, off, tc, toff, pair),))
        h.append('    {%du, %d, %du, %du, 0x%04xu},' % (off, toff, c, tc, (k << 13) | pair))
    h.append('};')
    h.append('static const struct pv2_payload_hook %s_hooks[%d] = {' % (p, len(hooks)))
    h.extend('    {PV2_LIBCD_%s, {%d, %du}},' % ((n,) + tuple(refs[s])) for n, s in sorted(hooks.items()))
    h.append('};')
    none = '{0xffffu, 0u}'
    cfg = lambda n: '{%d, %du}' % refs[n] if n in refs else none
    config_fields = ['mmce_config', 'pv2_session', 'cd_disc_config', 'mmce_read_impl',
                                   'pv2_base_impl', 'pv2_file_step', 'pv2_sector_step', 'pv2_redirect_step',
                                   'pv2_redirect', 'pv2_load_exec', 'pv2_bios_cd_init', 'cd_idle_poll_thunk',
                                   'cd_stream_config', 'pv2_irq', 'pv2_reset_callback', 'mmce_game_gp', 'pv2_image_info']
    desc = '    {"%s", PV2_BYTES(%s_bytes), @FILE_OFFSET@u, %s_chunks, %d, %s_relocs, %d, %s_hooks, %d, %s},' % (
        name, p, p, len(table), p, len(entries), p, len(hooks),
        ', '.join(cfg(n) for n in config_fields + RETURN_EXEC))
    print('payload %-4s %d bytes in %d chunks, %d relocations, verified against scattered link' % (
        name, size, len(table), len(entries)))
    return h, desc, meta, bytes(blob)


def build_kinstall(out):
    """Kernel installer blob (kinstall.c), linked at PV2_KI_BASE; returns (bytes, params address)."""
    here = pathlib.Path(__file__).parent
    base = int(re.search(r'#define PV2_KI_BASE (0x[0-9a-f]+)u', (here / 'kinstall.h').read_text()).group(1), 16)
    cell = int(re.search(r'#define PV2_KI_CELL (0x[0-9a-f]+)u', (here / 'kinstall.h').read_text()).group(1), 16)
    d = out / 'kinstall'; d.mkdir(parents=True, exist_ok=True)
    run(LLVM / 'clang', '--target=mipsel-none-elf', '-march=mips1', '-mabi=32', '-msoft-float', '-mno-abicalls',
        '-fno-pic', '-G0', '-Oz', '-ffreestanding', '-fno-builtin', '-ffunction-sections', '-fdata-sections',
        '-Wall', '-Wextra', '-Werror', '-I' + str(here), '-c', here / 'kinstall.c', '-o', d / 'kinstall.o')
    (d / 'ki.ld').write_text('''SECTIONS {
  . = 0x%08x;
  .text : { *(.text.ki_entry) *(.text*) *(.rodata*) }
  .data : { *(.data*) *(.sdata*) *(.bss*) *(.sbss*) LONG(0) }
  . = ALIGN(4);
  .ki_params : { *(.ki_params) LONG(0) }
  /DISCARD/ : { *(.MIPS.abiflags) *(.reginfo) *(.comment) *(.pdr) *(.mdebug*) *(.eh_frame*) *(.llvm_addrsig) }
  ASSERT(. <= 0x%08x, "kernel installer exceeds its reserved kernel RAM")
}
''' % (base, cell))
    run(LLD, '-m', 'elf32ltsmip', '-e', 'pv2_ki_entry', '-T', d / 'ki.ld', d / 'kinstall.o', '-o', d / 'kinstall.elf')
    run(LLVM / 'llvm-objcopy', '-O', 'binary', d / 'kinstall.elf', d / 'kinstall.bin')
    syms = subprocess.run([str(LLVM / 'llvm-nm'), str(d / 'kinstall.elf')], capture_output=True, text=True).stdout
    addr = {l.split()[2]: int(l.split()[0], 16) for l in syms.splitlines() if len(l.split()) == 3}
    if addr['pv2_ki_entry'] != base:
        raise SystemExit('kinstall: entry not at the base')
    blob = (d / 'kinstall.bin').read_bytes()
    print('kinstall %d bytes at 0x%08x (params 0x%08x)' % (len(blob), base, addr['ki_params']))
    return blob, addr['ki_params']


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--out', default=str(pathlib.Path(__file__).parent / 'build'))
    ap.add_argument('--poll-bytes', type=int, default=1024)
    a = ap.parse_args()
    out = pathlib.Path(a.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    body, descs, metas = [], [], {}
    # PV2PAYLD.BIN: every variant's bytes, 4-aligned, in table order. The
    # launcher keeps only chunk/relocation tables and reads the needed chunks
    # from this file on the SD card (verified by size + SHA-256 first).
    payload_file = bytearray()
    for name, state, disc, stream in VARIANTS:
        h, d, m, blob = build_variant(out, a.poll_bytes, name, state, disc, stream)
        payload_file += bytes(-len(payload_file) % 4)
        d = d.replace('@FILE_OFFSET@', '0x%x' % len(payload_file))
        m['file_offset'] = len(payload_file)
        payload_file += blob
        body += h
        descs.append(d)
        metas[name] = m
    ki_blob, ki_params = build_kinstall(out)
    payload_file += bytes(-len(payload_file) % 4)
    ki_offset = len(payload_file)
    payload_file += ki_blob
    (out / 'PV2PAYLD.BIN').write_bytes(bytes(payload_file))
    digest = hashlib.sha256(bytes(payload_file)).digest()
    head = ['/* Generated by patcher_v2/payload/build.py. Do not edit. Variants are',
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
            '#define PV2_PAYLOAD_FILE_SHA256 {%s}' % ', '.join('0x%02x' % b for b in digest),
            '#define PV2_KI_FILE_OFFSET 0x%xu' % ki_offset, '#define PV2_KI_SIZE %du' % len(ki_blob),
            '#define PV2_KI_PARAMS 0x%08xu' % ki_params]
    tail = ['static const struct pv2_payload pv2_payloads[PV2_PAYLOAD_VARIANTS] = {'] + descs + ['};']
    (out / 'payload_blob.h').write_text('\n'.join(head + body + tail) + '\n')
    (out / 'payload.json').write_text(json.dumps(dict(variants=metas, sources={
        str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest()
        for p in [LIBCD / 'hooks.c', LIBCD / 'sdk_services.c', LIBCD / 'disc_services.c',
                  pathlib.Path(__file__).parent / 'v2_sdk.c', pathlib.Path(__file__).parent / 'mmce_pipe.c',
                  pathlib.Path(__file__).parent / 'v2_disc.c',
                  COMMON / 'memory.c']}), indent=1) + '\n')


if __name__ == '__main__':
    main()
