/* Preparing games: the patcher writes its work into their images now, and not at their first start, which then
 * takes a few seconds as every other. The patcher needs all of the RAM, so it ends this program and starts it
 * again afterwards (pv2_request.h); a list on the card says how to go on. */
#ifndef PREPARE_H
#define PREPARE_H
#include "library.h"
void prepare_answer(void);              /* first of all: takes the patcher's answer out of RAM */
void prepare_resume(void);              /* when the card is there: goes on with a list that was begun */
void prepare_choose(void);              /* asks which games, and begins */
void prepare_one(const game_t *game);
#endif
