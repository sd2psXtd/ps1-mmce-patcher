/* What the list pages hold. Needs app (page and cursor), the library, the state and the folder's list. */
#include "entries.h"
#include "app.h"
#include "folder.h"
#include "state.h"
#include "str.h"

static uint16_t shown[GAMES_MAX];       /* entries of the library on this page */
static unsigned shown_count;

void entries_fill(void) {
    const library_t *list = library();
    shown_count = 0;
    for (unsigned i = 0; i < list->count; ++i) {
        const game_t *game = &list->games[i];
        const int wanted = app.page == GAMES ? game->kind != GAME_PROGRAM : is_favourite(game->key);
        if (wanted) shown[shown_count++] = (uint16_t)i;
    }
}

unsigned entries_count(void) {
    switch (app.page) {
    case GAMES:
    case FAVOURITES:
        return shown_count;
    case RECENT:
        return state.recent_count;
    case FOLDERS:
        return folder_count();
    }
    return 0;
}

game_t entries_game(unsigned row) { return library()->games[shown[row]]; }

const char *entries_chosen(game_t *game) {
    static char path[PATH_MAX];
    const unsigned row = app.cursor[app.page].row;
    if (row >= entries_count()) return 0;
    if (app.page == GAMES || app.page == FAVOURITES) {
        *game = entries_game(row);
        return game_path(game);
    }
    if (app.page == RECENT) {
        const char *recent = state.recent[row].path;
        return game_from_name(recent, game) ? recent : 0;
    }
    if (app.page == FOLDERS && !folder_is_directory(row)) {
        folder_path_of(row, path, sizeof path);
        return game_from_name(path, game) ? path : 0;
    }
    return 0;
}

void game_title(char *to, unsigned room, const char *path, const game_t *game) {
    latin1(to, room, path + game->title, game->title_length);
}

void entries_select_name(const char *name) {
    cursor_t *cursor = &app.cursor[FOLDERS];
    cursor_set(cursor, 0, folder_count(), list_rows());
    for (unsigned i = 0; i < folder_count(); ++i) {
        if (str_same(folder_name(i), name)) cursor_set(cursor, i, folder_count(), list_rows());
    }
}

void entries_changed(uint32_t key) {
    if (app.page != GAMES && app.page != FAVOURITES) return;
    entries_fill();
    cursor_t *cursor = &app.cursor[app.page];
    unsigned to = 0;
    if (cursor->row) {                        /* someone made a choice */
        while (to < shown_count && entries_game(to).key != key) ++to;
    }
    cursor_set(cursor, to < shown_count ? to : cursor->row, shown_count, list_rows());
}

static unsigned first_letter(unsigned row) {
    const game_t game = entries_game(row);
    return lower((uint8_t)game_path(&game)[game.title]);
}

void entries_jump_letter(int by) {
    if (app.page != GAMES && app.page != FAVOURITES) return;
    if (!shown_count) return;
    cursor_t *cursor = &app.cursor[app.page];
    unsigned i = cursor->row;
    const unsigned letter = first_letter(i);
    if (by > 0) {
        while (i + 1 < shown_count && first_letter(i) == letter) ++i;
    } else {                            /* to the first game of the letter before the one above */
        if (i) --i;
        const unsigned before = first_letter(i);
        while (i && first_letter(i - 1) == before) --i;
    }
    cursor_set(cursor, i, shown_count, list_rows());
}
