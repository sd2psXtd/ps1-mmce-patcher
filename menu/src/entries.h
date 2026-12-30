/* What the list pages hold and which entry is chosen: games of the library, the recent ones, a folder. */
#ifndef ENTRIES_H
#define ENTRIES_H
#include "library.h"
void entries_fill(void);                /* the games of the Games or Favourites page, after a change */
unsigned entries_count(void);           /* of the current page */
game_t entries_game(unsigned row);      /* of the Games or Favourites page */
const char *entries_chosen(game_t *game);        /* what is chosen: its path; 0: nothing to start */
void game_title(char *to, unsigned room, const char *path, const game_t *game);
void entries_select_name(const char *name);      /* the cursor of the folder page onto this entry */
void entries_changed(uint32_t key);     /* the library is another one: the cursor stays on the game */
void entries_jump_letter(int by);       /* the cursor to the next or the previous first letter */
#endif
