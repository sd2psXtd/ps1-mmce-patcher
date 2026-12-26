#include <stdint.h>
#include "screen.h"
#ifndef SCREEN_GP0
#define SCREEN_GP0(v) (*(volatile uint32_t *)0xbf801810 = (v))
#define SCREEN_GP1(v) (*(volatile uint32_t *)0xbf801814 = (v))
#define SCREEN_STATUS() (*(volatile uint32_t *)0xbf801814)
#define SCREEN_REGION() (*(volatile uint8_t *)0xbfc7ff52)
#endif
static unsigned row, col;
static void gpu(uint32_t v) {
    unsigned n = 10000000;
    while (!(SCREEN_STATUS() & ((1u << 26) | (1u << 28))))
        if (!--n) {
            SCREEN_GP1(0x01000000);
            return;
        }
    SCREEN_GP0(v);
}
/* Five columns, low bit at the top. Digits, uppercase A-Z, punctuation. */
static const uint8_t font[][5] = {{0x3e, 0x51, 0x49, 0x45, 0x3e},
                                  {0, 0x42, 0x7f, 0x40, 0},
                                  {0x42, 0x61, 0x51, 0x49, 0x46},
                                  {0x21, 0x41, 0x45, 0x4b, 0x31},
                                  {0x18, 0x14, 0x12, 0x7f, 0x10},
                                  {0x27, 0x45, 0x45, 0x45, 0x39},
                                  {0x3c, 0x4a, 0x49, 0x49, 0x30},
                                  {1, 0x71, 9, 5, 3},
                                  {0x36, 0x49, 0x49, 0x49, 0x36},
                                  {6, 0x49, 0x49, 0x29, 0x1e},
                                  {0x7e, 0x11, 0x11, 0x11, 0x7e},
                                  {0x7f, 0x49, 0x49, 0x49, 0x36},
                                  {0x3e, 0x41, 0x41, 0x41, 0x22},
                                  {0x7f, 0x41, 0x41, 0x22, 0x1c},
                                  {0x7f, 0x49, 0x49, 0x49, 0x41},
                                  {0x7f, 9, 9, 9, 1},
                                  {0x3e, 0x41, 0x49, 0x49, 0x7a},
                                  {0x7f, 8, 8, 8, 0x7f},
                                  {0, 0x41, 0x7f, 0x41, 0},
                                  {0x20, 0x40, 0x41, 0x3f, 1},
                                  {0x7f, 8, 0x14, 0x22, 0x41},
                                  {0x7f, 0x40, 0x40, 0x40, 0x40},
                                  {0x7f, 2, 0x0c, 2, 0x7f},
                                  {0x7f, 4, 8, 0x10, 0x7f},
                                  {0x3e, 0x41, 0x41, 0x41, 0x3e},
                                  {0x7f, 9, 9, 9, 6},
                                  {0x3e, 0x41, 0x51, 0x21, 0x5e},
                                  {0x7f, 9, 0x19, 0x29, 0x46},
                                  {0x46, 0x49, 0x49, 0x49, 0x31},
                                  {1, 1, 0x7f, 1, 1},
                                  {0x3f, 0x40, 0x40, 0x40, 0x3f},
                                  {0x1f, 0x20, 0x40, 0x20, 0x1f},
                                  {0x7f, 0x20, 0x18, 0x20, 0x7f},
                                  {0x63, 0x14, 8, 0x14, 0x63},
                                  {3, 4, 0x78, 4, 3},
                                  {0x61, 0x51, 0x49, 0x45, 0x43},
                                  {0, 0x60, 0x60, 0, 0},
                                  {0, 0x36, 0x36, 0, 0},
                                  {0x20, 0x10, 8, 4, 2},
                                  {8, 8, 8, 8, 8},
                                  {0x40, 0x40, 0x40, 0x40, 0x40},
                                  {0, 0x41, 0x22, 0x14, 8}};
static void clear(void) {
    gpu(0x020b0804);
    gpu(0x01000000);
    gpu((240u << 16) | 320);
    row = col = 0;
}
void screen_clear(void) { clear(); }
void screen_init(void) {
    /* Match the working Suite's cold GPU handoff. No GPUSTAT read until a
       write-only checkpoint is displayed, and use the installed BIOS region. */
    unsigned pal = SCREEN_REGION() == 'E';
    SCREEN_GP1(0);
    for (volatile unsigned i = 0; i < 4096; ++i) {}
    SCREEN_GP1(0x01000000);
    SCREEN_GP1(0x02000000);
    SCREEN_GP1(0x03000001);
    SCREEN_GP1(0x04000000);
    SCREEN_GP1(0x08000001 | (pal ? 8u : 0u));
    SCREEN_GP1(0x06c60260);
    SCREEN_GP1(0x07000000 | ((pal ? 0x123u : 0x100u) << 10) | (pal ? 0x33u : 0x10u));
    SCREEN_GP0(0x02ff00ff);
    SCREEN_GP0(0x01000000);
    SCREEN_GP0((240u << 16) | 320);
    SCREEN_GP1(0x05040000);
    SCREEN_GP1(0x03000000);
    gpu(0xe1000400);
    gpu(0xe2000000);
    gpu(0xe3000000);
    gpu(0xe407ffff);
    gpu(0xe5000000);
    gpu(0xe6000000);
    clear();
}
static void character(int c) {
    if (c == '\n') {
        ++row;
        col = 0;
        return;
    }
    if (c >= 'a' && c <= 'z') c -= 32;
    unsigned index = 100;
    if (c >= '0' && c <= '9')
        index = (unsigned)(c - '0');
    else if (c >= 'A' && c <= 'Z')
        index = 10 + (unsigned)(c - 'A');
    else {
        const char *p = ".:/-_>";
        for (unsigned i = 0; p[i]; ++i)
            if (c == p[i]) index = 36 + i;
    }
    if (row >= 28) clear();
    if (index < sizeof font / sizeof font[0])
        for (unsigned x = 0; x < 5; ++x)
            for (unsigned y = 0; y < 7; ++y)
                if (font[index][x] & (1u << y)) {
                    gpu(0x60d8e8e0);
                    gpu(((256 + 8 + row * 8 + y) << 16) | (4 + col * 6 + x));
                    gpu(0x00010001);
                }
    if (++col >= 51) {
        col = 0;
        ++row;
    }
}
/* Retail BIOS putchar can block on its inherited TTY/serial driver. */
void message(const char *s) {
    while (*s) character((unsigned char)*s++);
    character('\n');
}
void hex_message(const char *s, unsigned v) {
    char b[80];
    unsigned n = 0;
    while (*s && n < 68) b[n++] = *s++;
    for (int i = 28; i >= 0; i -= 4) b[n++] = "0123456789abcdef"[(v >> i) & 15];
    b[n] = 0;
    message(b);
}
void digest_message(const char *title, const uint8_t hash[32]) {
    char line[33];
    message(title);
    for (unsigned part = 0; part < 2; ++part) {
        for (unsigned i = 0; i < 16; ++i) {
            unsigned v = hash[part * 16 + i];
            line[2 * i] = "0123456789abcdef"[v >> 4];
            line[2 * i + 1] = "0123456789abcdef"[v & 15];
        }
        line[32] = 0;
        message(line);
    }
}
