/* MMCE Game Patcher launcher layout: the Crash 2 proof-of-concept launcher layout plus one
 * relocation. The calibration buffers (20 KiB) are only used before the
 * module pack or the boot EXE is read, so they live in the still free top of
 * the game area instead of the launcher image. */
OUTPUT_ARCH(mips)
ENTRY(_start)
SECTIONS {
 .calibration 0x801bb000 (NOLOAD) : { *(.bss.reference .bss.sample) }   /* calibration.c (one LTO object) */
 ASSERT(. <= 0x801c0000, "calibration buffers overlap the launcher")
 . = 0x801c0000;
 __code_start = .;
 .text : { *(.text.start) *(.text*) }
 .rodata : { *(.rodata*) }
 . = ALIGN(4); __code_end = .;
 .data : { *(.data*) *(.sdata*) }
 . = ALIGN(4); __bss_start = .;
 .bss : { *(.bss*) *(.sbss*) *(COMMON) }
 . = ALIGN(4); __bss_end = .;
 /DISCARD/ : { *(.MIPS.abiflags) *(.reginfo) *(.comment) *(.pdr) *(.mdebug*) *(.eh_frame*) *(.llvm_addrsig) }
 ASSERT(. <= 0x801f0c00,"launcher exceeds reserved high RAM")
}
