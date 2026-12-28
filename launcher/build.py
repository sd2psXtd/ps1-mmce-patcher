#!/usr/bin/env python3
"""Build the MMCE Game Patcher launcher (no game data embedded)."""
import hashlib
import json
import os
import pathlib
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
    # Whole-program build (as the payload): the C sources become one LTO
    # object; only launcher_main is called from assembly (start.S), memcpy /
    # memset / memmove / memcmp stay public for the calls llc emits itself. The
    # launcher must end at 0x801f0c00 (loader.ld); with the learned libcd
    # tables the separate-object build no longer fits.
    bcs, asm_objs = [], []
    for i, src in enumerate(sources):
        if src.suffix == '.S':
            obj = out / ('%d-%s.o' % (i, src.name))
            run(LLVM / 'clang', *flags, '-c', src, '-o', obj)
            asm_objs.append(obj)
        else:
            bc = out / ('%d-%s.bc' % (i, src.name))
            run(LLVM / 'clang', *flags, '-flto', '-c', src, '-o', bc)
            bcs.append(bc)
    run(LLVM / 'llvm-link', *bcs, '-o', out / 'launcher-linked.bc')
    # -Oz functions carry minsize; opt has no Oz pipeline of its own
    run(LLVM / 'opt', '-passes=internalize,globaldce,default<O2>', '-internalize-public-api-list=launcher_main,memcpy,memset,memmove,memcmp',
        out / 'launcher-linked.bc', '-o', out / 'launcher-optimized.bc')
    run(LLVM / 'llc', '-mtriple=mipsel-none-elf', '-mcpu=mips1', '-float-abi=soft', '-mno-check-zero-division',
        '-mips-ssection-threshold=0', '-mgpopt=false', '-relocation-model=static', '-mattr=+noabicalls',
        '-function-sections', '-data-sections', '-filetype=asm', '-O=2', *payload_build.LLC_SMALL,
        out / 'launcher-optimized.bc', '-o', out / 'launcher-llc.s')
    # As the payload: load delays and the peephole pass (4 KB here).
    text = (out / 'launcher-llc.s').read_text()
    (out / 'launcher-lto.s').write_text(peephole.optimise(payload_build.load_delays(text)))
    run(LLVM / 'llvm-mc', '-triple=mipsel-none-elf', '-mcpu=mips1', '-mattr=+soft-float,+noabicalls', '-filetype=obj',
        out / 'launcher-lto.s', '-o', out / 'launcher-lto.o')
    elf = out / 'PV2-MMCE-LAUNCHER.elf'
    run(LLD, '-m', 'elf32ltsmip', '-T', HERE / 'loader.ld', '--gc-sections', '--no-check-sections', '-Map=' + str(out / 'loader.map'),
        asm_objs[0], out / 'launcher-lto.o', *asm_objs[1:], '-o', elf)
    run(sys.executable, PV2 / 'tools/verify_isa.py', elf)
    raw = out / 'loader.bin'
    run(LLVM / 'llvm-objcopy', '-O', 'binary', elf, raw)
    body = raw.read_bytes()
    body += bytes((-len(body)) % 2048)
    h = bytearray(2048)
    h[:8] = b'PS-X EXE'
    struct.pack_into('<4I', h, 16, 0x801c0000, 0, 0x801c0000, len(body))
    struct.pack_into('<II', h, 48, 0x801ff000, 0)
    exe = out / 'PV2-MMCE-LAUNCHER.EXE'
    exe.write_bytes(h + body)
    nm = subprocess.check_output([str(LLVM / 'llvm-nm'), '--defined-only', '--numeric-sort', str(elf)], text=True)
    (out / 'symbols.txt').write_text(nm)
    end = max(int(l.split()[0], 16) for l in nm.splitlines() if l.split()[2] in ('__bss_end',))
    payload = json.loads((payload_out / 'payload.json').read_text())
    meta = dict(executable=str(exe), sha256=hashlib.sha256(h + body).hexdigest(), bytes=len(h + body),
                image_end=hex(end),
                payloads={k: dict(sha256=v['sha256'], size=v['size']) for k, v in payload['variants'].items()},
                version=(PV2 / 'VERSION').read_text().strip())
    (out / 'loader.json').write_text(json.dumps(meta, indent=2) + '\n')
    print(json.dumps({k: meta[k] for k in ('executable', 'sha256', 'bytes', 'image_end')}, indent=1))


if __name__ == '__main__':
    main()
