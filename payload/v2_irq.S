/* VBlank interrupt entry for the stream variant (payload/mmce_pipe.c).
 * The payload points the RAM exception vector (0x80000080) here instead of
 * the BIOS handler. For an interrupt with VBlank pending and enabled, it
 * saves every register plus EPC/SR/HI/LO, runs pv2_irq_tick(epc) on a
 * private stack (pv2_irq.stack_top, from the launcher) and restores all of
 * it. Then, and for every other exception, it continues at the original
 * handler (pv2_irq.next): the VBlank stays pending for the game/BIOS. */
.set noreorder
.set noat
.section .text.pv2_exc_entry,"ax",@progbits
.globl pv2_exc_entry
.ent pv2_exc_entry
pv2_exc_entry:
    mfc0 $k0, $13
    nop
    andi $k0, $k0, 0x7c
    bnez $k0, 9f                 /* not an interrupt */
    lui $k0, 0x1f80
    lw $k1, 0x1070($k0)
    lw $k0, 0x1074($k0)
    nop
    and $k1, $k1, $k0
    andi $k1, $k1, 1
    beqz $k1, 9f                 /* no VBlank */
    lui $k0, %hi(pv2_irq_busy)
    lw $k1, %lo(pv2_irq_busy)($k0)
    nop
    bnez $k1, 9f                 /* nested (a callback re-enabled IRQs) */
    addiu $k1, $zero, 1
    sw $k1, %lo(pv2_irq_busy)($k0)
    lui $k0, %hi(pv2_irq_save)
    addiu $k0, $k0, %lo(pv2_irq_save)
    sw $at, 0($k0)
    sw $v0, 4($k0)
    sw $v1, 8($k0)
    sw $a0, 12($k0)
    sw $a1, 16($k0)
    sw $a2, 20($k0)
    sw $a3, 24($k0)
    sw $t0, 28($k0)
    sw $t1, 32($k0)
    sw $t2, 36($k0)
    sw $t3, 40($k0)
    sw $t4, 44($k0)
    sw $t5, 48($k0)
    sw $t6, 52($k0)
    sw $t7, 56($k0)
    sw $s0, 60($k0)
    sw $s1, 64($k0)
    sw $s2, 68($k0)
    sw $s3, 72($k0)
    sw $s4, 76($k0)
    sw $s5, 80($k0)
    sw $s6, 84($k0)
    sw $s7, 88($k0)
    sw $t8, 92($k0)
    sw $t9, 96($k0)
    sw $gp, 100($k0)
    sw $sp, 104($k0)
    sw $fp, 108($k0)
    sw $ra, 112($k0)
    mfhi $t0
    mflo $t1
    mfc0 $t2, $14                /* EPC */
    mfc0 $t3, $12                /* SR */
    sw $t0, 116($k0)
    sw $t1, 120($k0)
    sw $t2, 124($k0)
    sw $t3, 128($k0)
    lui $t4, %hi(pv2_irq)
    lw $sp, %lo(pv2_irq)($t4)    /* pv2_irq.stack_top */
    move $a0, $t2
    jal pv2_irq_tick
    addiu $sp, $sp, -16
    lui $k0, %hi(pv2_irq_save)
    addiu $k0, $k0, %lo(pv2_irq_save)
    lw $t0, 116($k0)
    lw $t1, 120($k0)
    lw $t2, 124($k0)
    lw $t3, 128($k0)
    mthi $t0
    mtlo $t1
    mtc0 $t2, $14
    mtc0 $t3, $12
    lw $at, 0($k0)
    lw $v0, 4($k0)
    lw $v1, 8($k0)
    lw $a0, 12($k0)
    lw $a1, 16($k0)
    lw $a2, 20($k0)
    lw $a3, 24($k0)
    lw $t0, 28($k0)
    lw $t1, 32($k0)
    lw $t2, 36($k0)
    lw $t3, 40($k0)
    lw $t4, 44($k0)
    lw $t5, 48($k0)
    lw $t6, 52($k0)
    lw $t7, 56($k0)
    lw $s0, 60($k0)
    lw $s1, 64($k0)
    lw $s2, 68($k0)
    lw $s3, 72($k0)
    lw $s4, 76($k0)
    lw $s5, 80($k0)
    lw $s6, 84($k0)
    lw $s7, 88($k0)
    lw $t8, 92($k0)
    lw $t9, 96($k0)
    lw $gp, 100($k0)
    lw $sp, 104($k0)
    lw $fp, 108($k0)
    lw $ra, 112($k0)
    lui $k0, %hi(pv2_irq_busy)
    sw $zero, %lo(pv2_irq_busy)($k0)
9:
    lui $k0, %hi(pv2_irq + 4)
    lw $k0, %lo(pv2_irq + 4)($k0) /* pv2_irq.next: the original handler */
    nop
    jr $k0
    nop
.end pv2_exc_entry

.section .bss.pv2_irq_save,"aw",@nobits
.balign 4
.globl pv2_irq_save
pv2_irq_save:
    .space 132
.globl pv2_irq_busy
pv2_irq_busy:
    .space 4

.section .note.GNU-stack,"",@progbits
