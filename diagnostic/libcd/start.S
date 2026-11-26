.set noreorder
.set noat
.section .text.boot,"ax",@progbits
.globl _start
.ent _start
_start:
    mfc0 $s0, $12
    nop
    li $t0, -2
    and $t0, $s0, $t0
    mtc0 $t0, $12
    nop
    nop
    la $sp, __stack_top
    la $t0, __bss_start
    la $t1, __bss_end
1:
    beq $t0, $t1, 2f
    nop
    sw $zero, 0($t0)
    b 1b
    addiu $t0, $t0, 4
2:
    jal p3_main
    nop
3:
    b 3b
    nop
.end _start

.section .text.p3_helpers,"ax",@progbits
.globl p2_diag_irq_save
p2_diag_irq_save:
    mfc0 $v0, $12
    nop
    addiu $t0, $zero, -2
    and $t0, $v0, $t0
    mtc0 $t0, $12
    nop
    nop
    jr $ra
    nop
.globl p2_diag_irq_restore
p2_diag_irq_restore:
    mtc0 $a0, $12
    nop
    nop
    jr $ra
    nop
.globl p2_diag_flush_code
p2_diag_flush_code:
    addiu $t1, $zero, 0x44
    addiu $t2, $zero, 0xa0
    jr $t2
    nop

/* Eight 16-byte stubs; veneer i jumps to p3_stubs + 16*i and returns
 * P3_CALL_MARKER | i, proving the committed redirect executes. */
.section .text.p3_stubs,"ax",@progbits
.balign 16
.globl p3_stubs
p3_stubs:
.irp i,0,1,2,3,4,5,6,7
    lui $v0, 0xc0de
    jr $ra
    ori $v0, $v0, \i
    nop
.endr
.globl p3_stubs_end
p3_stubs_end:

.section .rodata.p3_game,"a",@progbits
.balign 16
.globl p3_game_text
p3_game_text:
.incbin GAME_TEXT_PATH
.globl p3_game_text_end
p3_game_text_end:
