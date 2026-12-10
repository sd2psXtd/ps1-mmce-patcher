#!/usr/bin/env python3
"""Build the kernel RAM exerciser PS-X EXE (investigation only)."""
import pathlib
import sys, struct, subprocess, os
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / 'tools'))
from toolchain import llvm_bin, lld  # noqa: E402
LLVM = llvm_bin()
LLD = lld()
HERE = pathlib.Path(__file__).resolve().parent
out = HERE / 'build'; out.mkdir(exist_ok=True)
flags = ['--target=mipsel-none-elf', '-march=mips1', '-mabi=32', '-msoft-float', '-mno-abicalls', '-fno-pic',
         '-G0', '-O1', '-ffreestanding', '-fno-builtin', '-Wall', '-Wextra']
objs = []
for src in ('start.S', 'main.c'):
    o = out / (src + '.o'); objs.append(o)
    subprocess.run([str(LLVM / 'clang'), *flags, '-c', str(HERE / src), '-o', str(o)], check=True)
(out / 'link.ld').write_text('ENTRY(_start)\nSECTIONS { . = 0x80010000; .text : { *(.text.start) *(.text*) } '
                             '.rodata : { *(.rodata*) } .data : { *(.data*) } . = ALIGN(4); __bss_start = .; '
                             '.bss : { *(.bss*) *(COMMON) } . = ALIGN(4); __bss_end = .; '
                             '/DISCARD/ : { *(.MIPS.abiflags) *(.reginfo) *(.comment) *(.pdr) } }\n')
elf = out / 'exerciser.elf'
subprocess.run([LLD, '-m', 'elf32ltsmip', '-T', str(out / 'link.ld'), *map(str, objs), '-o', str(elf)], check=True)
subprocess.run([str(LLVM / 'llvm-objcopy'), '-O', 'binary', str(elf), str(out / 'exerciser.bin')], check=True)
body = (out / 'exerciser.bin').read_bytes(); body += bytes((-len(body)) % 2048)
h = bytearray(2048); h[:8] = b'PS-X EXE'
struct.pack_into('<4I', h, 16, 0x80010000, 0, 0x80010000, len(body))
struct.pack_into('<II', h, 48, 0x801fff00, 0)
(out / 'KEXERCISE.EXE').write_bytes(bytes(h) + body)
print(out / 'KEXERCISE.EXE', len(body))
