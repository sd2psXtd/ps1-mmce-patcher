/* Starting a game or the disc queue, and the picture with the bar. Needs boot.c, the games card and the cover
 * of game_list.c. */
#include "start.h"
#include "app.h"
#include "boot.h"
#include "details.h"
#include "entries.h"
#include "game_list.h"
#include "games_card.h"
#include "link.h"
#include "mmce/mmce.h"
#include "pv2_request.h"
#include "queue.h"
#include "state.h"
#include "str.h"
#include "video.h"

#define QUEUE_FILE HOME "/Disc queue.m3u"
enum { COVER_W = 192, COVER_H = 120, COVER_Y = 36 };
enum { BAR_X = (SCREEN_W - BOOT_BAR_W) / 2, BAR_Y = 126, BAR_Y_COVER = 194 };
/* Without the patcher's messages (Settings, Debug): the game and a bar, which the patcher fills
 * (pv2_request.h). */
static struct {
    char title[100];
    int cover, bar;
} starting;

static int bar_y(void) { return starting.cover ? BAR_Y_COVER : BAR_Y; }
static void video_again(void) { video_init(state.video); }

static void draw_start(const char *stage) {
    const unsigned fits = (unsigned)text_fit(BODY, starting.title, SCREEN_W - 40);
    const int y = bar_y();
    for (unsigned i = 0; i < 2; ++i) {                  /* both buffers */
        video_begin();
        fill(0, 0, SCREEN_W, SCREEN_H, theme->back);
        if (starting.cover) cover_draw((SCREEN_W - COVER_W) / 2, COVER_Y, COVER_W, COVER_H);
        const int title_x = (SCREEN_W - text_width_n(BODY, starting.title, fits)) / 2;
        text_n(BODY, title_x, y - 32, starting.title, fits, theme->text);
        text(SMALL, (SCREEN_W - text_width(SMALL, stage)) / 2, y + PV2_BAR_STAGE, stage, theme->text);
        if (starting.bar) {
            text(SMALL, SCREEN_W / 2 - 8, y + PV2_BAR_PERCENT, "0%", theme->text);
            frame(BAR_X - 4, y - 2, BOOT_BAR_W + 8, BOOT_BAR_H + 4, theme->line);
            fill(BAR_X, y, BOOT_BAR_W, BOOT_BAR_H, theme->back);
        }
        video_end();
    }
}

/* quiet: the bar instead of messages. */
static int boot(const char *path, const game_t *game, uint32_t flags, int quiet) {
    if (game->kind == GAME_PROGRAM) return boot_program(&card, path, quiet ? 0 : say_now);
    if (!quiet) return boot_disc(&card, path, flags, say_now, video_again, 0);
    const boot_bar_t bar = {theme->accent, theme->back, theme->text, BAR_X, bar_y()};
    return boot_disc(&card, path, flags, draw_start, video_again, &bar);
}

/* What both ways to the patcher begin with. *path: of the playlist, if the game needs one; list: room for it. */
static int before(const char **path, const game_t *game, char list[PATH_MAX], int quiet) {
    game_title(starting.title, sizeof starting.title, *path, game);
    starting.cover = state.covers && cover_here(*path);
    starting.bar = game->kind != GAME_PROGRAM;
    card_release();
    app.search_due = 1;
    (void)mmce_fs_abort(bus, card.slot);
    if (game->kind != GAME_DISCS) return 0;
    if (!quiet) say_now("Making the playlist");
    *path = list;
    return playlist_make(&card, game, list);
}

/* The link speed that is set for all games or for this one. The game may be known by its playlist later. */
static uint32_t speed_flag(const char *path, const game_t *game) {
    game_t started;
    if (is_careful(game->key) && game_from_name(path, &started) && !is_careful(started.key)) {
        careful_toggle(started.key);
    }
    return state.careful || is_careful(game->key) ? PV2_REQUEST_CAREFUL : 0;
}

void start_game(const char *path, const game_t *game) {
    static recent_t recent[RECENT_MAX];
    const uint32_t recent_count = state.recent_count;
    char list[PATH_MAX];
    const int quiet = !state.debug;
    int error = before(&path, game, list, quiet);
    if (!error) {
        copy(recent, state.recent, sizeof recent);
        recent_add(path, card.slot);
        const uint32_t flags = speed_flag(path, game);
        if (quiet) {
            draw_start("Starting");
        } else {
            say_now("Starting");
        }
        card_remember();
        error = boot(path, game, flags, quiet);
        copy(state.recent, recent, sizeof recent);
        state.recent_count = recent_count;
        state_changed = 1;
    }
    say(error_text(error));
}

int start_preparing(const char *path, const game_t *game) {
    char list[PATH_MAX];
    const int error = before(&path, game, list, 1);
    if (error) return error;
    draw_start("Preparing");
    return boot(path, game, PV2_REQUEST_PREPARE | speed_flag(path, game), 1);
}

void start_queue(void) {
    static char lines[(QUEUE_MAX + 1) * PATH_MAX];
    game_t game;
    const unsigned n = queue_playlist(lines, sizeof lines);
    card_release();
    app.search_due = 1;
    if (state.debug) say_now("Writing the disc queue");
    (void)mcfs_mkdir(&card, HOME);
    const int error = file_write(&card, QUEUE_FILE, lines, n);
    if (error) {
        say(error_text(error));
        return;
    }
    game_from_name(QUEUE_FILE, &game);
    start_game(QUEUE_FILE, &game);
}
