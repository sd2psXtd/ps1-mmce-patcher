/* MMCE Launcher: starts games from an MMCE card through the MMCE Game Patcher. */
#include "app.h"
#include "background.h"
#include "boot.h"
#include "details.h"
#include "link.h"
#include "platform.h"
#include "state.h"
#include "str.h"
#include "util/time.h"
#include "video.h"

const sio_bus_t *bus;
mcfs_t card;
enum { GAMES, FAVOURITES, RECENT, FOLDERS, CARDS, SETTINGS, PAGES };
static const char *const page_names[PAGES] = {"Games", "Favourites", "Recent", "Folders", "Cards", "Settings"};
static unsigned page;
static cursor_t at[PAGES] = {[SETTINGS] = {0, 1}};
static uint16_t shown[GAMES_MAX];       /* entries of the library on this page */
static unsigned shown_count;
static const char *message; static uint32_t message_until;
static unsigned search_tries;
static int searching, again;            /* the search runs; the list from the file is not checked yet */
static uint32_t rested;                 /* the picture since which the choice stands */
static int countdown = -1; static uint32_t countdown_from;

/* ---- the pads ---- */
static uint16_t pad(unsigned port) {
    static const uint8_t request[5] = {1, 0x42, 0, 0, 0};
    uint8_t reply[9] = {0xff, 0xff, 0xff, 0xff, 0xff, 0x80, 0x80, 0x80, 0x80};
    if (bus->set_baud(bus->ctx, 0x88)) return 0;
    int error = bus->select(bus->ctx, port); unsigned bytes = 5;
    for (unsigned i = 0; !error && i < bytes; ++i) {
        error = bus->xfer(bus->ctx, i < 5 ? request[i] : 0, &reply[i], 1);
        if (i == 1 && !error) { const unsigned n = 3u + 2u * (reply[1] & 15u); bytes = reply[1] == 0xff ? 0 : n > 9 ? 9 : n < 5 ? 5 : n; }
        if (error && i + 1 == bytes) error = 0;             /* no acknowledge after the last byte */
    }
    bus->deselect(bus->ctx);
    if (error || !bytes || reply[2] != 0x5a) return 0;
    uint16_t held = (uint16_t)~(reply[3] | reply[4] << 8);
    if (reply[1] >> 4 == 7 || reply[1] >> 4 == 5) {          /* the left stick */
        if (reply[7] < 0x30) held |= LEFT;
        if (reply[7] > 0xd0) held |= RIGHT;
        if (reply[8] < 0x30) held |= UP;
        if (reply[8] > 0xd0) held |= DOWN;
    }
    if ((reply[1] >> 4) == 1) return 0;                      /* a mouse */
    return held;
}
static uint16_t held_before; static unsigned held_for;
uint16_t pressed(void) {
    uint16_t held = pad(0) | pad(1);
    if ((held & (L2 | R2)) == (L2 | R2)) held = 0;           /* a video adapter's menu is open (PS1Digital) */
    if ((held & (UP | DOWN)) == (UP | DOWN)) held &= (uint16_t)~(UP | DOWN);
    if ((held & (LEFT | RIGHT)) == (LEFT | RIGHT)) held &= (uint16_t)~(LEFT | RIGHT);
    uint16_t press = held & (uint16_t)~held_before;
    held_for = held == held_before ? held_for + 1 : 0;
    const uint16_t repeats = held & (UP | DOWN | LEFT | RIGHT);
    if (repeats && held_for > 20 && (held_for > 80 ? held_for % 2 : held_for % 5) == 0) press |= repeats;
    held_before = held;
    if (held) countdown = -1;
    return press;
}
/* ---- messages ---- */
void say(const char *text_) { message = text_; message_until = video_frame + 180; }
const char *error_text(int error) {
    static char line[40];
    switch (error) {
    case MMCE_FS_RESULT_NOT_FOUND: return "Not found on the card";
    case MMCE_FS_RESULT_UNSUPPORTED: case MMCE_FS_UNSUPPORTED: return "The card's firmware is too old for this";
    case MMCE_FS_RESULT_INVALID: return "The file is damaged";
    case MCFS_NOT_READY: return "No MMCE card";
    }
    unsigned n = str_put(line, 0, sizeof line, error < 0 ? "No answer from the card (" : "The card reports an error (");
    n = str_number(line, n, sizeof line, (unsigned)(error < 0 ? -error : error)); str_put(line, n, sizeof line, ")");
    return line;
}
void say_now(const char *text_) { say(text_); for (unsigned i = 0; i < 2; ++i) { video_begin(); draw_page(); video_end(); } }

/* ---- the lists ---- */
static unsigned rows(void) { return (unsigned)(LIST_H / row_height(BODY)); }
static void fill_page(void) {
    const library_t *l = library();
    shown_count = 0;
    for (unsigned i = 0; i < l->count; ++i)
        if (page == GAMES ? l->games[i].kind != GAME_PROGRAM : is_favourite(l->games[i].key)) shown[shown_count++] = (uint16_t)i;
}
static struct { char path[PATH_MAX]; unsigned count; struct { uint32_t name; uint8_t type; } entry[1024]; char names[48 * 1024]; unsigned used; } folder;
static struct { char path[16][PATH_MAX]; unsigned count; } queue;
static unsigned count_here(void) {
    switch (page) {
    case GAMES: case FAVOURITES: return shown_count;
    case RECENT: return state.recent_count;
    case FOLDERS: return folder.count;
    }
    return 0;
}
/* What is chosen: its path; 0: nothing to start. */
static const char *chosen(game_t *g) {
    static char path[PATH_MAX];
    if (at[page].at >= count_here()) return 0;
    if (page <= FAVOURITES) { *g = library()->games[shown[at[page].at]]; return game_path(g); }
    if (page == RECENT) { const char *p = state.recent[at[page].at].path; return game_from_name(p, g) ? p : 0; }
    if (page == FOLDERS && folder.entry[at[page].at].type != MMCE_FS_TYPE_DIRECTORY) {
        unsigned n = 0;
        if (folder.path[0]) { n = str_put(path, 0, sizeof path, folder.path); n = str_put(path, n, sizeof path, "/"); }
        str_put(path, n, sizeof path, folder.names + folder.entry[at[page].at].name);
        return game_from_name(path, g) ? path : 0;
    }
    return 0;
}
static void title_of(char *to, unsigned room, const char *path, const game_t *g) { latin1(to, room, path + g->title, g->title_length); }
static void folder_load(void) {
    static uint16_t order[1024], space[1024];
    mcfs_dir_t d;
    folder.count = folder.used = 0;
    say_now("Reading the folder");
    for (unsigned tries = 3; tries; --tries) {
        int error = mcfs_opendir(&card, folder.path, &d);
        folder.count = folder.used = 0;
        if (!error) {
            while (folder.count < 1024 && !(error = mcfs_readdir(&card, &d))) {
                game_t g; const unsigned n = str_len(d.name) + 1;
                if (d.name[0] == '.' || folder.used + n > sizeof folder.names || (d.type != MMCE_FS_TYPE_DIRECTORY && !game_from_name(d.name, &g))) continue;
                copy(folder.names + folder.used, d.name, n);
                folder.entry[folder.count].name = folder.used; folder.entry[folder.count++].type = d.type; folder.used += n;
            }
            if (error > 0) error = 0;                                       /* the end */
            (void)mcfs_closedir(&card, &d);
        }
        if (error >= 0 || mmce_fs_abort(bus, card.slot)) break;             /* an answer got lost: once more */
    }
    message = 0;
    for (unsigned i = 0; i < folder.count; ++i) order[i] = (uint16_t)i;
    for (unsigned run = 1; run < folder.count; run *= 2) {
        for (unsigned lo = 0; lo < folder.count; lo += 2 * run) {
            unsigned a = lo, mid = lo + run < folder.count ? lo + run : folder.count, b = mid, end = lo + 2 * run < folder.count ? lo + 2 * run : folder.count;
            for (unsigned k = lo; k < end; ++k) {
                int first = a < mid;
                if (first && b < end) {                            /* directories, then names */
                    const int da = folder.entry[order[a]].type == MMCE_FS_TYPE_DIRECTORY, db = folder.entry[order[b]].type == MMCE_FS_TYPE_DIRECTORY;
                    const char *x = folder.names + folder.entry[order[a]].name, *y = folder.names + folder.entry[order[b]].name;
                    while (*x && lower((uint8_t)*x) == lower((uint8_t)*y)) { ++x; ++y; }
                    first = da != db ? da : lower((uint8_t)*x) <= lower((uint8_t)*y);
                }
                space[k] = order[first ? a++ : b++];
            }
        }
        copy(order, space, folder.count * 2u);
    }
    static __typeof__(folder.entry[0]) sorted[1024];
    for (unsigned i = 0; i < folder.count; ++i) sorted[i] = folder.entry[order[i]];
    copy(folder.entry, sorted, folder.count * sizeof sorted[0]);
}
static void folder_up(void) {
    char from[PATH_MAX]; unsigned leaf = 0;
    if (!folder.path[0]) return;
    for (unsigned i = 0; folder.path[i]; ++i) if (folder.path[i] == '/') leaf = i + 1;
    str_put(from, 0, sizeof from, folder.path + leaf);
    folder.path[leaf ? leaf - 1 : 0] = 0;
    folder_load();
    cursor_set(&at[FOLDERS], 0, folder.count, rows());
    for (unsigned i = 0; i < folder.count; ++i) if (str_same(folder.names + folder.entry[i].name, from)) cursor_set(&at[FOLDERS], i, folder.count, rows());
}
/* ---- starting ---- */
static int cover_here(const char *path) { return path && details.width && details.rows == details.height && str_same(details.path, path); }
static void remember(void) { if (state_changed && card.ready) (void)state_save(&card); }
static void video_again(void) { video_init(state.video); }
/* Without the patcher's messages (Settings, Debug): the game and a bar, which the patcher fills (pv2_request.h). */
static struct { char title[100]; int cover, bar; } starting;
enum { BAR_X = (SCREEN_W - BOOT_BAR_W) / 2 };
static int bar_y(void) { return starting.cover ? 194 : 126; }
static void cover_draw(int x, int y, int w, int h);
static void draw_start(const char *stage) {
    const unsigned fits = (unsigned)text_fit(BODY, starting.title, SCREEN_W - 40); const int y = bar_y();
    for (unsigned i = 0; i < 2; ++i) {                        /* both buffers */
        video_begin();
        fill(0, 0, SCREEN_W, SCREEN_H, theme->back);
        if (starting.cover) cover_draw((SCREEN_W - 192) / 2, 36, 192, 120);
        text_n(BODY, (SCREEN_W - text_width_n(BODY, starting.title, fits)) / 2, y - 32, starting.title, fits, theme->text);
        text(SMALL, (SCREEN_W - text_width(SMALL, stage)) / 2, y + PV2_BAR_STAGE, stage, theme->text);
        if (starting.bar) { text(SMALL, SCREEN_W / 2 - 8, y + PV2_BAR_PERCENT, "0%", theme->text); frame(BAR_X - 4, y - 2, BOOT_BAR_W + 8, BOOT_BAR_H + 4, theme->line); fill(BAR_X, y, BOOT_BAR_W, BOOT_BAR_H, theme->back); }
        video_end();
    }
}
static void start(const char *path, const game_t *g) {
    char list[PATH_MAX]; int error = 0; const int quiet = !state.debug;
    title_of(starting.title, sizeof starting.title, path, g); starting.cover = state.covers && cover_here(path);
    details_stop(&card); background_stop(&card); search_stop(&card); searching = 0; again = 1;
    (void)mmce_fs_abort(bus, card.slot);
    if (g->kind == GAME_DISCS) {
        if (!quiet) say_now("Making the playlist");
        error = playlist_make(&card, g, list); path = list;
    }
    if (!error) {
        recent_add(path, card.slot);
        starting.bar = g->kind != GAME_PROGRAM;
        if (quiet) draw_start("Starting"); else say_now("Starting");
        remember();
        const boot_bar_t bar = {theme->accent, theme->back, theme->text, BAR_X, bar_y()};
        error = g->kind == GAME_PROGRAM ? boot_program(&card, path, quiet ? 0 : say_now) : boot_disc(&card, path, quiet ? draw_start : say_now, video_again, quiet ? &bar : 0);
        recent_remove(0);
    }
    say(error_text(error));
}
static void start_queue(void) {
    static char lines[17 * PATH_MAX]; unsigned n = 0; game_t g;
    for (unsigned i = 0; i < queue.count; ++i) { n = str_put(lines, n, sizeof lines, "/"); n = str_put(lines, n, sizeof lines, queue.path[i]); n = str_put(lines, n, sizeof lines, "\n"); }
    details_stop(&card); background_stop(&card); search_stop(&card); searching = 0; again = 1;
    if (state.debug) say_now("Writing the disc queue");
    (void)mcfs_mkdir(&card, HOME);
    const int error = file_write(&card, HOME "/Disc queue.m3u", lines, n);
    if (error) { say(error_text(error)); return; }
    game_from_name(HOME "/Disc queue.m3u", &g);
    start(HOME "/Disc queue.m3u", &g);
}
static void game_menu(void) {
    game_t g; const char *path = chosen(&g); char title[100];
    if (!path) return;
    title_of(title, sizeof title, path, &g);
    const int favourite = is_favourite(g.key);
    const char *items[MENU_MAX]; unsigned n = 0; int todo[MENU_MAX];
    items[n] = "Start"; todo[n++] = 0;
    items[n] = favourite ? "Remove from favourites" : "Add to favourites"; todo[n++] = 1;
    if (page != FOLDERS) { items[n] = "Show in its folder"; todo[n++] = 2; }
    if (page == RECENT) { items[n] = "Remove from this list"; todo[n++] = 3; }
    const int choice = menu(title, items, n, 0);
    if (choice < 0) return;
    switch (todo[choice]) {
    case 0: start(path, &g); break;
    case 1: favourite_toggle(g.key); if (page <= FAVOURITES) { const unsigned was = at[page].at; fill_page(); cursor_set(&at[page], was, shown_count, rows()); } break;
    case 2:
        copy(folder.path, path, PATH_MAX); folder.path[g.title ? g.title - 1 : 0] = 0;
        { char name[PATH_MAX]; str_put(name, 0, sizeof name, path + g.title);
          page = FOLDERS; folder_load(); cursor_set(&at[FOLDERS], 0, folder.count, rows());
          for (unsigned i = 0; i < folder.count; ++i) if (str_same(folder.names + folder.entry[i].name, name)) cursor_set(&at[FOLDERS], i, folder.count, rows()); }
        break;
    case 3: recent_remove(at[RECENT].at); cursor_set(&at[RECENT], at[RECENT].at, state.recent_count, rows()); break;
    }
}
/* ---- the card ---- */
static uint32_t next_look;
static void look_changed(void);
static void find_card(void) {
    for (unsigned i = 0; i < 2; ++i) {
        const unsigned slot = i ^ (state.slot & 1u);
        if (mmce_fs_abort(bus, slot) || mcfs_init(&card, bus, slot)) continue;   /* a game switched off while it was reading leaves its command behind */
        uint8_t result; (void)mmce_fs_close_all(bus, slot, &result);         /* what a game may have left open */
        details_forget(); background_forget();
        if (state_load(&card)) state.slot = (uint8_t)slot;                   /* at the standard speed: a damaged one would lose the favourites */
        look_changed();
        if (link_measure(&card, PAYLOAD_FILE, 32)) (void)link_measure(&card, LIBRARY_FILE, 32);
        if (library_load(&card) && link_slower(&card)) (void)library_load(&card);
        again = 1; folder.path[0] = 0; folder.count = 0; queue.count = 0;
        fill_page();
        background_find(&card);
        if (page == FOLDERS) folder_load();
        return;
    }
    card.ready = 0; library_clear(); fill_page(); folder.count = 0;
}
static void card_gone(void) { search_stop(&card); searching = 0; details_forget(); background_forget(); card.ready = 0; library_clear(); fill_page(); folder.count = 0; say("The card is gone"); next_look = video_frame + 30; }

/* ---- drawing ---- */
/* Where the lists are; the cover, if there is one, takes its place of them. */
enum { SMALL_COVER_W = 132, SMALL_COVER_H = 82, LARGE_W = 176, LARGE_H = 110 };
static list_box_t box(const char *path) {
    list_box_t b = {LIST_X, LIST_Y, LIST_W, rows(), row_height(BODY), BODY, 0, 0};
    if (state.covers == COVERS_LARGE && (page != FOLDERS || (folder.count && folder.entry[folder.count - 1].type != MMCE_FS_TYPE_DIRECTORY))) b.w -= LARGE_W + 8;
    else if (state.covers == COVERS_SMALL && cover_here(path)) { b.cut = (unsigned)(PAGE_END - 6 - SMALL_COVER_H - LIST_Y) / (unsigned)b.row_h; b.cut_w = LIST_W - 8 - SMALL_COVER_W - 8; }
    return b;
}
static void cover_draw(int x, int y, int w, int h) {
    const uint32_t age = video_frame - details.shown_from;
    fill(x, y, w, h, theme->line);
    picture_draw(details.slot, x + 2, y + 1, w - 4, h - 2, details.width, details.height, age > 15 ? 128 : (unsigned)age * 8);
}
static void draw_large(const char *path, const game_t *g) {
    const int x = LIST_X + LIST_W - LARGE_W, y = LIST_Y + 1; char title[100]; const int current = str_same(details.path, path);
    title_of(title, sizeof title, path, g);
    if (cover_here(path)) cover_draw(x, y, LARGE_W, LARGE_H);
    else {                                                                    /* none: the name on the region's colour */
        const uint32_t c = g->region == 'U' ? 0x804028 : g->region == 'E' ? 0x2c6c30 : g->region == 'J' ? 0x3c30a0 : 0x605048;
        fill(x, y, LARGE_W, LARGE_H, mix(c, 0, 75)); frame(x, y, LARGE_W, LARGE_H, theme->line);
        const char *s = title;
        for (unsigned k = 0; k < 3 && *s; ++k) {
            unsigned n = (unsigned)text_fit(TITLE, s, LARGE_W - 14), m = n;
            if (s[n]) { while (m && s[m] != ' ') --m; if (m) n = m; }
            text_n(TITLE, x + (LARGE_W - text_width_n(TITLE, s, n)) / 2, y + 26 + (int)k * 20, s, n, 0xffffff);
            s += n; while (*s == ' ') ++s;
        }
    }
    (void)wrapped(x, y + LARGE_H + 6, LARGE_W, 4, current && details.name[0] && !disc_number(details.name, 0, 0) ? details.name : title, theme->text);
}
static void info(const char *path, const game_t *g) {
    static char line[96], count[24]; unsigned n = 0; const int current = str_same(details.path, path); const unsigned all = count_here();
    if (current) n = str_put(line, 0, sizeof line, details.id); else line[0] = 0;
    if (g->region) { if (n) n = str_put(line, n, sizeof line, "  "); n = str_put(line, n, sizeof line, g->region == 'U' ? "USA" : g->region == 'E' ? "Europe" : "Japan"); }
    if (g->discs > 1) { if (n) n = str_put(line, n, sizeof line, "  "); n = str_number(line, n, sizeof line, g->discs); n = str_put(line, n, sizeof line, " discs"); }
    if (current && details.known && details.error && g->kind != GAME_PROGRAM) { if (n) n = str_put(line, n, sizeof line, "  "); str_put(line, n, sizeof line, error_text(details.error)); }
    n = str_number(count, 0, sizeof count, at[page].at + 1); n = str_put(count, n, sizeof count, "/"); str_number(count, n, sizeof count, all);
    ui_info(line, count);
}
static void draw_list(void) {
    const cursor_t *const c = &at[page]; const unsigned n = count_here();
    game_t picked = {0}; static char path[PATH_MAX]; path[0] = 0;
    { const char *const p = chosen(&picked); if (p) str_put(path, 0, sizeof path, p); }
    const list_box_t b = box(path[0] ? path : 0);
    if (!n) {
        const char *a = !card.ready ? "No MMCE card found" : page == FAVOURITES ? "No favourites yet" : page == RECENT ? "Nothing started yet" : searching ? "Looking for games" : page == FOLDERS ? "This folder has nothing to start" : "No games on the card";
        const char *z = !card.ready ? "Put a card with disc images into slot 1 or 2." : page == FAVOURITES ? S_SQUARE " in the list of games adds one." : page == GAMES && !searching ? "Disc images end with .mmcd. The companion app makes them from BIN/CUE." : "";
        char found[32];
        centered(BODY, LIST_X, LIST_W, 96, a, theme->text);
        if (searching && search_found) { str_put(found, str_number(found, 0, sizeof found, search_found), sizeof found, " found"); z = found; }
        if (text_width(SMALL, z) < LIST_W - 20) centered(SMALL, LIST_X, LIST_W, 114, z, theme->dim); else (void)wrapped(LIST_X + 40, 114, LIST_W - 80, 3, z, theme->dim);
    }
    list_focus(&b, c, n);
    for (unsigned i = c->first; i < n && i < c->first + b.rows; ++i) {
        char title[120], right[16]; game_t g; const char *sign = 0; uint32_t color = theme->text; right[0] = 0;
        if (page == FOLDERS) {
            const char *name = folder.names + folder.entry[i].name;
            latin1(title, sizeof title - 1, name, str_len(name));
            if (folder.entry[i].type == MMCE_FS_TYPE_DIRECTORY) { str_put(title, str_len(title), sizeof title, "/"); color = theme->accent; }
            else {
                char whole[PATH_MAX]; unsigned k = 0;
                game_from_name(name, &g);
                if (g.kind == GAME_PROGRAM) str_put(right, 0, sizeof right, "EXE"); else if (g.kind == GAME_PLAYLIST) str_put(right, 0, sizeof right, "Discs");
                if (folder.path[0]) { k = str_put(whole, 0, sizeof whole, folder.path); k = str_put(whole, k, sizeof whole, "/"); }
                str_put(whole, k, sizeof whole, name);
                for (unsigned q = 0; q < queue.count; ++q) if (str_same(queue.path[q], whole)) { sign = S_RIGHT; str_number(right, str_put(right, 0, sizeof right, "Queue "), sizeof right, q + 1); }
            }
        } else {
            const char *p;
            if (page == RECENT) { p = state.recent[i].path; if (!game_from_name(p, &g)) continue; }
            else { g = library()->games[shown[i]]; p = game_path(&g); }
            title_of(title, sizeof title, p, &g);
            if (g.kind == GAME_PROGRAM) str_put(right, 0, sizeof right, "EXE");
            else if (g.discs > 1) str_put(right, str_number(right, 0, sizeof right, g.discs), sizeof right, " discs");
            else if (g.kind == GAME_PLAYLIST) str_put(right, 0, sizeof right, "Discs");
            if (page != FAVOURITES && is_favourite(g.key)) sign = S_STAR;
        }
        list_text(&b, c, i, title, sign, right[0] ? right : 0, color);
    }
    list_scrollbar(&b, c, n);
    if (path[0]) {
        if (state.covers == COVERS_LARGE) draw_large(path, &picked);
        else if (b.cut) cover_draw(LIST_X + LIST_W - 8 - SMALL_COVER_W, PAGE_END - 5 - SMALL_COVER_H, SMALL_COVER_W, SMALL_COVER_H);
        info(path, &picked);
    } else if (page == FOLDERS && card.ready) { static char where[120]; latin1(where, sizeof where, folder.path, str_len(folder.path)); ui_info(where[0] ? where : "The card's top level", 0); }
}
/* ---- the settings ---- */
enum { SET_THEME, SET_BACKGROUND, SET_LIGHT, SET_TEXT, SET_COVERS, SET_PAGE, SET_AUTO, SET_DEBUG, SET_VIDEO, SET_SLOT, SET_SEARCH, HEADING };
static const struct { const char *name; int what; } settings[] = {
    {"Look", HEADING}, {"Colours", SET_THEME}, {"Background", SET_BACKGROUND}, {"Background brightness", SET_LIGHT}, {"Text size", SET_TEXT}, {"Covers", SET_COVERS},
    {"Start", HEADING}, {"First page", SET_PAGE}, {"Start the last game", SET_AUTO}, {"Debug", SET_DEBUG}, {"Video", SET_VIDEO},
    {"Card", HEADING}, {"Games card", SET_SLOT}, {"Search for games again", SET_SEARCH}};
enum { SETTINGS_COUNT = sizeof settings / sizeof *settings };
static const char *setting_value(int what) {
    static const char *const auto_names[] = {"Off", "After 3 seconds", "After 5 seconds", "After 10 seconds"};
    static const char *const video_names[] = {"As the console", "NTSC (60 Hz)", "PAL (50 Hz)"};
    static const char *const cover_names[] = {"Off", "Small", "Large"};
    switch (what) {
    case SET_THEME: return theme->name;
    case SET_BACKGROUND: return background_name();
    case SET_LIGHT: return background_light();
    case SET_TEXT: return state.large_text ? "Large" : "Normal";
    case SET_COVERS: return cover_names[state.covers % COVERS_COUNT];
    case SET_PAGE: return page_names[state.first_page % CARDS];
    case SET_AUTO: return auto_names[state.autostart % 4];
    case SET_DEBUG: return state.debug ? "On" : "Off";
    case SET_VIDEO: return video_names[state.video % 3];
    case SET_SEARCH: return searching ? "Searching" : "";
    case SET_SLOT: {
        static char line[32]; unsigned n;                                         /* the clock tells what the wiring takes (link.h) */
        if (!card.ready) return "None";
        n = str_put(line, 0, sizeof line, card.slot ? "Slot 2 at " : "Slot 1 at ");
        str_put(line, str_number(line, n, sizeof line, 33869u / card.reload), sizeof line, " kHz");
        return line;
    }
    }
    return "";
}
static void draw_settings(void) {
    const cursor_t *const c = &at[SETTINGS];
    const list_box_t b = {LIST_X, LIST_Y, LIST_W, rows(), row_height(BODY), BODY, 0, 0};
    list_focus(&b, c, SETTINGS_COUNT);
    for (unsigned i = c->first; i < SETTINGS_COUNT && i < c->first + b.rows; ++i) {
        const int y = b.y + (int)(i - c->first) * b.row_h + 1; char value[80];
        if (settings[i].what == HEADING) {
            const int x = text(BODY, b.x + 4, y, settings[i].name, theme->accent) + 8;
            fill(x, y + text_line(BODY) / 2, b.x + b.w - 14 - x, 1, mix(theme->back, theme->line, 110));
            continue;
        }
        const char *const v = setting_value(settings[i].what);
        if (i == c->at && settings[i].what != SET_SEARCH) { unsigned n = str_put(value, 0, sizeof value, S_LEFT " "); n = str_put(value, n, sizeof value, v); str_put(value, n, sizeof value, " " S_RIGHT); }
        else str_put(value, 0, sizeof value, v);
        list_text(&b, c, i, settings[i].name, 0, value[0] ? value : 0, theme->text);
    }
    list_scrollbar(&b, c, SETTINGS_COUNT);
    ui_info(settings[c->at].what == SET_DEBUG ? "On: the patcher's messages instead of the bar" :
            settings[c->at].what == SET_BACKGROUND ? background_bad ? "This picture cannot be read" : "Own pictures: MMCE-LAUNCHER/BACKGROUNDS" : "MMCE Launcher " LAUNCHER_VERSION, 0);
}
void draw_page(void) {
    const char *const said = message && (int32_t)(message_until - video_frame) > 0 ? message : 0;
    ui_page(page_names, PAGES, page);
    ui_quiet = said != 0;
    if (page == SETTINGS) draw_settings(); else if (page == CARDS) cards_draw(); else draw_list();
    if (said) ui_message(said);
    if (page == SETTINGS) ui_buttons((const char *const[][2]){{S_LEFT S_RIGHT, "Change"}, {"L1 R1", "Page"}}, 2);
    else if (page == CARDS) ui_buttons((const char *const[][2]){{S_CROSS, "Actions"}, {S_TRIANGLE, "Whole card"}, {S_SQUARE, "Read again"}, {"L1 R1", "Page"}}, 4);
    else if (page == FOLDERS) {
        if (queue.count) ui_buttons((const char *const[][2]){{S_CROSS, "Open"}, {S_SQUARE, "Queue"}, {"START", "Start the queue"}, {"SELECT", "Empty it"}}, 4);
        else ui_buttons((const char *const[][2]){{S_CROSS, "Open"}, {S_CIRCLE, "Back"}, {S_SQUARE, "Queue disc"}, {S_TRIANGLE, "Menu"}, {"L1 R1", "Page"}}, 5);
    } else ui_buttons((const char *const[][2]){{S_CROSS, "Start"}, {S_SQUARE, "Favourite"}, {S_TRIANGLE, "Menu"}, {"START", "Last game"}, {"L1 R1", "Page"}}, 5);
    if (countdown >= 0) {
        const unsigned hz = video_pal ? 50 : 60;
        int x, y; window(320, 52, &x, &y, "Starting the last game");
        game_t g; char title[100]; const char *path = state.recent[0].path; game_from_name(path, &g); title_of(title, sizeof title, path, &g);
        text_n(BODY, x + 14, y + 7, title, (unsigned)text_fit(BODY, title, 292), theme->text);
        progress(x + 14, y + 23, 292, video_frame - countdown_from, (unsigned)countdown * hz);
        text(SMALL, x + 14, y + 38, "Any button stops this", theme->dim);
    }
}
int menu(const char *title, const char *const *items, unsigned count, unsigned start_at) {
    const int row_h = row_height(BODY) + 2; const unsigned most = (unsigned)(SCREEN_H - 90) / (unsigned)row_h, lines = count < most ? count : most;
    cursor_t c = {0, 0}; cursor_set(&c, start_at, count, lines); int w = text_width(BODY, title) + 40;
    for (unsigned i = 0; i < count; ++i) if (text_width(BODY, items[i]) + 60 > w) w = text_width(BODY, items[i]) + 60;
    if (w > 440) w = 440;
    if (w < 220) w = 220;
    for (;;) {
        const uint16_t p = pressed();
        if (p & CROSS) return (int)c.at;
        if (p & (CIRCLE | TRIANGLE)) return -1;
        if (p & UP) cursor_move(&c, -1, count, lines, 1);
        if (p & DOWN) cursor_move(&c, 1, count, lines, 1);
        video_begin(); draw_page();
        int x, y; window(w, (int)lines * row_h + 8, &x, &y, title);
        const list_box_t b = {x + 6, y + 3, w - (count > lines ? 12 : 4), lines, row_h, BODY, 0, 0};
        list_focus(&b, &c, count);
        for (unsigned i = c.first; i < c.first + lines; ++i) list_text(&b, &c, i, items[i], 0, 0, theme->text);
        list_scrollbar(&b, &c, count);
        video_end();
    }
}
int confirm(const char *title, const char *yes) { const char *const items[] = {"No", yes}; return menu(title, items, 2, 0) == 1; }

/* ---- input ---- */
static void letter_jump(int by) {
    const unsigned n = shown_count; unsigned i = at[page].at;
    if (page > FAVOURITES || !n) return;
#define LETTER(k) lower((uint8_t)game_path(&library()->games[shown[k]])[library()->games[shown[k]].title])
    const unsigned c = LETTER(i);
    if (by > 0) { while (i + 1 < n && LETTER(i) == c) ++i; }
    else { if (i) --i; const unsigned d = LETTER(i); while (i && LETTER(i - 1) == d) --i; }
    cursor_set(&at[page], i, n, rows());
}
static void go_to(unsigned to) {
    page = to; message = 0;
    if (page <= FAVOURITES) { fill_page(); cursor_set(&at[page], at[page].at, shown_count, rows()); }
    if (page == FOLDERS && !folder.count && card.ready) folder_load();
    if (page == CARDS) { details_stop(&card); cards_enter(); }
    rested = video_frame;
}
/* What of the state the picture depends on */
static void look_changed(void) { theme_set(state.theme); video_large = state.large_text != 0; }
static void change_setting(int what, int by) {
#define STEP(value, count) (value) = (uint8_t)(((value) % (count) + (count) + (unsigned)by) % (count))
    state_changed = 1;
    switch (what) {
    case SET_THEME: STEP(state.theme, theme_count); look_changed(); break;
    case SET_BACKGROUND: background_stop(&card); background_change(by); break;
    case SET_LIGHT: STEP(state.light, LIGHTS); break;
    case SET_TEXT: STEP(state.large_text, 2u); look_changed(); cursor_set(&at[SETTINGS], at[SETTINGS].at, SETTINGS_COUNT, rows()); break;
    case SET_COVERS: STEP(state.covers, COVERS_COUNT); details_stop(&card); break;
    case SET_PAGE: STEP(state.first_page, (unsigned)CARDS); break;
    case SET_AUTO: STEP(state.autostart, 4u); break;
    case SET_DEBUG: STEP(state.debug, 2u); break;
    case SET_VIDEO: STEP(state.video, 3u); video_set_mode(state.video); break;
    case SET_SEARCH: state_changed = 0; search_stop(&card); again = 1; searching = 0; say("Searching the card"); break;
    case SET_SLOT: details_stop(&card); background_stop(&card); search_stop(&card); searching = 0; remember(); state.slot = (uint8_t)(card.ready ? card.slot ^ 1u : 0u); find_card(); say(card.ready ? "Card changed" : "No MMCE card there"); break;
    }
}
static void input(uint16_t p) {
    cursor_t *c = &at[page]; const unsigned n = page == SETTINGS ? SETTINGS_COUNT : count_here(), page_rows = rows();
    if (p) rested = video_frame;
    if (p & L1) { remember(); go_to((page + PAGES - 1u) % PAGES); return; }
    if (p & R1) { remember(); go_to((page + 1u) % PAGES); return; }
    if (page == CARDS) { cards_input(p); return; }
    if (p & UP) cursor_move(c, -1, n, page_rows, held_for < 2);
    if (p & DOWN) cursor_move(c, 1, n, page_rows, held_for < 2);
    if (page == SETTINGS) {
        if (settings[c->at].what == HEADING) { if (p & UP && !c->at) cursor_set(c, held_for < 2 ? n - 1 : 1, n, page_rows); else cursor_move(c, p & UP ? -1 : 1, n, page_rows, 1); }
        if (p & (CROSS | RIGHT)) change_setting(settings[c->at].what, 1);
        if (p & LEFT && settings[c->at].what != SET_SEARCH) change_setting(settings[c->at].what, -1);
        return;
    }
    if (p & LEFT) cursor_move(c, -(int)(page_rows - 1), n, page_rows, 0);
    if (p & RIGHT) cursor_move(c, (int)page_rows - 1, n, page_rows, 0);
    if (p & L2) letter_jump(-1);
    if (p & R2) letter_jump(1);
    game_t g; const char *path = chosen(&g);
    if (page == FOLDERS) {
        if (p & CIRCLE) { folder_up(); return; }
        if (p & SELECT) queue.count = 0;
        if (p & START && queue.count) { start_queue(); return; }
        if (p & SQUARE && path && !g.kind) {
            unsigned q = 0;
            while (q < queue.count && !str_same(queue.path[q], path)) ++q;
            if (q < queue.count) { for (; q + 1 < queue.count; ++q) copy(queue.path[q], queue.path[q + 1], PATH_MAX); --queue.count; }
            else if (q < 16) { str_put(queue.path[queue.count++], 0, PATH_MAX, path); cursor_move(c, 1, n, page_rows, 0); }
        }
        if (p & CROSS && !path && c->at < n) {
            const unsigned length = str_len(folder.path), k = length ? str_put(folder.path, length, PATH_MAX, "/") : 0;
            str_put(folder.path, k, PATH_MAX, folder.names + folder.entry[c->at].name);
            folder_load(); cursor_set(c, 0, folder.count, page_rows); return;
        }
    } else {
        if (p & SQUARE && path) {
            favourite_toggle(g.key); say(is_favourite(g.key) ? "Added to favourites" : "Removed from favourites");
            if (page == FAVOURITES) { fill_page(); cursor_set(c, c->at, shown_count, page_rows); }
        }
        if (p & START && state.recent_count && game_from_name(state.recent[0].path, &g)) { static char last[PATH_MAX]; copy(last, state.recent[0].path, PATH_MAX); start(last, &g); return; }
    }
    if (p & CROSS && path) { static char to_start[PATH_MAX]; str_put(to_start, 0, sizeof to_start, path); start(to_start, &g); return; }
    if (p & TRIANGLE) game_menu();
}
/* The list is another one: the choice stays on the same game (key), if someone made one. */
static void list_changed(uint32_t key) {
    if (page > FAVOURITES) return;
    fill_page();
    unsigned to = 0;
    if (at[page].at) while (to < shown_count && library()->games[shown[to]].key != key) ++to;
    cursor_set(&at[page], to < shown_count ? to : at[page].at, shown_count, rows());
}
/* Between two pictures there is time for the card: its answers take a millisecond or two each. */
static void work(uint32_t until) {
    do {
        if (!card.ready) { if ((int32_t)(video_frame - next_look) >= 0) { next_look = video_frame + 60; find_card(); } return; }
        if (page == CARDS && cards_step()) continue;
        game_t g; const char *path = page < CARDS && (state.covers || state.background == BACKGROUND_COVER) && video_frame - rested > 10 ? chosen(&g) : 0;
        if (path && g.kind != GAME_PROGRAM) details_ask(path);
        if (details_step(&card) || background_step(&card)) continue;
        if (again && !searching && video_frame > 30) { search_begin(); searching = 1; again = 0; }
        if (!searching) return;
        game_t was = {0};
        if (page <= FAVOURITES && at[page].at < shown_count) was = library()->games[shown[at[page].at]];
        const int got = search_step(&card);
        if (got == SEARCH_RUNS) continue;
        if (got == SEARCH_MORE) { list_changed(was.key); continue; }
        searching = 0;
        if (got == SEARCH_FAILED) {                                          /* a lost answer, or no card any more? */
            if (!mmce_fs_abort(bus, card.slot) && ++search_tries < 4) { again = 1; return; }
            search_tries = 0; card_gone(); return;
        }
        search_tries = 0;
        if (got == SEARCH_NEW) {
            list_changed(was.key);
            (void)library_save(&card);
            if (library_full) say("More games than the list can hold");
        }
        return;
    } while ((int32_t)(util_ticks32() - until) < 0);
}
int main(void) {
    platform_init();
    video_init(VIDEO_AUTO);
    bus = sio_bus_default();
    state_defaults(); look_changed();
    find_card();
    if (state.video) video_set_mode(state.video);
    page = state.first_page < CARDS ? state.first_page : GAMES;
    go_to(page);
    if (state.autostart && state.recent_count) { static const uint8_t seconds[] = {0, 3, 5, 10}; countdown = seconds[state.autostart & 3u]; countdown_from = video_frame; }
    for (;;) {
        const uint32_t begin = util_ticks32();
        input(pressed());
        if (countdown >= 0 && video_frame - countdown_from >= (unsigned)countdown * (video_pal ? 50u : 60u)) {
            game_t g; static char last[PATH_MAX]; countdown = -1; copy(last, state.recent[0].path, PATH_MAX);
            if (game_from_name(last, &g)) start(last, &g);
        }
        video_begin(); draw_page();
        const int idle = searching && (!library()->count || video_frame - rested > 30);
        work(begin + (idle ? UTIL_TIMER_HZ / 16u : UTIL_TIMER_HZ / 100u));   /* the first 10 ms of a picture's 16; more if nobody waits for the next one */
        video_end();
        if (state_changed && video_frame - rested > 120) remember();
    }
}
