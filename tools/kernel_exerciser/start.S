# Kernel RAM exerciser entry: own stack, BSS clear, main(), then idle.
.set noreorder
.section .text.start,"ax",@progbits
.globl _start
_start:
 lui $sp,0x801f
 ori $sp,$sp,0xff00
 la $t0,__bss_start
 la $t1,__bss_end
1: beq $t0,$t1,2f
 nop
 sw $zero,0($t0)
 b 1b
 addiu $t0,$t0,4
2: jal main
 nop
3: b 3b
 nop
.globl init_pad
init_pad:
 li $t2,0xb0
 jr $t2
 li $t1,0x12
.globl start_pad
start_pad:
 li $t2,0xb0
 jr $t2
 li $t1,0x13
.globl init_card
init_card:
 li $t2,0xb0
 jr $t2
 li $t1,0x4a
.globl start_card
start_card:
 li $t2,0xb0
 jr $t2
 li $t1,0x4b
.globl bu_init
bu_init:
 li $t2,0xa0
 jr $t2
 li $t1,0x70
.globl k_open
k_open:
 li $t2,0xb0
 jr $t2
 li $t1,0x32
.globl k_read
k_read:
 li $t2,0xb0
 jr $t2
 li $t1,0x34
.globl k_write
k_write:
 li $t2,0xb0
 jr $t2
 li $t1,0x35
.globl k_close
k_close:
 li $t2,0xb0
 jr $t2
 li $t1,0x36
.globl first_file
first_file:
 li $t2,0xb0
 jr $t2
 li $t1,0x42
.globl next_file
next_file:
 li $t2,0xb0
 jr $t2
 li $t1,0x43
.globl k_erase
k_erase:
 li $t2,0xb0
 jr $t2
 li $t1,0x45
.globl k_printf
k_printf:
 li $t2,0xa0
 jr $t2
 li $t1,0x3f
.globl exit_critical
exit_critical:
 li $a0,2
 syscall 0
 jr $ra
 nop
