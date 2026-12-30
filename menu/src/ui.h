#ifndef UI_H
#define UI_H
#include "video.h"
#include <stdint.h>
/* Buttons as they are in the pad's reply */
enum {
    SELECT = 1, START = 1 << 3, UP = 1 << 4, RIGHT = 1 << 5, DOWN = 1 << 6, LEFT = 1 << 7,
    L2 = 1 << 8, R2 = 1 << 9, L1 = 1 << 10, R1 = 1 << 11,
    TRIANGLE = 1 << 12, CIRCLE = 1 << 13, CROSS = 1 << 14, SQUARE = 1 << 15
};
typedef struct {
    const char *name;
    uint32_t back, back2;               /* behind everything; the lower end of a gradient */
    uint32_t line;                      /* frames and rules */
    uint32_t focus, focus_text;         /* the chosen row */
    uint32_t text, dim, accent;
    int light;                          /* dark letters on a light ground: no shadow */
} theme_t;
extern const theme_t themes[];
extern const unsigned theme_count;
extern const theme_t *theme;
void theme_set(unsigned i);
/* The page: tabs, a frame around the lists down to PAGE_END, below it a line about the choice and one with
 * the buttons. */
enum { PAGE_X = 14, PAGE_Y = 27, PAGE_W = 484, PAGE_H = 201, PAGE_END = 199 };
enum { LIST_X = 18, LIST_Y = 31, LIST_W = 476, LIST_H = 166 };
void ui_page(const char *const *tabs, unsigned count, unsigned tab);
extern int ui_quiet;                    /* a message is there: ui_info does nothing */
void ui_info(const char *left, const char *right);
void ui_message(const char *s);         /* in place of ui_info */
void ui_buttons(const char *const hints[][2], unsigned count);       /* button, what it does */
typedef struct {
    int x, y, w;
    unsigned rows;
    int row_h;
    font_t font;
    /* rows from this one on (0: none) are only so wide: a cover is beside them */
    unsigned cut;
    int cut_w;
} list_box_t;
typedef struct { unsigned first, row; } cursor_t;
int row_height(font_t font);
unsigned list_rows(void);               /* that fit the page */
void cursor_move(cursor_t *cursor, int by, unsigned count, unsigned rows, int wrap);
void cursor_set(cursor_t *cursor, unsigned row, unsigned count, unsigned rows);
/* The bar, then the rows; a chosen text wider than its room moves. */
void list_focus(const list_box_t *b, const cursor_t *cursor, unsigned count);
void list_text(const list_box_t *b, const cursor_t *cursor, unsigned i, const char *s, const char *sign,
               const char *right, uint32_t color);
void list_scrollbar(const list_box_t *b, const cursor_t *cursor, unsigned count);
/* small font; returns y after it */
int wrapped(int x, int y, int w, unsigned lines, const char *s, uint32_t color);
void centered(font_t font, int x, int w, int y, const char *s, uint32_t color);
/* A window over the page; h: without the title. *y: below it. */
void window(int w, int h, int *x, int *y, const char *title);
void progress(int x, int y, int w, unsigned part, unsigned whole);
#endif
