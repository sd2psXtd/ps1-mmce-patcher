/* From the Crash 2 proof of concept's idle_poll.S: calls cd_idle_poll on every
 * pass while IRQs are enabled (not only while a CdRead is pending), so the
 * C side also serves streams and keeps its VBlank anchor fresh.
 * Called from the SDK VSync foreground wait, replacing lw v0,16(sp); nop.
 * Preserve every live caller-saved integer register and HI/LO. The original
 * loop owns all timing/timeout/IRQ policy. Never run a wire read from an IRQ. */
.abicalls
.option pic0
.set noreorder
.set noat
.section .text.cd_idle_poll_thunk,"ax",@progbits
.globl cd_idle_poll_thunk
.ent cd_idle_poll_thunk
cd_idle_poll_thunk:
    mfc0 $v0,$12
    nop
    andi $v0,$v0,1
    beqz $v0,2f
    nop
    addiu $sp,$sp,-112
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
    lw $at,16($sp)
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
    addiu $sp,$sp,112
2:
    lw $v0,16($sp)
    jr $ra
    nop
.end cd_idle_poll_thunk

/* Entry of a CdRead-loaded module with segments outside its text (redirect
 * flags STUB): its entry stub jumps here with t8 = redirect entry index and
 * every other register as the module's caller left it (a0/a1 argc/argv, ra,
 * sp, gp). The resident that served the module installs the segments and
 * restores the entry words (pv2_entry_install_c), then the module starts. A
 * failed install stalls here (the module must not run without its resident). */
.section .text.pv2_entry_install,"ax",@progbits
.globl pv2_entry_install
.ent pv2_entry_install
pv2_entry_install:
    addiu $sp,$sp,-48
    sw $a0,16($sp)
    sw $a1,20($sp)
    sw $a2,24($sp)
    sw $a3,28($sp)
    sw $ra,32($sp)
    sw $gp,36($sp)
    sw $v0,40($sp)
    sw $v1,44($sp)
    addiu $a1,$sp,32
    jal pv2_entry_install_c
    move $a0,$t8
    move $t9,$v0
    lw $a0,16($sp)
    lw $a1,20($sp)
    lw $a2,24($sp)
    lw $a3,28($sp)
    lw $ra,32($sp)
    lw $gp,36($sp)
    lw $v0,40($sp)
    lw $v1,44($sp)
    addiu $sp,$sp,48
3:
    beqz $t9,3b
    nop
    jr $t9
    nop
.end pv2_entry_install
