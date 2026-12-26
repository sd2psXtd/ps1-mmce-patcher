#include "ui.h"
#include "str.h"
#include "video.h"
#define RGB(r, g, b) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16)
const theme_t themes[] = {
    {"Midnight", RGB(10, 16, 40), RGB(28, 12, 52), RGB(14, 20, 46), RGB(20, 28, 60), RGB(48, 60, 110), RGB(60, 110, 240), RGB(255, 255, 255), RGB(220, 226, 245), RGB(132, 144, 184), RGB(104, 176, 255)},
    {"Graphite", RGB(20, 20, 22), RGB(38, 38, 42), RGB(18, 18, 20), RGB(32, 32, 36), RGB(66, 66, 72), RGB(236, 124, 32), RGB(20, 12, 4), RGB(228, 228, 230), RGB(142, 142, 150), RGB(250, 156, 60)},
    {"Classic", RGB(120, 122, 132), RGB(74, 76, 88), RGB(54, 56, 66), RGB(196, 198, 206), RGB(150, 152, 162), RGB(0, 104, 168), RGB(255, 255, 255), RGB(24, 26, 34), RGB(92, 94, 106), RGB(228, 0, 60)},
    {"Light", RGB(232, 236, 244), RGB(200, 208, 224), RGB(250, 250, 252), RGB(244, 246, 250), RGB(196, 204, 220), RGB(40, 96, 220), RGB(255, 255, 255), RGB(28, 34, 50), RGB(104, 112, 134), RGB(24, 84, 212)},
    {"Forest", RGB(6, 26, 22), RGB(14, 46, 34), RGB(8, 28, 24), RGB(14, 40, 34), RGB(36, 78, 66), RGB(44, 160, 108), RGB(2, 20, 12), RGB(214, 236, 224), RGB(120, 162, 144), RGB(98, 224, 160)},
    {"Winter", RGB(56, 104, 160), RGB(176, 208, 236), RGB(30, 66, 116), RGB(224, 238, 250), RGB(160, 192, 224), RGB(30, 108, 190), RGB(255, 255, 255), RGB(16, 44, 80), RGB(84, 116, 156), RGB(20, 96, 184)},
};
const unsigned theme_count = sizeof themes / sizeof *themes;
const theme_t *theme = themes;
void ui_begin(void) { gradient(0, 0, SCREEN_W, SCREEN_H, theme->top, theme->bottom); }
/* What the header is drawn on is dark or light, whatever the lists are. */
static uint32_t on_bar(int bright) {
    const uint32_t c = theme->bar; const unsigned light = (c & 255) + (c >> 8 & 255) * 2 + (c >> 16 & 255);
    return light > 480 ? (bright ? RGB(20, 26, 40) : RGB(100, 108, 128)) : (bright ? RGB(255, 255, 255) : RGB(150, 160, 190));
}
void ui_header(const char *const *pages, unsigned count, unsigned page, const char *right) {
    fill(0, 0, SCREEN_W, 33, theme->bar);
    fill(0, 33, SCREEN_W, 1, theme->line);
    int x = 20;
    for (unsigned i = 0; i < count; ++i) {
        const int w = text_width(BODY, pages[i]);
        text(BODY, x, 13, pages[i], on_bar(i == page), theme->bar);
        if (i == page) fill(x, 31, w, 2, theme->accent);
        x += w + 11;
    }
    if (right) text(SMALL, SCREEN_W - 20 - text_width(SMALL, right), 16, right, on_bar(0), theme->bar);
}
void ui_footer(const char *const hints[][2], unsigned count, const char *message) {
    const int y = SCREEN_H - 27;
    fill(0, y, SCREEN_W, 27, theme->bar);
    fill(0, y - 1, SCREEN_W, 1, theme->line);
    if (message) { text(SMALL, 20, y + 4, message, on_bar(1), theme->bar); return; }
    int x = 20;
    for (unsigned i = 0; i < count; ++i) {
        const char *b = hints[i][0];
        if ((uint8_t)*b >= 128) x = text(SMALL, x, y + 4, b, theme->accent, theme->bar);
        else {
            const int w = text_width(SMALL, b) + 8;
            fill_round(x, y + 4, w, 13, theme->accent);
            text(SMALL, x + 4, y + 4, b, theme->bar, theme->accent); x += w;
        }
        x = text(SMALL, x + 4, y + 4, hints[i][1], on_bar(0), theme->bar) + 14;
    }
}
void cursor_set(cursor_t *c, unsigned at, unsigned count, unsigned rows) {
    const unsigned old = c->at - c->first;
    if (!count) { c->at = c->first = 0; return; }
    if (at >= count) at = count - 1;
    c->at = at;
    if (at < c->first + 1) c->first = at ? at - 1 : 0;
    if (at + 2 > c->first + rows) c->first = at + 2 - rows;
    if (c->first + rows > count) c->first = count > rows ? count - rows : 0;
    c->slide += ((int)old - (int)(c->at - c->first)) * 256;
}
void cursor_move(cursor_t *c, int by, unsigned count, unsigned rows, int wrap) {
    if (!count) return;
    int to = (int)c->at + by;
    if (to < 0) to = wrap && c->at == 0 ? (int)count - 1 : 0;
    if (to >= (int)count) to = wrap && c->at == count - 1 ? 0 : (int)count - 1;
    cursor_set(c, (unsigned)to, count, rows);
}
void list_panel(const list_box_t *b) { fill_round(b->x, b->y, b->w, (int)b->rows * b->row_h + 6, theme->panel); }
void list_focus(const list_box_t *b, cursor_t *c, unsigned count) {
    if (!count) return;
    c->slide -= c->slide / 3; if (c->slide > -24 && c->slide < 24) c->slide = 0;
    int y = (int)(c->at - c->first) * b->row_h + c->slide * b->row_h / 256;
    const int last = ((int)b->rows - 1) * b->row_h;
    if (y < 0) y = 0;
    if (y > last) y = last;
    fill_round(b->x + 4, b->y + 3 + y, b->w - 8, b->row_h, theme->focus);
}
void list_text(const list_box_t *b, const cursor_t *c, unsigned i, const char *s, const char *icon, const char *right, uint32_t color) {
    const int chosen = i == c->at, resting = chosen && !c->slide, y = b->y + 3 + (int)(i - c->first) * b->row_h + (b->row_h - text_line(BODY)) / 2;
    const uint32_t behind = resting ? theme->focus : theme->panel, ink = resting ? theme->focus_text : color;
    if (chosen && c->slide) return;                                /* the bar comes: one or two pictures without the text */
    int x = b->x + 10, end = b->x + b->w - 12;
    if (icon) { text(BODY, x, y, icon, resting ? theme->focus_text : theme->accent, behind); }
    x += 20;
    if (right) { const int w = text_width(SMALL, right); end -= w; text(SMALL, end, y + 2, right, resting ? theme->focus_text : theme->dim, behind); end -= 6; }
    const int w = text_width(BODY, s), room = end - x;
    clip(x, b->y, room, (int)b->rows * b->row_h + 6);
    int shift = 0;
    if (w > room) {
        if (chosen) {                                              /* there and back again */
            static uint32_t since; static unsigned last = ~0u; static const char *of;
            if (last != i || of != s) { last = i; of = s; since = video_frame; }
            const int way = w - room + 6; int t = (int)((video_frame - since) % (unsigned)(2 * way + 140));
            shift = t < 70 ? 0 : t < 70 + way ? t - 70 : t < 140 + way ? way : 2 * way + 140 - t;
        }
    }
    text(BODY, x - shift, y, s, ink, behind);
    clip_none();
    if (w > room && !chosen) {                                     /* fades out at the end */
        fill(end - 14, y, 14, text_line(BODY), theme->panel);
        text(BODY, end - 13, y, "...", theme->dim, theme->panel);
    }
}
void list_scrollbar(const list_box_t *b, const cursor_t *c, unsigned count) {
    if (count <= b->rows) return;
    const int whole = (int)b->rows * b->row_h - 4, h = whole * (int)b->rows / (int)count < 10 ? 10 : whole * (int)b->rows / (int)count;
    fill(b->x + b->w - 5, b->y + 5, 2, whole, theme->line);
    fill(b->x + b->w - 5, b->y + 5 + (whole - h) * (int)c->first / (int)(count - b->rows), 2, h, theme->accent);
}
int wrapped(int x, int y, int w, unsigned lines, const char *s, uint32_t color, uint32_t behind) {
    for (; lines && *s; --lines) {
        unsigned n = (unsigned)text_fit(SMALL, s, w), k = n;
        if (s[n]) { while (k && s[k] != ' ') --k; if (k) n = k; if (lines == 1 && s[n] && n > 2) n = (unsigned)text_fit(SMALL, s, w - 10); }
        const int end = text_n(SMALL, x, y, s, n, color, behind);
        if (lines == 1 && s[n]) text(SMALL, end, y, "...", color, behind);
        s += n; while (*s == ' ') ++s;
        y += text_line(SMALL);
    }
    return y;
}
void window(int w, int h, int *x, int *y, const char *title) {
    shade(0, 0, SCREEN_W, SCREEN_H, 0);
    *x = (SCREEN_W - w) / 2; *y = (SCREEN_H - h) / 2;
    fill_round(*x - 2, *y - 1, w + 4, h + 2, theme->line);
    fill_round(*x, *y, w, h, theme->panel);
    if (title) { text(BODY, *x + 14, *y + 6, title, theme->text, theme->panel); fill(*x + 14, *y + 25, w - 28, 1, theme->line); *y += 30; }
}
void progress(int x, int y, int w, unsigned part, unsigned whole) {
    fill(x, y, w, 5, theme->line);
    if (whole) fill(x, y, (int)((unsigned)w * (part > whole ? whole : part) / whole), 5, theme->accent);
}
