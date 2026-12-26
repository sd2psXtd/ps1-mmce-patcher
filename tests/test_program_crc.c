/* The CRC a program keeps of its text (launcher/pack.c): the usual CRC-32 or a CRC-16, and what a changed word makes of it. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
static uint32_t table[256];
#define CRC_TABLE table
#include "program_crc.inc"
int main(void) {
    static uint32_t w[2048];
    const uint32_t *const text = (const uint32_t *)(const void *)"\x31\x32\x33\x34\x35\x36\x37\x38";
    for (uint32_t crc16 = 0; crc16 < 2u; ++crc16) {
        const uint32_t start = crc16 ? 0xfbeau : ~0u;
        crc_begin(crc16);
        if (crc16 ? crc_words(0, text, 8) != 0x3c9du : ~crc_words(~0u, text, 8) != 0x9ae0daafu) return 1;
        for (int round = 0; round < 3000; ++round) {
            const uint32_t n = 1u + (uint32_t)rand() % 2048u, at = (uint32_t)rand() % n;
            uint32_t changed = 1u + (uint32_t)rand() % 12u, change[12];
            if (changed > n - at) changed = n - at;
            for (uint32_t i = 0; i < n; ++i) w[i] = (uint32_t)rand() * 3u;
            const uint32_t before = crc_words(start, w, 4u * n);
            for (uint32_t i = 0; i < changed; ++i) { change[i] = (uint32_t)rand() * 7u; w[at + i] ^= change[i]; }
            if ((before ^ crc_behind(crc_words(0, change, 4u * changed), 4u * (n - at - changed))) != crc_words(start, w, 4u * n)) return 1;
        }
    }
    puts("program CRC tests passed");
    return 0;
}
