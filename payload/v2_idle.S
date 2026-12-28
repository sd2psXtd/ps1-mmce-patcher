/* From the Crash 2 proof of concept's idle_poll.S: calls cd_idle_poll on every
 * pass while IRQs are enabled (not only while a CdRead is pending), so the
 * C side also serves streams and keeps its VBlank anchor fresh.
 * Called from the SDK VSync foreground wait, replacing lw v0,16(sp); nop.
 * Preserve every live caller-saved integer register and HI/LO. The original
 * loop owns the IRQ policy. Never run a wire read from an IRQ.
 * The loop counts its passes down (16(sp), 0x8000 or n * 0x8000) and gives up
 * at the end. One pass with this call takes as long as about 14 of the
 * original (478 against 33 cycles), so IDLE_PASSES more are taken off here:
 * Rayman waits 200 times while the BIOS swallows every VBlank (InitCARD,
 * StartPAD) and lives on this timeout, 0.5 s a time instead of 0.03 s. */
#define IDLE_PASSES 12
.abicalls
.option pic0
.set noreorder
.set noat
.section .text.cd_idle_poll_thunk,"ax",@progbits
.globl cd_idle_poll_thunk
.ent cd_idle_poll_thunk
cd_idle_poll_thunk:
#ifndef MMCE_STREAM
    sll $v0,$sp,3       /* a stack in the scratchpad (0x1f8....): no room for us there (Asterix: Mega Madness has its */
    bltz $v0,2f         /* film decoder's tables below it) */
#endif
    mfc0 $v0,$12
    nop
    andi $v0,$v0,1
    beqz $v0,2f
#ifdef MMCE_STREAM
    /* Not the stack that CdInit was called on: a task of the program with a few hundred bytes (Mortal Kombat Mythologies: 0x420 for each
     * object, the next one's pointers below it), or the scratchpad. We need some 400, so then the poll has the stack of the VBlank step,
     * with interrupts off like that. */
    lui $v0,%hi(pv2_main_stack)
    lw $v0,%lo(pv2_main_stack)($v0)
    nop
    subu $v0,$v0,$sp
    addiu $v0,$v0,0x1000
    sltiu $v0,$v0,0x7000
    bnez $v0,1f
    move $v0,$sp
    mfc0 $v0,$12
    nop
    xori $v0,$v0,1
    mtc0 $v0,$12
    nop
    nop
    lui $k0,%hi(pv2_irq)
    lw $k0,%lo(pv2_irq)($k0)
    move $v0,$sp
    beqz $k0,1f             /* no VBlank step in this program */
    nop
    move $sp,$k0
1:  addiu $sp,$sp,-112
    sw $v0,96($sp)
#else
    nop
    addiu $sp,$sp,-112
#endif
    sw $at,16($sp)
    sw $v1,20($sp)
    sw $a0,24($sp)
    sw $a1,28($sp)
    sw $a2,32($sp)
    sw $a3,36($sp)
    sw $t0,40($sp)
    sw $t1,44($sp)
    sw $t2,48($sp)
    sw $t3,52($sp)
    sw $t4,56($sp)
    sw $t5,60($sp)
    sw $t6,64($sp)
    sw $t7,68($sp)
    sw $t8,72($sp)
    sw $t9,76($sp)
    sw $gp,80($sp)
    sw $ra,84($sp)
    mfhi $v0
    nop
    sw $v0,88($sp)
    mflo $v0
    nop
    sw $v0,92($sp)
    /* Derive counter from the guarded helper's repeated LUI/LW pair.
       ra=helper+0x30, counter instructions=helper+0x0c/+0x10. */
    lw $a1,-36($ra)
    lw $v0,-32($ra)
    sll $a1,$a1,16
    sll $v0,$v0,16
    sra $v0,$v0,16
    jal cd_idle_poll
    addu $a1,$a1,$v0
    lw $v0,88($sp)
    nop
    mthi $v0
    lw $v0,92($sp)
    nop
    mtlo $v0
#ifdef MMCE_STREAM
    lw $at,96($sp)
    nop
#else
    addiu $at,$sp,112
#endif
    lw $v0,16($at)          /* the wait's pass count */
    nop
    addiu $v0,$v0,-IDLE_PASSES
    bltz $v0,1f
    nop
    sw $v0,16($at)
1:  lw $at,16($sp)
    lw $v1,20($sp)
    lw $a0,24($sp)
    lw $a1,28($sp)
    lw $a2,32($sp)
    lw $a3,36($sp)
    lw $t0,40($sp)
    lw $t1,44($sp)
    lw $t2,48($sp)
    lw $t3,52($sp)
    lw $t4,56($sp)
    lw $t5,60($sp)
    lw $t6,64($sp)
    lw $t7,68($sp)
    lw $t8,72($sp)
    lw $t9,76($sp)
    lw $gp,80($sp)
    lw $ra,84($sp)
#ifdef MMCE_STREAM
    mfc0 $v0,$12
    lw $sp,96($sp)
    ori $v0,$v0,1
    mtc0 $v0,$12
    nop
    nop
2:
#else
    addiu $sp,$sp,112
2:
#endif
    lw $v0,16($sp)
    jr $ra
    nop
.end cd_idle_poll_thunk

/* A pad or card transfer is going on: a selection (2), or the SIO interrupt armed by the BIOS card driver (0x80). Or
 * the BIOS has a sector of a card to read (2) or to write (4), a byte for each card: it begins with
 * that in the next VBlank, needs 9 ms and must be done before the one after, when the program looks at the pads. After a tick
 * of ours there was not enough time left (Need for Speed III: "save failed"). A program that stops the card
 * driver (StopCARD) in the middle of that leaves the state as it is for good, so the state counts only while the
 * driver runs: a word of the BIOS 0xac before it, 0 or 1. The launcher corrects the
 * addresses, which are those of all but the first BIOS versions. */
.section .text.pv2_bus_taken,"ax",@progbits
.globl pv2_bus_taken
.ent pv2_bus_taken
pv2_bus_taken:
    lui $v1,0xbf80
    lhu $v0,0x104a($v1)
    lhu $v1,0x1074($v1)
.globl pv2_card_state
pv2_card_state:
    lhu $a0,0x7568($zero)
    lw $a1,0x7568-0xac($zero)
    andi $v0,$v0,2
    andi $v1,$v1,0x80
    andi $a0,$a0,0x606
    negu $a1,$a1
    and $a0,$a0,$a1
    or $v0,$v0,$v1
    jr $ra
    or $v0,$v0,$a0
.end pv2_bus_taken

