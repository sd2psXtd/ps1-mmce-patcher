#ifndef DETAILS_H
#define DETAILS_H
/* What an image tells about its game: ID, title and cover, read in small steps while the list stays in
 * use. */
#include "mmce/mcfs.h"
#include <stdint.h>
typedef struct {
    char path[240];                     /* of what is asked for; empty: nothing */
    char id[16], name[96];              /* SLUS_005.94; the title in the image */
    int error;                          /* of opening the image */
    unsigned known;                     /* id and name are there */
    unsigned width, height, rows;       /* of the cover: 0 none; rows in VRAM so far */
    unsigned slot;                      /* picture slot in VRAM */
    uint32_t shown_from;                /* the picture (video_frame) at which it was whole */
} details_t;
extern details_t details;
void details_ask(const char *path);     /* the same path again: nothing happens */
int details_step(mcfs_t *fs);           /* 1: there was something to do */
void details_stop(mcfs_t *fs);          /* before the card is used for something else */
void details_forget(void);              /* the card has changed */
#endif
