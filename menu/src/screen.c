/* What is on the screen: the page with its footer, messages, the menus over it and the countdown. The
 * other modules call say_now and menu, which draw a whole page, and so the drawing of every page is
 * reached from here. */
#include "app.h"
#include "boot.h"
#include "cards.h"
#include "entries.h"
#include "game_list.h"
#include "library.h"
#include "pads.h"
#include "queue.h"
#include "settings.h"
#include "state.h"
#include "str.h"
#include "video.h"

enum { SAID_FOR = 180, MENU_W_MIN = 220, MENU_W_MAX = 440 };
const char *const page_names[PAGES] = {"Games", "Favourites", "Recent", "Folders", "Cards", "Settings"};
static const char *message;
static uint32_t message_until;

void say(const char *words) {
    message = words;
    message_until = video_frame + SAID_FOR;
}

void say_nothing(void) { message = 0; }

void say_now(const char *words) {
    say(words);
    for (unsigned i = 0; i < 2; ++i) {                  /* both buffers */
        video_begin();
        draw_page();
        video_end();
    }
}

const char *error_text(int error) {
    static char line[40];
    switch (error) {
    case MMCE_FS_RESULT_NOT_FOUND:
        return "Not found on the card";
    case MMCE_FS_RESULT_UNSUPPORTED:
    case MMCE_FS_UNSUPPORTED:
        return "The card's firmware is too old for this";
    case MMCE_FS_RESULT_INVALID:
        return "The file is damaged";
    case MCFS_NOT_READY:
        return "No MMCE card";
    case BOOT_REFUSED:
        return "The BIOS of this console is not known";
    }
    const char *const words = error < 0 ? "No answer from the card (" : "The card reports an error (";
    unsigned n = str_put(line, 0, sizeof line, words);
    n = str_number(line, n, sizeof line, (unsigned)(error < 0 ? -error : error));
    str_put(line, n, sizeof line, ")");
    return line;
}

void screen_apply_look(void) {
    theme_set(state.theme);
    video_large = state.large_text != 0;
}

#define BUTTONS(hints) ui_buttons(hints, sizeof hints / sizeof *hints)
static void draw_buttons(void) {
    static const char *const settings[][2] = {{S_LEFT S_RIGHT, "Change"}, {"L1 R1", "Page"}};
    static const char *const actions[][2] = {{S_CROSS, "Start"}, {"L1 R1", "Page"}};
    static const char *const cards[][2] = {
        {S_CROSS, "Actions"}, {S_TRIANGLE, "Whole card"}, {S_SQUARE, "Read again"}, {"L1 R1", "Page"}};
    static const char *const queued[][2] = {
        {S_CROSS, "Open"}, {S_SQUARE, "Queue"}, {"START", "Start the queue"}, {"SELECT", "Empty it"}};
    static const char *const folders[][2] = {
        {S_CROSS, "Open"}, {S_CIRCLE, "Back"}, {S_SQUARE, "Queue disc"}, {S_TRIANGLE, "Menu"},
        {"L1 R1", "Page"}};
    static const char *const games[][2] = {
        {S_CROSS, "Start"}, {S_SQUARE, "Favourite"}, {S_TRIANGLE, "Menu"}, {"START", "Last game"},
        {"L1 R1", "Page"}};
    switch (app.page) {
    case SETTINGS:
        if (settings_action()) {
            BUTTONS(actions);
        } else {
            BUTTONS(settings);
        }
        break;
    case CARDS:
        BUTTONS(cards);
        break;
    case FOLDERS:
        if (queue_count()) {
            BUTTONS(queued);
        } else {
            BUTTONS(folders);
        }
        break;
    default:
        BUTTONS(games);
    }
}

static void draw_countdown(void) {
    const unsigned hz = video_pal ? 50 : 60;
    int x, y;
    window(320, 52, &x, &y, "Starting the last game");
    game_t game;
    char title[100];
    const char *path = state.recent[0].path;
    game_from_name(path, &game);
    game_title(title, sizeof title, path, &game);
    text_n(BODY, x + 14, y + 7, title, (unsigned)text_fit(BODY, title, 292), theme->text);
    progress(x + 14, y + 23, 292, video_frame - app.countdown_from, (unsigned)app.countdown * hz);
    text(SMALL, x + 14, y + 38, "Any button stops this", theme->dim);
}

void draw_page(void) {
    const char *said = 0;
    if (message && (int32_t)(message_until - video_frame) > 0) said = message;
    ui_page(page_names, PAGES, app.page);
    ui_quiet = said != 0;
    if (app.page == SETTINGS) {
        settings_draw();
    } else if (app.page == CARDS) {
        cards_draw();
    } else {
        game_list_draw();
    }
    if (said) ui_message(said);
    draw_buttons();
    if (app.countdown >= 0) draw_countdown();
}

static int menu_width(const char *title, const char *const *items, unsigned count) {
    int w = text_width(BODY, title) + 40;
    for (unsigned i = 0; i < count; ++i) {
        if (text_width(BODY, items[i]) + 60 > w) w = text_width(BODY, items[i]) + 60;
    }
    if (w > MENU_W_MAX) w = MENU_W_MAX;
    if (w < MENU_W_MIN) w = MENU_W_MIN;
    return w;
}

int menu(const char *title, const char *const *items, unsigned count, unsigned start_at) {
    const int row_h = row_height(BODY) + 2;
    const unsigned most = (unsigned)(SCREEN_H - 90) / (unsigned)row_h;
    const unsigned lines = count < most ? count : most;
    cursor_t cursor = {0, 0};
    cursor_set(&cursor, start_at, count, lines);
    const int w = menu_width(title, items, count);
    for (;;) {
        const uint16_t press = pressed();
        if (press & CROSS) return (int)cursor.row;
        if (press & (CIRCLE | TRIANGLE)) return -1;
        if (press & UP) cursor_move(&cursor, -1, count, lines, 1);
        if (press & DOWN) cursor_move(&cursor, 1, count, lines, 1);
        video_begin();
        draw_page();
        int x, y;
        window(w, (int)lines * row_h + 8, &x, &y, title);
        const list_box_t b = {x + 6, y + 3, w - (count > lines ? 12 : 4), lines, row_h, BODY, 0, 0};
        list_focus(&b, &cursor, count);
        for (unsigned i = cursor.first; i < cursor.first + lines; ++i) {
            list_text(&b, &cursor, i, items[i], 0, 0, theme->text);
        }
        list_scrollbar(&b, &cursor, count);
        video_end();
    }
}

int confirm(const char *title, const char *yes) {
    const char *const items[] = {"No", yes};
    return menu(title, items, 2, 0) == 1;
}
