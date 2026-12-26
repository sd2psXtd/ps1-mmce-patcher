#include "video.h"
#include "platform.h"
typedef struct { uint8_t x, y, w, h; int8_t left; uint8_t top, advance; } glyph_t;
#include "font_data.inc"

int video_pal;
uint32_t video_frame;
static int back;                      /* the buffer that is drawn: 0 or 1 */
static int clip_x0, clip_y0, clip_x1, clip_y1;

enum { FONT_X = 512, PICTURE_X = 640, ICON_X = 896, CLUT_X = 512, CLUT_Y = 480, CLUT_ROWS = 4, PICTURE_CLUT_Y = 478 };
static const struct { const glyph_t *glyphs; const uint8_t *page; uint16_t bytes; uint8_t line, dx; uint16_t x, width, rows; } fonts[3] = {
    [BODY]  = {body_glyphs, body_page, sizeof body_page, body_LINE, 0, FONT_X, body_WIDTH, body_ROWS},
    [SMALL] = {small_glyphs, small_page, sizeof small_page, small_LINE, 0, FONT_X + 64, small_WIDTH, small_ROWS},
    [TITLE] = {title_glyphs, title_page, sizeof title_page, title_LINE, 0, FONT_X + 64, title_WIDTH, title_ROWS}};
static const uint16_t font_y[3] = {[BODY] = 0, [SMALL] = 256, [TITLE] = 0};

/* The first word of a command waits until the GPU is through with the one before (bit 26). Then the FIFO is empty, and its
 * 16 words take what follows (gp): the console clears bit 28 with the first word of a polygon, so waiting for it there
 * would never end. Pixels wait for bit 28 as DMA does; MiSTer keeps bit 26 low for the whole transfer. */
static void begin(uint32_t word) { while (!(GP1 & 1u << 26)) {} GP0 = word; }
static void gp(uint32_t word) { GP0 = word; }
static void pixels(uint32_t word) { while (!(GP1 & (1u << 26 | 1u << 28))) {} GP0 = word; }
static void area(int x0, int y0, int x1, int y1) {
    const int top = back * 256;
    begin(0xe3000000u | (uint32_t)x0 | (uint32_t)(y0 + top) << 10);
    begin(0xe4000000u | (uint32_t)(x1 - 1) | (uint32_t)(y1 - 1 + top) << 10);
}
void clip(int x, int y, int w, int h) {
    clip_x0 = x < 0 ? 0 : x; clip_y0 = y < 0 ? 0 : y;
    clip_x1 = x + w > SCREEN_W ? SCREEN_W : x + w; clip_y1 = y + h > SCREEN_H ? SCREEN_H : y + h;
    if (clip_x1 <= clip_x0) clip_x1 = clip_x0 + 1;
    if (clip_y1 <= clip_y0) clip_y1 = clip_y0 + 1;
    area(clip_x0, clip_y0, clip_x1, clip_y1);
}
void clip_none(void) { clip(0, 0, SCREEN_W, SCREEN_H); }

static void transfer(unsigned x, unsigned y, unsigned w, unsigned h) {   /* CPU to VRAM */
    begin(0x01000000);
    begin(0xa0000000);
    gp(x | y << 16);
    gp(w | h << 16);
}
static void load_font(unsigned i) {
    const uint8_t *p = fonts[i].page, *const end = p + fonts[i].bytes;
    unsigned zeros = 0;
    transfer(fonts[i].x, font_y[i], fonts[i].width / 4u, fonts[i].rows);
    for (unsigned words = fonts[i].width * fonts[i].rows / 8u; words; --words) {
        uint32_t w = 0;
        for (unsigned k = 0; k < 4; ++k) {
            unsigned v = 0;
            if (zeros) --zeros;
            else if (p < end) { v = *p++; if (!v) { zeros = *p++; if (zeros) --zeros; } }
            w |= v << 8 * k;
        }
        pixels(w);
    }
}
static void display_mode(void) {
    GP1 = 0x08000000u | 2u | (video_pal ? 8u : 0u);          /* 512 columns, 15 bits */
    GP1 = 0x06000000u | 0x260u | (0x260u + 2560u) << 12;
    GP1 = 0x07000000u | (video_pal ? 0x2fu | 0x11fu << 10 : 0x10u | 0x100u << 10);   /* 240 lines, where every TV shows them */
}
void video_set_mode(int mode) {
    video_pal = mode == VIDEO_AUTO ? REG8(0xbfc7ff52) == 'E' : mode == VIDEO_PAL;
    GP1 = 0x03000001;
    display_mode();
    GP1 = 0x05000000u | (uint32_t)(back ^ 1) * 256u << 10;
    GP1 = 0x03000000;
}
void video_init(int mode) {
    GP1 = 0x00000000;
    for (volatile unsigned i = 0; i < 4096; ++i) {}          /* its answers are not to be trusted right after the reset */
    GP1 = 0x01000000;
    GP1 = 0x02000000;
    GP1 = 0x04000000;
    video_pal = mode == VIDEO_AUTO ? REG8(0xbfc7ff52) == 'E' : mode == VIDEO_PAL;
    GP1 = 0x03000001;
    display_mode();
    for (unsigned i = 0; i < 2; ++i) { begin(0x02000000); gp(i * 256u << 16); gp(SCREEN_W | 256u << 16); }   /* 512 lines at once would be none */
    begin(0xe1000000u | 1u << 9); begin(0xe2000000); begin(0xe5000000); begin(0xe6000000);
    for (unsigned i = 0; i < 3; ++i) load_font(i);
    back = 0; GP1 = 0x05000000u | 256u << 10;
    GP1 = 0x03000000;
}
/* Palettes of the text: one for each pair of colours, 128 of them. */
static struct { uint32_t color, behind; } cluts[32 * CLUT_ROWS];
static unsigned clut_count;
uint32_t mix(uint32_t from, uint32_t to, unsigned part) {
    const uint32_t rb = ((from & 0xff00ffu) * (256u - part) + (to & 0xff00ffu) * part) >> 8 & 0xff00ffu;
    const uint32_t g = ((from & 0xff00u) * (256u - part) + (to & 0xff00u) * part) >> 8 & 0xff00u;
    return rb | g;
}
static uint16_t color15(uint32_t c) {
    const uint16_t v = (uint16_t)((c >> 3 & 31u) | (c >> 11 & 31u) << 5 | (c >> 19 & 31u) << 10);
    return v ? v : 0x0421;            /* 0 would be a hole */
}
static uint32_t clut(uint32_t color, uint32_t behind) {
    unsigned i = 0;
    while (i < clut_count && (cluts[i].color != color || cluts[i].behind != behind)) ++i;
    if (i == clut_count) {
        if (i == sizeof cluts / sizeof *cluts) i = clut_count = 0;
        ++clut_count; cluts[i].color = color; cluts[i].behind = behind;
        transfer(CLUT_X + i % 32u * 16u, CLUT_Y + i / 32u, 16, 1);
        for (unsigned k = 0; k < 16; k += 2)
            pixels((k ? color15(mix(behind, color, k * 256u / 15u)) : 0u) | (uint32_t)color15(mix(behind, color, (k + 1) * 256u / 15u)) << 16);
    }
    return (CLUT_X + i % 32u * 16u) >> 4 | (CLUT_Y + i / 32u) << 6;
}
static uint32_t at(int x, int y) { return ((uint32_t)x & 0xffffu) | (uint32_t)(y + back * 256) << 16; }

void video_begin(void) { clip_none(); }
void video_end(void) {
    while (!(GP1 & 1u << 26)) {}      /* all drawn */
    REG32(0xbf801070) = ~1u;
    while (!(REG32(0xbf801070) & 1u)) {}
    GP1 = 0x05000000u | (uint32_t)back * 256u << 10;
    back ^= 1; ++video_frame;
}
void fill(int x, int y, int w, int h, uint32_t color) {
    if (w <= 0 || h <= 0) return;
    begin(0x60000000u | color); gp(at(x, y)); gp((uint32_t)w | (uint32_t)h << 16);
}
void fill_round(int x, int y, int w, int h, uint32_t color) {
    static const uint8_t in[3] = {4, 2, 1};
    if (h < 6 || w < 10) { fill(x, y, w, h, color); return; }
    for (int i = 0; i < 3; ++i) { fill(x + in[i], y + i, w - 2 * in[i], 1, color); fill(x + in[i], y + h - 1 - i, w - 2 * in[i], 1, color); }
    fill(x, y + 3, w, h - 6, color);
}
void shade(int x, int y, int w, int h, uint32_t color) {
    if (w <= 0 || h <= 0) return;
    begin(0xe1000000u | 1u << 9);        /* half and half */
    begin(0x62000000u | color); gp(at(x, y)); gp((uint32_t)w | (uint32_t)h << 16);
}
void gradient(int x, int y, int w, int h, uint32_t top, uint32_t bottom) {
    begin(0xe1000000u | 1u << 9);        /* dithered */
    begin(0x38000000u | top); gp(at(x, y)); gp(top); gp(at(x + w, y));
    gp(bottom); gp(at(x, y + h)); gp(bottom); gp(at(x + w, y + h));
}
static const glyph_t *glyph(font_t font, char c) {
    const unsigned i = (uint8_t)c - 32u;
    return &fonts[font].glyphs[i < 224u ? i : '?' - 32];
}
int text_line(font_t font) { return fonts[font].line; }
int text_width_n(font_t font, const char *s, unsigned n) { int w = 0; for (; n && *s; --n) w += glyph(font, *s++)->advance; return w; }
int text_width(font_t font, const char *s) { return text_width_n(font, s, ~0u); }
int text_fit(font_t font, const char *s, int width) {
    int n = 0;
    for (; s[n]; ++n) if ((width -= glyph(font, s[n])->advance) < 0) break;
    return n;
}
int text_n(font_t font, int x, int y, const char *s, unsigned n, uint32_t color, uint32_t behind) {
    const uint32_t palette = clut(color, behind) << 16;
    begin(0xe1000000u | fonts[font].x >> 6 | (uint32_t)(font_y[font] >> 8) << 4);
    for (; n && *s; --n) {
        const glyph_t *g = glyph(font, *s++);
        const int gx = x + g->left;
        if (g->w && gx < clip_x1 && gx + g->w > clip_x0) {
            begin(0x65000000u); gp(at(gx, y + g->top));
            gp(g->x | (uint32_t)g->y << 8 | palette); gp(g->w | (uint32_t)g->h << 16);
        }
        x += g->advance;
    }
    return x;
}
int text(font_t font, int x, int y, const char *s, uint32_t color, uint32_t behind) { return text_n(font, x, y, s, ~0u, color, behind); }

/* ---- pictures ---- */
void picture_palette(unsigned slot, const uint16_t palette[256]) {
    transfer(512, PICTURE_CLUT_Y + slot, 256, 1);
    for (unsigned i = 0; i < 256; i += 2) pixels(palette[i] | (uint32_t)palette[i + 1] << 16);
}
/* An 8-bit page is 128 halfwords wide: the slots lie side by side at PICTURE_X, 256 lines each. */
void picture_rows(unsigned slot, unsigned width, unsigned y, unsigned rows, const uint8_t *from) {
    transfer(PICTURE_X + slot * 128u, y, width / 2u, rows);
    for (unsigned i = 0; i < width * rows; i += 4)
        pixels(from[i] | (uint32_t)from[i + 1] << 8 | (uint32_t)from[i + 2] << 16 | (uint32_t)from[i + 3] << 24);
}
static void quad(int x, int y, int w, int h, unsigned u, unsigned v, unsigned uw, unsigned vh, uint32_t palette, uint32_t page, unsigned light) {
    begin(0x2c000000u | light | light << 8 | light << 16);
    gp(at(x, y)); gp(u | v << 8 | palette << 16);
    gp(at(x + w, y)); gp((u + uw) | v << 8 | page << 16);
    gp(at(x, y + h)); gp(u | (v + vh) << 8);
    gp(at(x + w, y + h)); gp((u + uw) | (v + vh) << 8);
}
void picture_draw(unsigned slot, int x, int y, int w, int h, unsigned from_w, unsigned from_h, unsigned light) {
    if (from_w > 255) from_w = 255;
    quad(x, y, w, h, 0, 0, from_w, from_h, 512u >> 4 | (PICTURE_CLUT_Y + slot) << 6, (PICTURE_X + slot * 128u) >> 6 | 1u << 7, light);
}
void icon_load(unsigned index, const uint8_t *palette, const uint8_t *from) {
    transfer(ICON_X + index % 16u * 4u, index / 16u * 16u, 4, 16);
    for (unsigned i = 0; i < 128; i += 4) pixels(from[i] | (uint32_t)from[i + 1] << 8 | (uint32_t)from[i + 2] << 16 | (uint32_t)from[i + 3] << 24);
    transfer(ICON_X + index % 8u * 16u, 128u + index / 8u, 16, 1);
    for (unsigned i = 0; i < 32; i += 4) pixels(palette[i] | (uint32_t)palette[i + 1] << 8 | (uint32_t)palette[i + 2] << 16 | (uint32_t)palette[i + 3] << 24);
}
void icon_draw(unsigned index, int x, int y, int w, int h, unsigned light) {
    quad(x, y, w, h, index % 16u * 16u, index / 16u * 16u, 15, 15, (ICON_X + index % 8u * 16u) >> 4 | (128u + index / 8u) << 6, ICON_X >> 6, light);
}
