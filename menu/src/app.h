/* What all pages share: the games card, the page that is shown and its cursor, messages and menus over the
 * page. The data is defined in main.c (app) and games_card.c (bus, card), the functions in screen.c. */
#ifndef APP_H
#define APP_H
#include "mmce/mcfs.h"
#include "sio/sio.h"
#include "ui.h"
#include <stdint.h>

enum { GAMES, FAVOURITES, RECENT, FOLDERS, CARDS, SETTINGS, PAGES };
typedef struct {
    unsigned page;
    cursor_t cursor[PAGES];
    uint32_t rested;                    /* the picture since which the choice stands */
    int searching;                      /* the search for games runs */
    int search_due;                     /* the list from the file is not checked yet */
    int countdown;                      /* seconds until the last game starts; -1: not counting */
    uint32_t countdown_from;            /* the picture at which it began */
} app_t;
extern app_t app;
extern const sio_bus_t *bus;
extern mcfs_t card;                     /* the card with the games; card.ready 0: none */

/* screen.c */
extern const char *const page_names[PAGES];
void say(const char *message);          /* in the footer for a while */
void say_now(const char *message);      /* and shown at once, before something that takes time */
void say_nothing(void);                 /* takes the message away */
const char *error_text(int error);
/* everything of the current page, between video_begin and video_end */
void draw_page(void);
void screen_apply_look(void);           /* what of the state the picture depends on */
enum { MENU_MAX = 8 };
/* A menu over the page: the entry that was chosen, -1: none; keeps the pictures going itself. */
int menu(const char *title, const char *const *items, unsigned count, unsigned start_at);
int confirm(const char *title, const char *yes);
#endif
