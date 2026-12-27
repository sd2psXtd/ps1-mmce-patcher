/* SPDX-License-Identifier: MIT */
/*
 * int burst_rx(uint32_t *data, uint32_t bytes, uint32_t seed, unsigned speed);
 *
 * One piece of a READ_SECTORS_BURST answer (sd2psx doc/ps1-mmce-burst.md), after
 * its status byte: the data and two checksum words, then the /ACK that ends it.
 * speed: bits 0-11 the reload, 12-15 the clock mode; its bits 12, 13: a zero word comes
 * first, which the card's sums leave out.
 * The card is selected, interrupts and DMA are off. The reload before the call is restored.
 * Returns 0 if the two words are a and b, where a starts at seed and every data
 * word w does a += w, b += a, and the /ACK came. bytes: a multiple of 4, at least 16.
 * Wrong sums return at once: a card that missed clock pulses waits for them and never sends
 * the /ACK (it took 7 ms per bad piece, half a frame).
 *
 * The PS1's receiver takes a phantom bit, without an SCK pulse, if SCK pauses
 * for exactly one bit between two bytes. No pause, and pauses of two bits or
 * more, are fine (measured at reload 4 to 0a).
 *
 * So a byte has to be written between TXRDY and the end of the byte in the shifter, a window of one byte's
 * time: 8 * reload CPU cycles, 24 at reload 3. A status read costs 5, and to wait for TXRDY before each byte
 * takes too long there. So only one byte of four waits for it, 6 to 13 cycles into its window, and the
 * other three keep that place: each is written 8 * reload cycles after the one before it.
 * Four bytes are taken by one 32-bit read. Word g is read after 4g + 7 bytes were written: at least 4g + 5
 * have arrived, and the FIFO never holds more than seven.
 *
 * A cache miss is enough to be late, and a miss loads only from that word to the end of its
 * line. So all of it runs once before, with the buffer in place of SIO0.
 *
 * a0 data  a1 bytes left, below 0: only the last byte is left to write  a2 a  v1 b  t0 SIO0 or the buffer  t1 status
 * t2 SIO0  t4 word  t5 bytes to write without a look, less one  t7 rounds of the wait between them, and 3  at rounds left  t8 reload before  t9 t3 v0 data, bytes, seed for the second pass
 */
.abicalls
.option pic0
.set noreorder
.set noat

.section .text.burst_rx,"ax",@progbits
.balign 4
.globl burst_rx
.type burst_rx, @function
.ent burst_rx
burst_rx:
    lui   $t2, 0xbf80
    ori   $t2, $t2, 0x1040
    lhu   $t8, 14($t2)                      /* BAUD */
    lhu   $t1, 10($t2)                      /* CTRL: clear the latched /ACK */
    andi  $at, $a3, 0xfff
    sh    $at, 14($t2)
    sll   $t7, $at, 2
    ori   $t1, $t1, 0x10
    sh    $t1, 10($t2)
    move  $t9, $a0
    move  $t3, $a1
    move  $v0, $a2
    li    $t1, 0x205                        /* room, all sent, /ACK seen and gone */
    sw    $t1, 4($a0)
    move  $t0, $a0
    addiu $a0, $a0, 8
    li    $a1, 4
1:  move  $v1, $zero
    sb    $zero, 0($t0)                     /* shifts at once: the second one a quarter of a byte later */
    li    $t5, 4
    b     4f
    srl   $at, $t7, 2
2:  lw    $t1, 4($t0)
3:  addiu $at, $t7, -8                      /* less the 10 cycles of the work below */
    andi  $t1, $t1, 1                       /* room for a byte */
    beqz  $t1, 2b
    li    $t5, 2
    sb    $zero, 0($t0)
    lw    $t4, 0($t0)                       /* four bytes, the oldest lowest */
    beqz  $a1, 9f
    addiu $a1, $a1, -4
    addu  $a2, $a2, $t4
    addu  $v1, $v1, $a2
    sw    $t4, 0($a0)
    b     4f
    addiu $a0, $a0, 4
9:  xor   $a2, $a2, $t4                     /* the first word after the data */
    move  $t5, $zero
4:  bnez  $at, 4b                           /* 2 cycles a round, 6 for the rest */
    addiu $at, $at, -1
    sb    $zero, 0($t0)
    addiu $t5, $t5, -1
    bgez  $t5, 4b
    addiu $at, $t7, -3
    bgez  $a1, 3b
    lw    $t1, 4($t0)
5:  lw    $t1, 4($t0)                       /* all sent, which comes up to one bit before the byte is in: a byte's time more */
    move  $a0, $t9
    andi  $t1, $t1, 4
    beqz  $t1, 5b
    move  $a1, $t3
6:  bnez  $at, 6b
    addiu $at, $at, -1
    bne   $t0, $t9, 6f
    lw    $t4, 0($t0)
    move  $a2, $v0                          /* now the real one */
    b     1b
    move  $t0, $t2
6:  andi  $at, $a3, 0x3000
    beqz  $at, 7f
    subu  $v1, $v1, $t4
    subu  $v1, $v1, $v0                     /* the zero word added a, still the seed, to b */
7:  lw    $t1, 4($t0)
    or    $v0, $a2, $v1
    bnez  $v0, 9f
    li    $t5, 0x4000
8:  andi  $t1, $t1, 0x280                   /* the end of the /ACK, some ms at most */
    xori  $v0, $t1, 0x200
    beqz  $v0, 9f
    lw    $t1, 4($t0)
    bnez  $t5, 8b
    addiu $t5, $t5, -1
9:  jr    $ra
    sh    $t8, 14($t0)
.end burst_rx
.size burst_rx, . - burst_rx
.section .note.GNU-stack,"",@progbits
