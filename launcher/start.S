.set noreorder
.section .text.start,"ax",@progbits
.globl _start
_start:
 mtc0 $zero,$12
 mtc0 $zero,$7
 nop
 nop
 lui $sp,0x801f
 ori $sp,$sp,0xf000
 la $t0,__bss_start
 la $t1,__bss_end
1: beq $t0,$t1,2f
 nop
 sw $zero,0($t0)
 b 1b
 addiu $t0,$t0,4
2: jal launcher_main
 nop
3: b 3b
 nop
.globl bios_flush_cache
bios_flush_cache:
 li $t1,0x44
 li $t2,0xa0
 jr $t2
 nop
.globl start_game
start_game:
 move $t9,$a0
 move $gp,$a1
 move $sp,$a2
 move $fp,$zero
 move $ra,$zero
 jr $t9
 nop
