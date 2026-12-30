/* Starting a game. */
#ifndef START_H
#define START_H
#include "library.h"
void start_game(const char *path, const game_t *game);   /* returns only if it did not work, with a message */
void start_queue(void);                                  /* the disc queue as a playlist */
/* The patcher prepares the game and starts this program again (prepare.h). Returns only if it did not work. */
int start_preparing(const char *path, const game_t *game);
#endif
