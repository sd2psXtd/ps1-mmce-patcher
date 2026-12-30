/* The list of the games to prepare, and working it off (prepare.h). Needs start.c for the patcher, link.c, the
 * library and app.h. */
#include "prepare.h"
#include "app.h"
#include "entries.h"
#include "games_card.h"
#include "link.h"
#include "mmce/mmce.h"
#include "mmce/mmce_disc.h"
#include "pads.h"
#include "pv2_request.h"
#include "start.h"
#include "state.h"
#include "str.h"
#include "video.h"

#define LIST_FILE HOME "/PREPARE.DAT"
enum { FAILED_MAX = 48, WHY_MAX = 48 };
typedef struct { uint32_t key; char why[WHY_MAX]; } failed_t;
typedef struct {
    char magic[4];
    uint32_t sum;                       /* of what follows */
    uint32_t count, next;               /* the one before `next` is with the patcher */
    uint32_t ready, failed_count;
    failed_t failed[FAILED_MAX];
    uint32_t games[GAMES_MAX];          /* their keys; the file has `count` of them */
} list_t;
enum { HEAD = __builtin_offsetof(list_t, games), SUMMED = __builtin_offsetof(list_t, count) };
static list_t list;
static struct pv2_answer answer;

void prepare_answer(void) {
    struct pv2_answer *const there = (struct pv2_answer *)PV2_REQUEST_ADDRESS;
    answer = *there;
    answer.why[sizeof answer.why - 1] = 0;
    there->magic = 0;
}

/* ---- the list ---- */
static unsigned list_size(void) { return HEAD + list.count * sizeof *list.games; }
static uint32_t list_sum(void) { return checksum(&list.count, list_size() - SUMMED); }

static void list_new(void) {
    clear(&list, HEAD);
    copy(list.magic, "MLP1", sizeof list.magic);
}

static int list_save(void) {
    list.sum = list_sum();
    (void)mcfs_mkdir(&card, HOME);
    return file_write(&card, LIST_FILE, &list, list_size());
}

static int list_load(void) {
    uint32_t bytes = 0;
    list_new();
    if (file_read(&card, LIST_FILE, &list, sizeof list, &bytes)) return 0;
    if (bytes < HEAD || list.count > GAMES_MAX || bytes != list_size() || list.sum != list_sum()) return 0;
    return list.magic[2] == 'P' && list.next && list.next <= list.count && list.failed_count <= list.count;
}

static const game_t *find(uint32_t key) {
    const library_t *const games = library();
    for (unsigned i = 0; i < games->count; ++i) {
        if (games->games[i].key == key) return &games->games[i];
    }
    return 0;
}

static void failed(uint32_t key, const char *why) {
    if (list.failed_count < FAILED_MAX) {
        failed_t *const f = &list.failed[list.failed_count];
        f->key = key;
        str_put(f->why, 0, sizeof f->why, why);
    }
    ++list.failed_count;
}

/* ---- the picture ---- */
static void title_of(const game_t *game, char *to, unsigned room) {
    game_title(to, room, game_path(game), game);
}

static void draw(const char *title) {
    enum { W = 340, INSIDE = W - 28 };
    char count[40];
    int x, y;
    unsigned n = str_number(count, 0, sizeof count, list.next + 1);
    n = str_put(count, n, sizeof count, " of ");
    str_number(count, n, sizeof count, list.count);
    video_begin();
    draw_page();
    window(W, 62, &x, &y, "Preparing games");
    text_n(BODY, x + 14, y + 7, title, (unsigned)text_fit(BODY, title, INSIDE), theme->text);
    progress(x + 14, y + 25, INSIDE, list.next, list.count);
    text(SMALL, x + 14, y + 40, count, theme->dim);
    text(SMALL, x + 14, y + 51, "Hold a button to stop", theme->dim);
    video_end();
}

/* Shows the game for so many pictures. 1: a button is held, no more. */
static int stopped(const char *title, unsigned pictures) {
    do {
        draw(title);
        (void)pressed();
        if (pads_held()) return 1;
    } while (--pictures);
    return 0;
}

static void show_failed(const char *title) {
    static char lines[FAILED_MAX][PATH_MAX + WHY_MAX];
    static const char *items[FAILED_MAX];
    const unsigned count = list.failed_count < FAILED_MAX ? list.failed_count : FAILED_MAX;
    for (unsigned i = 0; i < count; ++i) {
        const game_t *const game = find(list.failed[i].key);
        items[i] = lines[i];
        lines[i][0] = 0;
        if (game) title_of(game, lines[i], sizeof lines[i]);
        const unsigned n = str_put(lines[i], str_len(lines[i]), sizeof lines[i], ": ");
        str_put(lines[i], n, sizeof lines[i], list.failed[i].why);
    }
    (void)menu(title, items, count, 0);
}

static void finish(void) {
    static char line[64];
    const int stopped_early = list.next < list.count;
    (void)mcfs_unlink(&card, LIST_FILE);
    app.search_due = 1;
    unsigned n = str_put(line, 0, sizeof line, stopped_early ? "Stopped. " : "");
    n = str_number(line, n, sizeof line, list.ready);
    n = str_put(line, n, sizeof line, list.ready == 1 ? " game is ready" : " games are ready");
    if (list.failed_count) {
        n = str_put(line, n, sizeof line, ", ");
        n = str_number(line, n, sizeof line, list.failed_count);
        str_put(line, n, sizeof line, " cannot be prepared");
        show_failed(line);
    }
    say(line);
}

/* ---- the patcher's index in an image (docs/FILES.md, PV2I) ---- */
enum { INDEX_MAGIC = 0x49415650, SEVERAL_DISCS = 16 };
typedef struct { uint32_t magic, build, console; } index_t;
typedef struct { uint8_t disc; mcfs_file_t file; } open_index_t;

/* 1: it is there and open. */
static int index_open(const game_t *game, unsigned access, open_index_t *index) {
    uint8_t result = 0xff;
    int error = mmce_fs_open_disc(bus, card.slot, game_path(game), &index->disc, &result);
    if (!error && result) return 0;
    if (!error) {
        error = mmce_fs_open_disc_blob(bus, card.slot, index->disc, "PV2I", access, &index->file.handle, &result);
        if (!error && !result) return 1;
        (void)mmce_fs_close_disc(bus, card.slot, index->disc, &result);
    }
    if (error < 0) (void)mmce_fs_abort(bus, card.slot);
    return 0;
}

static void index_close(open_index_t *index) {
    uint8_t result;
    if (mcfs_close(&card, &index->file) < 0) (void)mmce_fs_abort(bus, card.slot);
    (void)mmce_fs_close_disc(bus, card.slot, index->disc, &result);
}

/* Has this build of the patcher been there before? */
static int is_ready(const game_t *game) {
    open_index_t open;
    index_t index = {0, 0, 0};
    uint32_t got = 0;
    if (!index_open(game, MMCE_FS_BLOB_READ, &open)) return 0;
    (void)mcfs_read(&card, &open.file, &index, sizeof index, &got);
    index_close(&open);
    if (got != sizeof index || index.magic != INDEX_MAGIC || index.build != PATCHER_BUILD) return 0;
    return !(game->kind & GAME_DISCS) || index.console & SEVERAL_DISCS;
}

/* The patcher writes the index before it finds out that it cannot do the game: that one must not count. */
static void index_spoil(const game_t *game) {
    static const index_t none = {0, 0, 0};
    open_index_t open;
    uint32_t written;
    if (!index_open(game, MMCE_FS_BLOB_UPDATE, &open)) return;
    (void)mcfs_write(&card, &open.file, &none, sizeof none, &written);
    index_close(&open);
}

/* ---- working it off ---- */
static void work_off(void) {
    enum { LOOK = 45 };                 /* pictures, after the patcher was there */
    unsigned pictures = LOOK;
    while (list.next < list.count) {
        static char title[PATH_MAX];
        const uint32_t key = list.games[list.next];
        const game_t *const game = find(key);
        title[0] = 0;
        if (game) title_of(game, title, sizeof title);
        if (stopped(title, pictures)) break;
        pictures = 1;
        ++list.next;
        if (!game) {
            failed(key, "not on the card any more");
        } else if (is_ready(game)) {
            ++list.ready;
        } else {
            int error = list_save();
            if (!error) error = start_preparing(game_path(game), game);
            failed(key, error_text(error));             /* the patcher did not start */
            if (error < 0) break;
        }
    }
    finish();
}

void prepare_resume(void) {
    if (!card.ready || !list_load()) return;
    const uint32_t key = list.games[list.next - 1];
    if (answer.magic != PV2_ANSWER_MAGIC) {
        failed(key, "the console was switched off, or stopped");
        if (!confirm("Go on preparing games?", "Go on")) {
            finish();
            return;
        }
    } else if (answer.why[0]) {
        const game_t *const game = find(key);
        failed(key, answer.why);
        if (game) index_spoil(game);
    } else {
        ++list.ready;
    }
    work_off();
}

/* ---- beginning ---- */
/* The patcher comes back by starting BOOT.EXE: that has to be this program. */
static int comes_back(void) {
    enum { MARK_AT = 0x4c, VERSION_AT = 0x60, BYTES = 0x80 };           /* tools/mkexe.py */
    static const char mark[] = "MMCE LAUNCHER";
    char head[BYTES];
    uint32_t got = 0;
    mcfs_file_t file;
    if (mcfs_open(&card, PV2_REQUEST_HOST, MMCE_FS_OPEN_READ, &file)) return 0;
    (void)mcfs_read(&card, &file, head, sizeof head, &got);
    (void)mcfs_close(&card, &file);
    if (got != sizeof head) return 0;
    head[BYTES - 1] = head[VERSION_AT - 1] = 0;
    return str_same(head + MARK_AT, mark) && str_same(head + VERSION_AT, LAUNCHER_VERSION);
}

static void begin(void) {
    do {                                /* the button that began this does not stop it */
        draw("");
        (void)pressed();
    } while (pads_held());
    card_release();
    if (comes_back()) {
        work_off();
    } else {
        say("Install this launcher as BOOT.EXE for that");
    }
}

void prepare_one(const game_t *game) {
    if (!find(game->key)) {
        say("The search has not found this game yet");
        return;
    }
    list_new();
    list.count = 1;
    list.games[0] = game->key;
    begin();
}

static unsigned take(int favourites) {
    const library_t *const games = library();
    list_new();
    for (unsigned i = 0; i < games->count; ++i) {
        const game_t *const game = &games->games[i];
        if (game->kind == GAME_PROGRAM || (favourites && !is_favourite(game->key))) continue;
        list.games[list.count++] = game->key;
    }
    return list.count;
}

void prepare_choose(void) {
    char lines[2][32];
    const char *const items[] = {lines[0], lines[1]};
    for (int favourites = 0; favourites < 2; ++favourites) {
        const unsigned n = str_put(lines[favourites], 0, sizeof *lines, favourites ? "Favourites: " : "All games: ");
        str_number(lines[favourites], n, sizeof *lines, take(favourites));
    }
    const int choice = menu("Prepare games", items, 2, 0);
    if (choice >= 0 && take(choice)) begin();
}
