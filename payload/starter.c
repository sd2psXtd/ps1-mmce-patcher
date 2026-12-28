/* SPDX-License-Identifier: MIT
 *
 * Module starter. A module whose resident does not fit its own text has
 * segments (kernel RAM, its stack window) that a CdRead of its file does not
 * bring. This small program brings them. It is position independent, runs on the
 * stack and has three entries:
 *
 *   first entry     the game loaded the module and jumped to it. The module's first
 *                   two words jump here, to a copy somewhere in the module's text.
 *                   It copies itself onto the stack. What it covers in the text is one
 *                   more segment. The segments are read, the two words put back,
 *                   and the module starts.
 *   by name         the LoadExec replacement (mmce_pipe.c pv2_load_exec) reads
 *                   a copy onto the stack: also the rest of the text (where the
 *                   caller's own resident is, or all from a failed read on), and
 *                   what BIOS Exec does.
 *   return          the module returned (v2_back.S reads a copy onto the stack).
 *
 * Everything is read from the card with READ_AT in pieces of 256 bytes, every byte
 * acknowledged, at the rate the launcher measured; a failed piece is asked
 * for again, slower. The exception vector is the one the launcher found (no
 * resident's VBlank hook survives; the module hooks it again in CdInit).
 *
 * The segments may replace the resident of the program that loaded the module. The
 * pieces of the boot EXE's and of the modules' that start programs are in the pack,
 * those outside the program's own text (code only, the data is in the text). A
 * module may return if such a resident is found at the start, by the sum over
 * those places (a loader's, which has its data there too, by its config alone): they are read again, and the exception vector and the jump at the
 * module's entry come back. If none is, the module's return address is a halt loop.
 *
 * Built alone (payload/build.py build_starter: absolute jumps become branches,
 * any other address of its own stops the build).
 */
#include <stdint.h>
#include "starter.h"

struct sio { volatile uint8_t data; uint8_t pad[3]; volatile uint32_t stat; volatile uint16_t mode, ctrl, pad2, baud;
             uint32_t others[8]; volatile uint32_t istat; };
/* Bases the compiler cannot see through: it then uses offsets from one register
 * instead of building every address again (this blob is all about size). */
#define OPAQUE(type, address) (__extension__({ type *p_ = (type *)(address); __asm__("" : "+r"(p_)); p_; }))
#define R32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define NOINLINE __attribute__((noinline)) static

NOINLINE void wait_us(uint32_t us) {
    uint32_t loops = us * 12u;
    __asm__ volatile(".set push\n\t.set noreorder\n1:\n\taddiu %0,%0,-1\n\tbnez %0,1b\n\tnop\n\t.set pop" : "+r"(loops) :: "memory");
}
/* Transport errors are sticky: a piece checks once at its end. */
struct link { const volatile struct pv2_starter_params *p; uint32_t err, baud; };
NOINLINE void wait_status(struct link *link, uint32_t mask, uint32_t expected) {
    for (uint32_t i = 100000u; !link->err; link->err = !--i)
        if ((OPAQUE(struct sio, 0xbf801040u)->stat & mask) == expected) return;
}
/* One byte, its ACK awaited. */
NOINLINE uint32_t xfer(struct link *link, uint32_t tx) {
    struct sio *sio = OPAQUE(struct sio, 0xbf801040u);
    wait_status(link, 0x81, 1);
    sio->ctrl |= 0x10;
    sio->data = (uint8_t)tx;
    wait_status(link, 2, 2);
    uint32_t rx = sio->data;
    wait_status(link, 0x280, 0x200);
    wait_us(2);
    return rx;
}
NOINLINE void deselect(void) {
    struct sio *sio = OPAQUE(struct sio, 0xbf801040u);
    sio->ctrl = 0; sio->baud = 0x88; wait_us(100);   /* the rate of controllers and memory cards */
    sio->istat = ~UINT32_C(0x80);
}
/* 0x81 0x28 command -> 0x5A, then bytes `from` to `to` of the words w, highest
 * byte of a word first, each answered with 0; the answer, 0 if anything else came. */
NOINLINE uint32_t request(struct link *link, uint32_t command, const uint32_t *w, uint32_t from, uint32_t to) {
    struct sio *sio = OPAQUE(struct sio, 0xbf801040u);
    sio->ctrl = 0x40; sio->mode = 0x0d; sio->baud = (uint16_t)link->baud; sio->ctrl = 0;
    wait_us(100); sio->ctrl = (uint16_t)link->p->select; wait_us(30);
    xfer(link, 0x81); xfer(link, 0x28);
    uint32_t bad = xfer(link, command) ^ 0x5au;
    for (; from < to; ++from) bad |= xfer(link, ((const uint8_t *)w)[from ^ 3u]);
    command = xfer(link, 0);
    return bad ? 0 : command;
}
/* READ_AT (0x14) of one block, POLL (0x0D) while the device is BUSY; the block:
 * sequence 0, length, bytes, "more" 0. Nonzero: failed. */
NOINLINE uint32_t piece(struct link *link, uint32_t fd, uint32_t offset, uint8_t *dst, uint32_t n) {
    /* two bytes too many; reserved (0xA5: short ACK delay, only for the fast rates), handle; offset;
     * blocks and bytes in the last one */
    uint32_t w[3] = {fd | (link->baud <= 0x20u ? 0xa500u : 0), offset, 1u << 16 | n}, frame = 0;
    uint32_t status = request(link, 0x14, w, 2, 12);
    w[0] &= 0xa500u;
    while (status == 0xf0) { deselect(); status = request(link, 0x0d, w, 2, 4); }
    for (uint32_t i = 0; i < 4; ++i) frame = frame << 8 | xfer(link, 0);
    if (status != 1 || frame != n) return 1;
    do *dst++ = (uint8_t)xfer(link, 0); while (--n);
    return xfer(link, 0) | link->err;
}
/* What is left of a read is cancelled (ABORT, 0x0E, no reserved byte: BUSY until the card has stopped). */
NOINLINE void cancel(struct link *link) {
    uint32_t answer;
    do {
        link->err = 0;
        answer = request(link, 0x0e, 0, 0, 0);
        deselect();
    } while (answer == 0xf0);
}
/* n bytes of file fd[which]; never returns if the card does not deliver them. */
NOINLINE void read_all(struct link *link, uint32_t which, uint32_t offset, uint8_t *dst, uint32_t n) {
    for (uint32_t got = 0; n;) {
        uint32_t part = n < 256u ? n : 256u;
        link->err = 0;
        uint32_t failed = piece(link, link->p->fd[which], offset, dst, part);
        deselect();
        if (!failed) {
            offset += part; dst += part; n -= part; got += part;
            if (!(got & 2047u)) offset += link->p->gap[which];
            continue;
        }
        if (link->baud < 0x88u) link->baud *= 2u;
        cancel(link);
    }
}
static void flush_cache(void) {
    register uint32_t r9 __asm__("$9") = 0x44;
    __asm__ volatile("li $10,0xa0\n\tjalr $10\n\tnop" : "+r"(r9) :: "$1", "$2", "$3", "$4", "$5", "$6", "$7", "$8",
                     "$10", "$11", "$12", "$13", "$14", "$15", "$24", "$25", "$31", "memory");
}

static uint32_t irqs_off(void) {
    uint32_t sr;
    __asm__ volatile("mfc0 %0,$12\n\tnop" : "=r"(sr));
    __asm__ volatile("mtc0 %0,$12\n\tnop\n\tnop" :: "r"(sr & ~1u) : "memory");
    return sr;
}
static void copy_notes(volatile uint32_t *to, const volatile uint32_t *from) {
    for (uint32_t i = 0; i < sizeof(struct pv2_starter_notes) / 4u; ++i) to[i] = from[i];
}
/* PV2_SEGMENTS places and lengths, their bytes one behind the other in the pack. */
NOINLINE void bring(struct link *link, uint32_t at, const uint32_t *seg) {
    uint32_t k = PV2_SEGMENTS;
    do {
        const uint32_t n = seg[1];
        read_all(link, 0, at, (uint8_t *)(uintptr_t)seg[0], n);
        at += n; seg += 2;
    } while (--k);
}
/* The residents that a module may return to (struct pv2_resident_image): which of them are
 * there, complete (want negative)? Or: those of `want` again. There may be more than one, left from an
 * earlier program: bringing it back as it was does no harm. */
NOINLINE uint32_t images(struct link *link, int32_t want) {
    uint32_t there = 0, from = PV2_PACK_IMAGES;
    for (uint32_t bit = 1; bit < 1u << PV2_IMAGES; bit <<= 1, from += sizeof(struct pv2_resident_image)) {
        struct pv2_resident_image b;
        if (!((uint32_t)want & bit)) continue;
        read_all(link, 0, from, (uint8_t *)&b, sizeof b);
        if (want > 0) { bring(link, b.at, &b.seg[0].to); continue; }
        uint32_t sum = R32(b.config);
        for (const uint32_t *seg = &b.seg[0].to; seg < &b.seg[PV2_SEGMENTS].to && sum != b.sum; seg += 2)
            sum = pv2_image_sum(sum, (const volatile uint32_t *)(uintptr_t)seg[0], seg[1]);
        if (sum == b.sum) there |= bit;
    }
    return there;
}
/* The module returned: where to. */
uint32_t pv2_return(const volatile struct pv2_starter_notes *notes, const volatile struct pv2_starter_params *p) {
    struct link link = {p, 0, p->baud};
    struct pv2_starter_notes n;
    copy_notes(&n.ra, &notes->ra);   /* their place is overwritten */
    uint32_t sr = irqs_off();
    cancel(&link);
    images(&link, (int32_t)n.images);
    for (uint32_t i = 0; i < 4; ++i) OPAQUE(uint32_t, 0x80000080u)[i] = n.vector[i];
    R32(n.entry) = n.jump[0]; R32(n.entry + 4u) = n.jump[1];
    /* This starter where that jump goes, over what was brought there: the module may be called again as it is. */
    uint32_t *to = (uint32_t *)(uintptr_t)(0x80000000u | (n.jump[0] << 6) >> 4);
    const volatile uint32_t *from = (const volatile uint32_t *)((uintptr_t)p - PV2_STARTER_PARAMS), *const end = from + PV2_STARTER_MAX / 4u;
    ((volatile struct pv2_starter_params *)p)->record = n.record;
    do *to++ = *from++; while (from != end);
    flush_cache();
    __asm__ volatile("mtc0 %0,$12\n\tnop\n\tnop" :: "r"(sr) : "memory");
    return n.ra;
}

/* The registers the entry saved. */
struct frame { uint32_t a[4], gp, ra, sp; };
/* The entry to continue at. named: the record, if started by name. */
uint32_t pv2_start(uint32_t named, struct frame *f, const volatile struct pv2_starter_params *p) {
    struct pv2_module_record r;
    struct link link = {p, 0, p->baud};
    uint32_t sr = irqs_off(), record = named ? named : p->record;
    struct pv2_starter_notes n;
    read_all(&link, 0, record, (uint8_t *)&r, sizeof r);
    n.ra = f->ra; n.entry = r.entry;
    for (uint32_t i = 0; i < 2; ++i) n.jump[i] = OPAQUE(uint32_t, r.entry)[i];
    for (uint32_t i = 0; i < 4; ++i) { uint32_t *now = OPAQUE(uint32_t, 0x80000080u); n.vector[i] = now[i]; now[i] = p->vector[i]; }
    if (r.halt) f->ra = r.halt;
    n.images = 0; n.record = record;
    if (r.back && !named && (n.images = images(&link, -1)) != 0) f->ra = r.back;
    if (named) {
        read_all(&link, 1, f->a[0], (uint8_t *)(uintptr_t)f->a[2], f->a[3]);
        for (uint32_t a = r.bss; a < r.bss_end; a += 4u) R32(a) = 0;
        if (f->a[1]) r.sp = f->a[1];
        if (r.sp) f->sp = r.sp;
        f->gp = r.gp;
        f->a[0] = 1; f->a[1] = 0;
    }
    bring(&link, record + sizeof r, &r.seg[0].to);
    if (r.patched) { R32(r.entry) = r.word[0]; R32(r.entry + 4u) = r.word[1]; }
    if (r.back) copy_notes((volatile uint32_t *)(uintptr_t)r.notes, &n.ra);
    flush_cache();
    __asm__ volatile("mtc0 %0,$12\n\tnop\n\tnop" :: "r"(sr) : "memory");
    return r.entry;
}

/* The entries and the parameters (PV2_STARTER_*). */
_Static_assert(sizeof(struct pv2_starter_params) == 44, "room for the parameters below");
#define STRING_(x) #x
#define STRING(x) STRING_(x)
__asm__(".section .text.start,\"ax\",@progbits\n"
        ".globl pv2_starter\n"
        ".set push\n.set noreorder\n.set noat\n"
        "pv2_starter:\n"
        "  b 5f\n  sll $t1,$sp,3\n"
        "  b 2f\n  move $t9,$sp\n"
        "  bal 9f\n  nop\n"
        "1: .space 44\n"
        /* first entry: the copy, sp at its start; above it the arguments */
        /* no stack for the entry, which sets its own: past the end of the RAM (Andretti Racing: 0x801fff00 and 0x5000 more)
         * or a number that is no address (Cheesy: rubbish in the header). Then there is one here,
         * for the entry too: a program that returns comes back with it (v2_back.S). */
        "5: srl $t1,$t1,24\n"
        "  beqz $t1,5f\n"
        "  lui $t1,0x801f\n"
        "  ori $sp,$t1,0x4f00\n"
        /* nor one that is no multiple of 4: 0x801fffff (Tennis Arena) */
        "5: srl $t1,$sp,2\n"
        "  sll $t1,$t1,2\n"
        "  move $t0,$sp\n"
        "  addiu $sp,$t1,-32\n"
        "  sw $t0,20($sp)\n"
        "  sw $a0,0($sp)\n  sw $a1,4($sp)\n  sw $a2,8($sp)\n  sw $a3,12($sp)\n  sw $ra,16($sp)\n"
        "  bal 6f\n"
        "  addiu $t3,$sp,0\n"
        "6: addiu $t0,$ra,pv2_starter-6b+" STRING(PV2_STARTER_MAX) "\n"
        "  addiu $t2,$sp,-" STRING(PV2_STARTER_MAX) "\n"
        "  move $sp,$t2\n"
        "7: addiu $t0,$t0,-4\n"
        "  lw $t1,0($t0)\n"
        "  addiu $t3,$t3,-4\n"
        "  bne $t3,$t2,7b\n"
        "  sw $t1,0($t3)\n"
        "  addiu $sp,$sp,-16\n"
        "  li $t2,0xa0\n"
        "  jalr $t2\n"
        "  li $t1,0x44\n"           /* FlushCache */
        "  addiu $t8,$sp,16+" STRING(PV2_STARTER_MAX) "\n"
        "  lw $a0,0($t8)\n  lw $a1,4($t8)\n  lw $a2,8($t8)\n  lw $a3,12($t8)\n  lw $ra,16($t8)\n"
        "  addiu $t9,$sp,16+3f-pv2_starter\n"
        "  jr $t9\n"
        "  addiu $sp,$sp,16\n"
        "3: lw $t9,20($t8)\n"
        "  move $t8,$zero\n"
        /* t8: the record or 0, t9: the module's sp */
        "2: addiu $sp,$sp,-48\n"
        "  sw $a0,16($sp)\n  sw $a1,20($sp)\n  sw $a2,24($sp)\n  sw $a3,28($sp)\n"
        "  sw $gp,32($sp)\n  sw $ra,36($sp)\n"
        "  sw $t9,40($sp)\n"
        "  bal 4f\n"
        "  move $a0,$t8\n"
        "4: addiu $a2,$ra,1b-4b\n"
        "  jal pv2_start\n"
        "  addiu $a1,$sp,16\n"
        "  move $t9,$v0\n"
        "  lw $a0,16($sp)\n  lw $a1,20($sp)\n  lw $a2,24($sp)\n  lw $a3,28($sp)\n"
        "  lw $gp,32($sp)\n  lw $ra,36($sp)\n"
        "  lw $sp,40($sp)\n"   /* not in the delay slot: the entry's first instruction may use it */
        "  jr $t9\n"
        "  nop\n"
        /* return: sp as v2_back.S left it */
        "9: move $a1,$ra\n"          /* 1: follows the entry's bal */
        "  jal pv2_return\n"
        "  nop\n"
        "  move $ra,$v0\n"
        "  lw $v0,16($sp)\n  lw $v1,20($sp)\n"
        "  jr $ra\n"
        "  addiu $sp,$sp,32+" STRING(PV2_STARTER_MAX) "\n"
        ".set pop\n");
