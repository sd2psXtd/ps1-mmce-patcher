/* The menu of the chosen game: start, favourite, link speed, prepare, show in its folder, remove from the
 * recent ones. */
#include "game_menu.h"
#include "app.h"
#include "entries.h"
#include "folder.h"
#include "prepare.h"
#include "start.h"
#include "state.h"
#include "str.h"

enum { DO_START, DO_FAVOURITE, DO_CAREFUL, DO_PREPARE, DO_SHOW, DO_FORGET };

static void toggle_favourite(const game_t *game) {
    favourite_toggle(game->key);
    if (app.page != GAMES && app.page != FAVOURITES) return;
    cursor_t *cursor = &app.cursor[app.page];
    const unsigned was = cursor->row;
    entries_fill();
    cursor_set(cursor, was, entries_count(), list_rows());
}

static void show_in_folder(const char *path, const game_t *game) {
    char name[PATH_MAX];
    folder_set(path, game->title);
    str_put(name, 0, sizeof name, path + game->title);
    app.page = FOLDERS;
    folder_load();
    entries_select_name(name);
}

static void remove_recent(void) {
    cursor_t *cursor = &app.cursor[RECENT];
    recent_remove(cursor->row);
    cursor_set(cursor, cursor->row, state.recent_count, list_rows());
}

void game_menu(void) {
    game_t game;
    const char *path = entries_chosen(&game);
    char title[100];
    if (!path) return;
    game_title(title, sizeof title, path, &game);
    const char *items[MENU_MAX];
    int todo[MENU_MAX];
    unsigned n = 0;
    items[n] = "Start";
    todo[n++] = DO_START;
    items[n] = is_favourite(game.key) ? "Remove from favourites" : "Add to favourites";
    todo[n++] = DO_FAVOURITE;
    if (game.kind != GAME_PROGRAM) {
        if (!state.careful) {                                   /* else all of them are */
            items[n] = is_careful(game.key) ? "Link speed: Careful" : "Link speed: Automatic";
            todo[n++] = DO_CAREFUL;
        }
        items[n] = "Prepare";
        todo[n++] = DO_PREPARE;
    }
    if (app.page != FOLDERS) {
        items[n] = "Show in its folder";
        todo[n++] = DO_SHOW;
    }
    if (app.page == RECENT) {
        items[n] = "Remove from this list";
        todo[n++] = DO_FORGET;
    }
    const int choice = menu(title, items, n, 0);
    if (choice < 0) return;
    switch (todo[choice]) {
    case DO_START:
        start_game(path, &game);
        break;
    case DO_FAVOURITE:
        toggle_favourite(&game);
        break;
    case DO_CAREFUL:
        careful_toggle(game.key);
        say(is_careful(game.key) ? "Starts at a careful link speed" : "Starts at the fastest link speed");
        break;
    case DO_PREPARE:
        prepare_one(&game);
        break;
    case DO_SHOW:
        show_in_folder(path, &game);
        break;
    case DO_FORGET:
        remove_recent();
        break;
    }
}
