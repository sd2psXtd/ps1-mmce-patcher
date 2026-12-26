/* Return address of a module that may return to the boot EXE (payload/starter.c):
 * the module starter, read onto the stack again, puts back what the boot EXE's
 * resident had outside the boot EXE, over this resident, and continues at the
 * caller. v0 and v1 are the module's result. */
#include "starter.h"
.set noreorder
.set noat
.section .text.pv2_back,"ax",@progbits
.globl pv2_back
.ent pv2_back
pv2_back:
    addiu $sp, $sp, -(PV2_STARTER_MAX + 32)
    sw $v0, 16($sp)
    sw $v1, 20($sp)
    jal pv2_back_load
    addiu $a0, $sp, 32
    lui $a0, %hi(pv2_notes)
    addiu $a0, $a0, %lo(pv2_notes)
    addiu $t9, $sp, 32 + PV2_STARTER_RETURN
    jr $t9
    nop
.end pv2_back

/* LoadExec(name, stack base, offset), the way in: a program may have its stack in the scratchpad (Grudge Warriors), where
 * what is needed here (the module starter) has no room. The new program's stack is free. */
.section .text.pv2_load_exec,"ax",@progbits
.globl pv2_load_exec
.ent pv2_load_exec
pv2_load_exec:
    srl $t0, $sp, 24
    addiu $t0, $t0, -0x1f
    bnez $t0, 1f
    move $t0, $sp
    addu $sp, $a1, $a2
    addiu $sp, $sp, -32
    sw $ra, 24($sp)
    jal pv2_load_program
    sw $t0, 28($sp)
    lw $ra, 24($sp)
    lw $sp, 28($sp)
    jr $ra
    nop
1:  j pv2_load_program
    nop
.end pv2_load_exec
