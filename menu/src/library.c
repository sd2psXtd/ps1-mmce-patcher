/* The games of a card: what a file name tells, the list and its file, the search, playlists. Needs the
 * card's file system, link.c (writing) and str.c. */
#include "library.h"
#include "link.h"
#include "str.h"

enum { DISCS_MAX = 16, REGION_TEXT = 8, MMCD_SUFFIX = 5 };      /* MMCD_SUFFIX: the length of ".mmcd" */
static library_t lists[2];
static unsigned now;                    /* lists[now] is shown, the other one is made by the search */
unsigned search_found;
int library_full;

const library_t *library(void) { return &lists[now]; }
const char *game_path(const game_t *game) { return library()->names + game->path; }
void library_clear(void) { lists[now].count = lists[now].used = 0; }

/* The disc number that begins at `name` with one of the words; *after: behind its closing bracket. 0:
 * none. */
static unsigned disc_at(const char *name, const char *word, unsigned *after) {
    unsigned n = 0, value = 0;
    while (word[n] && lower((uint8_t)name[n]) == (uint8_t)word[n]) ++n;
    if (word[n]) return 0;
    for (; name[n] >= '0' && name[n] <= '9'; ++n) value = value * 10u + (unsigned)(name[n] - '0');
    while (name[n] && name[n] != ')') ++n;              /* "(Disc 1 of 2)" */
    if (!name[n] || !value || value > DISCS_MAX) return 0;
    *after = n + 1;
    return value;
}

unsigned disc_number(const char *name, unsigned *begin, unsigned *end) {
    static const char *const word[] = {"(disc ", "(disk ", "(cd "};
    for (unsigned i = 0; name[i]; ++i) {
        for (unsigned k = 0; k < 3; ++k) {
            unsigned after;
            const unsigned value = disc_at(name + i, word[k], &after);
            if (!value) continue;
            if (begin) *begin = i && name[i - 1] == ' ' ? i - 1 : i;
            if (end) *end = i + after;
            return value;
        }
    }
    return 0;
}

/* The region that a remark in brackets begins with; 0: it names none. */
static uint8_t region_of(const char *remark) {
    static const struct { char text[REGION_TEXT]; char region; } names[] = {
        {"usa", 'U'}, {"europe", 'E'}, {"japan", 'J'}, {"france", 'E'}, {"germany", 'E'},
        {"spain", 'E'}, {"italy", 'E'}, {"austral", 'E'}, {"uk", 'E'}};
    for (unsigned k = 0; k < sizeof names / sizeof *names; ++k) {
        unsigned n = 0;
        const char *const text = names[k].text;
        while (n < REGION_TEXT && text[n] && lower((uint8_t)remark[n]) == (uint8_t)text[n]) ++n;
        if (n == REGION_TEXT || !text[n]) return (uint8_t)names[k].region;
    }
    return 0;
}

int game_from_name(const char *path, game_t *game) {
    const unsigned length = str_len(path);
    unsigned leaf = 0;
    for (unsigned i = 0; i < length; ++i) {
        if (path[i] == '/') leaf = i + 1;
    }
    clear(game, sizeof *game);
    if (has_suffix(path + leaf, ".m3u")) {
        game->kind = GAME_PLAYLIST;
    } else if (has_suffix(path + leaf, ".exe")) {
        game->kind = GAME_PROGRAM;
    } else if (!has_suffix(path + leaf, ".mmcd")) {
        return 0;
    }
    if (length >= PATH_MAX || path[leaf] == '.') return 0;
    unsigned end = length;
    while (path[--end] != '.') {}
    game->discs = game->kind == GAME_PROGRAM ? 0 : 1;
    /* The title ends before the first remark in brackets; which region is in one of them. */
    unsigned stop = end;
    for (unsigned i = leaf + 1; i < end; ++i) {
        if ((path[i] != '(' && path[i] != '[') || path[i - 1] != ' ') continue;
        if (stop == end) stop = i - 1;
        if (!game->region) game->region = region_of(path + i + 1);
    }
    game->title = (uint8_t)leaf;
    game->title_length = (uint8_t)(stop - leaf);
    game->key = checksum(path, length);
    return 1;
}

/* ---- files ---- */
typedef struct { char magic[4]; uint32_t games, names, sum; } library_head_t;

static uint32_t library_sum(const library_t *list) {
    return checksum(list->games, list->count * sizeof(game_t)) ^ checksum(list->names, list->used);
}

static int head_fits(const library_head_t *head) {
    const char *const magic = head->magic;
    if (magic[0] != 'M' || magic[1] != 'L' || magic[2] != 'B' || magic[3] != '1') return 0;
    return head->games <= GAMES_MAX && head->names <= NAMES_MAX;
}

static int read_list(mcfs_t *fs, mcfs_file_t *file, library_head_t *head, library_t *list) {
    uint32_t got = 0;
    int error = mcfs_read(fs, file, head, sizeof *head, &got);
    if (!error && !head_fits(head)) error = 1;
    if (!error && head->games) error = mcfs_read(fs, file, list->games, head->games * sizeof(game_t), &got);
    if (!error && head->names) error = mcfs_read(fs, file, list->names, head->names, &got);
    return error;
}

int library_load(mcfs_t *fs) {
    library_t *list = &lists[now];
    library_head_t head;
    mcfs_file_t file;
    list->count = list->used = 0;
    int error = mcfs_open(fs, LIBRARY_FILE, MMCE_FS_OPEN_READ, &file);
    if (error) return error;
    error = read_list(fs, &file, &head, list);
    (void)mcfs_close(fs, &file);
    if (!error) {
        list->count = head.games;
        list->used = head.names;
        if (library_sum(list) != head.sum) error = 1;
        for (unsigned i = 0; i < list->count && !error; ++i) {
            if (list->games[i].path >= list->used) error = 1;
        }
    }
    if (error) list->count = list->used = 0;
    return error;
}

int library_save(mcfs_t *fs) {
    /* one file, one write */
    static uint8_t out[sizeof(library_head_t) + sizeof lists[0].games + NAMES_MAX];
    const library_t *list = &lists[now];
    const library_head_t head = {{'M', 'L', 'B', '1'}, list->count, list->used, library_sum(list)};
    copy(out, &head, sizeof head);
    copy(out + sizeof head, list->games, list->count * sizeof(game_t));
    copy(out + sizeof head + list->count * sizeof(game_t), list->names, list->used);
    (void)mcfs_mkdir(fs, HOME);
    const uint32_t games = list->count * (uint32_t)sizeof(game_t);
    return file_write(fs, LIBRARY_FILE, out, sizeof head + games + list->used);
}

/* ---- the search ---- */
enum { PENDING_MAX = 48 * 1024 };
static char pending[PENDING_MAX];       /* directories to look at, one string after the other */
static unsigned pending_end, pending_at;
static mcfs_dir_t dir;
static int state = SEARCH_OFF, dir_open;
static unsigned first_here;             /* games from this directory on */
static int nothing_yet;                 /* there was no list: what is found shows at once */
static uint16_t sort_space[GAMES_MAX];

void search_begin(void) {
    library_t *list = &lists[now ^ 1u];
    list->count = list->used = 0;
    search_found = 0;
    library_full = 0;
    pending[0] = 0;
    pending_end = 1;
    pending_at = 0;
    dir_open = 0;
    state = SEARCH_RUNS;
    nothing_yet = !lists[now].count;
}

void search_stop(mcfs_t *fs) {
    if (dir_open) (void)mcfs_closedir(fs, &dir);
    dir_open = 0;
    state = SEARCH_OFF;
}

static int left_out(const char *name) {
    static const char *const names[] = {
        HOME, "MemoryCards", "System Volume Information", "$RECYCLE.BIN", "LOST.DIR"};
    if (name[0] == '.') return 1;
    for (unsigned i = 0; i < sizeof names / sizeof *names; ++i) {
        if (str_same(name, names[i])) return 1;
    }
    return 0;
}

/* Is `name` a disc of the game that `other` is a disc or the playlist of? */
static int same_game(const char *name, unsigned cut, unsigned rest, const char *other) {
    unsigned begin = 0, end = 0;
    const char *tail = name + rest;
    if (disc_number(other, &begin, &end)) {
        if (begin != cut) return 0;
        for (unsigned i = 0; i < cut; ++i) {
            if (name[i] != other[i]) return 0;
        }
        return str_same(tail, other + end);
    }
    for (unsigned i = 0; i < cut; ++i) {
        if (lower((uint8_t)name[i]) != lower((uint8_t)other[i])) return 0;
    }
    for (unsigned i = 0; ; ++i) {                       /* up to the suffix */
        if (tail[i] == '.' && has_suffix(tail + i - 1, ".mmcd")) return str_same(other + cut + i, ".m3u");
        if (!tail[i] || lower((uint8_t)tail[i]) != lower((uint8_t)other[cut + i])) return 0;
    }
}

static const char *file_name(const library_t *list, const game_t *game) {
    return list->names + game->path + game->title;
}

/* Looks at the other discs of the game at i: it goes if it is not the first or there is a playlist. */
static void join_disc(library_t *list, unsigned i) {
    game_t *game = &list->games[i];
    const char *name = file_name(list, game);
    unsigned cut, rest;
    const unsigned number = game->kind ? 0 : disc_number(name, &cut, &rest);
    if (!number) return;
    int listed = 0;
    unsigned discs = 1, lowest = i, low = number;
    for (unsigned k = first_here; k < list->count; ++k) {
        const char *other = file_name(list, &list->games[k]);
        if (k == i || !same_game(name, cut, rest, other)) continue;
        if (list->games[k].kind == GAME_PLAYLIST) {
            listed = 1;
        } else if (list->games[k].kind != GAME_PROGRAM) {
            ++discs;
            const unsigned n = disc_number(other, 0, 0);
            if (n < low) {
                low = n;
                lowest = k;
            }
        }
    }
    if (listed || lowest != i) {
        game->spare[0] = 1;                                /* goes, when all are looked at */
    } else if (discs > 1) {
        game->kind = GAME_DISCS;
        game->discs = (uint8_t)discs;
    }
}

/* A directory is through: the discs of a game become one entry, or go if there is a playlist. */
static void join_discs(library_t *list) {
    for (unsigned i = first_here; i < list->count; ++i) join_disc(list, i);
    unsigned to = first_here;
    for (unsigned i = first_here; i < list->count; ++i) {
        if (!list->games[i].spare[0]) list->games[to++] = list->games[i];
    }
    list->count = to;
}

/* By title without regard to case, then by path. */
static int before(const library_t *list, unsigned a, unsigned b) {
    const game_t *x = &list->games[a], *y = &list->games[b];
    const uint8_t *s = (const uint8_t *)file_name(list, x), *t = (const uint8_t *)file_name(list, y);
    for (unsigned i = 0; ; ++i) {
        const unsigned c = i < x->title_length ? lower(s[i]) : 0, d = i < y->title_length ? lower(t[i]) : 0;
        if (c != d) return c < d;
        if (!c) break;
    }
    for (unsigned i = 0; ; ++i) {
        const uint8_t c = (uint8_t)list->names[x->path + i], d = (uint8_t)list->names[y->path + i];
        if (c != d || !c) return c < d;
    }
}

/* Puts the game at order[i] to i, cycle by cycle, without a second table of games. */
static void reorder(library_t *list, const uint16_t *order) {
    static uint8_t done[GAMES_MAX];
    const unsigned n = list->count;
    for (unsigned i = 0; i < n; ++i) done[i] = 0;
    for (unsigned i = 0; i < n; ++i) {
        if (done[i]) continue;
        const game_t keep = list->games[i];
        unsigned to = i;
        for (;;) {
            const unsigned from = order[to];
            done[to] = 1;
            if (from == i) {
                list->games[to] = keep;
                break;
            }
            list->games[to] = list->games[from];
            to = from;
        }
    }
}

/* Merges runs of growing length; the entries themselves move at the end. */
static void sort(library_t *list) {
    static uint16_t order[GAMES_MAX];
    const unsigned n = list->count;
    for (unsigned i = 0; i < n; ++i) order[i] = (uint16_t)i;
    for (unsigned run = 1; run < n; run *= 2) {
        for (unsigned lo = 0; lo < n; lo += 2 * run) {
            const unsigned mid = lo + run < n ? lo + run : n;
            const unsigned end = lo + 2 * run < n ? lo + 2 * run : n;
            unsigned a = lo, b = mid;
            for (unsigned k = lo; k < end; ++k) {
                const int first = a < mid && (b >= end || !before(list, order[b], order[a]));
                sort_space[k] = first ? order[a++] : order[b++];
            }
        }
        for (unsigned i = 0; i < n; ++i) order[i] = sort_space[i];
    }
    reorder(list, order);
}

static int same_list(const library_t *a, const library_t *b) {
    if (a->count != b->count) return 0;
    for (unsigned i = 0; i < a->count; ++i) {
        const game_t *x = &a->games[i], *y = &b->games[i];
        if (x->key != y->key || x->kind != y->kind || x->discs != y->discs) return 0;
    }
    return 1;
}

static void add(library_t *list, const char *path, const game_t *game) {
    const unsigned length = str_len(path) + 1;
    if (list->count == GAMES_MAX || list->used + length > NAMES_MAX) {
        library_full = 1;
        return;
    }
    list->games[list->count] = *game;
    list->games[list->count++].path = list->used;
    copy(list->names + list->used, path, length);
    list->used += length;
}

/* All directories are through: is there a new list? */
static int finish(library_t *list) {
    sort(list);
    state = SEARCH_OFF;
    if (same_list(list, &lists[now]) && !(nothing_yet && list->count)) return SEARCH_SAME;
    now ^= 1u;
    return SEARCH_NEW;
}

/* The next directory of `pending`. */
static int open_next(mcfs_t *fs, const char *here, const library_t *list) {
    const int error = mcfs_opendir(fs, here, &dir);
    if (error) {
        if (error < 0 || !pending_at) {                 /* no card */
            state = SEARCH_OFF;
            return SEARCH_FAILED;
        }
        pending_at += str_len(here) + 1;
        return SEARCH_RUNS;
    }
    dir_open = 1;
    first_here = list->count;
    return SEARCH_RUNS;
}

/* A directory is through; without a list from before, what is found is shown at once. */
static int close_directory(mcfs_t *fs, const char *here, library_t *list) {
    (void)mcfs_closedir(fs, &dir);
    dir_open = 0;
    join_discs(list);
    pending_at += str_len(here) + 1;
    if (nothing_yet && list->count > search_found) {
        library_t *shown = &lists[now];
        search_found = list->count;
        copy(shown->games, list->games, list->count * sizeof(game_t));
        copy(shown->names, list->names, list->used);
        shown->count = list->count;
        shown->used = list->used;
        sort(shown);
        return SEARCH_MORE;
    }
    search_found = list->count;
    return SEARCH_RUNS;
}

/* The entry that was just read: a directory to look at later, a game, or neither. */
static void take_entry(const char *here, library_t *list) {
    if (left_out(dir.name)) return;
    char path[PATH_MAX];
    unsigned n = 0;
    if (*here) {
        n = str_put(path, 0, sizeof path, here);
        n = str_put(path, n, sizeof path, "/");
    }
    n = str_put(path, n, sizeof path, dir.name);
    if (n + 1 >= sizeof path) return;                   /* too long for the patcher */
    game_t game;
    if (dir.type != MMCE_FS_TYPE_DIRECTORY) {
        if (game_from_name(path, &game)) add(list, path, &game);
    } else if (pending_end + n + 1 <= PENDING_MAX) {
        copy(pending + pending_end, path, n + 1);
        pending_end += n + 1;
    } else {
        library_full = 1;
    }
}

int search_step(mcfs_t *fs) {
    library_t *list = &lists[now ^ 1u];
    if (state != SEARCH_RUNS) return state;
    const char *here = pending + pending_at;
    if (!dir_open) {
        if (pending_at == pending_end) return finish(list);
        return open_next(fs, here, list);
    }
    const int error = mcfs_readdir(fs, &dir);
    if (error < 0) {
        search_stop(fs);
        return SEARCH_FAILED;
    }
    if (error) return close_directory(fs, here, list);
    take_entry(here, list);
    return SEARCH_RUNS;
}

/* The names of all discs of the game in its folder, by number. */
static int find_discs(mcfs_t *fs, const char *folder, const char *name, unsigned cut, unsigned rest,
                      char found[DISCS_MAX][PATH_MAX]) {
    mcfs_dir_t d;
    for (unsigned i = 0; i < DISCS_MAX; ++i) found[i][0] = 0;
    int error = mcfs_opendir(fs, folder, &d);
    if (error) return error;
    while (!(error = mcfs_readdir(fs, &d))) {
        const unsigned number = has_suffix(d.name, ".mmcd") ? disc_number(d.name, 0, 0) : 0;
        if (number && same_game(name, cut, rest, d.name)) str_put(found[number - 1], 0, PATH_MAX, d.name);
    }
    (void)mcfs_closedir(fs, &d);
    return error < 0 ? error : 0;
}

int playlist_make(mcfs_t *fs, const game_t *first, char to[PATH_MAX]) {
    static char list[(DISCS_MAX + 1) * PATH_MAX];
    static char found[DISCS_MAX][PATH_MAX];
    const char *path = game_path(first), *name = path + first->title;
    unsigned cut, rest, used = 0;
    char folder[PATH_MAX];
    if (!disc_number(name, &cut, &rest)) return MMCE_FS_ARGUMENT;
    copy(folder, path, first->title);
    folder[first->title ? first->title - 1 : 0] = 0;
    const int error = find_discs(fs, folder, name, cut, rest, found);
    if (error) return error;
    for (unsigned i = 0; i < DISCS_MAX; ++i) {
        if (!found[i][0]) continue;
        used = str_put(list, used, sizeof list, found[i]);
        used = str_put(list, used, sizeof list, "\n");
    }
    copy(to, path, first->title + cut);
    unsigned n = str_put(to, first->title + cut, PATH_MAX, name + rest);
    n -= MMCD_SUFFIX;
    str_put(to, n, PATH_MAX, ".m3u");
    return file_write(fs, to, list, used);
}
