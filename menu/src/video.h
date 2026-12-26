#ifndef VIDEO_H
#define VIDEO_H
/* The picture: 512 columns, 240 lines (PAL 256), 15 bits, two buffers. A pixel is 0.625 as wide as high.
 * Colours are 0xBBGGRR as the GPU takes them. Everything is drawn in the order of the calls. */
#include <stdint.h>
enum { SCREEN_W = 512, SCREEN_H = 240 };
enum { VIDEO_AUTO, VIDEO_NTSC, VIDEO_PAL };
typedef enum { SMALL, BODY, TITLE } font_t;
/* Symbols of the fonts SMALL and BODY */
#define S_CROSS "\x80"
#define S_CIRCLE "\x81"
#define S_SQUARE "\x82"
#define S_TRIANGLE "\x83"
#define S_STAR "\x84"
#define S_FOLDER "\x85"
#define S_DISC "\x86"
#define S_DISCS "\x87"
#define S_CARD "\x88"
#define S_CHECK "\x89"
#define S_ARROW "\x8a"
#define S_GEAR "\x8b"

extern int video_pal;               /* 50 Hz */
extern uint32_t video_frame;         /* counts pictures shown */
void video_init(int mode);
void video_set_mode(int mode);
void video_begin(void);
void video_end(void);                /* shows it at the next vertical blank */
uint32_t mix(uint32_t from, uint32_t to, unsigned part);   /* part of 256 */
void fill(int x, int y, int w, int h, uint32_t color);
void fill_round(int x, int y, int w, int h, uint32_t color);
void gradient(int x, int y, int w, int h, uint32_t top, uint32_t bottom);
void shade(int x, int y, int w, int h, uint32_t color);    /* half of what is there, half of this */
void clip(int x, int y, int w, int h);
void clip_none(void);
/* Text is ISO 8859-1; `behind` is what it is drawn on. Returns the x after it. */
int text(font_t font, int x, int y, const char *s, uint32_t color, uint32_t behind);
int text_n(font_t font, int x, int y, const char *s, unsigned n, uint32_t color, uint32_t behind);
int text_width(font_t font, const char *s);
int text_width_n(font_t font, const char *s, unsigned n);
int text_fit(font_t font, const char *s, int width);       /* characters of s that fit */
int text_line(font_t font);
/* VRAM right of the two buffers: 8-bit pictures with their own palette (two slots), and 4-bit icons of 16 x 16. */
enum { PICTURE_MAX_W = 256, PICTURE_MAX_H = 200 };
void picture_palette(unsigned slot, const uint16_t palette[256]);
void picture_rows(unsigned slot, unsigned width, unsigned y, unsigned rows, const uint8_t *pixels);
void picture_draw(unsigned slot, int x, int y, int w, int h, unsigned from_w, unsigned from_h, unsigned light);   /* light: 128 as it is */
void icon_load(unsigned index, const uint8_t *palette, const uint8_t *pixels);   /* 32 and 128 bytes; index < 128 */
void icon_draw(unsigned index, int x, int y, int w, int h, unsigned light);
#endif
