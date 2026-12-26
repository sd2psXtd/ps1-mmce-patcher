OUTPUT_ARCH(mips)
ENTRY(_start)
SECTIONS {
    . = 0x80010000;
    .text : { KEEP(*(.text.start)) *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .data : { *(.data .data.*) *(.sdata .sdata.*) }
    . = ALIGN(4);
    __bss_start = .;
    .bss (NOLOAD) : { *(.bss .bss.*) *(.sbss .sbss.*) *(COMMON) . = ALIGN(4); }
    __bss_end = .;
    ASSERT(__bss_end < 0x801bb000, "The launcher overlaps reserved loader/bootstrap RAM")
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.reginfo) *(.MIPS.abiflags) *(.pdr) *(.gnu.attributes) }
}
