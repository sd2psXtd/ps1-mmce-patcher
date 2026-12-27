#include <stdint.h>
#include "screen.h"
#ifndef SCREEN_GP0
#define SCREEN_GP0(v) (*(volatile uint32_t *)0xbf801810 = (v))
#define SCREEN_GP1(v) (*(volatile uint32_t *)0xbf801814 = (v))
#define SCREEN_STATUS() (*(volatile uint32_t *)0xbf801814)
#define SCREEN_REGION() (*(volatile uint8_t *)0xbfc7ff52)
#endif
static unsigned row, col;
struct screen_bar screen_bar;
static void gpu(uint32_t v) {
    unsigned n = 10000000;
    while (!(SCREEN_STATUS() & ((1u << 26) | (1u << 28))))
        if (!--n) {
            SCREEN_GP1(0x01000000);
            return;
        }
    SCREEN_GP0(v);
}
/* Five columns, low bit at the top: ASCII from FIRST to LAST. What is not used stays empty. */
enum { FIRST = '-', LAST = '_' };
static const uint8_t font[LAST + 1 - FIRST][5] = {
    ['-' - FIRST] = {0x08, 0x08, 0x08, 0x08, 0x08}, ['.' - FIRST] = {0x00, 0x60, 0x60, 0x00, 0x00},
    ['/' - FIRST] = {0x20, 0x10, 0x08, 0x04, 0x02}, ['0' - FIRST] = {0x3e, 0x51, 0x49, 0x45, 0x3e},
    ['1' - FIRST] = {0x00, 0x42, 0x7f, 0x40, 0x00}, ['2' - FIRST] = {0x42, 0x61, 0x51, 0x49, 0x46},
    ['3' - FIRST] = {0x21, 0x41, 0x45, 0x4b, 0x31}, ['4' - FIRST] = {0x18, 0x14, 0x12, 0x7f, 0x10},
    ['5' - FIRST] = {0x27, 0x45, 0x45, 0x45, 0x39}, ['6' - FIRST] = {0x3c, 0x4a, 0x49, 0x49, 0x30},
    ['7' - FIRST] = {0x01, 0x71, 0x09, 0x05, 0x03}, ['8' - FIRST] = {0x36, 0x49, 0x49, 0x49, 0x36},
    ['9' - FIRST] = {0x06, 0x49, 0x49, 0x29, 0x1e}, [':' - FIRST] = {0x00, 0x36, 0x36, 0x00, 0x00},
    ['>' - FIRST] = {0x00, 0x41, 0x22, 0x14, 0x08}, ['A' - FIRST] = {0x7e, 0x11, 0x11, 0x11, 0x7e},
    ['B' - FIRST] = {0x7f, 0x49, 0x49, 0x49, 0x36}, ['C' - FIRST] = {0x3e, 0x41, 0x41, 0x41, 0x22},
    ['D' - FIRST] = {0x7f, 0x41, 0x41, 0x22, 0x1c}, ['E' - FIRST] = {0x7f, 0x49, 0x49, 0x49, 0x41},
    ['F' - FIRST] = {0x7f, 0x09, 0x09, 0x09, 0x01}, ['G' - FIRST] = {0x3e, 0x41, 0x49, 0x49, 0x7a},
    ['H' - FIRST] = {0x7f, 0x08, 0x08, 0x08, 0x7f}, ['I' - FIRST] = {0x00, 0x41, 0x7f, 0x41, 0x00},
    ['J' - FIRST] = {0x20, 0x40, 0x41, 0x3f, 0x01}, ['K' - FIRST] = {0x7f, 0x08, 0x14, 0x22, 0x41},
    ['L' - FIRST] = {0x7f, 0x40, 0x40, 0x40, 0x40}, ['M' - FIRST] = {0x7f, 0x02, 0x0c, 0x02, 0x7f},
    ['N' - FIRST] = {0x7f, 0x04, 0x08, 0x10, 0x7f}, ['O' - FIRST] = {0x3e, 0x41, 0x41, 0x41, 0x3e},
    ['P' - FIRST] = {0x7f, 0x09, 0x09, 0x09, 0x06}, ['Q' - FIRST] = {0x3e, 0x41, 0x51, 0x21, 0x5e},
    ['R' - FIRST] = {0x7f, 0x09, 0x19, 0x29, 0x46}, ['S' - FIRST] = {0x46, 0x49, 0x49, 0x49, 0x31},
    ['T' - FIRST] = {0x01, 0x01, 0x7f, 0x01, 0x01}, ['U' - FIRST] = {0x3f, 0x40, 0x40, 0x40, 0x3f},
    ['V' - FIRST] = {0x1f, 0x20, 0x40, 0x20, 0x1f}, ['W' - FIRST] = {0x7f, 0x20, 0x18, 0x20, 0x7f},
    ['X' - FIRST] = {0x63, 0x14, 0x08, 0x14, 0x63}, ['Y' - FIRST] = {0x03, 0x04, 0x78, 0x04, 0x03},
    ['Z' - FIRST] = {0x61, 0x51, 0x49, 0x45, 0x43}, ['_' - FIRST] = {0x40, 0x40, 0x40, 0x40, 0x40},
};
static void clear(void) {
    gpu(0x020b0804);
    gpu(0x01000000);
    gpu((240u << 16) | 320);
    row = col = 0;
}
void screen_clear(void) { if (!screen_bar.look.color) clear(); }
/* 50 pictures a second or 60, 240 lines where every TV shows them; as wide as the host's with the bar. */
void screen_mode(uint32_t pal) {
    SCREEN_GP1(0x08000001u + (screen_bar.look.color != 0) + (pal << 3));
    SCREEN_GP1(pal ? 0x07000000u | 0x11fu << 10 | 0x2fu : 0x07000000u | 0x100u << 10 | 0x10u);
}
void screen_init(void) {
    /* Match the working Suite's cold GPU handoff. No GPUSTAT read until a
       write-only checkpoint is displayed, and use the installed BIOS region. */
    static const uint32_t display[] = {0x01000000, 0x02000000, 0x03000001, 0x04000000, 0x06c60260};
    static const uint32_t drawing[] = {0xe1000400, 0xe2000000, 0xe3000000, 0xe407ffff, 0xe5000000, 0xe6000000};
    SCREEN_GP1(0);
    for (volatile unsigned i = 0; i < 4096; ++i) {}
    for (unsigned i = 0; i < sizeof display / sizeof *display; ++i) SCREEN_GP1(display[i]);
    screen_mode(SCREEN_REGION() == 'E');
    SCREEN_GP0(0x02ff00ff);
    SCREEN_GP0(0x01000000);
    SCREEN_GP0((240u << 16) | 320);
    SCREEN_GP1(0x05040000);
    SCREEN_GP1(0x03000000);
    for (unsigned i = 0; i < sizeof drawing / sizeof *drawing; ++i) gpu(drawing[i]);
    clear();
}
static void character(int c) {
    if (c == '\n') {
        ++row;
        col = 0;
        return;
    }
    if (c >= 'a' && c <= 'z') c -= 32;
    if (row >= 28) clear();
    if (c >= FIRST && c <= LAST)
        for (unsigned x = 0; x < 5; ++x)
            for (unsigned y = 0; y < 7; ++y)
                if (font[c - FIRST][x] >> y & 1) {
                    gpu(0x60d8e8e0);
                    gpu(((256 + 8 + row * 8 + y) << 16) | (4 + col * 6 + x));
                    gpu(0x00010001);
                }
    if (++col >= 51) {
        col = 0;
        ++row;
    }
}
static void box(uint32_t color, int line, uint32_t size) { gpu(0x60000000u | color); SCREEN_GP0(screen_bar.look.at + ((uint32_t)line << 16)); SCREEN_GP0(size); }
/* In the middle above or below the bar, with the host's font. The FIFO takes a whole command once the one before is through. */
static void line_at(int line, const char *s) {
    unsigned n = 0;
    while (s[n]) ++n;
    box(screen_bar.look.back, line, PV2_FONT_CELL << 16 | PV2_BAR_WIDTH);
    uint32_t at = screen_bar.look.at + ((uint32_t)line << 16) + PV2_BAR_WIDTH / 2u - n * (PV2_FONT_STEP / 2u);
    for (; *s; ++s, at += PV2_FONT_STEP) {
        const unsigned i = (uint8_t)*s - ' ';
        gpu(0x65000000u); SCREEN_GP0(at);
        SCREEN_GP0(i % PV2_FONT_ACROSS * PV2_FONT_CELL | i / PV2_FONT_ACROSS * PV2_FONT_CELL << 8 | screen_bar.look.clut << 16);
        SCREEN_GP0(PV2_FONT_CELL << 16 | PV2_FONT_CELL);
    }
}
void screen_step(void) { if (screen_bar.look.color) message(0); }
void stage(const char *s) {
    if (screen_bar.look.color) line_at(PV2_BAR_STAGE, s);
    message(s);
}
/* Retail BIOS putchar can block on its inherited TTY/serial driver. */
void screen_bar_part(uint32_t parts) { screen_bar.limit = screen_bar.now + (int32_t)((uint32_t)(SCREEN_BAR - screen_bar.now) / parts); }
void message(const char *s) {
    if (screen_bar.look.color) {
        screen_bar.now += (screen_bar.limit - screen_bar.now) >> 4;
        box(screen_bar.look.color, 0, PV2_BAR_HEIGHT << 16 | (uint32_t)screen_bar.now >> 8);
        const unsigned percent = (uint32_t)screen_bar.now * 100u / SCREEN_BAR;
        const char b[5] = {'1', (char)('0' + percent / 10u % 10u), (char)('0' + percent % 10u), '%', 0};
        line_at(PV2_BAR_PERCENT, b + (percent < 100u) + (percent < 10u));
        return;
    }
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
