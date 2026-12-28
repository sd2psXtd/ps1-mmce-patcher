/* pv2_crt0_analyse on synthetic start-up code (no game or SDK bytes). */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "crt0.h"

#define BASE 0x80010000u
static uint8_t img[0x1000];
static uint32_t at;
static void put(uint32_t w) { img[at] = (uint8_t)w; img[at + 1] = (uint8_t)(w >> 8); img[at + 2] = (uint8_t)(w >> 16); img[at + 3] = (uint8_t)(w >> 24); at += 4; }
static uint32_t lui(int rt, uint32_t v) { return 0x3c000000u | (uint32_t)rt << 16 | (v >> 16); }
static uint32_t addiu(int rt, int rs, int32_t v) { return 0x24000000u | (uint32_t)rs << 21 | (uint32_t)rt << 16 | ((uint32_t)v & 0xffff); }
static uint32_t lw(int rt, int rs, int32_t v) { return 0x8c000000u | (uint32_t)rs << 21 | (uint32_t)rt << 16 | ((uint32_t)v & 0xffff); }
static uint32_t r3(int fn, int rd, int rs, int rt) { return (uint32_t)rs << 21 | (uint32_t)rt << 16 | (uint32_t)rd << 11 | (uint32_t)fn; }
static uint32_t shift(int fn, int rd, int rt, int sh) { return (uint32_t)rt << 16 | (uint32_t)rd << 11 | (uint32_t)sh << 6 | (uint32_t)fn; }
static uint32_t hi(uint32_t a) { return (a + 0x8000u) & 0xffff0000u; }
static int32_t lo(uint32_t a) { return (int32_t)(int16_t)(a & 0xffff); }

/* Start-up shape the analyser understands: sp = _ramsize + adjust | KSEG0,
   InitHeap(bss_end + 4, ramsize + adjust - stacksize - physical(bss_end)).
   Written independently for the test (registers and order are our own); the
   analyser only interprets constants, loads from the image and ALU results. */
static uint32_t build(uint32_t ramsize, uint32_t stack, int32_t sp_adjust) {
    const uint32_t ram_word = BASE + 0x800, stack_word = BASE + 0x804, bss_end = 0x80061cc0u;
    memset(img, 0, sizeof img); at = 0;
    put(lui(9, hi(ram_word))); put(lw(9, 9, lo(ram_word))); put(0);                 /* t1 = _ramsize */
    put(lui(10, hi(stack_word))); put(lw(10, 10, lo(stack_word))); put(0);          /* t2 = _stacksize */
    put(0x20000000u | 9u << 21 | 9u << 16 | ((uint32_t)sp_adjust & 0xffff));        /* addi t1,t1,adjust */
    put(lui(11, 0x80000000u)); put(r3(0x25, 29, 9, 11));                            /* sp = t1 | KSEG0 */
    put(lui(12, hi(bss_end))); put(addiu(12, 12, lo(bss_end)));                     /* t4 = bss_end */
    put(r3(0x23, 5, 9, 10));                                                        /* a1 = t1 - t2 */
    put(shift(0, 13, 12, 3)); put(shift(2, 13, 13, 3));                             /* t5 = physical(t4) */
    put(r3(0x23, 5, 5, 13));                                                        /* a1 -= t5 */
    put(addiu(4, 12, 4));                                                           /* a0 = bss_end + 4 */
    put(0x0c000000u | ((BASE + 0x400) >> 2 & 0x03ffffffu)); put(0);                 /* jal InitHeap; nop */
    at = 0x800; put(ramsize); put(stack);
    return BASE;
}

int main(void) {
    const pv2_image image = {.bytes = (const uint8_t *)img, .size = sizeof img, .base = BASE};
    struct pv2_crt0 r;
    struct pv2_stack_window win;
    uint32_t entry = build(0x200000u, 0x8000u, 0);
    assert(!pv2_crt0_analyse(&image, entry, &r));
    assert(r.sp == 0x80200000u && r.heap_base == 0x80061cc4u && r.heap_end == 0x801f8004u);
    assert(pv2_stack_window(&image, entry, 0, &win) == PV2_STACK_WINDOW_OK);
    assert(win.start == 0x801f8010u && win.end == 0x801fd000u);
    assert(pv2_stack_window(&image, entry, 1, &win) == PV2_STACK_WINDOW_OK);
    assert(win.start == 0x801f8010u && win.end == 0x801fe000u);
    /* Two large frames: more is left to the stack. One that is never given back is none. */
    at = 0xa40; put(addiu(29, 29, -0x1800)); put(addiu(29, 29, 0x1800)); put(addiu(29, 29, -0x1000)); put(addiu(29, 29, 0x1000));
    put(addiu(29, 29, -0x4000)); put(addiu(29, 29, -0x20)); put(addiu(29, 29, 0x20));
    assert(pv2_stack_window(&image, entry, 1, &win) == PV2_STACK_WINDOW_OK);
    assert(win.start == 0x801f8010u && win.end == 0x801fc800u);
    put(addiu(29, 29, 0x4000));
    assert(pv2_stack_window(&image, entry, 1, &win) == PV2_STACK_WINDOW_OK && win.end == 0x801f9800u);
    for (at = 0xa40; at < 0xa60;) put(0);
    /* LUI + ORI builds 0x801fa000, inside the proposed window. */
    at = 0xa00;
    put(lui(7, 0x801f0000u)); put(0x34e7a000u);
    assert(pv2_stack_window(&image, entry, 0, &win) == PV2_STACK_WINDOW_GAME_REFERENCE);
    assert(win.start == 0 && win.end == 0 && win.reference == 0x801fa000u);
    /* f(0x801e7800, 0x18000): a buffer from below the window through it. One that ends below it is none; the address may
       come along with a branch to the call. */
    at = 0xa00; put(lui(4, 0x801e0000u)); put(0x34847800u); put(lui(5, 0x10000u)); put(0x0c004000u); put(0x34a58000u);
    assert(pv2_stack_window(&image, entry, 0, &win) == PV2_STACK_WINDOW_GAME_REFERENCE && win.reference == 0x801e7800u);
    at = 0xa10; put(0x34a50000u);
    assert(pv2_stack_window(&image, entry, 0, &win) == PV2_STACK_WINDOW_OK);
    for (at = 0xa00; at < 0xa20;) put(0);
    at = 0xa00; put(0x10400000u | 0x1fu); put(lui(4, 0x801e0000u));
    at = 0xa80; put(0x34847800u); put(lui(5, 0x10000u)); put(0x0c004000u); put(0x34a58000u);
    assert(pv2_stack_window(&image, entry, 0, &win) == PV2_STACK_WINDOW_GAME_REFERENCE && win.reference == 0x801e7800u);
    for (at = 0xa80; at < 0xa90;) put(0);
    /* 8 MiB dev-kit _ramsize: the linear heap runs past the 2 MiB RAM and
       overwrites its top, so there is no reserve (fail closed). */
    entry = build(0x800000u, 0x8000u, -8);
    assert(pv2_crt0_analyse(&image, entry, &r));
    assert(pv2_stack_window(&image, entry, 0, &win) == PV2_STACK_WINDOW_UNKNOWN_CRT0);
    assert(win.start == 0 && win.end == 0);
    /* Unknown $sp source (load outside the image) is refused. */
    entry = build(0x200000u, 0x8000u, 0);
    img[0] = 0; img[1] = 0; img[2] = 0x09; img[3] = 0x3c;                      /* lui t1,0x0000 */
    assert(pv2_crt0_analyse(&image, entry, &r));
    /* High references: lui+ori constant, lui+sw access, KSEG1, stack top. */
    static const uint32_t code[] = {
        0x3c02801fu, 0x3442e000u,              /* lui v0,0x801f; ori v0,v0,0xe000 */
        0x3c03a020u, 0xac60c000u,              /* lui v1,0xa020; sw zero,-0x4000(v1) */
        0x3c1d801fu, 0x37bdfff0u,              /* lui sp,0x801f; ori sp,sp,0xfff0 */
        0x3c04801fu, 0x00000000u, 0x24840100u, /* lui a0,0x801f; nop; addiu a0,a0,0x100 */
        0x3c04801eu, 0x0c000000u, 0x34057800u, /* lui a0,0x801e; jal; ori a1,zero,0x7800 (bare) */
    };
    uint8_t text[sizeof code];
    for (unsigned i = 0; i < sizeof code / 4; ++i)
        for (unsigned b = 0; b < 4; ++b) text[4 * i + b] = (uint8_t)(code[i] >> (8 * b));
    assert(pv2_high_refs(text, sizeof text, 0x801f8000u, 0x801ff000u) == 0x801fc000u);
    assert(pv2_high_refs(text, sizeof text, 0x801fc000u, 0x801ff000u) == 0x801fc000u);  /* inclusive */
    assert(pv2_high_refs(text, sizeof text, 0x801fc004u, 0x801ff000u) == 0x801fe000u);
    assert(pv2_high_refs(text, sizeof text, 0x801fe004u, 0x801ff000u) == 0);   /* 0x801ffff0: stack top */
    assert(pv2_high_refs(text, sizeof text, 0x801f0000u, 0x801ff000u) == 0x801f0100u);
    /* A bare upper half (InitHeap(0x801e0000, ...), Castlevania SotN) is an address. */
    assert(pv2_high_refs(text, sizeof text, 0x801e0000u, 0x801ff000u) == 0x801e0000u);
    puts("crt0 tests passed");
    return 0;
}
