#ifndef LIBRARY_H
#define LIBRARY_H
/* The games on a card: what a search of all its directories finds, kept in a file, so that the list is there at once the
 * next time. The search goes on in the background, one directory entry a step, and replaces the list if something changed. */
#include "mmce/mcfs.h"
#include <stdint.h>
#define HOME "MMCE-LAUNCHER"
#define LIBRARY_FILE HOME "/LIBRARY.DAT"
enum { GAMES_MAX = 2048, NAMES_MAX = 192 * 1024, PATH_MAX = 240 };   /* PATH_MAX: what the patcher takes */
enum { GAME_PLAYLIST = 1, GAME_PROGRAM = 2, GAME_DISCS = 4 };        /* .m3u; .exe; the first of several discs without a playlist */
typedef struct {
    uint32_t path;                      /* in names */
    uint32_t key;                       /* checksum of the path: favourites */
    uint8_t title, title_length;        /* in the path */
    uint8_t kind, discs;
    uint8_t region;                     /* 'U' 'E' 'J' or 0, from the name */
    uint8_t spare[3];
} game_t;
typedef struct { unsigned count, used; game_t games[GAMES_MAX]; char names[NAMES_MAX]; } library_t;
enum { SEARCH_OFF, SEARCH_RUNS, SEARCH_SAME, SEARCH_NEW, SEARCH_FAILED, SEARCH_MORE };
extern unsigned search_found;           /* games so far */
extern int library_full;                /* there were more */
const library_t *library(void);
const char *game_path(const game_t *g);
int library_load(mcfs_t *fs);           /* 0: from the file */
int library_save(mcfs_t *fs);
void library_clear(void);
void search_begin(void);
void search_stop(mcfs_t *fs);
int search_step(mcfs_t *fs);            /* SEARCH_*: RUNS until the last step; NEW: library() has changed; MORE: too, and it runs on */
/* What a file name tells: 0 if it is nothing to start. */
int game_from_name(const char *path, game_t *g);
/* `.m3u` for a game of several discs that has none; to: its path. Returns 0 or an error. */
int playlist_make(mcfs_t *fs, const game_t *first, char to[PATH_MAX]);
unsigned disc_number(const char *name, unsigned *at, unsigned *end);   /* "(Disc 2)": 2, and where it is; 0: none */
#endif
