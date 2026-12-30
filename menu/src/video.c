/* Drawing with the GPU: rectangles, lines, text, pictures, the two buffers. Needs font_data.inc and
 * pv2_request.h. */
#include "video.h"
#include "platform.h"
#include "pv2_request.h"
#include "font_data.inc"

int video_pal;
uint32_t video_frame;
static int back;                      /* the buffer that is drawn: 0 or 1 */
static int clip_x0, clip_y0, clip_x1, clip_y1;

/* VRAM right of the buffers: the fonts (4 bits), two covers and below them the backdrop (8 bits), icons;
 * at the bottom the palettes. */
enum { FONT_X = 512, PICTURE_X = 640, ICON_X = 896 };
enum { PICTURE_CLUT_Y = 496, CLUT_X = 512, CLUT_Y = 500, CLUT_ROWS = 4 };
/* In the page of the fonts every letter has a pixel more to the right and below, for its shadow. */
typedef struct { uint8_t w, h, y, across; } sheet_t;
static const sheet_t small = {8, 8, 0, 25}, large = {12, 12, 81, 19}, symbol = {12, 8, 238, 19};
enum { FONT_ROWS = 247 };
int video_large;
uint32_t video_shadow;

enum { FIRST_LETTER = 32, LETTERS = 224, SYMBOL_STEP = 13, FIRST_SYMBOL = 0x80 };
enum { VBLANK = 1 };                  /* in the interrupt registers */

/* The first word of a command waits until the GPU is through with the one before (bit 26). Then the FIFO
 * is empty, and its 16 words take what follows (gp): the console clears bit 28 with the first word of a
 * polygon, so waiting for it there would never end. Pixels wait for bit 28 as DMA does; MiSTer keeps bit
 * 26 low for the whole transfer. */
static void begin(uint32_t word) { while (!(GP1 & 1u << 26)) {} GP0 = word; }
static void gp(uint32_t word) { GP0 = word; }
static void pixels(uint32_t word) { while (!(GP1 & (1u << 26 | 1u << 28))) {} GP0 = word; }

static void area(int x0, int y0, int x1, int y1) {
    const int top = back * 256;
    begin(0xe3000000u | (uint32_t)x0 | (uint32_t)(y0 + top) << 10);
    begin(0xe4000000u | (uint32_t)(x1 - 1) | (uint32_t)(y1 - 1 + top) << 10);
}
void clip(int x, int y, int w, int h) {
    clip_x0 = x < 0 ? 0 : x;
    clip_y0 = y < 0 ? 0 : y;
    clip_x1 = x + w > SCREEN_W ? SCREEN_W : x + w;
    clip_y1 = y + h > SCREEN_H ? SCREEN_H : y + h;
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
static int ink(const sheet_t *s, unsigned i, int x, int y) {
    if (x < 0 || y < 0 || x >= s->w || y >= s->h) return 0;
    if (s == &small) return small_font[i][y] >> (7 - x) & 1;
    if (s == &large) return large_font[i][y] >> (7 - x / 2) & 1;          /* 6 x 12, twice as wide */
    return symbols[i][y] >> (11 - x) & 1;
}
/* One pixel of the page of a font, a cell being a letter with the space for its shadow. */
static uint32_t font_pixel(const sheet_t *s, unsigned first, unsigned count, unsigned x, int row) {
    const unsigned cell = x / (s->w + 1u), i = first + cell;
    const int column = (int)(x % (s->w + 1u));
    if (cell >= s->across || i >= count) return 0;
    if (ink(s, i, column, row)) return 1;
    return ink(s, i, column - 1, row - 1) ? 2 : 0;
}

/* Which font a line of the page belongs to. */
static const sheet_t *sheet_of_line(unsigned y) {
    if (y >= symbol.y) return &symbol;
    return y >= large.y ? &large : &small;
}

/* Colour 1: the letter, 2: its shadow. */
static void load_fonts(void) {
    transfer(FONT_X, 0, 64, FONT_ROWS);
    for (unsigned y = 0; y < FONT_ROWS; ++y) {
        const sheet_t *const s = sheet_of_line(y);
        const unsigned count = s == &symbol ? sizeof symbols / sizeof *symbols : LETTERS;
        const unsigned first = (y - s->y) / (s->h + 1u) * s->across;
        const int row = (int)((y - s->y) % (s->h + 1u));
        uint32_t word = 0;
        for (unsigned x = 0; x < 256; ++x) {
            word |= font_pixel(s, first, count, x, row) << x % 8u * 4u;
            if (x % 8u == 7) {
                pixels(word);
                word = 0;
            }
        }
    }
}

static uint32_t mode_word(void) { return 2u | (video_pal ? 8u : 0u); }     /* 512 columns, 15 bits */

static void display_mode(void) {
    GP1 = 0x08000000u | mode_word();
    GP1 = 0x06000000u | 0x260u | (0x260u + 2560u) << 12;
    /* 240 lines, where every TV shows them */
    GP1 = 0x07000000u | (video_pal ? 0x2fu | 0x11fu << 10 : 0x10u | 0x100u << 10);
}

/* VIDEO_AUTO: the region letter in the console's ROM. */
static void choose_standard(int mode) {
    video_pal = mode == VIDEO_AUTO ? REG8(0xbfc7ff52) == 'E' : mode == VIDEO_PAL;
}

void video_set_mode(int mode) {
    choose_standard(mode);
    GP1 = 0x03000001;                                   /* display off */
    display_mode();
    GP1 = 0x05000000u | (uint32_t)(back ^ 1) * 256u << 10;
    GP1 = 0x03000000;                                   /* display on */
}

void video_init(int mode) {
    GP1 = 0x00000000;
    /* its answers are not to be trusted right after the reset */
    for (volatile unsigned i = 0; i < 4096; ++i) {}
    GP1 = 0x01000000;
    GP1 = 0x02000000;
    GP1 = 0x04000000;
    choose_standard(mode);
    GP1 = 0x03000001;
    display_mode();
    for (unsigned i = 0; i < 2; ++i) {                  /* 512 lines at once would be none */
        begin(0x02000000);
        gp(i * 256u << 16);
        gp(SCREEN_W | 256u << 16);
    }
    begin(0xe1000000u | 1u << 9);
    begin(0xe2000000);
    begin(0xe5000000);
    begin(0xe6000000);
    load_fonts();
    back = 0;
    GP1 = 0x05000000u | 256u << 10;
    GP1 = 0x03000000;
}

/* Palettes of the text: one for each colour (and shadow), 128 of them. */
static struct { uint32_t color, shadow; } cluts[32 * CLUT_ROWS];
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
static uint32_t clut(uint32_t color) {
    unsigned i = 0;
    while (i < clut_count && (cluts[i].color != color || cluts[i].shadow != video_shadow)) ++i;
    if (i == clut_count) {
        if (i == sizeof cluts / sizeof *cluts) i = clut_count = 0;
        ++clut_count;
        cluts[i].color = color;
        cluts[i].shadow = video_shadow;
        transfer(CLUT_X + i % 32u * 16u, CLUT_Y + i / 32u, 16, 1);
        pixels((uint32_t)color15(color) << 16);
        pixels(~video_shadow ? color15(video_shadow) : 0u);
        for (unsigned k = 0; k < 6; ++k) pixels(0);
    }
    return (CLUT_X + i % 32u * 16u) >> 4 | (CLUT_Y + i / 32u) << 6;
}
static uint32_t vertex(int x, int y) { return ((uint32_t)x & 0xffffu) | (uint32_t)(y + back * 256) << 16; }

void video_begin(void) { clip_none(); }
_Static_assert(PV2_FONT_ACROSS == 25 && PV2_FONT_CELL == 9 && PV2_FONT_STEP == 8,
               "the patcher writes with the small font");
uint32_t video_hand_over(uint32_t color, uint32_t *palette) {
    back ^= 1;
    clip_none();
    *palette = clut(color);
    begin(0xe1000000u | FONT_X >> 6);
    while (!(GP1 & 1u << 26)) {}
    return (uint32_t)back * 256u;
}
void video_end(void) {
    while (!(GP1 & 1u << 26)) {}      /* all drawn */
    REG32(0xbf801070) = ~(uint32_t)VBLANK;
    while (!(REG32(0xbf801070) & VBLANK)) {}
    GP1 = 0x05000000u | (uint32_t)back * 256u << 10;
    back ^= 1;
    ++video_frame;
}
void fill(int x, int y, int w, int h, uint32_t color) {
    if (w <= 0 || h <= 0) return;
    begin(0x60000000u | color);
    gp(vertex(x, y));
    gp((uint32_t)w | (uint32_t)h << 16);
}

void frame(int x, int y, int w, int h, uint32_t color) {
    fill(x, y, w, 1, color);
    fill(x, y + h - 1, w, 1, color);
    fill(x, y, 2, h, color);
    fill(x + w - 2, y, 2, h, color);
}

void line(int x0, int y0, int x1, int y1, uint32_t color) {
    begin(0x40000000u | color);
    gp(vertex(x0, y0));
    gp(vertex(x1, y1));
}

void shade(int x, int y, int w, int h, uint32_t color) {
    if (w <= 0 || h <= 0) return;
    begin(0xe1000000u | 1u << 9);        /* half and half */
    begin(0x62000000u | color);
    gp(vertex(x, y));
    gp((uint32_t)w | (uint32_t)h << 16);
}

void gradient(int x, int y, int w, int h, uint32_t top, uint32_t bottom) {
    begin(0xe1000000u | 1u << 9);        /* dithered */
    begin(0x38000000u | top);
    gp(vertex(x, y));
    gp(top);
    gp(vertex(x + w, y));
    gp(bottom);
    gp(vertex(x, y + h));
    gp(bottom);
    gp(vertex(x + w, y + h));
}

static void quad(int x, int y, int w, int h, unsigned u, unsigned v, unsigned uw, unsigned vh,
                 uint32_t palette, uint32_t page, unsigned light);
static const sheet_t *sheet(font_t font) { return font == BODY && video_large ? &large : &small; }
static int is_symbol(char c) {
    return (uint8_t)c - (unsigned)FIRST_SYMBOL < sizeof symbols / sizeof *symbols;
}
static int advance(font_t font, char c) {
    return is_symbol(c) ? SYMBOL_STEP : sheet(font)->w << (font == TITLE);
}
int text_line(font_t font) { return sheet(font)->h << (font == TITLE); }

int text_width_n(font_t font, const char *s, unsigned n) {
    int w = 0;
    for (; n && *s; --n) w += advance(font, *s++);
    return w;
}

int text_width(font_t font, const char *s) { return text_width_n(font, s, ~0u); }

int text_fit(font_t font, const char *s, int width) {
    int n = 0;
    for (; s[n]; ++n) {
        if ((width -= advance(font, s[n])) < 0) break;
    }
    return n;
}

/* The place of a character in the sheet of its font; what the font does not have is '?'. */
static unsigned glyph(unsigned c, int symbol_sheet) {
    if (symbol_sheet) return c - FIRST_SYMBOL;
    if (c < FIRST_LETTER || (c >= 127 && c < 160)) return '?' - FIRST_LETTER;
    return c - FIRST_LETTER;
}

static void draw_letter(font_t font, int x, int y, char c, uint32_t palette) {
    const int sign = is_symbol(c);
    const sheet_t *const f = sign ? &symbol : sheet(font);
    const unsigned i = glyph((uint8_t)c, sign);
    const unsigned u = i % f->across * (f->w + 1u), v = f->y + i / f->across * (f->h + 1u);
    if (font == TITLE && !sign) {
        quad(x, y, 2 * (f->w + 1), 2 * (f->h + 1), u, v, f->w + 1u, f->h + 1u, palette, FONT_X >> 6, 128);
        return;
    }
    const int down = (text_line(font) - f->h) / 2;      /* a symbol in the middle of the line */
    begin(0xe1000000u | FONT_X >> 6);
    begin(0x65000000u);
    gp(vertex(x, sign ? y + down : y));
    gp(u | v << 8 | palette << 16);
    gp((f->w + 1u) | (f->h + 1u) << 16);
}

/* Many callers: a copy in each of them would make the program 5 KiB bigger. */
__attribute__((noinline))
int text_n(font_t font, int x, int y, const char *s, unsigned n, uint32_t color) {
    const uint32_t palette = clut(color);
    for (; n && *s; --n, ++s) {
        const int step = advance(font, *s);
        if (*s != ' ' && x < clip_x1 && x + step >= clip_x0) draw_letter(font, x, y, *s, palette);
        x += step;
    }
    return x;
}

int text(font_t font, int x, int y, const char *s, uint32_t color) {
    return text_n(font, x, y, s, ~0u, color);
}

/* ---- pictures ---- */
static void palette_load(unsigned y, const uint16_t palette[256]) {
    transfer(CLUT_X, y, 256, 1);
    for (unsigned i = 0; i < 256; i += 2) pixels(palette[i] | (uint32_t)palette[i + 1] << 16);
}

static void bytes_load(const uint8_t *from, unsigned bytes) {
    for (unsigned i = 0; i < bytes; i += 4) {
        const uint32_t low = from[i] | (uint32_t)from[i + 1] << 8;
        pixels(low | (uint32_t)from[i + 2] << 16 | (uint32_t)from[i + 3] << 24);
    }
}
void picture_palette(unsigned slot, const uint16_t palette[256]) {
    palette_load(PICTURE_CLUT_Y + slot, palette);
}
/* An 8-bit page is 128 halfwords wide: the slots lie side by side at PICTURE_X, 256 lines each. */
void picture_rows(unsigned slot, unsigned width, unsigned y, unsigned rows, const uint8_t *from) {
    transfer(PICTURE_X + slot * 128u, y, width / 2u, rows);
    bytes_load(from, width * rows);
}
/* A textured rectangle, scaled. */
static void quad(int x, int y, int w, int h, unsigned u, unsigned v, unsigned uw, unsigned vh,
                 uint32_t palette, uint32_t page, unsigned light) {
    /* darker than it is: dithered, 32 steps would be seen */
    begin(0xe1000000u | (light < 128 ? 1u << 9 : 0u));
    begin(0x2c000000u | light | light << 8 | light << 16);
    gp(vertex(x, y));
    gp(u | v << 8 | palette << 16);
    gp(vertex(x + w, y));
    gp((u + uw) | v << 8 | page << 16);
    gp(vertex(x, y + h));
    gp(u | (v + vh) << 8);
    gp(vertex(x + w, y + h));
    gp((u + uw) | (v + vh) << 8);
}

void picture_draw(unsigned slot, int x, int y, int w, int h, unsigned from_w, unsigned from_h,
                  unsigned light) {
    if (from_w > 255) from_w = 255;
    const uint32_t palette = CLUT_X >> 4 | (PICTURE_CLUT_Y + slot) << 6;
    quad(x, y, w, h, 0, 0, from_w, from_h, palette, (PICTURE_X + slot * 128u) >> 6 | 1u << 7, light);
}

void backdrop_palette(const uint16_t palette[256]) { palette_load(PICTURE_CLUT_Y + 2, palette); }

void backdrop_rows(unsigned y, unsigned rows, const uint8_t *from) {
    transfer(PICTURE_X, 256u + y, 256, rows);
    bytes_load(from, 512u * rows);
}

void backdrop_draw(unsigned light) {
    const uint32_t palette = CLUT_X >> 4 | (PICTURE_CLUT_Y + 2) << 6;
    for (unsigned i = 0; i < 2; ++i) {                      /* a page each half of the screen */
        const uint32_t page = (PICTURE_X + i * 128u) >> 6 | 1u << 4 | 1u << 7;
        quad((int)i * 256, 0, 256, SCREEN_H, 0, 0, 255, SCREEN_H, palette, page, light);
    }
}

void icon_load(unsigned index, const uint8_t *palette, const uint8_t *from) {
    transfer(ICON_X + index % 16u * 4u, index / 16u * 16u, 4, 16);
    bytes_load(from, 128);
    transfer(ICON_X + index % 8u * 16u, 128u + index / 8u, 16, 1);
    bytes_load(palette, 32);
}

void icon_draw(unsigned index, int x, int y, int w, int h, unsigned light) {
    const uint32_t palette = (ICON_X + index % 8u * 16u) >> 4 | (128u + index / 8u) << 6;
    quad(x, y, w, h, index % 16u * 16u, index / 16u * 16u, 15, 15, palette, ICON_X >> 6, light);
}
