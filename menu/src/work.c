/* What the card does between two pictures: its answers take a millisecond or two each. Looks for a card,
 * reads the memory cards, the chosen game's details and the background, and searches for games. */
#include "work.h"
#include "app.h"
#include "background.h"
#include "cards.h"
#include "details.h"
#include "entries.h"
#include "games_card.h"
#include "library.h"
#include "mmce/mmce.h"
#include "state.h"
#include "util/time.h"
#include "video.h"

enum {
    DETAILS_AFTER = 10,                 /* pictures the choice must stand */
    SEARCH_AFTER = 30,                  /* pictures after the start */
    SEARCH_TRIES = 4
};

/* Asks for what the image of the chosen game tells, if a page shows it. */
static void ask_details(void) {
    game_t game;
    const char *path = 0;
    const int shown = app.page < CARDS && (state.covers || state.background == BACKGROUND_COVER);
    if (shown && video_frame - app.rested > DETAILS_AFTER) path = entries_chosen(&game);
    if (path && game.kind != GAME_PROGRAM) details_ask(path);
}

/* One step of the search. 0: nothing more to do before the next picture. */
static int search(void) {
    static unsigned tries;
    game_t was = {0};
    if ((app.page == GAMES || app.page == FAVOURITES) && app.cursor[app.page].row < entries_count()) {
        was = entries_game(app.cursor[app.page].row);
    }
    const int got = search_step(&card);
    if (got == SEARCH_RUNS) return 1;
    if (got == SEARCH_MORE) {
        entries_changed(was.key);
        return 1;
    }
    app.searching = 0;
    if (got == SEARCH_FAILED) {         /* a lost answer, or no card any more? */
        if (!mmce_fs_abort(bus, card.slot) && ++tries < SEARCH_TRIES) {
            app.search_due = 1;
            return 0;
        }
        tries = 0;
        card_lost();
        return 0;
    }
    tries = 0;
    if (got == SEARCH_NEW) {
        entries_changed(was.key);
        (void)library_save(&card);
        if (library_full) say("More games than the list can hold");
    }
    return 0;
}

void work(uint32_t until) {
    do {
        if (!card.ready) {
            card_look();
            return;
        }
        if (app.page == CARDS && cards_step()) continue;
        ask_details();
        if (details_step(&card) || background_step(&card)) continue;
        if (app.search_due && !app.searching && video_frame > SEARCH_AFTER) {
            search_begin();
            app.searching = 1;
            app.search_due = 0;
        }
        if (!app.searching) return;
        if (!search()) return;
    } while ((int32_t)(util_ticks32() - until) < 0);
}
