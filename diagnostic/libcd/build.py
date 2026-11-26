#!/usr/bin/env python3
"""Build the libcd diagnostic PS-X EXE around one unmodified original EXE.

The original text is embedded byte-for-byte; only its load base is taken from
the EXE header. Outputs go to a local build directory and must not be
committed (they contain game code).
"""
import argparse
import hashlib
import json
import os
import pathlib
import struct
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[3]
HERE = pathlib.Path(__file__).resolve().parent
PV2 = ROOT / 'patcher_v2'
LLVM = pathlib.Path(os.environ.get('LLVM_BIN', '/opt/homebrew/opt/llvm/bin'))
LLD = os.environ.get('LLD', '~/.rustup/toolchains/stable-aarch64-apple-darwin/lib/rustlib/'
                            'aarch64-apple-darwin/bin/gcc-ld/ld.lld')


def run(*args, **kw):
    subprocess.run([str(a) for a in args], check=True, **kw)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('exe')
    ap.add_argument('--out', default=str(HERE / 'build'))
    a = ap.parse_args()
    exe = pathlib.Path(a.exe).read_bytes()
    if exe[:8] != b'PS-X EXE':
        raise SystemExit('not a PS-X EXE')
    base, size = struct.unpack_from('<II', exe, 0x18)
    text = exe[2048:2048 + size]
    if len(text) != size or base & 3 or not 0x80010000 <= base < base + size <= 0x801c0000:
        raise SystemExit('unsupported load layout %08x+%x' % (base, size))
    out = pathlib.Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    game = out / 'game-text.bin'
    game.write_bytes(text)
    origin = max(0x80100000, (base + size + 0xffff) & ~0xffff)
    flags = ['--target=mipsel-none-elf', '-march=mips1', '-mno-check-zero-division', '-mabi=32',
             '-msoft-float', '-mno-abicalls', '-fno-pic', '-fno-pie', '-G0', '-O2', '-ffreestanding',
             '-fno-builtin', '-ffunction-sections', '-fdata-sections', '-fno-stack-protector',
             '-Wall', '-Wextra', '-Werror', '-DP3_GAME_BASE=0x%08xu' % base]
    sources = [HERE / 'start.S', HERE / 'main.c', PV2 / 'libcd_detect.c', PV2 / 'libcd_plan.c',
               PV2 / 'plan.c', PV2 / 'diagnostic/guarded_commit.c', PV2 / 'diagnostic/freestanding.c',
               ROOT / 'crash2-mmce/launcher/sha256.c']
    objs = []
    for i, src in enumerate(sources):
        obj = out / ('%d-%s.o' % (i, src.name))
        extra = ['-DGAME_TEXT_PATH="%s"' % game] if src.suffix == '.S' else []
        run(LLVM / 'clang', *flags, *extra, '-c', src, '-o', obj)
        objs.append(obj)
    elf = out / 'p3-libcd.elf'
    run(LLD, '-m', 'elf32ltsmip', '-T', HERE / 'link.ld', '--defsym=P3_ORIGIN=0x%08x' % origin,
        '--gc-sections', '-Map=' + str(out / 'p3-libcd.map'), *objs, '-o', elf)
    run(sys.executable, ROOT / 'crash2-mmce/verify_isa.py', elf)
    nm = subprocess.check_output([str(LLVM / 'llvm-nm'), '--defined-only', str(elf)], text=True)
    sym = {f[2]: int(f[0], 16) for f in (l.split() for l in nm.splitlines()) if len(f) == 3}
    for name in ('_start', 'p3_report', 'p3_stubs', 'p3_game_text', '__bss_end', '__stack_bottom'):
        if name not in sym:
            raise SystemExit('missing symbol ' + name)
    if sym['_start'] != origin or sym['__bss_end'] > sym['__stack_bottom']:
        raise SystemExit('layout check failed')
    if origin < base + size:
        raise SystemExit('diagnostic overlaps the game text placement')
    raw = out / 'p3-libcd.bin'
    run(LLVM / 'llvm-objcopy', '-O', 'binary', elf, raw)
    body = raw.read_bytes()
    body += bytes((-len(body)) % 2048)
    header = bytearray(2048)
    header[:8] = b'PS-X EXE'
    struct.pack_into('<4I', header, 0x10, origin, 0, origin, len(body))
    struct.pack_into('<II', header, 0x30, 0x801efff0, 0)
    (out / 'p3-libcd.exe').write_bytes(header + body)
    meta = dict(game_sha256_text=hashlib.sha256(text).hexdigest(), game_base=base, game_size=size,
                origin=origin, symbols={k: sym[k] for k in ('p3_report', 'p3_stubs', 'p3_game_text')},
                exe_sha256=hashlib.sha256(header + body).hexdigest(), source_exe=str(pathlib.Path(a.exe).resolve()))
    (out / 'build.json').write_text(json.dumps(meta, indent=1) + '\n')
    print('built %s origin=%08x report=%08x image=%d bytes' % (out / 'p3-libcd.exe', origin,
                                                               sym['p3_report'], len(body)))


if __name__ == '__main__':
    main()
