/* MMCE Launcher: starts games from an MMCE card through the MMCE Game Patcher.
 * Here: the pages and their input, the countdown to the last game and the main loop. */
#include "app.h"
#include "cards.h"
#include "details.h"
#include "entries.h"
#include "folder.h"
#include "game_menu.h"
#include "games_card.h"
#include "library.h"
#include "pads.h"
#include "platform.h"
#include "prepare.h"
#include "queue.h"
#include "settings.h"
#include "start.h"
#include "state.h"
#include "str.h"
#include "util/time.h"
#include "video.h"
#include "work.h"

enum { BUSY_UNTIL_RESTED = 30, SAVE_AFTER = 120 };        /* pictures */
app_t app = {.cursor = {[SETTINGS] = {0, 1}}, .countdown = -1};

static void go_to(unsigned to) {
    app.page = to;
    say_nothing();
    if (app.page == GAMES || app.page == FAVOURITES) {
        entries_fill();
        cursor_set(&app.cursor[app.page], app.cursor[app.page].row, entries_count(), list_rows());
    }
    if (app.page == FOLDERS && !folder_count() && card.ready) folder_load();
    if (app.page == CARDS) {
        details_stop(&card);
        cards_enter();
    }
    app.rested = video_frame;
}

/* The path may be one that the drawing overwrites while the game starts: a copy. */
static void start_copy(const char *path, const game_t *game) {
    static char to_start[PATH_MAX];
    str_put(to_start, 0, sizeof to_start, path);
    start_game(to_start, game);
}

static void open_folder(unsigned i) {
    folder_enter(i);
    cursor_set(&app.cursor[FOLDERS], 0, folder_count(), list_rows());
}

static void leave_folder(void) {
    char left[PATH_MAX];
    if (folder_up(left)) entries_select_name(left);
}

/* The buttons of the Folders page only. 1: nothing else is to be done with this press. */
static int folders_input(uint16_t press, const char *path, const game_t *game, unsigned count) {
    cursor_t *cursor = &app.cursor[FOLDERS];
    const unsigned rows = list_rows();
    if (press & CIRCLE) {
        leave_folder();
        return 1;
    }
    if (press & SELECT) queue_clear();
    if (press & START && queue_count()) {
        start_queue();
        return 1;
    }
    if (press & SQUARE && path && !game->kind) {        /* discs only */
        if (queue_toggle(path)) cursor_move(cursor, 1, count, rows, 0);
    }
    if (press & CROSS && !path && cursor->row < count) {
        open_folder(cursor->row);
        return 1;
    }
    return 0;
}

/* The buttons of the Games, Favourites and Recent pages only. 1: as above. */
static int games_input(uint16_t press, const char *path, game_t *game) {
    cursor_t *cursor = &app.cursor[app.page];
    const unsigned rows = list_rows();
    if (press & SQUARE && path) {
        favourite_toggle(game->key);
        say(is_favourite(game->key) ? "Added to favourites" : "Removed from favourites");
        if (app.page == FAVOURITES) {
            entries_fill();
            cursor_set(cursor, cursor->row, entries_count(), rows);
        }
    }
    if (press & START && state.recent_count && game_from_name(state.recent[0].path, game)) {
        static char last[PATH_MAX];
        copy(last, state.recent[0].path, PATH_MAX);
        start_game(last, game);
        return 1;
    }
    return 0;
}

static void list_input(uint16_t press, unsigned count) {
    cursor_t *cursor = &app.cursor[app.page];
    const unsigned rows = list_rows();
    if (press & LEFT) cursor_move(cursor, -(int)(rows - 1), count, rows, 0);
    if (press & RIGHT) cursor_move(cursor, (int)rows - 1, count, rows, 0);
    if (press & L2) entries_jump_letter(-1);
    if (press & R2) entries_jump_letter(1);
    game_t game;
    const char *path = entries_chosen(&game);
    if (app.page == FOLDERS) {
        if (folders_input(press, path, &game, count)) return;
    } else {
        if (games_input(press, path, &game)) return;
    }
    if (press & CROSS && path) {
        start_copy(path, &game);
        return;
    }
    if (press & TRIANGLE) game_menu();
}

static void input(uint16_t press) {
    cursor_t *cursor = &app.cursor[app.page];
    const unsigned count = app.page == SETTINGS ? settings_count() : entries_count();
    const unsigned rows = list_rows();
    if (press) app.rested = video_frame;
    if (press & L1) {
        card_remember();
        go_to((app.page + PAGES - 1u) % PAGES);
        return;
    }
    if (press & R1) {
        card_remember();
        go_to((app.page + 1u) % PAGES);
        return;
    }
    if (app.page == CARDS) {
        cards_input(press);
        return;
    }
    if (press & UP) cursor_move(cursor, -1, count, rows, pads_fresh());
    if (press & DOWN) cursor_move(cursor, 1, count, rows, pads_fresh());
    if (app.page == SETTINGS) {
        settings_input(press);
        return;
    }
    list_input(press, count);
}

static void countdown_begin(void) {
    static const uint8_t seconds[] = {0, 3, 5, 10};      /* AUTO_* */
    app.countdown = seconds[state.autostart & 3u];
    app.countdown_from = video_frame;
}

static void countdown_step(void) {
    if (app.countdown < 0) return;
    if (video_frame - app.countdown_from < (unsigned)app.countdown * (video_pal ? 50u : 60u)) return;
    game_t game;
    static char last[PATH_MAX];
    app.countdown = -1;
    copy(last, state.recent[0].path, PATH_MAX);
    if (game_from_name(last, &game)) start_game(last, &game);
}

int main(void) {
    prepare_answer();
    platform_init();
    video_init(VIDEO_AUTO);
    bus = sio_bus_default();
    state_defaults();
    screen_apply_look();
    card_find();
    if (state.video) video_set_mode(state.video);
    go_to(state.first_page < CARDS ? state.first_page : GAMES);
    prepare_resume();
    if (state.autostart && state.recent_count) countdown_begin();
    for (;;) {
        const uint32_t begin = util_ticks32();
        const uint16_t press = pressed();
        if (pads_held()) app.countdown = -1;             /* any button stops it */
        input(press);
        countdown_step();
        video_begin();
        draw_page();
        const int idle = app.searching && (!library()->count || video_frame - app.rested > BUSY_UNTIL_RESTED);
        /* the first 10 ms of a picture's 16; more if nobody waits for the next one */
        work(begin + (idle ? UTIL_TIMER_HZ / 16u : UTIL_TIMER_HZ / 100u));
        video_end();
        if (state_changed && video_frame - app.rested > SAVE_AFTER) card_remember();
    }
}
