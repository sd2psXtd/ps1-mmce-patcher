.set noreorder
.section .text.start,"ax",@progbits
.globl _start
.ent _start
_start:
    mtc0 $zero, $12
    mtc0 $zero, $7
    nop
    la $sp, 0x801fff00
    la $t0, __bss_start
    la $t1, __bss_end
1:
    beq $t0, $t1, 2f
    nop
    sw $zero, 0($t0)
    b 1b
    addiu $t0, $t0, 4
2:
    jal main
    nop
3:
    b 3b
    nop
.end _start
.section .note.GNU-stack,"",@progbits
