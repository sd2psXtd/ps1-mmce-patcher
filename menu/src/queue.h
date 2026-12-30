/* The disc queue: discs picked on the Folders page, started as one playlist. */
#ifndef QUEUE_H
#define QUEUE_H
#include "library.h"
enum { QUEUE_MAX = 16 };
unsigned queue_count(void);
unsigned queue_position(const char *path);      /* 1..: its place in the queue; 0: not in it */
int queue_toggle(const char *path);             /* 1: it was added; else removed, or the queue is full */
void queue_clear(void);
unsigned queue_playlist(char *to, unsigned room);        /* the .m3u; returns its length */
#endif
