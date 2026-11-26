.abicalls
.option pic0
.set noreorder
.section .text.worker_bios_start_pad,"ax",@progbits
.globl worker_bios_start_pad
.ent worker_bios_start_pad
worker_bios_start_pad:
 addiu $t2,$zero,0xb0
 jr $t2
 addiu $t1,$zero,0x13
.end worker_bios_start_pad
.section .text.worker_bios_enqueue,"ax",@progbits
.globl worker_bios_enqueue
.ent worker_bios_enqueue
worker_bios_enqueue:
 addiu $t2,$zero,0xc0
 jr $t2
 addiu $t1,$zero,2
.end worker_bios_enqueue
.section .text.worker_bios_dequeue,"ax",@progbits
.globl worker_bios_dequeue
.ent worker_bios_dequeue
worker_bios_dequeue:
 addiu $t2,$zero,0xc0
 jr $t2
 addiu $t1,$zero,3
.end worker_bios_dequeue
.section .text.worker_invoke_callback,"ax",@progbits
.globl worker_invoke_callback
.ent worker_invoke_callback
worker_invoke_callback:
 addiu $sp,$sp,-24
 sw $ra,16($sp)
 sw $gp,20($sp)
 move $t9,$a0
 move $a0,$a1
 lui $gp,%hi(mmce_game_gp)
 lw $gp,%lo(mmce_game_gp)($gp)
 jalr $t9
 move $a1,$a2
 lw $ra,16($sp)
 lw $gp,20($sp)
 jr $ra
 addiu $sp,$sp,24
.end worker_invoke_callback
