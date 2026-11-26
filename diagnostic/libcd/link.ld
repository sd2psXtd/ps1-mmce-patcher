OUTPUT_ARCH(mips)
ENTRY(_start)
SECTIONS {
    . = P3_ORIGIN;
    .text : { KEEP(*(.text.boot)) KEEP(*(.text.p3_stubs)) *(.text .text.*) }
    .rodata : { *(.rodata .rodata.* .srodata.*) }
    .data : { *(.data .data.* .sdata .sdata.*) . = ALIGN(16); }
    __load_end = .;
    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.* .sbss .sbss.* COMMON)
        . = ALIGN(16);
        __bss_end = .;
    }
    __stack_bottom = 0x801e0000;
    __stack_top = 0x801efff0;
    ASSERT(__bss_end <= __stack_bottom, "diagnostic overlaps stack")
    /DISCARD/ : { *(.MIPS.abiflags .reginfo .pdr .comment .note.* .eh_frame*) }
}
