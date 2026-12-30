#ifndef BACKGROUND_H
#define BACKGROUND_H
/* What is behind everything: something drawn, the cover of the chosen game, or a picture from the card
 * (MMCE-LAUNCHER/BACKGROUNDS/NAME.mcv, docs/FILES.md), read in small steps while the list stays in use. */
#include "mmce/mcfs.h"
enum {
    BACKGROUND_PLAIN, BACKGROUND_GRADIENT, BACKGROUND_SHAPES, BACKGROUND_STARS,
    BACKGROUND_COVER, BACKGROUND_PICTURE
};
enum { LIGHTS = 4 };
void background_find(mcfs_t *fs);       /* the pictures on the card; it has changed */
int background_step(mcfs_t *fs);        /* 1: there was something to do */
void background_stop(mcfs_t *fs);       /* before the card is used for something else; it begins again */
void background_forget(void);           /* no card any more */
void background_change(int by);         /* state.background and state.picture */
extern int background_bad;              /* the picture is not there or damaged */
const char *background_name(void);
const char *background_light(void);
void background_draw(void);
#endif
