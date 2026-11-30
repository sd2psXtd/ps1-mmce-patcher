/* SPDX-License-Identifier: MIT
 *
 * Kernel installer for stub modules (redirect flags PV2_REDIRECT_STUB).
 *
 * A module whose resident needs segments outside its text (kernel RAM, its
 * stack window) is loaded by the game with CdRead; its entry jumps to a stub
 * that loads the word at PV2_KI_CELL (this installer's entry) and jumps there
 * with t8 = its redirect entry index. The installer is one fixed blob in
 * reserved kernel RAM that no image's resident or segments ever use, written
 * by the launcher with everything it needs (ki_params), so it works whichever
 * image served the module's reads. It reads the module's segments from the
 * pack (blocking READ_AT at the default SIO rate: module starts only),
 * copies the per-boot values in, restores the exception vector the launcher
 * found (no resident's VBlank hook survives the switch; the module hooks it
 * again in CdInit), restores the module's entry words and continues at the
 * entry with the module's registers. The serving resident publishes in
 * PV2_KI_CELL + 4 whether the module may return to it (its pieces are clear of
 * the module's segments); otherwise the return address becomes a halt loop in
 * the stub (the loader may be partly overwritten). A failed install stalls.
 *
 * Built alone (payload/build.py: kinstall.bin, linked at PV2_KI_BASE).
 */
#include <stdint.h>
#include "kinstall.h"

#define R8(a) (*(volatile uint8_t *)(uintptr_t)(a))
#define R16(a) (*(volatile uint16_t *)(uintptr_t)(a))
#define R32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define DATA R8(0xbf801040)
#define STAT R32(0xbf801044)
#define MODE R16(0xbf801048)
#define CTRL R16(0xbf80104a)
#define BAUD R16(0xbf80104e)
#define ISTAT R32(0xbf801070)

__attribute__((section(".ki_params"))) volatile struct pv2_ki_params ki_params;

static void wait_us(uint32_t us) {
    uint32_t loops = us * 12u;
    __asm__ volatile(".set push\n\t.set noreorder\n1:\n\taddiu %0,%0,-1\n\tbnez %0,1b\n\tnop\n\t.set pop" : "+r"(loops) :: "memory");
}
/* Transport errors are sticky (err): a transaction checks once at its end. */
static int err;
volatile uint32_t ki_fail;   /* last failure: step << 24 | detail (diagnostics) */
__attribute__((noinline)) static void wait_status(uint32_t mask, uint32_t expected) {
    for (uint32_t i = 0; i < 100000u; ++i) if ((STAT & mask) == expected) return;
    err = 1;
}
static uint16_t saved_mode, saved_baud, saved_ctrl;
__attribute__((noinline)) static void deselect(void) {
    CTRL = 0; wait_us(100);
    ISTAT = ~UINT32_C(0x80); CTRL = 0x10;
    MODE = saved_mode; BAUD = saved_baud; CTRL = (uint16_t)(saved_ctrl & ~0x50u);
}
/* One byte, ACK checked (every field of a READ_AT/POLL exchange is ACKed). */
__attribute__((noinline)) static uint32_t xfer(uint32_t tx) {
    wait_status(0x80, 0);
    CTRL |= 0x10;
    wait_status(1, 1);
    DATA = (uint8_t)tx;
    wait_status(2, 2);
    uint32_t rx = DATA;
    if (STAT & 8) err = 1;
    wait_status(0x200, 0x200); wait_status(0x80, 0);
    wait_us(3);
    return rx;
}
__attribute__((noinline)) static void put(uint32_t v) { if (xfer(v)) err = 1; }   /* the device answers 0 */
/* Payload bytes (mmce_pipe.c receive_pipelined): RX-paced two-byte pipeline,
 * no ACK per byte; the ACK line settles at the block's end. */
static void receive(uint8_t *dst, uint32_t length) {
    uint32_t sent = 1, done = 0;
    CTRL |= 0x10;
    wait_status(1, 1); DATA = 0;
    while (done < length && !err) {
        wait_status(2, 2);
        uint32_t state = STAT;
        if (state & 8) err = 1;
        if (sent < length && (state & 1)) { DATA = 0; ++sent; }
        dst[done++] = DATA;
        if (sent < length && sent == done) { wait_status(1, 1); DATA = 0; ++sent; }
    }
    wait_us(8);
    for (uint32_t spins = 0, quiet = 0; quiet < 32u; ++spins) {
        if (STAT & 0x80) quiet = 0; else ++quiet;
        if (spins > 100000u) { err = 1; break; }
    }
}
/* MFS1 header at the default rate: 0x81 0x28 command -> 0x5A, reserved -> 0x00. */
__attribute__((noinline)) static void begin(uint32_t command) {
    saved_mode = MODE; saved_baud = BAUD; saved_ctrl = CTRL;
    CTRL = 0x40; MODE = 0x0d; BAUD = 0x88; CTRL = 0;
    wait_us(100); CTRL = (uint16_t)(0x1003u | (ki_params.slot ? 0x2000u : 0)); wait_us(30);
    xfer(0x81); xfer(0x28);
    if (xfer(command) != 0x5a) err = 1;
    put(0);
}
/* READ_AT (0x14) of n <= 2048 pack bytes, POLL (0x0D) while BUSY; blocks:
 * sequence, length, bytes, "more"; or a COMPLETE footer. 0 = all n bytes. */
static int pack_read(uint32_t offset, uint8_t *dst, uint32_t n) {
    uint32_t total = 0, sequence = 0, blocks = (n + 255u) / 256u, last = n - (blocks - 1u) * 256u, polls = 0;
    err = 0;
    begin(0x14); put(ki_params.pack_fd);
    put(offset >> 24); put(offset >> 16); put(offset >> 8); put(offset);
    put(blocks >> 8); put(blocks); put(last >> 8); put(last);
    uint32_t status = xfer(0);
    while (!err) {
        if (status == 0xf0) {
            deselect();
            if (++polls > 20000u) return -1;
            begin(0x0d); put(0);
            status = xfer(0);
        } else if (status == 0x01) {
            uint32_t seq = xfer(0) << 8; seq |= xfer(0);
            uint32_t len = xfer(0) << 8; len |= xfer(0);
            if (seq != sequence || !len || total + len > n) break;
            receive(dst + total, len);
            total += len; ++sequence;
            if (!xfer(0)) {   /* no further block ready yet: done, or POLL again */
                deselect();
                if (err || total == n) return err;
                begin(0x0d); put(0);
            }
            status = xfer(0);
        } else if (status == 0x02) {
            uint32_t result = xfer(0);
            for (int i = 0; i < 4; ++i) xfer(0);
            deselect();
            return err || result || total != n;
        } else break;
    }
    deselect();
    ki_fail = 0x01000000u | (status & 0xffu) << 16 | (total & 0xffffu);
    return -1;
}
static int read_all(uint32_t offset, uint8_t *dst, uint32_t n) {
    for (uint32_t at = 0; at < n; at += 2048u)
        if (pack_read(offset + at, dst + at, n - at < 2048u ? n - at : 2048u)) return -1;
    return 0;
}
static void fixup(uint32_t at, uint32_t size, const volatile uint32_t *src, uint32_t off, uint8_t *dst, uint32_t len) {
    for (uint32_t i = 0; at && i < size; ++i)
        if (at + i >= off && at + i < off + len) dst[at + i - off] = ((const volatile uint8_t *)src)[i];
}
static void flush_cache(void) {
    register uint32_t r9 __asm__("$9") = 0x44;
    __asm__ volatile("li $10,0xa0\n\tjalr $10\n\tnop" : "+r"(r9) :: "$1", "$2", "$3", "$4", "$5", "$6", "$7", "$8",
                     "$10", "$11", "$12", "$13", "$14", "$15", "$24", "$25", "$31", "memory");
}

static uint32_t install(uint32_t index, uint32_t *ra_slot);
uint32_t pv2_ki_install(uint32_t index, uint32_t *ra_slot) {
    uint32_t sr, off;
    __asm__ volatile("mfc0 %0,$12\n\tnop" : "=r"(sr));
    off = sr & ~1u;
    __asm__ volatile("mtc0 %0,$12\n\tnop\n\tnop" :: "r"(off) : "memory");
    uint32_t pc0 = install(index, ra_slot);
    __asm__ volatile("mtc0 %0,$12\n\tnop\n\tnop" :: "r"(sr) : "memory");
    return pc0;
}
static uint32_t install(uint32_t index, uint32_t *ra_slot) {
    uint32_t hdr[8], seg[1u + 2u * PV2_KI_SEGS];
    ki_fail = 0x02000000u | index;
    if (index >= PV2_KI_ENTRIES) return 0;
    const volatile struct pv2_ki_entry *e = &ki_params.e[index];
    ki_fail = 0x03000000u | index;
    if (!e->pack_offset && !e->config_off) return 0;
    if (read_all(e->pack_offset, (uint8_t *)hdr, sizeof hdr)) { ki_fail |= 0x00100000u; return 0; }
    ki_fail = 0x04000000u | hdr[7];
    if (read_all(e->pack_offset + 2048u + hdr[7], (uint8_t *)seg, sizeof seg) || !seg[0] || seg[0] >= PV2_KI_SEGS) return 0;
    ki_fail = 0x05000000u | seg[0];
    uint32_t pc0 = hdr[4], jump = R32(pc0);
    if (ki_params.vector[0])
        for (uint32_t i = 0; i < 4; ++i) R32(0x80000080u + 4u * i) = ki_params.vector[i];
    for (uint32_t k = 0, off = 2048u + hdr[7] + sizeof seg; k < seg[0]; ++k) {
        uint8_t *to = (uint8_t *)(uintptr_t)seg[1u + 2u * k];
        uint32_t len = seg[2u + 2u * k];
        if (read_all(e->pack_offset + off, to, len)) { ki_fail = 0x06000000u | k; return 0; }
        fixup(e->config_off, sizeof ki_params.config, ki_params.config, off, to, len);
        fixup(e->session_off, sizeof ki_params.session, ki_params.session, off, to, len);
        off += len;
    }
    R32(pc0) = seg[1u + 2u * (PV2_KI_SEGS - 1u)]; R32(pc0 + 4u) = seg[2u + 2u * (PV2_KI_SEGS - 1u)];
    if (!R32(PV2_KI_CELL + 4u)) {   /* the loader may be overwritten: no return into it */
        uint32_t stub = (pc0 & 0xf0000000u) | ((jump & 0x03ffffffu) << 2);
        R32(stub) = 0x1000ffffu; R32(stub + 4u) = 0;
        *ra_slot = stub;
    }
    flush_cache();
    return pc0;
}

/* Entry (PV2_KI_CELL holds its address): t8 = redirect entry index. */
__asm__(".section .text.ki_entry,\"ax\",@progbits\n"
        ".globl pv2_ki_entry\n"
        ".set push\n.set noreorder\n.set noat\n"
        "pv2_ki_entry:\n"
        "  addiu $sp,$sp,-48\n"
        "  sw $a0,16($sp)\n  sw $a1,20($sp)\n  sw $a2,24($sp)\n  sw $a3,28($sp)\n"
        "  sw $ra,32($sp)\n  sw $gp,36($sp)\n  sw $v0,40($sp)\n  sw $v1,44($sp)\n"
        "  addiu $a1,$sp,32\n"
        "  jal pv2_ki_install\n"
        "  move $a0,$t8\n"
        "  move $t9,$v0\n"
        "  lw $a0,16($sp)\n  lw $a1,20($sp)\n  lw $a2,24($sp)\n  lw $a3,28($sp)\n"
        "  lw $ra,32($sp)\n  lw $gp,36($sp)\n  lw $v0,40($sp)\n  lw $v1,44($sp)\n"
        "  addiu $sp,$sp,48\n"
        "3: beqz $t9,3b\n  nop\n"
        "  jr $t9\n  nop\n"
        ".set pop\n");
