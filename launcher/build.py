#!/usr/bin/env python3
"""Build the MMCE Game Patcher launcher (no game data embedded)."""
import hashlib
import json
import os
import pathlib
import re
import struct
import subprocess
import sys
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'tools'))
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'payload'))
from toolchain import llvm_bin, lld  # noqa: E402
import peephole  # noqa: E402
import importlib.util  # noqa: E402
_spec = importlib.util.spec_from_file_location('payload_build', pathlib.Path(__file__).resolve().parents[1] / 'payload/build.py')
payload_build = importlib.util.module_from_spec(_spec)   # not "import build": that is this file
_spec.loader.exec_module(payload_build)
LLVM = llvm_bin()
LLD = lld()

PV2 = pathlib.Path(__file__).resolve().parents[1]   # this repository (any folder name)
ROOT = PV2.parent                                     # its parent: ps1-mmce, pcsx-redux beside it
HERE = pathlib.Path(__file__).resolve().parent
SDK = ROOT / 'ps1-mmce' / 'src'   # PS1 MMCE reference library (SIO, util, MMCE FS)


def run(*a, **k):
    subprocess.run([str(x) for x in a], check=True, **k)


# The companion runs the launcher on the PC to prepare a game while it copies it (app/companion/page/prepare). For that the
# same sources are linked without what works on the console's hardware. These functions, and what is left of the calls
# into those files, are traps there: "break N", N is the number in loader-pc.json.
CONSOLE_ONLY = ('sio.c', 'transport.c', 'time.c', 'mmce_fs.c', 'mmce_disc.c', 'mmce.c', 'screen.c', 'calibration.c', 'burst_probe.c',
                'burst_rx.S')
TRAPS = ('back_to_host', 'calibrate', 'find_sound_map', 'sector_lines', 'kernel_known', 'launcher_build_id')
PC_DATA = {'screen_bar': 64}
PUBLIC = 'launcher_main,memcpy,memset,memmove,memcmp'


def compile_sources(out, flags, sources):
    """{source: object}: the C sources as LLVM bitcode"""
    objects = {}
    for i, src in enumerate(sources):
        assembly = src.suffix == '.S'
        objects[src] = out / ('%d-%s.%s' % (i, src.name, 'o' if assembly else 'bc'))
        run(LLVM / 'clang', *flags, *([] if assembly else ['-flto']), '-c', src, '-o', objects[src])
    return objects


def whole_program(out, name, bitcode, *options):
    """One object from all C sources (as the payload). Only launcher_main is called from assembly (start.S); memcpy, memset,
    memmove and memcmp stay public for the calls llc emits itself. The launcher must fit its high RAM reservation (loader.ld); with the
    learned libcd tables separate objects no longer fit."""
    step = lambda what: out / ('%s-%s' % (name, what))
    run(LLVM / 'llvm-link', *bitcode, '-o', step('linked.bc'))
    # -Oz functions carry minsize; opt has no Oz pipeline of its own
    run(LLVM / 'opt', '-passes=forceattrs,internalize,globaldce,default<O2>', '-internalize-public-api-list=' + PUBLIC, *options,
        step('linked.bc'), '-o', step('optimized.bc'))
    run(LLVM / 'llc', '-mtriple=mipsel-none-elf', '-mcpu=mips1', '-float-abi=soft', '-mno-check-zero-division',
        '-mips-ssection-threshold=0', '-mgpopt=false', '-relocation-model=static', '-mattr=+noabicalls',
        '-function-sections', '-data-sections', '-filetype=asm', '-O=2', *payload_build.LLC_SMALL, '-disable-copyprop',
        step('optimized.bc'), '-o', step('llc.s'))
    # As the payload: load delays and the peephole pass (4 KB here).
    step('lto.s').write_text(peephole.optimise(payload_build.load_delays(step('llc.s').read_text())))
    assemble(step('lto.s'), step('lto.o'))
    return step('lto.o')


def assemble(source, to):
    run(LLVM / 'llvm-mc', '-triple=mipsel-none-elf', '-mcpu=mips1', '-mattr=+soft-float,+noabicalls', '-filetype=obj', source, '-o', to)


def link(out, name, image, objects):
    """The program as raw bytes in `image`, and its symbols."""
    elf = out / (name + '.elf')
    run(LLD, '-m', 'elf32ltsmip', '-T', HERE / 'loader.ld', '--gc-sections', '--no-check-sections', '-Map=' + str(image.with_suffix('.map')),
        *objects, '-o', elf)
    run(LLVM / 'llvm-objcopy', '-O', 'binary', elf, image)
    text = subprocess.check_output([str(LLVM / 'llvm-nm'), '--defined-only', '--numeric-sort', str(elf)], text=True)
    return elf, text


def symbol(text, name):
    return next(int(l.split()[0], 16) for l in text.splitlines() if l.split()[2] == name)


def build_id(body, symbols, sums):
    """As launcher_build_id (pack.c)."""
    h = 2166136261
    for s in sums: h = (h ^ s) * 16777619 & 0xffffffff
    start = symbol(symbols, '__code_start')
    for w in struct.unpack_from('<%dI' % ((symbol(symbols, '__code_end') - start) // 4), body):
        h = (h ^ w) * 16777619 & 0xffffffff
        h ^= h >> 13
    return h


def build_for_pc(out, objects, ident):
    keep = [o for s, o in objects.items() if s.name not in CONSOLE_ONLY]
    lto = whole_program(out, 'pc', [o for o in keep if o.suffix == '.bc'], *('-force-attribute=%s:noinline' % f for f in TRAPS))
    missing = [l.split()[-1] for l in subprocess.check_output([str(LLVM / 'llvm-nm'), '--undefined-only', str(lto)], text=True).splitlines()]
    known = {'__early_start', '__plan_end', '__code_start', '__code_end', '__bss_start', '__bss_end', 'bios_flush_cache', 'hi_copy', 'hi_copy_end'}
    calls = sorted(set(missing) - known - set(PC_DATA))
    names = calls + list(TRAPS)
    stubs = out / 'pc-stubs.s'
    stubs.write_text('.set noreorder\n' + ''.join('.section .text.%s,"ax",@progbits\n.globl %s\n%s:\n .word %d\n jr $ra\n nop\n' % (c, c, c, n << 6 | 0xd)
                                                 for n, c in enumerate(calls)) +
                     ''.join('.comm %s,%d,4\n' % d for d in PC_DATA.items()))
    assemble(stubs, out / 'pc-stubs.o')
    image = out / 'loader-pc.bin'
    _, symbols = link(out, 'loader-pc', image, [o for o in keep if o.suffix == '.o'] + [lto, out / 'pc-stubs.o'])
    body = bytearray(image.read_bytes())
    for n, name in enumerate(TRAPS, len(calls)):
        struct.pack_into('<3I', body, symbol(symbols, name) - 0x801c0000, n << 6 | 0xd, 0x03e00008, 0)
    image.write_bytes(body)
    (out / 'loader-pc.json').write_text(json.dumps({'build': ident, 'traps': names, 'bss': [symbol(symbols, '__bss_start'), symbol(symbols, '__bss_end')]}) + '\n')


def main():
    out = pathlib.Path(os.environ.get('PV2_LAUNCHER_OUT', HERE / 'build'))
    out.mkdir(parents=True, exist_ok=True)
    payload_out = pathlib.Path(os.environ.get('PV2_PAYLOAD_OUT', PV2 / 'payload/build')).resolve()
    run(sys.executable, PV2 / 'payload/build.py', '--out', payload_out,
        *(['--poll-bytes', os.environ['PV2_POLL_BYTES']] if os.environ.get('PV2_POLL_BYTES') else []))
    # payload bytes ship beside the launcher (card root), see main.c check_payload_file
    (out / 'PV2PAYLD.BIN').write_bytes((payload_out / 'PV2PAYLD.BIN').read_bytes())
    flags = ['--target=mipsel-none-elf', '-march=mips1', '-mno-check-zero-division', '-mabi=32', '-msoft-float',
             '-mno-abicalls', '-fno-pic', '-fno-pie', '-G0', '-Oz', '-ffreestanding', '-fno-builtin',
             '-ffunction-sections', '-fdata-sections', '-fno-stack-protector', '-Wall', '-Wextra', '-Werror',
             '-I' + str(HERE), '-I' + str(SDK),
             '-I' + str(PV2), '-I' + str(payload_out), '-DPV2_PAYLOAD_EXTERNAL', '-DPV2_FACTS_STEP=screen_step'] + os.environ.get('PV2_LAUNCHER_DEFINES', '').split()
    sources = [HERE / 'start.S', HERE / 'main.c', HERE / 'log.c', HERE / 'card.c', HERE / 'kernel_ram.c',
               HERE / 'patch.c', HERE / 'share.c', HERE / 'pack.c', HERE / 'calibration.c', HERE / 'core.c', HERE / 'sha256.c',
               HERE / 'screen.c', SDK / 'sio/sio.c', SDK / 'sio/transport.c', SDK / 'util/time.c',
               SDK / 'mmce/mmce_fs.c', SDK / 'mmce/mmce_disc.c', SDK / 'mmce/mmce.c', PV2 / 'common/memory.c',
               PV2 / 'image_facts.c', PV2 / 'libcd_detect.c', PV2 / 'libcd_layout.c', PV2 / 'crt0.c', PV2 / 'idle_detect.c', PV2 / 'plan.c', PV2 / 'payload_reloc.c',
               PV2 / 'resident_place.c',
               PV2 / 'diagnostic/guarded_commit.c', HERE / 'memcpy.c', HERE / 'mmce_disc.c', HERE / 'hi_copy.S', HERE / 'burst_probe.c', PV2 / 'payload/burst_rx.S']
    objects = compile_sources(out, flags, sources)
    start, *assembly = [o for o in objects.values() if o.suffix == '.o']
    lto = whole_program(out, 'launcher', [o for o in objects.values() if o.suffix == '.bc'])
    raw = out / 'loader.bin'
    elf, nm = link(out, 'PV2-MMCE-LAUNCHER', raw, [start, lto, *assembly])
    run(sys.executable, PV2 / 'tools/verify_isa.py', elf)
    body = raw.read_bytes()
    body += bytes((-len(body)) % 2048)
    h = bytearray(2048)
    h[:8] = b'PS-X EXE'
    struct.pack_into('<4I', h, 16, 0x801c0000, 0, 0x801c0000, len(body))
    struct.pack_into('<II', h, 48, 0x801ff000, 0)
    exe = out / 'PV2-MMCE-LAUNCHER.EXE'
    exe.write_bytes(h + body)
    (out / 'symbols.txt').write_text(nm)
    end = symbol(nm, '__bss_end')
    sums = re.search(r'PV2_PAYLOAD_FILE_SUM \{(\w+?)u?, *(\w+?)u?\}', (payload_out / 'payload_blob.h').read_text()).groups()
    build_for_pc(out, objects, build_id(body, nm, [int(s, 0) for s in sums]))
    payload = json.loads((payload_out / 'payload.json').read_text())
    meta = dict(executable=str(exe), sha256=hashlib.sha256(h + body).hexdigest(), bytes=len(h + body),
                image_end=hex(end),
                payloads={k: dict(sha256=v['sha256'], size=v['size']) for k, v in payload['variants'].items()},
                version=(PV2 / 'VERSION').read_text().strip())
    (out / 'loader.json').write_text(json.dumps(meta, indent=2) + '\n')
    print(json.dumps({k: meta[k] for k in ('executable', 'sha256', 'bytes', 'image_end')}, indent=1))


if __name__ == '__main__':
    main()
