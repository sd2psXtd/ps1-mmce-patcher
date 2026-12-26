#ifndef UI_H
#define UI_H
#include <stdint.h>
/* Buttons as they are in the pad's reply */
enum { SELECT = 1, START = 1 << 3, UP = 1 << 4, RIGHT = 1 << 5, DOWN = 1 << 6, LEFT = 1 << 7, L2 = 1 << 8, R2 = 1 << 9, L1 = 1 << 10, R1 = 1 << 11,
       TRIANGLE = 1 << 12, CIRCLE = 1 << 13, CROSS = 1 << 14, SQUARE = 1 << 15 };
typedef struct {
    const char *name;
    uint32_t top, bottom;               /* behind everything */
    uint32_t bar, panel, line;          /* header and footer, lists, thin lines */
    uint32_t focus, focus_text;         /* the chosen row */
    uint32_t text, dim, accent;
} theme_t;
extern const theme_t themes[];
extern const unsigned theme_count;
extern const theme_t *theme;
void ui_begin(void);                    /* background, header with the pages */
void ui_header(const char *const *pages, unsigned count, unsigned page, const char *right);
void ui_footer(const char *const hints[][2], unsigned count, const char *message);   /* button, what it does */
typedef struct { int x, y, w; unsigned rows; int row_h; } list_box_t;
typedef struct { unsigned first, at; int slide; } cursor_t;   /* slide: the bar on its way, in lines * 16 */
void cursor_move(cursor_t *c, int by, unsigned count, unsigned rows, int wrap);
void cursor_set(cursor_t *c, unsigned at, unsigned count, unsigned rows);
void list_panel(const list_box_t *b);
/* The row bar, then the rows; marquee: a text wider than its room moves in the chosen row. */
void list_focus(const list_box_t *b, cursor_t *c, unsigned count);
void list_text(const list_box_t *b, const cursor_t *c, unsigned i, const char *s, const char *icon, const char *right, uint32_t color);
void list_scrollbar(const list_box_t *b, const cursor_t *c, unsigned count);
int wrapped(int x, int y, int w, unsigned lines, const char *s, uint32_t color, uint32_t behind);   /* small font; returns y after it */
/* A window over the page */
void window(int w, int h, int *x, int *y, const char *title);
void progress(int x, int y, int w, unsigned part, unsigned whole);
#endif
