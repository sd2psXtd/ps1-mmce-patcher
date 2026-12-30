/* The card with the games. Needs the library, state and readers of the card, and the lists (entries,
 * folder, queue). */
#include "games_card.h"
#include "app.h"
#include "background.h"
#include "boot.h"
#include "console.h"
#include "details.h"
#include "entries.h"
#include "folder.h"
#include "library.h"
#include "link.h"
#include "mmce/mmce.h"
#include "mmce/mmce_disc.h"
#include "queue.h"
#include "state.h"
#include "video.h"

enum { LOOK_EVERY = 60, LOOK_AFTER_LOSS = 30 };          /* pictures */
const sio_bus_t *bus;
mcfs_t card;
static uint32_t next_look;

/* Closes what a game may have left open. */
static void close_all(unsigned slot) {
    enum { HANDLES = 4 };               /* 1 to 4, of firmware that is older than the command for all of them */
    uint8_t result = 0;
    if (!mmce_fs_close_all(bus, slot, &result) && result != MMCE_FS_RESULT_UNSUPPORTED) return;
    for (uint8_t handle = 1; handle <= HANDLES; ++handle) {
        (void)mmce_fs_close_disc(bus, slot, handle, &result);
        (void)mmce_fs_close_file(bus, slot, handle, &result);
        (void)mmce_fs_close_dir(bus, slot, handle, &result);
    }
}

/* What the card in this slot holds. */
static void load(unsigned slot) {
    close_all(slot);
    details_forget();
    background_forget();
    /* at the standard speed: a damaged one would lose the favourites */
    if (state_load(&card)) state.slot = (uint8_t)slot;
    screen_apply_look();
    if (link_measure(&card, PAYLOAD_FILE, 32)) (void)link_measure(&card, LIBRARY_FILE, 32);
    if (library_load(&card) && link_slower(&card)) (void)library_load(&card);
    console_note(&card);
    app.search_due = 1;
    folder_reset();
    queue_clear();
    entries_fill();
    background_find(&card);
    if (app.page == FOLDERS) folder_load();
}

static void nothing_there(void) {
    card.ready = 0;
    library_clear();
    entries_fill();
    folder_forget();
}

void card_find(void) {
    for (unsigned i = 0; i < 2; ++i) {
        const unsigned slot = i ^ (state.slot & 1u);
        /* a game switched off while it was reading leaves its command behind */
        if (mmce_fs_abort(bus, slot) || mcfs_init(&card, bus, slot)) continue;
        load(slot);
        return;
    }
    nothing_there();
}

void card_look(void) {
    if ((int32_t)(video_frame - next_look) < 0) return;
    next_look = video_frame + LOOK_EVERY;
    card_find();
}

void card_lost(void) {
    search_stop(&card);
    app.searching = 0;
    details_forget();
    background_forget();
    nothing_there();
    say("The card is gone");
    next_look = video_frame + LOOK_AFTER_LOSS;
}

void card_release(void) {
    details_stop(&card);
    background_stop(&card);
    search_stop(&card);
    app.searching = 0;
}

void card_switch(void) {
    card_release();
    card_remember();
    state.slot = (uint8_t)(card.ready ? card.slot ^ 1u : 0u);
    card_find();
    say(card.ready ? "Card changed" : "No MMCE card there");
}

void card_remember(void) {
    if (state_changed && card.ready) (void)state_save(&card);
}
