/* VBlank interrupt entry for the stream variant (payload/mmce_pipe.c).
 * The payload points the RAM exception vector (0x80000080) here instead of
 * the BIOS handler. For an interrupt with VBlank pending and enabled, it
 * saves the registers a C function may change plus EPC/SR/HI/LO, runs
 * pv2_irq_tick(epc) on a private stack (pv2_irq.stack_top, from the launcher)
 * and restores them. Then, and for every other exception, it continues at the
 * original handler (pv2_irq.next): the VBlank stays pending for the game/BIOS.
 *
 * An exception inside the tick (a game's callback called the kernel, or the tick
 * let the MDEC's DMA interrupt in) went straight to the original handler and
 * changed EPC, which is read only on the R3000A: the original handler would now
 * return into the tick. So this returns to the game itself, and the VBlank, still
 * pending, comes again at once with the right EPC; pv2_irq_busy = 2 lets it through
 * to the original handler. Like the BIOS it steps over a GTE command there: the
 * interrupted one was carried out already.
 *
 * The same way the game gets the quiet time after a tick (mmce_pipe.c irq_quiet): the
 * VBlank stays masked till root counter 0 has come round, for each bit of pv2_quiet once. Once only: then
 * the tick goes on, else the VBlank goes to the original handler. A game that
 * saves I_MASK meanwhile and restores it later masks the VBlank again, but also turns
 * that counter's interrupt on again, which puts it right. One that turns the VBlank on
 * meanwhile (the BIOS's StartCard: Road Rash Jailbreak) ends the quiet time with it: the
 * VBlank would never have got to the original handler, and the game never on. One that sets that
 * counter up for itself meanwhile (WCW Backstage Assault) ends it with the next interrupt.
 *
 * If the VBlank goes to the original handler first (LATE), the program may be at it for longer than one round. The
 * kernel would then see that counter's interrupt as well, acknowledge it and return at once (its ChangeClearRCnt
 * flag): libetc never got to acknowledge the VBlank, which came again, and the program's event for it twice (Kensei).
 * So the flag is off from there to the first round.
 *
 * $k1 is the game's as well: the kernel gives it back like every other register, only $k0 is lost. A task
 * switcher exchanges it with $sp (Kurt Warner's Arena Football Unleashed). The two entries
 * tell irq_attach's vectors apart, pv2_irq_old is the offset of the one before. */
#include "shared_config.h"
#define BUSY 96                      /* pv2_irq_busy ... from pv2_irq_save */
#define QUIET 100
#define K1 112
.set noreorder
.set noat
.section .text.pv2_exc_entry,"ax",@progbits
.globl pv2_exc_entry
.ent pv2_exc_entry
pv2_exc_entry:
    lui $k0, %hi(pv2_irq_k1)
    sw $k1, %lo(pv2_irq_k1)($k0)
    b 3f
    move $k1, $zero
    lui $k0, %hi(pv2_irq_k1)     /* the second entry: PV2_ENTRY2 (16) behind the first */
    sw $k1, %lo(pv2_irq_k1)($k0)
    addiu $k1, $zero, 16
3:  lui $k0, %hi(pv2_irq_old)
    lw $k0, %lo(pv2_irq_old)($k0)
    nop
    beq $k0, $k1, 8f             /* called by a game's handler that is behind ours now (irq_attach) */
    mfc0 $k0, $13
    nop
    andi $k0, $k0, 0x7c
    bnez $k0, 9f                 /* not an interrupt */
    lui $k0, 0x1f80
    lw $k1, 0x1070($k0)
    lw $k0, 0x1074($k0)
    nop
    and $k1, $k1, $k0
    andi $k0, $k1, 1
    beqz $k0, 5f                 /* no VBlank */
0:  lui $k0, %hi(pv2_irq_save)
    addiu $k0, $k0, %lo(pv2_irq_save)
    lw $k1, BUSY($k0)
    nop
    beqz $k1, 1f
    addiu $k1, $k1, -2
    bnez $k1, 9f                 /* nested */
    nop
    b 9f                         /* the same VBlank again */
    sw $k1, BUSY($k0)
1:  sw $k1, BUSY($k0)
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
    sw $t8, 60($k0)
    sw $t9, 64($k0)
    sw $gp, 68($k0)
    sw $sp, 72($k0)
    sw $ra, 76($k0)
    mfhi $t0
    mflo $t1
    mfc0 $a0, $14                /* EPC */
    mfc0 $t3, $12                /* SR */
    sw $t0, 80($k0)
    sw $t1, 84($k0)
    sw $a0, 88($k0)
    sw $t3, 92($k0)
    sw $zero, QUIET($k0)
    lui $t4, %hi(pv2_irq)
    lw $sp, %lo(pv2_irq)($t4)    /* pv2_irq.stack_top */
    lw $k1, K1($k0)              /* a nested exception keeps it again */
.globl pv2_tick_call
pv2_tick_call:                   /* with several discs the launcher writes pv2_change_tick here */
    jal pv2_irq_tick
    addiu $sp, $sp, -16
    lui $k0, %hi(pv2_irq_save)
    addiu $k0, $k0, %lo(pv2_irq_save)
    lw $t0, 80($k0)
    lw $t1, 84($k0)
    lw $t2, 88($k0)
    lw $t3, 92($k0)
    mfc0 $t4, $14
    lw $t5, QUIET($k0)
    xor $t4, $t4, $t2
    mthi $t0
    or $t4, $t4, $t5
    beqz $t4, 2f
    move $k1, $zero
    lui $t0, 0x1f80
    lw $t0, 0x1070($t0)
    move $k1, $t2
    andi $t0, $t0, 1             /* unless a nested handler served the VBlank */
    nor $t5, $t5, $zero          /* or the tick goes on: rounds & 1 */
    and $t0, $t0, $t5
    sll $t0, $t0, 1
    sw $t0, BUSY($k0)
2:  mtlo $t1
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
    lw $t8, 60($k0)
    lw $t9, 64($k0)
    lw $gp, 68($k0)
    lw $sp, 72($k0)
    lw $ra, 76($k0)
    bnez $k1, 7f
    move $k0, $k1
    lui $k0, %hi(pv2_irq_busy)
    b 9f
    sw $zero, %lo(pv2_irq_busy)($k0)
5:  lui $k0, 0x1f80
    lhu $k0, 0x1108($k0)         /* root counter 0's target: ours? */
    andi $k1, $k1, 0x10
    xori $k0, $k0, QUIET_CYCLES
    bnez $k0, 4f
    lui $k0, 0x1f80
    beqz $k1, 9f
    addiu $k1, $zero, ~0x10
    sw $k1, 0x1070($k0)
    lui $k0, %hi(pv2_irq + PV2_IRQ_ACKNOWLEDGE)
    lw $k0, %lo(pv2_irq + PV2_IRQ_ACKNOWLEDGE)($k0) /* pv2_irq.acknowledge: any number but 0, as it was */
    nop
    sw $k1, 0($k0)
    lui $k0, %hi(pv2_quiet)
    lw $k1, %lo(pv2_quiet)($k0)
    nop
    srl $k1, $k1, 1
    bnez $k1, 6f
    sw $k1, %lo(pv2_quiet)($k0)
    lui $k0, 0x1f80
    lw $k1, 0x1074($k0)
    b 2f
    andi $k1, $k1, 0xffef
4:  lui $k1, %hi(pv2_quiet)      /* the program's own, set up in a quiet time: that ends */
    lw $k1, %lo(pv2_quiet)($k1)
    nop
    beqz $k1, 9f
    lw $k1, 0x1074($k0)
    nop
2:  ori $k1, $k1, 1
    b 0b                         /* also without a VBlank: the tick looks */
    sw $k1, 0x1074($k0)
6:  mfc0 $k0, $14                /* nothing for the original handler: back */
    nop
7:  lw $k1, 0($k0)
    nop
    srl $k1, $k1, 25
    xori $k1, $k1, 0x25          /* 0: a GTE command */
    sltiu $k1, $k1, 1
    sll $k1, $k1, 2
    addu $k0, $k0, $k1
    lui $k1, %hi(pv2_irq_k1)
    lw $k1, %lo(pv2_irq_k1)($k1)
    jr $k0
    .word 0x42000010             /* rfe */
8:  lui $k0, %hi(pv2_irq_base)
    b 1f
    lw $k0, %lo(pv2_irq_base)($k0)
9:  lui $k0, %hi(pv2_irq + PV2_IRQ_NEXT)
    lw $k0, %lo(pv2_irq + PV2_IRQ_NEXT)($k0) /* pv2_irq.next: the original handler */
1:  lui $k1, %hi(pv2_irq_k1)
    lw $k1, %lo(pv2_irq_k1)($k1)
    jr $k0
    nop
.end pv2_exc_entry

/* Threads (mmce_pipe.c pv2_thread_work): only with PV2_NEED_THREADS. The launcher writes pv2_thread_tick into pv2_tick_call, and
 * what is PV2_THREAD_CALL (payload_reloc.h) behind it, into pv2_invoke_call. */
.section .text.pv2_thread_tick,"ax",@progbits
.globl pv2_thread_tick
.ent pv2_thread_tick
pv2_thread_tick:
    addiu $sp, $sp, -64
    sw $s0, 16($sp)
    sw $s1, 20($sp)
    sw $s2, 24($sp)
    sw $s3, 28($sp)
    sw $s4, 32($sp)
    sw $s5, 36($sp)
    sw $s6, 40($sp)
    sw $s7, 44($sp)
    sw $fp, 48($sp)
    sw $ra, 60($sp)
    jal pv2_thread_work
    addiu $a1, $sp, 16
    lw $s0, 16($sp)
    lw $s1, 20($sp)
    lw $s2, 24($sp)
    lw $s3, 28($sp)
    lw $s4, 32($sp)
    lw $s5, 36($sp)
    lw $s6, 40($sp)
    lw $s7, 44($sp)
    lw $fp, 48($sp)
    lw $ra, 60($sp)
    nop
    jr $ra
    addiu $sp, $sp, 64
/* $t9: the callback. The program may destroy $s0 (packet_worker.S). */
.if . - pv2_thread_tick - 104        /* PV2_THREAD_CALL */
.error "PV2_THREAD_CALL"
.endif
    lw $t0, 0x108($zero)
    addiu $sp, $sp, -40
    lw $s1, 0($t0)
    sw $ra, 32($sp)
    sw $t9, 28($sp)
    sw $a0, 24($sp)
    jal pv2_thread_before
    sw $a1, 20($sp)
    lw $t9, 28($sp)
    lw $a0, 24($sp)
    lw $a1, 20($sp)
    jalr $t9
    nop
    jal pv2_thread_after
    move $a0, $s1
    lw $ra, 32($sp)
    nop
    jr $ra
    addiu $sp, $sp, 40
.end pv2_thread_tick

.section .bss.pv2_irq_save,"aw",@nobits
.balign 4
.globl pv2_irq_save
pv2_irq_save:
    .space 96
.if . - pv2_irq_save - BUSY
.error "BUSY"
.endif
.globl pv2_irq_busy
pv2_irq_busy:
    .space 4
.if . - pv2_irq_save - QUIET
.error "QUIET"
.endif
.globl pv2_quiet
pv2_quiet:
    .space 4
.globl pv2_irq_old
pv2_irq_old:
    .space 4
.globl pv2_irq_base
pv2_irq_base:
    .space 4
.if . - pv2_irq_save - K1
.error "K1"
.endif
pv2_irq_k1:
    .space 4

.section .note.GNU-stack,"",@progbits
