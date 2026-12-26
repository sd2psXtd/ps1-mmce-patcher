/* Renders the fonts of the game menu (menu/assets/Barlow-*.ttf, SIL Open Font License) into one 4-bit texture page each.
 * The screen has 512 columns for a 4:3 picture, so a pixel is 0.625 as wide as high (240 lines): glyphs are drawn
 * 1.6 times as wide as they are high.
 *   make font */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define STB_TRUETYPE_IMPLEMENTATION
#pragma GCC diagnostic ignored "-Wunused-function"
#include "stb_truetype.h"

enum { PAGE = 256, FIRST = 32, GLYPHS = 224 };   /* ISO 8859-1 without the control characters */
static unsigned char *load(const char *dir, const char *name) {
    char path[512]; snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "rb"); if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
    unsigned char *b = malloc((size_t)n); if (fread(b, 1, (size_t)n, f) != (size_t)n) exit(1);
    fclose(f); return b;
}
/* Symbols at 128 and up: the pad's four, star, folder, disc, several discs, memory card, check mark, arrow, gear. x to the right, y down, -1 to 1. */
enum { SYMBOLS = 128, SYMBOL_COUNT = 12 };
static double line_distance(double x, double y, double ax, double ay, double bx, double by) {
    double dx = bx - ax, dy = by - ay, t = ((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy);
    t = t < 0 ? 0 : t > 1 ? 1 : t; x -= ax + t * dx; y -= ay + t * dy;
    return sqrt(x * x + y * y);
}
static int inside(int symbol, double x, double y) {
    const double r = sqrt(x * x + y * y), pen = 0.15;
    switch (symbol) {
    case 0: return line_distance(x, y, -.7, -.7, .7, .7) < pen || line_distance(x, y, -.7, .7, .7, -.7) < pen;
    case 1: return fabs(r - .78) < pen;
    case 2: return fmax(fabs(x), fabs(y)) < .85 && fmax(fabs(x), fabs(y)) > .85 - 2 * pen;
    case 3: return line_distance(x, y, 0, -.72, .82, .68) < pen || line_distance(x, y, 0, -.72, -.82, .68) < pen || line_distance(x, y, -.82, .68, .82, .68) < pen;
    case 4: { double a = atan2(x, -y), k = fmod(a + 7 * M_PI / 5, 2 * M_PI / 5) - M_PI / 5, out = .95, in = .40;   /* a star */
        double px = r * sin(fabs(k)), py = r * cos(k), qx = in * sin(M_PI / 5), qy = in * cos(M_PI / 5);
        return (qx - 0) * (py - out) - (qy - out) * (px - 0) < 0; }
    case 5: return y > -.45 ? fabs(x) < .92 && y < .72 : x > -.92 && x < -.05 && y > -.72;
    case 6: return r < .92 && (r > .34 || r < .14);
    case 7: { double q = sqrt((x + .25) * (x + .25) + (y - .1) * (y - .1)), u = sqrt((x - .28) * (x - .28) + (y + .12) * (y + .12));
        return (q < .68 && (q > .25 || q < .1)) || (u < .68 && q > .8); }
    case 8: return fabs(x) < .62 && y > -.9 && y < .9 && !(fabs(x) < .36 && y > -.6 && y < .1) && !(x > .3 && y < -.62 + (x - .3));
    case 9: return line_distance(x, y, -.7, .05, -.2, .55) < pen + .04 || line_distance(x, y, -.2, .55, .75, -.55) < pen + .04;
    case 10: return x > -.4 && x < .55 && fabs(y) < (.55 - x) * .85;
    case 11: { double a = atan2(y, x), t = cos(8 * a) > 0 ? .95 : .7; return r < t && r > .32; }
    }
    return 0;
}
static void symbol(unsigned char *to, int pitch, int which, int w, int h) {
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        int n = 0;
        for (int i = 0; i < 64; ++i) n += inside(which, ((x + (i % 8 + .5) / 8) / w * 2 - 1) * 1.04, ((y + (i / 8 + .5) / 8) / h * 2 - 1) * 1.04);
        to[y * pitch + x] = (unsigned char)(n * 255 / 64);
    }
}
static void font(const char *dir, const char *file, const char *name, double height, double stretch, int last, int half) {
    static unsigned char page[PAGE][PAGE]; memset(page, 0, sizeof page);
    unsigned char *ttf = load(dir, file); stbtt_fontinfo f; stbtt_InitFont(&f, ttf, 0);
    const float sy = stbtt_ScaleForPixelHeight(&f, (float)height), sx = (float)(sy * stretch);
    int ascent, descent, gap; stbtt_GetFontVMetrics(&f, &ascent, &descent, &gap);
    const int base = (int)(ascent * sy + 0.5f);
    int x = 0, y = 0, row = 0; const int width = half ? PAGE / 2 : PAGE;
    printf("static const glyph_t %s_glyphs[%d] = {\n", name, GLYPHS);
    for (int i = 0; i < GLYPHS; ++i) {
        const int code = FIRST + i, sign = code - SYMBOLS, is_sign = sign >= 0 && sign < SYMBOL_COUNT;
        const int skip = !is_sign && ((code >= 127 && code < 161) || code > last);
        int advance, bearing, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        stbtt_GetCodepointHMetrics(&f, code, &advance, &bearing);
        if (!skip) stbtt_GetCodepointBitmapBox(&f, code, sx, sy, &x0, &y0, &x1, &y1);
        if (is_sign) { y1 = (int)(height * .69 + .5); x1 = (int)(y1 * 1.6 + .5); x0 = 1; x1 += x0; y0 = 0; }
        const int w = x1 - x0, h = y1 - y0, top = is_sign ? base - y1 + (int)(height * .06 + .5) : base + y0;
        if (x + w > width) { x = 0; y += row + 1; row = 0; }
        if (y + h > PAGE) { fprintf(stderr, "%s: page full at %d\n", name, code); exit(1); }
        if (is_sign) symbol(&page[y][x], PAGE, sign, w, h);
        else if (w && h) stbtt_MakeCodepointBitmap(&f, &page[y][x], w, h, PAGE, sx, sy, code);
        printf("{%d,%d,%d,%d,%d,%d,%d},%s", x, y, w, h, x0, top, skip ? 0 : is_sign ? w + 3 : (int)(advance * sx + 0.5f), i % 8 == 7 ? "\n" : "");
        x += w + 1; if (h > row) row = h;
    }
    const int rows = y + row;
    printf("};\nstatic const uint8_t %s_page[] = {   /* %d x %d, 4 bits, two pixels a byte, run lengths: 0 n (n empty bytes), else the byte */\n", name, width, rows);
    unsigned zeros = 0, out = 0, bytes = 0;
    for (int r = 0; r < rows; ++r) for (int c = 0; c < width; c += 2) {
        const unsigned a = (page[r][c] + 8u) / 17u, b = (page[r][c + 1] + 8u) / 17u, v = a | b << 4;
        if (!v && zeros < 255) { ++zeros; continue; }
        if (zeros) { printf("0,%u,", zeros); zeros = 0; bytes += 2; }
        if (!v) { zeros = 1; continue; }
        printf("%u,%s", v, ++out % 32 ? "" : "\n"); ++bytes;
    }
    if (zeros) { printf("0,%u,", zeros); bytes += 2; }
    printf("};\nenum { %s_ROWS = %d, %s_WIDTH = %d, %s_LINE = %d };\n", name, rows, name, width, name, (int)((ascent - descent) * sy + 0.5f));
    fprintf(stderr, "%s: %d rows of %d, %u bytes, line %d, base %d\n", name, rows, width, bytes, (int)((ascent - descent) * sy + 0.5f), base);
    free(ttf);
}
int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "menu/assets";
    puts("/* Made by tools/mkfont.c from Barlow (assets/OFL.txt). */");
    font(dir, "Barlow-Medium.ttf", "small", 13.0, 1.5, 255, 1);
    font(dir, "Barlow-Medium.ttf", "body", 16.0, 1.55, 255, 0);
    font(dir, "Barlow-SemiBold.ttf", "title", 22.0, 1.55, 126, 0);
    return 0;
}
