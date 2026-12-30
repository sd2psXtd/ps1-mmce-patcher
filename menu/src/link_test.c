/* The link test: reads from a disc image as a game does, at every speed that works on this console, and asks the
 * controllers in between, as a game does too. Some wireless receivers lose their way on a fast bus: then the
 * speed called Careful is the better one. Needs the patcher's code for bursts (launcher/burst_probe.c). */
#include "link_test.h"
#include "app.h"
#include "burst_probe.h"
#include "games_card.h"
#include "library.h"
#include "mmce/mmce.h"
#include "mmce/mmce_disc.h"
#include "pads.h"
#include "state.h"
#include "str.h"
#include "util/time.h"
#include "video.h"

enum {
    STANDARD = 0x88,
    SECTOR = 2048,
    DESCRIPTOR = 16,                    /* the sector that every disc has: the reading begins there */
    PART = 16,                          /* sectors in one request, as many as a game takes at once */
    PARTS = 64,                         /* 2 MiB for each speed */
    REACH = 1024,                       /* sectors from the start of the disc: those are data */
    PORTS = 2,
    CAREFUL_RELOAD = 8                  /* where a careful start begins (launcher/main.c, FIRST_RATE) */
};
typedef struct {
    unsigned reload, kib;               /* a second; 0: it could not be read at this speed */
    unsigned lost[PORTS];               /* questions that a controller did not answer */
} row_t;
static struct {
    row_t rows[BURST_LADDER];
    unsigned count, asked;
    int there[PORTS];                   /* a controller answers in this port */
    uint8_t disc;
    uint32_t sectors;                   /* of the disc that are read */
} test;

/* "8.4 MHz" */
static unsigned put_speed(char *to, unsigned n, unsigned room, unsigned reload) {
    enum { CLOCK = 338688 };            /* 0.1 kHz */
    const unsigned tenths = (CLOCK / reload + 500u) / 1000u;
    n = str_number(to, n, room, tenths / 10u);
    n = str_put(to, n, room, ".");
    n = str_number(to, n, room, tenths % 10u);
    return str_put(to, n, room, " MHz");
}

static void put_answers(char *to, unsigned room, const row_t *row, unsigned port) {
    if (!test.there[port]) {
        str_put(to, 0, room, "-");
    } else if (!row->lost[port]) {
        str_put(to, 0, room, "all answers");
    } else {
        const unsigned n = str_put(to, str_number(to, 0, room, row->lost[port]), room, " lost of ");
        str_number(to, n, room, test.asked);
    }
}

/* What it means; empty as long as it runs. */
static const char *verdict(int done) {
    int fast = 0, careful = 0;
    if (!done) return "";
    if (!test.count) return "This card cannot be read without an acknowledge for each byte: about 130 KiB/s.";
    for (unsigned i = 0; i < test.count; ++i) {
        const int lost = test.rows[i].lost[0] || test.rows[i].lost[1];
        if (test.rows[i].reload < CAREFUL_RELOAD) fast |= lost;
        if (test.rows[i].reload >= CAREFUL_RELOAD) careful |= lost;
    }
    if (!test.there[0] && !test.there[1]) return "Games start at the first of these speeds.";
    if (!fast && !careful) return "The controller keeps up. Games start at the first of these speeds.";
    if (!careful) return "The controller loses its way at the fast speeds. Set Link speed to Careful.";
    return "The controller loses its way. Try Careful, another port, or another receiver.";
}

static void draw(int done) {
    enum { W = 440, H = 146, ROW = 11, READS = 100, PORT = 200, PORT_W = 116 };
    int x, y;
    char part[32];
    video_begin();
    draw_page();
    window(W, H, &x, &y, "Link test");
    x += 14;
    y += 5;
    text(SMALL, x, y, "Speed", theme->accent);
    text(SMALL, x + READS, y, "Reading", theme->accent);
    text(SMALL, x + PORT, y, "Controller 1", theme->accent);
    text(SMALL, x + PORT + PORT_W, y, "Controller 2", theme->accent);
    for (unsigned i = 0; i < test.count; ++i) {
        const row_t *const row = &test.rows[i];
        y += ROW;
        put_speed(part, 0, sizeof part, row->reload);
        text(SMALL, x, y, part, theme->text);
        str_put(part, str_number(part, 0, sizeof part, row->kib), sizeof part, " KiB/s");
        text(SMALL, x + READS, y, row->kib ? part : "errors", theme->text);
        for (unsigned port = 0; port < PORTS; ++port) {
            put_answers(part, sizeof part, row, port);
            text(SMALL, x + PORT + PORT_W * (int)port, y, part, theme->text);
        }
    }
    y += ROW + 6;
    (void)wrapped(x, y, W - 28, 3, done ? verdict(done) : "Testing ...", theme->text);
    if (done) text(SMALL, x, y + 34, "Any button closes this", theme->dim);
    video_end();
}

static void draw_both(int done) {
    draw(done);
    draw(done);
}

/* ---- measuring ---- */
/* Asks both controllers; what is not answered counts in `row`. */
static void ask(row_t *row) {
    for (unsigned port = 0; port < PORTS; ++port) {
        if (test.there[port] && !pad_answers(port)) ++row->lost[port];
    }
}

static void measure(row_t *row, uint16_t way) {
    static uint32_t data[PART * SECTOR / 4];
    const uint16_t ladder[BURST_LADDER] = {way};        /* only this speed */
    uint32_t ticks = 0, lba = 0;
    row->reload = way & 0xfffu;
    test.asked = 0;
    for (unsigned i = 0; i < PARTS; ++i) {
        const uint32_t before = util_ticks32();
        const uint32_t got = burst_read(bus, card.slot, test.disc, ladder, DESCRIPTOR + lba, PART, STANDARD, (uint8_t *)data);
        ticks += util_ticks32() - before;
        if (got != PART) return;
        ask(row);
        ++test.asked;
        lba = (lba + PART) % test.sectors;
    }
    row->kib = (unsigned)((uint64_t)PARTS * PART * SECTOR / 1024u * UTIL_TIMER_HZ / ticks);
}

/* The first disc there is; the one started last, if it is still there. */
static const char *an_image(void) {
    const library_t *const games = library();
    game_t game;
    if (state.recent_count && game_from_name(state.recent[0].path, &game) && game.kind != GAME_PROGRAM) {
        return state.recent[0].path;
    }
    for (unsigned i = 0; i < games->count; ++i) {
        if (games->games[i].kind != GAME_PROGRAM) return game_path(&games->games[i]);
    }
    return 0;
}

/* The speeds that work, fastest first. 0 or an error. */
static int find_speeds(const char *path, uint16_t ladder[BURST_LADDER]) {
    static uint32_t right[SECTOR / 4], sample[1 + SECTOR / 4];
    uint8_t result = 0;
    uint32_t got = 0;
    mmce_fs_toc_t toc;
    int error = mmce_fs_open_disc(bus, card.slot, path, &test.disc, &result);
    if (error || result) return error ? error : result;
    error = mmce_fs_get_toc(bus, card.slot, test.disc, 0, &toc, &result);
    if (!error && !result) {
        error = mmce_fs_read_sectors(bus, card.slot, test.disc, DESCRIPTOR, 1, MMCE_FS_SECTOR_DATA, (uint8_t *)right, &got, &result);
    }
    if (error || result) return error ? error : result;
    const uint32_t behind = DESCRIPTOR + 2u * PART;
    test.sectors = toc.lba > REACH + behind ? REACH : PART;
    (void)probe_burst(0, bus, card.slot, test.disc, DESCRIPTOR, STANDARD, (const uint8_t *)right, (uint8_t *)&sample[1], ladder);
    return 0;
}

static void wait_for_button(void) {
    do draw(1); while (pressed() || pads_held());
    do draw(1); while (!pressed());
}

void link_test(void) {
    uint16_t ladder[BURST_LADDER] = {0};
    uint8_t result;
    const char *const path = an_image();
    if (!path) {
        say("This needs a game on the card");
        return;
    }
    card_release();
    app.search_due = 1;
    clear(&test, sizeof test);
    draw_both(0);
    for (unsigned port = 0; port < PORTS; ++port) {
        for (unsigned tries = 0; tries < 8 && !test.there[port]; ++tries) test.there[port] = pad_answers(port);
    }
    const int error = find_speeds(path, ladder);
    for (unsigned i = 0; !error && i < BURST_LADDER && ladder[i]; ++i) {
        measure(&test.rows[i], ladder[i]);
        ++test.count;
        draw_both(0);
    }
    (void)mmce_fs_abort(bus, card.slot);
    (void)mmce_fs_close_disc(bus, card.slot, test.disc, &result);
    if (error) {
        say(error_text(error));
    } else {
        wait_for_button();
    }
}
