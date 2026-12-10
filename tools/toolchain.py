"""LLVM and LLD discovery shared by the build scripts.

LLVM_BIN (clang, opt, llc, llvm-objcopy, llvm-nm, llvm-readelf) and LLD
(ld.lld) override the search. Without them: Homebrew LLVM, then the newest
Debian/Ubuntu llvm-N, then clang on PATH; ld.lld next to LLVM, on PATH, or
the one in a Rust toolchain (gcc-ld/ld.lld).
"""
import glob
import os
import pathlib
import shutil


def llvm_bin():
    if os.environ.get('LLVM_BIN'):
        return pathlib.Path(os.environ['LLVM_BIN'])
    candidates = ['/opt/homebrew/opt/llvm/bin', '/usr/local/opt/llvm/bin',
                  *sorted(glob.glob('/usr/lib/llvm-*/bin'), key=lambda p: int(p.split('-')[-1].split('/')[0]),
                          reverse=True)]
    for c in candidates:
        if (pathlib.Path(c) / 'clang').exists():
            return pathlib.Path(c)
    clang = shutil.which('clang')
    if clang:
        return pathlib.Path(clang).resolve().parent
    raise SystemExit('LLVM not found: set LLVM_BIN to the directory with clang, opt and llc')


def lld():
    if os.environ.get('LLD'):
        return os.environ['LLD']
    candidates = [str(llvm_bin() / 'ld.lld'), shutil.which('ld.lld'),
                  *sorted(glob.glob(os.path.expanduser('~/.rustup/toolchains/*/lib/rustlib/*/bin/gcc-ld/ld.lld')))]
    for c in candidates:
        if c and pathlib.Path(c).exists():
            return c
    raise SystemExit('ld.lld not found: set LLD')
