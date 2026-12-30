/* The page of the memory cards. */
#ifndef CARDS_H
#define CARDS_H
#include <stdint.h>
void cards_enter(void);                 /* reads both cards again */
void cards_input(uint16_t press);
void cards_draw(void);
int cards_step(void);                   /* reads one sector; 1: there is more to do */
#endif
