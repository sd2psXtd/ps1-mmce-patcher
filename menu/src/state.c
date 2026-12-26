#include "state.h"
#include "link.h"
#include "str.h"
state_t state;
int state_changed;
#define STATE_FILE HOME "/STATE.DAT"
static uint32_t state_sum(void) { return checksum(&state.theme, sizeof state - (unsigned)((const uint8_t *)&state.theme - (const uint8_t *)&state)); }
void state_defaults(void) {
    clear(&state, sizeof state);
    state.magic[0] = 'M'; state.magic[1] = 'L'; state.magic[2] = 'S'; state.magic[3] = '1';
    state.covers = 1;
}
int state_load(mcfs_t *fs) {
    mcfs_file_t file; uint32_t got = 0;
    int error = mcfs_open(fs, STATE_FILE, MMCE_FS_OPEN_READ, &file);
    if (!error) {
        error = mcfs_read(fs, &file, &state, sizeof state, &got);
        (void)mcfs_close(fs, &file);
        if (error || got != sizeof state || state.magic[0] != 'M' || state.magic[3] != '1' || state.sum != state_sum() ||
            state.favourite_count > FAVOURITES_MAX || state.recent_count > RECENT_MAX) error = error ? error : 1;
        for (unsigned i = 0; i < RECENT_MAX; ++i) state.recent[i].path[PATH_MAX - 1] = 0;
    }
    if (error) state_defaults();
    return error;
}
int state_save(mcfs_t *fs) {
    state.sum = state_sum();
    (void)mcfs_mkdir(fs, HOME);
    const int error = file_write(fs, STATE_FILE, &state, sizeof state);
    if (!error) state_changed = 0;
    return error;
}
int is_favourite(uint32_t key) {
    for (unsigned i = 0; i < state.favourite_count; ++i) if (state.favourites[i] == key) return 1;
    return 0;
}
void favourite_toggle(uint32_t key) {
    state_changed = 1;
    for (unsigned i = 0; i < state.favourite_count; ++i) if (state.favourites[i] == key) { state.favourites[i] = state.favourites[--state.favourite_count]; return; }
    if (state.favourite_count < FAVOURITES_MAX) state.favourites[state.favourite_count++] = key;
}
void recent_remove(unsigned i) {
    if (i >= state.recent_count) return;
    for (; i + 1 < state.recent_count; ++i) state.recent[i] = state.recent[i + 1];
    --state.recent_count; state_changed = 1;
}
void recent_add(const char *path, unsigned slot) {
    recent_t r; clear(&r, sizeof r); str_put(r.path, 0, sizeof r.path, path); r.slot = (uint8_t)slot; r.starts = 1;
    for (unsigned i = 0; i < state.recent_count; ++i) if (str_same(state.recent[i].path, path)) { r.starts = (uint16_t)(state.recent[i].starts + 1); recent_remove(i); break; }
    if (state.recent_count < RECENT_MAX) ++state.recent_count;
    for (unsigned i = state.recent_count - 1; i; --i) state.recent[i] = state.recent[i - 1];
    state.recent[0] = r; state_changed = 1;
}
