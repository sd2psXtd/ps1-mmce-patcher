/* The settings page: the table of the settings, their names and values, changing one, drawing. Needs the
 * state, what each setting acts on (background, video, search, games card) and app.h. */
#include "settings.h"
#include "app.h"
#include "background.h"
#include "details.h"
#include "games_card.h"
#include "library.h"
#include "link_test.h"
#include "pads.h"
#include "prepare.h"
#include "state.h"
#include "str.h"
#include "video.h"

enum {
    SET_THEME, SET_BACKGROUND, SET_LIGHT, SET_TEXT, SET_COVERS, SET_PAGE, SET_AUTO, SET_DEBUG, SET_VIDEO,
    SET_SLOT, SET_LINK, SET_LINK_TEST, SET_PREPARE, SET_SEARCH, HEADING
};
enum { AUTO_CHOICES = 4, VIDEO_CHOICES = 3, SIO_CLOCK_KHZ = 33869 };
static const struct { const char *name; int what; } settings[] = {
    {"Look", HEADING},
    {"Colours", SET_THEME},
    {"Background", SET_BACKGROUND},
    {"Background brightness", SET_LIGHT},
    {"Text size", SET_TEXT},
    {"Covers", SET_COVERS},
    {"Start", HEADING},
    {"First page", SET_PAGE},
    {"Start the last game", SET_AUTO},
    {"Debug", SET_DEBUG},
    {"Video", SET_VIDEO},
    {"Card", HEADING},
    {"Games card", SET_SLOT},
    {"Link speed", SET_LINK},
    {"Link test", SET_LINK_TEST},
    {"Prepare games", SET_PREPARE},
    {"Search for games again", SET_SEARCH},
};
enum { SETTINGS_COUNT = sizeof settings / sizeof *settings };

unsigned settings_count(void) { return SETTINGS_COUNT; }

/* The slot and the clock: the clock tells what the wiring takes (link.h). */
static const char *card_value(void) {
    static char line[32];
    if (!card.ready) return "None";
    const unsigned n = str_put(line, 0, sizeof line, card.slot ? "Slot 2 at " : "Slot 1 at ");
    str_put(line, str_number(line, n, sizeof line, SIO_CLOCK_KHZ / card.reload), sizeof line, " kHz");
    return line;
}

static const char *setting_value(int what) {
    static const char *const auto_names[AUTO_CHOICES] = {
        "Off", "After 3 seconds", "After 5 seconds", "After 10 seconds"};
    static const char *const video_names[VIDEO_CHOICES] = {"As the console", "NTSC (60 Hz)", "PAL (50 Hz)"};
    static const char *const cover_names[COVERS_COUNT] = {"Off", "Small", "Large"};
    switch (what) {
    case SET_THEME:
        return theme->name;
    case SET_BACKGROUND:
        return background_name();
    case SET_LIGHT:
        return background_light();
    case SET_TEXT:
        return state.large_text ? "Large" : "Normal";
    case SET_COVERS:
        return cover_names[state.covers % COVERS_COUNT];
    case SET_PAGE:
        return page_names[state.first_page % CARDS];
    case SET_AUTO:
        return auto_names[state.autostart % AUTO_CHOICES];
    case SET_DEBUG:
        return state.debug ? "On" : "Off";
    case SET_VIDEO:
        return video_names[state.video % VIDEO_CHOICES];
    case SET_SEARCH:
        return app.searching ? "Searching" : "";
    case SET_SLOT:
        return card_value();
    case SET_LINK:
        return state.careful ? "Careful" : "Automatic";
    }
    return "";
}

/* One choice further (by 1) or back (by -1), around the end. */
static void step(uint8_t *value, unsigned count, int by) {
    *value = (uint8_t)((*value % count + count + (unsigned)by) % count);
}

/* Something that is done, not a value: Cross starts it. */
static int is_action(int what) { return what == SET_SEARCH || what == SET_LINK_TEST || what == SET_PREPARE; }

int settings_action(void) { return is_action(settings[app.cursor[SETTINGS].row].what); }

static void act(int what) {
    if (!card.ready) return;
    switch (what) {
    case SET_LINK_TEST:
        link_test();
        break;
    case SET_PREPARE:
        prepare_choose();
        break;
    case SET_SEARCH:
        search_stop(&card);
        app.search_due = 1;
        app.searching = 0;
        say("Searching the card");
        break;
    }
}

static void change(int what, int by) {
    state_changed = 1;
    switch (what) {
    case SET_THEME:
        step(&state.theme, theme_count, by);
        screen_apply_look();
        break;
    case SET_BACKGROUND:
        background_stop(&card);
        background_change(by);
        break;
    case SET_LIGHT:
        step(&state.light, LIGHTS, by);
        break;
    case SET_TEXT:
        step(&state.large_text, 2u, by);
        screen_apply_look();
        cursor_set(&app.cursor[SETTINGS], app.cursor[SETTINGS].row, SETTINGS_COUNT, list_rows());
        break;
    case SET_COVERS:
        step(&state.covers, COVERS_COUNT, by);
        details_stop(&card);
        break;
    case SET_PAGE:
        step(&state.first_page, CARDS, by);
        break;
    case SET_AUTO:
        step(&state.autostart, AUTO_CHOICES, by);
        break;
    case SET_DEBUG:
        step(&state.debug, 2u, by);
        break;
    case SET_VIDEO:
        step(&state.video, VIDEO_CHOICES, by);
        video_set_mode(state.video);
        break;
    case SET_LINK:
        state.careful = !state.careful;
        break;
    case SET_SLOT:
        card_switch();
        break;
    }
}

void settings_input(uint16_t press) {
    cursor_t *cursor = &app.cursor[SETTINGS];
    const unsigned rows = list_rows();
    if (settings[cursor->row].what == HEADING) {              /* the cursor does not stay on one */
        if (press & UP && !cursor->row) {                     /* the first row: around, or back below it */
            cursor_set(cursor, pads_fresh() ? SETTINGS_COUNT - 1 : 1, SETTINGS_COUNT, rows);
        } else {
            cursor_move(cursor, press & UP ? -1 : 1, SETTINGS_COUNT, rows, 1);
        }
    }
    const int what = settings[cursor->row].what;
    if (is_action(what)) {
        if (press & CROSS) act(what);
        return;
    }
    if (press & (CROSS | RIGHT)) change(what, 1);
    if (press & LEFT) change(what, -1);
}

/* The line below the list, for the chosen setting. */
static const char *hint(int what) {
    switch (what) {
    case SET_DEBUG:
        return "On: the patcher's messages instead of the bar";
    case SET_LINK:
        return "Careful: for receivers that lose the controller";
    case SET_LINK_TEST:
        return "How fast it is, and what the controllers make of it";
    case SET_PREPARE:
        return "The long first start of games, done beforehand";
    }
    if (what != SET_BACKGROUND) return "MMCE Launcher " LAUNCHER_VERSION;
    if (background_bad) return "This picture cannot be read";
    return "Own pictures: MMCE-LAUNCHER/BACKGROUNDS";
}

static void draw_row(const list_box_t *b, const cursor_t *cursor, unsigned i) {
    const int y = b->y + (int)(i - cursor->first) * b->row_h + 1;
    char value[80];
    if (settings[i].what == HEADING) {
        const int x = text(BODY, b->x + 4, y, settings[i].name, theme->accent) + 8;
        fill(x, y + text_line(BODY) / 2, b->x + b->w - 14 - x, 1, mix(theme->back, theme->line, 110));
        return;
    }
    const char *const v = setting_value(settings[i].what);
    if (i == cursor->row && !is_action(settings[i].what)) {  /* arrows: it can be changed */
        unsigned n = str_put(value, 0, sizeof value, S_LEFT " ");
        n = str_put(value, n, sizeof value, v);
        str_put(value, n, sizeof value, " " S_RIGHT);
    } else {
        str_put(value, 0, sizeof value, v);
    }
    list_text(b, cursor, i, settings[i].name, 0, value[0] ? value : 0, theme->text);
}

void settings_draw(void) {
    const cursor_t *const cursor = &app.cursor[SETTINGS];
    const list_box_t b = {LIST_X, LIST_Y, LIST_W, list_rows(), row_height(BODY), BODY, 0, 0};
    list_focus(&b, cursor, SETTINGS_COUNT);
    for (unsigned i = cursor->first; i < SETTINGS_COUNT && i < cursor->first + b.rows; ++i) {
        draw_row(&b, cursor, i);
    }
    list_scrollbar(&b, cursor, SETTINGS_COUNT);
    ui_info(hint(settings[cursor->row].what), 0);
}
