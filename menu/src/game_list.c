/* Drawing the lists of the Games, Favourites, Recent and Folders pages. Needs the entries, folder and
 * queue, the details of the chosen game, and error_text (app.h). */
#include "game_list.h"
#include "app.h"
#include "details.h"
#include "entries.h"
#include "folder.h"
#include "library.h"
#include "queue.h"
#include "state.h"
#include "str.h"
#include "video.h"

/* Where the lists are; the cover, if there is one, takes its place of them. */
enum { SMALL_COVER_W = 132, SMALL_COVER_H = 82, LARGE_W = 176, LARGE_H = 110 };
enum { NAME_LINES = 3, NAME_LINE_H = 20 };
typedef struct {
    char title[120], right[16];
    const char *sign;
    uint32_t color;
} row_t;

int cover_here(const char *path) {
    return path && details.width && details.rows == details.height && str_same(details.path, path);
}

void cover_draw(int x, int y, int w, int h) {
    const uint32_t age = video_frame - details.shown_from;
    fill(x, y, w, h, theme->line);
    const unsigned light = age > 15 ? 128 : (unsigned)age * 8;           /* fades in */
    picture_draw(details.slot, x + 2, y + 1, w - 4, h - 2, details.width, details.height, light);
}

/* Is there something to start in the folder? Its files come after its directories. */
static int folder_has_files(void) { return folder_count() && !folder_is_directory(folder_count() - 1); }

static list_box_t box(const char *path) {
    list_box_t b = {LIST_X, LIST_Y, LIST_W, list_rows(), row_height(BODY), BODY, 0, 0};
    if (state.covers == COVERS_LARGE && (app.page != FOLDERS || folder_has_files())) {
        b.w -= LARGE_W + 8;
    } else if (state.covers == COVERS_SMALL && cover_here(path)) {
        b.cut = (unsigned)(PAGE_END - 6 - SMALL_COVER_H - LIST_Y) / (unsigned)b.row_h;
        b.cut_w = LIST_W - 8 - SMALL_COVER_W - 8;
    }
    return b;
}

static uint32_t region_color(uint8_t region) {
    switch (region) {
    case 'U':
        return 0x804028;
    case 'E':
        return 0x2c6c30;
    case 'J':
        return 0x3c30a0;
    }
    return 0x605048;
}

static const char *region_name(uint8_t region) {
    switch (region) {
    case 'U':
        return "USA";
    case 'E':
        return "Europe";
    }
    return "Japan";
}

/* In place of a cover: the name on the region's colour, broken at spaces. */
static void draw_name_card(int x, int y, const char *title, uint8_t region) {
    fill(x, y, LARGE_W, LARGE_H, mix(region_color(region), 0, 75));
    frame(x, y, LARGE_W, LARGE_H, theme->line);
    const char *s = title;
    for (unsigned k = 0; k < NAME_LINES && *s; ++k) {
        unsigned n = (unsigned)text_fit(TITLE, s, LARGE_W - 14);
        if (s[n]) {
            unsigned space = n;
            while (space && s[space] != ' ') --space;
            if (space) n = space;
        }
        const int line_x = x + (LARGE_W - text_width_n(TITLE, s, n)) / 2;
        text_n(TITLE, line_x, y + 26 + (int)k * NAME_LINE_H, s, n, 0xffffff);
        s += n;
        while (*s == ' ') ++s;
    }
}

static void draw_large(const char *path, const game_t *game) {
    const int x = LIST_X + LIST_W - LARGE_W, y = LIST_Y + 1;
    char title[100];
    const int current = str_same(details.path, path);
    game_title(title, sizeof title, path, game);
    if (cover_here(path)) {
        cover_draw(x, y, LARGE_W, LARGE_H);
    } else {
        draw_name_card(x, y, title, game->region);
    }
    /* The name in the image says more, unless it is the one of a disc. */
    const char *name = title;
    if (current && details.name[0] && !disc_number(details.name, 0, 0)) name = details.name;
    (void)wrapped(x, y + LARGE_H + 6, LARGE_W, 4, name, theme->text);
}

/* The line below the list: ID, region, discs, what is wrong with the image; the place in the list. */
static void draw_info(const char *path, const game_t *game) {
    static char line[96], count[24];
    unsigned n = 0;
    const int current = str_same(details.path, path);
    const unsigned all = entries_count();
    if (current) {
        n = str_put(line, 0, sizeof line, details.id);
    } else {
        line[0] = 0;
    }
    if (game->region) {
        if (n) n = str_put(line, n, sizeof line, "  ");
        n = str_put(line, n, sizeof line, region_name(game->region));
    }
    if (game->discs > 1) {
        if (n) n = str_put(line, n, sizeof line, "  ");
        n = str_number(line, n, sizeof line, game->discs);
        n = str_put(line, n, sizeof line, " discs");
    }
    if (current && details.known && details.error && game->kind != GAME_PROGRAM) {
        if (n) n = str_put(line, n, sizeof line, "  ");
        str_put(line, n, sizeof line, error_text(details.error));
    }
    n = str_number(count, 0, sizeof count, app.cursor[app.page].row + 1);
    n = str_put(count, n, sizeof count, "/");
    str_number(count, n, sizeof count, all);
    ui_info(line, count);
}

/* Why the list is empty. */
static const char *empty_title(void) {
    if (!card.ready) return "No MMCE card found";
    if (app.page == FAVOURITES) return "No favourites yet";
    if (app.page == RECENT) return "Nothing started yet";
    if (app.searching) return "Looking for games";
    if (app.page == FOLDERS) return "This folder has nothing to start";
    return "No games on the card";
}

/* And what to do about it. */
static const char *empty_hint(void) {
    if (!card.ready) return "Put a card with disc images into slot 1 or 2.";
    if (app.page == FAVOURITES) return S_SQUARE " in the list of games adds one.";
    if (app.page == GAMES && !app.searching) {
        return "Disc images end with .mmcd. The companion app makes them from BIN/CUE.";
    }
    return "";
}

static void draw_empty(void) {
    char found[32];
    const char *title = empty_title();
    const char *hint = empty_hint();
    centered(BODY, LIST_X, LIST_W, 96, title, theme->text);
    if (app.searching && search_found) {
        str_put(found, str_number(found, 0, sizeof found, search_found), sizeof found, " found");
        hint = found;
    }
    if (text_width(SMALL, hint) < LIST_W - 20) {
        centered(SMALL, LIST_X, LIST_W, 114, hint, theme->dim);
    } else {
        (void)wrapped(LIST_X + 40, 114, LIST_W - 80, 3, hint, theme->dim);
    }
}

static void folder_row(unsigned i, row_t *row) {
    const char *name = folder_name(i);
    latin1(row->title, sizeof row->title - 1, name, str_len(name));
    if (folder_is_directory(i)) {
        str_put(row->title, str_len(row->title), sizeof row->title, "/");
        row->color = theme->accent;
        return;
    }
    char path[PATH_MAX];
    game_t game;
    game_from_name(name, &game);
    if (game.kind == GAME_PROGRAM) {
        str_put(row->right, 0, sizeof row->right, "EXE");
    } else if (game.kind == GAME_PLAYLIST) {
        str_put(row->right, 0, sizeof row->right, "Discs");
    }
    folder_path_of(i, path, sizeof path);
    const unsigned queued = queue_position(path);
    if (queued) {
        row->sign = S_RIGHT;
        const unsigned n = str_put(row->right, 0, sizeof row->right, "Queue ");
        str_number(row->right, n, sizeof row->right, queued);
    }
}

/* 0: nothing to show in this row. */
static int game_row(unsigned i, row_t *row) {
    game_t game;
    const char *path;
    if (app.page == RECENT) {
        path = state.recent[i].path;
        if (!game_from_name(path, &game)) return 0;
    } else {
        game = entries_game(i);
        path = game_path(&game);
    }
    game_title(row->title, sizeof row->title, path, &game);
    if (game.kind == GAME_PROGRAM) {
        str_put(row->right, 0, sizeof row->right, "EXE");
    } else if (game.discs > 1) {
        const unsigned n = str_number(row->right, 0, sizeof row->right, game.discs);
        str_put(row->right, n, sizeof row->right, " discs");
    } else if (game.kind == GAME_PLAYLIST) {
        str_put(row->right, 0, sizeof row->right, "Discs");
    }
    if (app.page != FAVOURITES && is_favourite(game.key)) row->sign = S_STAR;
    return 1;
}

static void draw_rows(const list_box_t *b, const cursor_t *cursor, unsigned count) {
    for (unsigned i = cursor->first; i < count && i < cursor->first + b->rows; ++i) {
        row_t row;
        row.right[0] = 0;
        row.sign = 0;
        row.color = theme->text;
        if (app.page == FOLDERS) {
            folder_row(i, &row);
        } else if (!game_row(i, &row)) {
            continue;
        }
        list_text(b, cursor, i, row.title, row.sign, row.right[0] ? row.right : 0, row.color);
    }
}

void game_list_draw(void) {
    const cursor_t *const cursor = &app.cursor[app.page];
    const unsigned count = entries_count();
    game_t picked = {0};
    static char path[PATH_MAX];         /* of the chosen game; empty: none */
    path[0] = 0;
    const char *const chosen = entries_chosen(&picked);
    if (chosen) str_put(path, 0, sizeof path, chosen);
    const list_box_t b = box(path[0] ? path : 0);
    if (!count) draw_empty();
    list_focus(&b, cursor, count);
    draw_rows(&b, cursor, count);
    list_scrollbar(&b, cursor, count);
    if (path[0]) {
        if (state.covers == COVERS_LARGE) {
            draw_large(path, &picked);
        } else if (b.cut) {
            const int x = LIST_X + LIST_W - 8 - SMALL_COVER_W, y = PAGE_END - 5 - SMALL_COVER_H;
            cover_draw(x, y, SMALL_COVER_W, SMALL_COVER_H);
        }
        draw_info(path, &picked);
    } else if (app.page == FOLDERS && card.ready) {
        static char where[120];
        latin1(where, sizeof where, folder_path(), str_len(folder_path()));
        ui_info(where[0] ? where : "The card's top level", 0);
    }
}
