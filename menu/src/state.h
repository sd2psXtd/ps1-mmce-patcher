#ifndef STATE_H
#define STATE_H
/* What the launcher remembers on the card: settings, the games started last, favourites. */
#include "library.h"
enum { RECENT_MAX = 12, FAVOURITES_MAX = 512 };
enum { AUTO_OFF, AUTO_3, AUTO_5, AUTO_10 };
enum { COVERS_OFF, COVERS_SMALL, COVERS_LARGE, COVERS_COUNT };
enum { PICTURE_NAME = 48, CAREFUL_MAX = 128 };
typedef struct { char path[PATH_MAX]; uint16_t starts; uint8_t slot, spare; } recent_t;
typedef struct {
    char magic[4];
    uint32_t sum;
    uint8_t theme, video, first_page, autostart, covers, sort_unused, slot, spare;
    uint32_t favourite_count, recent_count;
    recent_t recent[RECENT_MAX];
    uint32_t favourites[FAVOURITES_MAX];
    uint8_t background, light, large_text, debug;   /* from here on: not in files MLS1 */
    char picture[PICTURE_NAME];         /* background BACKGROUND_PICTURE: which */
    uint32_t careful;                   /* link speed of all games; from here on: only in files MLS3 */
    uint32_t careful_count;
    uint32_t careful_games[CAREFUL_MAX];            /* keys, as the favourites */
} state_t;
extern state_t state;
extern int state_changed;
void state_defaults(void);
int state_load(mcfs_t *fs);
int state_save(mcfs_t *fs);
int is_favourite(uint32_t key);
void favourite_toggle(uint32_t key);
int is_careful(uint32_t key);           /* this game by itself */
void careful_toggle(uint32_t key);
void recent_add(const char *path, unsigned slot);
void recent_remove(unsigned i);
#endif
