/* Little-endian word of a program image. The PS1 reads it as one word: image
 * text and every offset into it are word aligned (the launcher refuses a
 * header whose load address is not). */
#ifndef PV2_LOAD_WORD_H
#define PV2_LOAD_WORD_H
#include <stdint.h>
static inline uint32_t load(const uint8_t *p) {
#ifdef __mips__
    typedef uint32_t __attribute__((may_alias)) word;
    return *(const word *)(const void *)p;
#else
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
#endif
}
/* Can the register loaded by w = "lui r,hi" reach [lo, end) with a 16-bit
 * offset? Compared as physical addresses with the RAM mirrors folded: a cheap
 * test before the LUI's consumers are searched; 1 may be a false alarm. */
static inline int lui_reaches(uint32_t w, uint32_t lo, uint32_t end) {
    uint32_t a = (w & 0x1fffu) << 16;
    if (a >= 0x00200000u && a <= 0x00800000u && !(a &= 0x001fffffu)) return 1;
    return a + 0x10000u > (lo & 0x1fffffffu) && a < (end & 0x1fffffffu) + 0x8000u;
}
/* The first word from i on with (word & mask) == value; `words` if none. The
 * analysis goes over a whole program with it again and again: on the PS1 four
 * words a turn, written out, which is 8 cycles a word instead of 15. */
uint32_t __attribute__((weak, noinline)) next_word(const uint8_t *text, uint32_t i, uint32_t words, uint32_t mask, uint32_t value) {
    const uint8_t *p = text + 4u * i, *stop = text + 4u * words;
#ifdef __mips__
    if (stop - p >= 32) {
        uint32_t a, b;
        __asm__(".set push\n.set noreorder\n.set noat\n"
                "1: lw %1,0(%0)\n lw %2,4(%0)\n and %1,%1,%4\n beq %1,%5,2f\n lw %1,8(%0)\n"
                "and %2,%2,%4\n beq %2,%5,2f\n lw %2,12(%0)\n and %1,%1,%4\n beq %1,%5,2f\n"
                "and %2,%2,%4\n beq %2,%5,2f\n sltu $1,%0,%3\n bnez $1,1b\n addiu %0,%0,16\n"
                "2:\n.set pop"
                : "+r"(p), "=&r"(a), "=&r"(b) : "r"(stop - 31), "r"(mask), "r"(value) : "memory");
    }
#endif
    while (p < stop && (load(p) & mask) != value) p += 4;
    return (uint32_t)(p - text) / 4u;
}
/* First word from i that loads such a register (not $zero); `words` if none. */
uint32_t __attribute__((weak, noinline)) next_lui(const uint8_t *text, uint32_t i, uint32_t words, uint32_t lo, uint32_t end) {
    for (; (i = next_word(text, i, words, 0xfc000000u, 0x3c000000u)) < words; ++i) {
        uint32_t w = load(text + 4u * i);
        if ((w >> 16) & 31u && lui_reaches(w, lo, end)) break;
    }
    return i;
}
#endif
