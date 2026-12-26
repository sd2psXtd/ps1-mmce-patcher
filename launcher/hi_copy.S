/* Last step of the launcher (main.c start_boot): copied to 0x801ff000 and run
 * from there, so position independent and without stack. a0 = parameter
 * block {dst, src, bytes, bss, bss_bytes, entry, gp, sp, start, end, ..., 0, 0, a0-a3, t8}.
 * Moves the text if it was staged (overlapping copy, either direction), clears
 * the BSS and every range (whole words), flushes the I-cache (BIOS A0h:44h) and
 * enters the game, or the module starter that brings the rest of it (pack.c load_packed). */
.set noreorder
.section .text
.globl hi_copy
.globl hi_copy_end
hi_copy:
 lw $s0,0($a0)
 lw $s1,4($a0)
 lw $s2,8($a0)
 lw $s3,12($a0)
 lw $s4,16($a0)
 lw $s5,20($a0)
 lw $s6,24($a0)
 lw $s7,28($a0)
 beq $s0,$s1,4f
 sltu $t0,$s0,$s1
 beq $t0,$zero,2f
 nop
 move $t1,$s0              /* dst below src: forward */
 move $t2,$s1
 addu $t3,$s1,$s2
1: beq $t2,$t3,4f
 nop
 lw $t4,0($t2)
 addiu $t2,$t2,4
 sw $t4,0($t1)
 b 1b
 addiu $t1,$t1,4
2: addu $t1,$s0,$s2        /* dst above src: backward */
 addu $t2,$s1,$s2
3: beq $t2,$s1,4f
 nop
 addiu $t2,$t2,-4
 lw $t4,0($t2)
 addiu $t1,$t1,-4
 b 3b
 sw $t4,0($t1)
4: addu $t3,$s3,$s4
5: beq $s3,$t3,6f
 nop
 sb $zero,0($s3)
 b 5b
 addiu $s3,$s3,1
6: lw $t0,32($a0)          /* the ranges */
 lw $t1,36($a0)
 beq $t0,$zero,8f
 addiu $a0,$a0,8
7: sltu $t2,$t0,$t1
 beq $t2,$zero,6b
 nop
 sw $zero,0($t0)
 b 7b
 addiu $t0,$t0,4
8: addiu $s3,$a0,32       /* behind the ranges */
 lui $t0,0x8020
 addiu $t1,$t0,-0x1000
 sltu $t1,$s5,$t1
 beq $t1,$zero,9f          /* the module starter begins at 0x801ff000: the word below would be in it */
 addiu $t1,$t0,-0x448      /* the BIOS leaves its old stack, with addresses in it: Cheesy walks */
 sw $t1,-0x45c($t0)        /* a list without an end until it meets a word with bit 19 */
9:
 li $t2,0xa0
 jalr $t2
 li $t1,0x44
 lw $a0,0($s3)
 lw $a1,4($s3)
 lw $a2,8($s3)
 lw $a3,12($s3)
 lw $t8,16($s3)
 move $t9,$s5
 move $gp,$s6
 move $sp,$s7
 move $fp,$sp              /* what the BIOS leaves in the registers a program must not use, but does: CyberSpeed */
 lui $s0,0xa001            /* stores a number where s1, never set, points to */
 addiu $s0,$s0,-0x4790
 move $s1,$zero
 move $s2,$zero
 move $s3,$zero
 move $s4,$zero
 move $s5,$zero
 move $s6,$zero
 lui $s7,0xbfc0
 ori $s7,$s7,0x702c
 jr $t9
 move $ra,$zero
hi_copy_end:
