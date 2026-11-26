/* Staged boot EXE start (main.c start_staged): copied to 0x801ff000 and run
 * from there, so position independent and without stack. a0 = parameter
 * block {dst, src, bytes, bss, bss_bytes, entry, gp, sp}. Moves the text
 * (overlapping copy, either direction), clears the BSS, flushes the
 * I-cache (BIOS A0h:44h) and enters the game like start_game. */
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
6: li $t2,0xa0
 jalr $t2
 li $t1,0x44
 move $t9,$s5
 move $gp,$s6
 move $sp,$s7
 move $fp,$zero
 move $ra,$zero
 jr $t9
 nop
hi_copy_end:
