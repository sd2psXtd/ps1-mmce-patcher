/* The card with the games: finding it, losing it, and stopping what reads it. */
#ifndef GAMES_CARD_H
#define GAMES_CARD_H
void card_find(void);                   /* looks in both slots and loads what is there */
void card_look(void);                   /* now and then, while there is none */
void card_lost(void);                   /* it does not answer any more */
void card_switch(void);                 /* to the other slot */
/* stops the readers and the search, before the card is used otherwise */
void card_release(void);
void card_remember(void);               /* writes the state if it has changed */
#endif
