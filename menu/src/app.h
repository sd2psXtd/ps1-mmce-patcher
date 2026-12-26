#ifndef APP_H
#define APP_H
#include "mmce/mcfs.h"
#include "sio/sio.h"
#include "ui.h"
#include <stdint.h>
/* Shared by the pages. */
extern const sio_bus_t *bus;
extern mcfs_t card;                     /* the card with the games; card.ready 0: none */
void say(const char *message);          /* in the footer for a while */
void say_now(const char *message);      /* and shown at once, before something that takes time */
const char *error_text(int error);
enum { MENU_MAX = 8 };
/* A menu over the page: the entry that was chosen, -1: none; keeps the pictures going itself. */
int menu(const char *title, const char *const *items, unsigned count, unsigned at);
int confirm(const char *title, const char *yes);
void draw_page(void);                   /* everything of the current page, between video_begin and video_end */
uint16_t pressed(void);                 /* buttons that went down (or repeat: directions, L1, R1) */
/* cards.c */
void cards_enter(void);
void cards_input(uint16_t press);
void cards_draw(void);
int cards_step(void);
#endif
