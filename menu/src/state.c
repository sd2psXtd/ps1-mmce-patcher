/* The state and its file (state.h). Needs link.c, the background's numbers and str.c. */
#include "state.h"
#include "background.h"
#include "link.h"
#include "str.h"

state_t state;
int state_changed;
#define STATE_FILE HOME "/STATE.DAT"
/* The size of the files MLS1 (before there were backgrounds), MLS2 (before the link speed), MLS3. */
static const uint16_t sizes[] = {
    __builtin_offsetof(state_t, background), __builtin_offsetof(state_t, careful), sizeof(state_t)};
enum { VERSIONS = sizeof sizes / sizeof *sizes };

static uint32_t state_sum(unsigned size) {
    return checksum(&state.theme, size - __builtin_offsetof(state_t, theme));
}

/* What the file of this version does not have. */
static void newer_defaults(unsigned version) {
    clear((uint8_t *)&state + sizes[version], sizeof state - sizes[version]);
    if (version == 0) {
        state.background = BACKGROUND_SHAPES;
        state.light = 1;
    }
    state.magic[3] = '0' + VERSIONS;
}

void state_defaults(void) {
    clear(&state, sizeof state);
    copy(state.magic, "MLS", 3);
    state.covers = COVERS_SMALL;
    newer_defaults(0);
}

static int state_right(uint32_t got, unsigned version) {
    if (state.magic[0] != 'M' || version >= VERSIONS || got != sizes[version]) return 0;
    if (state.sum != state_sum(sizes[version])) return 0;
    if (version == VERSIONS - 1 && state.careful_count > CAREFUL_MAX) return 0;
    return state.favourite_count <= FAVOURITES_MAX && state.recent_count <= RECENT_MAX;
}

int state_load(mcfs_t *fs) {
    mcfs_file_t file;
    uint32_t got = 0;
    int error = mcfs_open(fs, STATE_FILE, MMCE_FS_OPEN_READ, &file);
    if (!error) {
        error = mcfs_read(fs, &file, &state, sizeof state, &got);
        (void)mcfs_close(fs, &file);
        const unsigned version = (unsigned)state.magic[3] - '1';
        if (error == MMCE_FS_RESULT_EOF) error = 0;             /* an older file is shorter */
        if (!error && !state_right(got, version)) error = 1;
        if (!error) newer_defaults(version);
        for (unsigned i = 0; i < RECENT_MAX; ++i) state.recent[i].path[PATH_MAX - 1] = 0;
        state.picture[PICTURE_NAME - 1] = 0;
    }
    if (error) state_defaults();
    return error;
}

int state_save(mcfs_t *fs) {
    state.sum = state_sum(sizeof state);
    (void)mcfs_mkdir(fs, HOME);
    const int error = file_write(fs, STATE_FILE, &state, sizeof state);
    if (!error) state_changed = 0;
    return error;
}

/* ---- sets of games, by their keys ---- */
static int has(const uint32_t *keys, uint32_t count, uint32_t key) {
    for (unsigned i = 0; i < count; ++i) {
        if (keys[i] == key) return 1;
    }
    return 0;
}

/* Takes it out, or puts it in if there is room. */
static void toggle(uint32_t *keys, uint32_t *count, unsigned most, uint32_t key) {
    state_changed = 1;
    for (unsigned i = 0; i < *count; ++i) {
        if (keys[i] != key) continue;
        keys[i] = keys[--*count];
        return;
    }
    if (*count < most) keys[(*count)++] = key;
}

int is_favourite(uint32_t key) { return has(state.favourites, state.favourite_count, key); }
void favourite_toggle(uint32_t key) { toggle(state.favourites, &state.favourite_count, FAVOURITES_MAX, key); }
int is_careful(uint32_t key) { return has(state.careful_games, state.careful_count, key); }
void careful_toggle(uint32_t key) { toggle(state.careful_games, &state.careful_count, CAREFUL_MAX, key); }

/* ---- the games started last ---- */
void recent_remove(unsigned i) {
    if (i >= state.recent_count) return;
    for (; i + 1 < state.recent_count; ++i) state.recent[i] = state.recent[i + 1];
    --state.recent_count;
    state_changed = 1;
}

void recent_add(const char *path, unsigned slot) {
    recent_t r;
    clear(&r, sizeof r);
    str_put(r.path, 0, sizeof r.path, path);
    r.slot = (uint8_t)slot;
    r.starts = 1;
    for (unsigned i = 0; i < state.recent_count; ++i) {
        if (!str_same(state.recent[i].path, path)) continue;
        r.starts = (uint16_t)(state.recent[i].starts + 1);
        recent_remove(i);
        break;
    }
    if (state.recent_count < RECENT_MAX) ++state.recent_count;
    for (unsigned i = state.recent_count - 1; i; --i) state.recent[i] = state.recent[i - 1];
    state.recent[0] = r;
    state_changed = 1;
}
