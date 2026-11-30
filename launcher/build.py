#!/usr/bin/env python3
"""Build the generic MMCE launcher PS-X EXE (no game data embedded)."""
import hashlib
import json
import os
import pathlib
import struct
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
HERE = pathlib.Path(__file__).resolve().parent
PV2 = ROOT / 'patcher_v2'
SDK = ROOT / 'ps1-mmce' / 'src'   # PS1 MMCE reference library (SIO, util, MMCE FS)
LLVM = pathlib.Path(os.environ.get('LLVM_BIN', '/opt/homebrew/opt/llvm/bin'))
LLD = os.environ.get('LLD', '~/.rustup/toolchains/stable-aarch64-apple-darwin/lib/rustlib/'
                            'aarch64-apple-darwin/bin/gcc-ld/ld.lld')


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
             '-DMC_LINK_LOADER', '-DPV2_PLACE_WORK=reread', '-I' + str(HERE), '-I' + str(SDK),
             '-I' + str(PV2), '-I' + str(payload_out), '-DPV2_PAYLOAD_EXTERNAL'] + os.environ.get('PV2_LAUNCHER_DEFINES', '').split()
    sources = [HERE / 'start.S', HERE / 'main.c', HERE / 'calibration.c', HERE / 'core.c', HERE / 'sha256.c',
               HERE / 'screen.c', SDK / 'sio/sio.c', SDK / 'sio/transport.c', SDK / 'util/time.c',
               SDK / 'mmce/mmce_fs.c', SDK / 'mmce/mmce.c', PV2 / 'common/memory.c',
               PV2 / 'libcd_detect.c', PV2 / 'libcd_layout.c', PV2 / 'crt0.c', PV2 / 'idle_detect.c', PV2 / 'plan.c', PV2 / 'payload_reloc.c',
               PV2 / 'resident_place.c',
               PV2 / 'diagnostic/guarded_commit.c', HERE / 'memcpy.c', HERE / 'mmce_disc.c', HERE / 'hi_copy.S']
    objs = []
    for i, src in enumerate(sources):
        obj = out / ('%d-%s.o' % (i, src.name))
        run(LLVM / 'clang', *flags, '-c', src, '-o', obj)
        objs.append(obj)
    elf = out / 'PV2-MMCE-LAUNCHER.elf'
    run(LLD, '-m', 'elf32ltsmip', '-T', HERE / 'loader.ld', '--gc-sections', '-Map=' + str(out / 'loader.map'),
        *objs, '-o', elf)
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
                behavior='root *.CUE (GAME.CUE preferred); original BOOT EXE read twice with equal SHA-256; '
                         'PS1-side libcd detection/layout; payload in dead libcd code or 0x801f0000 fallback; '
                         'guarded call retargeting; leave live image FD open and jump')
    (out / 'loader.json').write_text(json.dumps(meta, indent=2) + '\n')
    print(json.dumps({k: meta[k] for k in ('executable', 'sha256', 'bytes', 'image_end')}, indent=1))


if __name__ == '__main__':
    main()
