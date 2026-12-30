/* What the compiler calls without being asked: memcpy, memset and the 64-bit division. */
#include <stddef.h>
#include <stdint.h>

#ifndef SUITE_RUNTIME_TEST
/* LTO must retain these: aggregate copies can be lowered after its symbol pass. */
__attribute__((used, externally_visible)) void *memcpy(void *destination, const void *source, size_t count) {
    unsigned char *d = destination;
    const unsigned char *s = source;
    while (count--) *d++ = *s++;
    return destination;
}

__attribute__((used, externally_visible)) void *memset(void *destination, int value, size_t count) {
    unsigned char *d = destination;
    while (count--) *d++ = (unsigned char)value;
    return destination;
}
#endif

/* The Linux toolchain's libgcc division uses a newer ISA/ABI than the PS1. */
__attribute__((used, externally_visible)) uint64_t __udivdi3(uint64_t numerator, uint64_t denominator) {
    uint64_t quotient = 0, remainder = 0;
    if (!denominator) return UINT64_MAX;
    for (unsigned bit = 0; bit < 64; ++bit) {
        const unsigned carry = (unsigned)(remainder >> 63);
        remainder = (remainder << 1) | (numerator >> 63);
        numerator <<= 1;
        quotient <<= 1;
        if (carry || remainder >= denominator) {
            remainder -= denominator;
            quotient |= 1;
        }
    }
    return quotient;
}
