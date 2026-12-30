/* The page's frame, lists, windows and the themes. Needs video.c, background.c and str.c. */
#include "ui.h"
#include "background.h"
#include "str.h"
#define RGB(r, g, b) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16)
const theme_t themes[] = {
    {"Black", RGB(0, 0, 0), RGB(0, 24, 72), RGB(200, 200, 208), RGB(0, 72, 184), RGB(255, 255, 255),
     RGB(240, 240, 240), RGB(152, 152, 160), RGB(104, 184, 255), 0},
    {"Grey", RGB(16, 16, 16), RGB(64, 64, 68), RGB(176, 176, 176), RGB(104, 104, 104), RGB(255, 255, 255),
     RGB(236, 236, 236), RGB(152, 152, 152), RGB(255, 208, 64), 0},
    {"Blue", RGB(0, 0, 80), RGB(0, 24, 160), RGB(160, 184, 255), RGB(224, 232, 255), RGB(0, 0, 80),
     RGB(240, 244, 255), RGB(144, 160, 224), RGB(255, 224, 96), 0},
    {"Green", RGB(0, 10, 4), RGB(0, 56, 24), RGB(0, 152, 72), RGB(0, 184, 88), RGB(0, 16, 6),
     RGB(120, 255, 168), RGB(48, 160, 88), RGB(216, 255, 120), 0},
    {"Amber", RGB(14, 6, 0), RGB(72, 32, 0), RGB(184, 112, 16), RGB(240, 152, 24), RGB(24, 10, 0),
     RGB(255, 200, 104), RGB(176, 120, 48), RGB(255, 240, 176), 0},
    {"Console", RGB(200, 202, 210), RGB(152, 156, 170), RGB(72, 76, 92), RGB(0, 88, 160), RGB(255, 255, 255),
     RGB(16, 18, 28), RGB(84, 88, 104), RGB(184, 0, 48), 1},
    {"Winter", RGB(12, 40, 84), RGB(104, 152, 200), RGB(184, 216, 244), RGB(216, 236, 252), RGB(12, 40, 84),
     RGB(244, 250, 255), RGB(152, 188, 224), RGB(144, 224, 255), 0},
    {"Midnight", RGB(10, 14, 36), RGB(56, 20, 88), RGB(128, 116, 184), RGB(104, 64, 208), RGB(255, 255, 255),
     RGB(228, 226, 245), RGB(146, 140, 188), RGB(255, 144, 208), 0},
};
const unsigned theme_count = sizeof themes / sizeof *themes;
const theme_t *theme = themes;
enum { SCROLLBAR_W = 6, SIGN_W = 14 };

void theme_set(unsigned i) {
    theme = &themes[i < theme_count ? i : 0];
    video_shadow = theme->light ? ~0u : mix(theme->back, 0, 160);
}

int row_height(font_t font) { return text_line(font) + 2; }
unsigned list_rows(void) { return (unsigned)(LIST_H / row_height(BODY)); }

void centered(font_t font, int x, int w, int y, const char *s, uint32_t color) {
    text(font, x + (w - text_width(font, s)) / 2, y, s, color);
}

static int tab_width(const char *name) { return text_width(SMALL, name) + 14; }

static void draw_tabs(const char *const *tabs, unsigned count, unsigned tab) {
    int x = PAGE_X + 4;
    for (unsigned i = 0; i < count; ++i) {
        const int w = tab_width(tabs[i]), on = i == tab, y = PAGE_Y - (on ? 14 : 12);
        fill(x, y, w, PAGE_Y - y, on ? theme->line : mix(theme->back, theme->line, 90));
        fill(x + 2, y + 1, w - 4, PAGE_Y - y - 1 + on, mix(theme->back, theme->line, on ? 70 : 24));
        text(SMALL, x + 7, y + 3, tabs[i], on ? theme->text : theme->dim);
        x += w + 2;
    }
}

void ui_page(const char *const *tabs, unsigned count, unsigned tab) {
    background_draw();
    draw_tabs(tabs, count, tab);
    frame(PAGE_X, PAGE_Y, PAGE_W, PAGE_H, theme->line);
    fill(PAGE_X, PAGE_END, PAGE_W, 1, theme->line);
    int x = PAGE_X + 4;                      /* the page is open to its tab */
    for (unsigned i = 0; i < count; ++i) {
        const int w = tab_width(tabs[i]);
        if (i == tab) fill(x + 2, PAGE_Y, w - 4, 1, mix(theme->back, theme->line, 70));
        x += w + 2;
    }
}

int ui_quiet;
void ui_info(const char *left, const char *right) {
    if (ui_quiet) return;
    int end = PAGE_X + PAGE_W - 10;
    if (right) {
        end -= text_width(SMALL, right);
        text(SMALL, end, PAGE_END + 5, right, theme->dim);
        end -= 10;
    }
    if (left) {
        const unsigned fits = (unsigned)text_fit(SMALL, left, end - PAGE_X - 10);
        text_n(SMALL, PAGE_X + 10, PAGE_END + 5, left, fits, theme->dim);
    }
}

void ui_message(const char *s) {
    text_n(SMALL, PAGE_X + 10, PAGE_END + 5, s, (unsigned)text_fit(SMALL, s, PAGE_W - 20), theme->accent);
}

/* The colour of a button's name: that of the pad for its four symbols. */
static uint32_t button_color(const char *button) {
    static const uint32_t pad[] = {
        RGB(124, 178, 232), RGB(255, 102, 102), RGB(255, 105, 248), RGB(64, 226, 160)};
    const unsigned sign = (uint8_t)button[0] - 0x80u;
    if (sign >= 4) return theme->accent;
    return theme->light ? mix(pad[sign], 0, 100) : pad[sign];
}

void ui_buttons(const char *const hints[][2], unsigned count) {
    int x = PAGE_X + 10;
    for (unsigned i = 0; i < count; ++i) {
        x = text(SMALL, x, PAGE_END + 17, hints[i][0], button_color(hints[i][0]));
        x = text(SMALL, x + 5, PAGE_END + 17, hints[i][1], theme->text) + 13;
    }
}

void cursor_set(cursor_t *cursor, unsigned row, unsigned count, unsigned rows) {
    if (!count) {
        cursor->row = cursor->first = 0;
        return;
    }
    if (row >= count) row = count - 1;
    cursor->row = row;
    if (row < cursor->first + 1) cursor->first = row ? row - 1 : 0;
    if (row + 2 > cursor->first + rows) cursor->first = row + 2 - rows;
    if (cursor->first + rows > count) cursor->first = count > rows ? count - rows : 0;
}

void cursor_move(cursor_t *cursor, int by, unsigned count, unsigned rows, int wrap) {
    if (!count) return;
    int to = (int)cursor->row + by;
    if (to < 0) to = wrap && cursor->row == 0 ? (int)count - 1 : 0;
    if (to >= (int)count) to = wrap && cursor->row == count - 1 ? 0 : (int)count - 1;
    cursor_set(cursor, (unsigned)to, count, rows);
}

static int width_of(const list_box_t *b, unsigned row) {
    return b->cut && row >= b->cut ? b->cut_w : b->w - 8;       /* 8: the scrollbar */
}

void list_focus(const list_box_t *b, const cursor_t *cursor, unsigned count) {
    const unsigned row = cursor->row - cursor->first;
    if (count) fill(b->x, b->y + (int)row * b->row_h, width_of(b, row), b->row_h, theme->focus);
}

/* How far a text that is `way` wider than its room has moved: there and back again, with a rest at both
 * ends. */
static int scrolled(int t, int way) {
    if (t < 70) return 0;
    if (t < 70 + way) return t - 70;
    if (t < 140 + way) return way;
    return 2 * way + 140 - t;
}

/* The chosen text, wider than its room. */
static void list_moving(const list_box_t *b, unsigned i, const char *s, int x, int y, int room,
                        uint32_t color) {
    static uint32_t since;
    static unsigned last = ~0u, sum;
    const unsigned now = checksum(s, str_len(s));       /* the text's place is the same for every row */
    if (last != i || sum != now) {
        last = i;
        sum = now;
        since = video_frame;
    }
    const int way = text_width(b->font, s) - room + 4;
    const int t = (int)((video_frame - since) % (unsigned)(2 * way + 140));
    clip(x, b->y, room, (int)b->rows * b->row_h);
    text(b->font, x - scrolled(t, way), y, s, color);
    clip_none();
}

void list_text(const list_box_t *b, const cursor_t *cursor, unsigned i, const char *s, const char *sign,
               const char *right, uint32_t color) {
    const int on = i == cursor->row;
    const int y = b->y + (int)(i - cursor->first) * b->row_h + (b->row_h - text_line(b->font)) / 2;
    const uint32_t shadow = video_shadow, light = (theme->focus_text & 255) + (theme->focus_text >> 8 & 255);
    int x = b->x + 4, end = b->x + width_of(b, i - cursor->first) - 6;
    if (on) {
        color = theme->focus_text;
        if (light < 256) video_shadow = ~0u;            /* dark letters: no shadow */
    }
    if (sign) text(b->font, x, y, sign, on ? color : theme->accent);
    x += SIGN_W;
    if (right) {
        end -= text_width(b->font, right);
        text(b->font, end, y, right, on ? color : theme->dim);
        end -= 8;
    }
    const int room = end - x;
    if (text_width(b->font, s) <= room) {
        text(b->font, x, y, s, color);
    } else if (on) {
        list_moving(b, i, s, x, y, room, color);
    } else {
        const unsigned fits = (unsigned)text_fit(b->font, s, room - text_width(b->font, "..."));
        text(b->font, text_n(b->font, x, y, s, fits, color), y, "...", theme->dim);
    }
    video_shadow = shadow;
}

void list_scrollbar(const list_box_t *b, const cursor_t *cursor, unsigned count) {
    if (count <= b->rows) return;
    const int whole = (int)b->rows * b->row_h, part = whole * (int)b->rows / (int)count;
    const int h = part < 10 ? 10 : part;
    const int x = b->x + b->w - SCROLLBAR_W;
    fill(x, b->y, SCROLLBAR_W, whole, mix(theme->back, theme->line, 60));
    fill(x, b->y + (whole - h) * (int)cursor->first / (int)(count - b->rows), SCROLLBAR_W, h, theme->line);
}

int wrapped(int x, int y, int w, unsigned lines, const char *s, uint32_t color) {
    for (; lines && *s; --lines) {
        unsigned n = (unsigned)text_fit(SMALL, s, w), k = n;
        /* break at a space; the last line makes room for dots */
        if (s[n]) {
            while (k && s[k] != ' ') --k;
            if (k) n = k;
            if (lines == 1) n = (unsigned)text_fit(SMALL, s, w - 24);
        }
        const int end = text_n(SMALL, x, y, s, n, color);
        if (lines == 1 && s[n]) text(SMALL, end, y, "...", color);
        s += n;
        while (*s == ' ') ++s;
        y += text_line(SMALL) + 2;
    }
    return y;
}

void window(int w, int h, int *x, int *y, const char *title) {
    const int head = title ? text_line(BODY) + 11 : 4;
    h += head;
    shade(0, 0, SCREEN_W, SCREEN_H, theme->light ? 0x808080 : 0);
    *x = (SCREEN_W - w) / 2;
    *y = (SCREEN_H - h) / 2;
    fill(*x, *y, w, h, theme->back);
    frame(*x, *y, w, h, theme->line);
    if (title) {
        text_n(BODY, *x + 14, *y + 6, title, (unsigned)text_fit(BODY, title, w - 24), theme->accent);
        fill(*x, *y + head - 1, w, 1, theme->line);
    }
    *y += head;
}

void progress(int x, int y, int w, unsigned part, unsigned whole) {
    frame(x, y, w, 8, theme->line);
    if (!whole) return;
    if (part > whole) part = whole;
    fill(x + 4, y + 2, (int)((unsigned)(w - 8) * part / whole), 4, theme->accent);
}
