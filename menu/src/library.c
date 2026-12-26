#include "library.h"
#include "link.h"
#include "str.h"
static library_t lists[2];
static unsigned now;                    /* lists[now] is shown, the other one is made by the search */
unsigned search_found;
int library_full;
const library_t *library(void) { return &lists[now]; }
const char *game_path(const game_t *g) { return library()->names + g->path; }
void library_clear(void) { lists[now].count = lists[now].used = 0; }

unsigned disc_number(const char *name, unsigned *at, unsigned *end) {
    static const char *const word[] = {"(disc ", "(disk ", "(cd "};
    for (unsigned i = 0; name[i]; ++i) for (unsigned k = 0; k < 3; ++k) {
        unsigned n = 0, value = 0;
        while (word[k][n] && lower((uint8_t)name[i + n]) == (uint8_t)word[k][n]) ++n;
        if (word[k][n]) continue;
        for (n += i; name[n] >= '0' && name[n] <= '9'; ++n) value = value * 10u + (unsigned)(name[n] - '0');
        while (name[n] && name[n] != ')') ++n;      /* "(Disc 1 of 2)" */
        if (!name[n] || !value || value > 16) continue;
        if (at) *at = i && name[i - 1] == ' ' ? i - 1 : i;
        if (end) *end = n + 1;
        return value;
    }
    return 0;
}
int game_from_name(const char *path, game_t *g) {
    const unsigned length = str_len(path);
    unsigned leaf = 0;
    for (unsigned i = 0; i < length; ++i) if (path[i] == '/') leaf = i + 1;
    clear(g, sizeof *g);
    if (has_suffix(path + leaf, ".m3u")) g->kind = GAME_PLAYLIST;
    else if (has_suffix(path + leaf, ".exe")) g->kind = GAME_PROGRAM;
    else if (!has_suffix(path + leaf, ".mmcd")) return 0;
    if (length >= PATH_MAX || path[leaf] == '.') return 0;
    unsigned end = length;
    while (path[--end] != '.') {}
    g->discs = g->kind == GAME_PROGRAM ? 0 : 1;
    /* The title ends before the first remark in brackets; which region is in one of them. */
    unsigned stop = end;
    for (unsigned i = leaf + 1; i < end; ++i) if ((path[i] == '(' || path[i] == '[') && path[i - 1] == ' ') {
        if (stop == end) stop = i - 1;
        static const struct { char text[8]; char region; } names[] = {{"usa", 'U'}, {"europe", 'E'}, {"japan", 'J'}, {"france", 'E'}, {"germany", 'E'}, {"spain", 'E'}, {"italy", 'E'}, {"austral", 'E'}, {"uk", 'E'}};
        for (unsigned k = 0; k < sizeof names / sizeof *names && !g->region; ++k) {
            unsigned n = 0;
            while (n < 8 && names[k].text[n] && lower((uint8_t)path[i + 1 + n]) == (uint8_t)names[k].text[n]) ++n;
            if (n == 8 || !names[k].text[n]) g->region = (uint8_t)names[k].region;
        }
    }
    g->title = (uint8_t)leaf; g->title_length = (uint8_t)(stop - leaf);
    g->key = checksum(path, length);
    return 1;
}
/* ---- files ---- */
typedef struct { char magic[4]; uint32_t games, names, sum; } library_head_t;
static uint32_t library_sum(const library_t *l) { return checksum(l->games, l->count * sizeof(game_t)) ^ checksum(l->names, l->used); }
int library_load(mcfs_t *fs) {
    library_t *l = &lists[now]; library_head_t head; mcfs_file_t file; uint32_t got = 0;
    l->count = l->used = 0;
    int error = mcfs_open(fs, LIBRARY_FILE, MMCE_FS_OPEN_READ, &file);
    if (error) return error;
    error = mcfs_read(fs, &file, &head, sizeof head, &got);
    if (!error && (head.magic[0] != 'M' || head.magic[1] != 'L' || head.magic[2] != 'B' || head.magic[3] != '1' || head.games > GAMES_MAX || head.names > NAMES_MAX)) error = 1;
    if (!error && head.games) error = mcfs_read(fs, &file, l->games, head.games * sizeof(game_t), &got);
    if (!error && head.names) error = mcfs_read(fs, &file, l->names, head.names, &got);
    (void)mcfs_close(fs, &file);
    if (!error) {
        l->count = head.games; l->used = head.names;
        if (library_sum(l) != head.sum) error = 1;
        for (unsigned i = 0; i < l->count && !error; ++i) if (l->games[i].path >= l->used) error = 1;
    }
    if (error) l->count = l->used = 0;
    return error;
}
int library_save(mcfs_t *fs) {
    static uint8_t out[sizeof(library_head_t) + sizeof lists[0].games + NAMES_MAX];   /* one file, one write */
    const library_t *l = &lists[now];
    const library_head_t head = {{'M', 'L', 'B', '1'}, l->count, l->used, library_sum(l)};
    copy(out, &head, sizeof head);
    copy(out + sizeof head, l->games, l->count * sizeof(game_t));
    copy(out + sizeof head + l->count * sizeof(game_t), l->names, l->used);
    (void)mcfs_mkdir(fs, HOME);
    return file_write(fs, LIBRARY_FILE, out, sizeof head + l->count * (uint32_t)sizeof(game_t) + l->used);
}
/* ---- the search ---- */
enum { PENDING_MAX = 48 * 1024, ADDS_MAX = 512 };
static char pending[PENDING_MAX];       /* directories to look at, one string after the other */
static unsigned pending_end, pending_at;
static mcfs_dir_t dir;
static int state = SEARCH_OFF, dir_open;
static unsigned first_here;             /* games from this directory on */
static int nothing_yet;                 /* there was no list: what is found shows at once */
static uint16_t sort_space[GAMES_MAX];
void search_begin(void) {
    library_t *l = &lists[now ^ 1u];
    l->count = l->used = 0; search_found = 0; library_full = 0;
    pending[0] = 0; pending_end = 1; pending_at = 0;
    dir_open = 0; state = SEARCH_RUNS; nothing_yet = !lists[now].count;
}
void search_stop(mcfs_t *fs) { if (dir_open) (void)mcfs_closedir(fs, &dir); dir_open = 0; state = SEARCH_OFF; }
static int left_out(const char *name) {
    static const char *const names[] = {HOME, "MemoryCards", "System Volume Information", "$RECYCLE.BIN", "LOST.DIR"};
    if (name[0] == '.') return 1;
    for (unsigned i = 0; i < sizeof names / sizeof *names; ++i) if (str_same(name, names[i])) return 1;
    return 0;
}
/* Is `name` a disc of the game that `other` is a disc or the playlist of? */
static int same_game(const char *name, unsigned cut, unsigned rest, const char *other) {
    unsigned at = 0, end = 0;
    const char *tail = name + rest;
    if (disc_number(other, &at, &end)) {
        if (at != cut) return 0;
        for (unsigned i = 0; i < cut; ++i) if (name[i] != other[i]) return 0;
        return str_same(tail, other + end);
    }
    for (unsigned i = 0; i < cut; ++i) if (lower((uint8_t)name[i]) != lower((uint8_t)other[i])) return 0;
    for (unsigned i = 0; ; ++i) {                                  /* up to the suffix */
        if (tail[i] == '.' && has_suffix(tail + i - 1, ".mmcd")) return str_same(other + cut + i, ".m3u");
        if (!tail[i] || lower((uint8_t)tail[i]) != lower((uint8_t)other[cut + i])) return 0;
    }
}
/* A directory is through: the discs of a game become one entry, or go if there is a playlist. */
static void join_discs(library_t *l) {
    for (unsigned i = first_here; i < l->count; ++i) {
        game_t *g = &l->games[i];
        const char *name = l->names + g->path + g->title;
        unsigned cut, rest; const unsigned number = g->kind ? 0 : disc_number(name, &cut, &rest);
        if (!number) continue;
        int listed = 0; unsigned discs = 1, lowest = i, low = number;
        for (unsigned k = first_here; k < l->count; ++k) {
            const char *other = l->names + l->games[k].path + l->games[k].title;
            if (k == i || !same_game(name, cut, rest, other)) continue;
            if (l->games[k].kind == GAME_PLAYLIST) listed = 1;
            else if (l->games[k].kind != GAME_PROGRAM) { ++discs; const unsigned n = disc_number(other, 0, 0); if (n < low) { low = n; lowest = k; } }
        }
        if (listed || lowest != i) g->spare[0] = 1;                /* goes, when all are looked at */
        else if (discs > 1) { g->kind = GAME_DISCS; g->discs = (uint8_t)discs; }
    }
    unsigned to = first_here;
    for (unsigned i = first_here; i < l->count; ++i) if (!l->games[i].spare[0]) l->games[to++] = l->games[i];
    l->count = to;
}
static int before(const library_t *l, unsigned a, unsigned b) {
    const game_t *x = &l->games[a], *y = &l->games[b];
    const uint8_t *s = (const uint8_t *)l->names + x->path + x->title, *t = (const uint8_t *)l->names + y->path + y->title;
    for (unsigned i = 0; ; ++i) {
        const unsigned c = i < x->title_length ? lower(s[i]) : 0, d = i < y->title_length ? lower(t[i]) : 0;
        if (c != d) return c < d;
        if (!c) break;
    }
    for (unsigned i = 0; ; ++i) {
        const uint8_t c = (uint8_t)l->names[x->path + i], d = (uint8_t)l->names[y->path + i];
        if (c != d || !c) return c < d;
    }
}
static void sort(library_t *l) {          /* merges runs of growing length; the entries themselves move at the end */
    static uint16_t order[GAMES_MAX]; static uint8_t done[GAMES_MAX];
    const unsigned n = l->count;
    for (unsigned i = 0; i < n; ++i) { order[i] = (uint16_t)i; done[i] = 0; }
    for (unsigned run = 1; run < n; run *= 2) {
        for (unsigned lo = 0; lo < n; lo += 2 * run) {
            unsigned a = lo, mid = lo + run < n ? lo + run : n, b = mid, end = lo + 2 * run < n ? lo + 2 * run : n;
            for (unsigned k = lo; k < end; ++k) sort_space[k] = a < mid && (b >= end || !before(l, order[b], order[a])) ? order[a++] : order[b++];
        }
        for (unsigned i = 0; i < n; ++i) order[i] = sort_space[i];
    }
    for (unsigned i = 0; i < n; ++i) {
        if (done[i]) continue;
        const game_t keep = l->games[i]; unsigned at = i;
        for (;;) { const unsigned from = order[at]; done[at] = 1; if (from == i) { l->games[at] = keep; break; } l->games[at] = l->games[from]; at = from; }
    }
}
static int same_list(const library_t *a, const library_t *b) {
    if (a->count != b->count) return 0;
    for (unsigned i = 0; i < a->count; ++i) if (a->games[i].key != b->games[i].key || a->games[i].kind != b->games[i].kind || a->games[i].discs != b->games[i].discs) return 0;
    return 1;
}
static void add(library_t *l, const char *path, const game_t *g) {
    const unsigned length = str_len(path) + 1;
    if (l->count == GAMES_MAX || l->used + length > NAMES_MAX) { library_full = 1; return; }
    l->games[l->count] = *g; l->games[l->count++].path = l->used;
    copy(l->names + l->used, path, length); l->used += length;
}
int search_step(mcfs_t *fs) {
    library_t *l = &lists[now ^ 1u];
    if (state != SEARCH_RUNS) return state;
    const char *here = pending + pending_at;
    if (!dir_open) {
        if (pending_at == pending_end) {
            sort(l); state = SEARCH_OFF;
            if (same_list(l, &lists[now]) && !(nothing_yet && l->count)) return SEARCH_SAME;
            now ^= 1u; return SEARCH_NEW;
        }
        const int error = mcfs_opendir(fs, here, &dir);
        if (error) {
            if (error < 0 || !pending_at) { state = SEARCH_OFF; return SEARCH_FAILED; }   /* no card */
            pending_at += str_len(here) + 1; return SEARCH_RUNS;
        }
        dir_open = 1; first_here = l->count;
        return SEARCH_RUNS;
    }
    const int error = mcfs_readdir(fs, &dir);
    if (error < 0) { search_stop(fs); return SEARCH_FAILED; }
    if (error) {
        (void)mcfs_closedir(fs, &dir); dir_open = 0;
        join_discs(l);
        pending_at += str_len(here) + 1;
        if (nothing_yet && l->count > search_found) {
            library_t *shown = &lists[now];
            search_found = l->count;
            copy(shown->games, l->games, l->count * sizeof(game_t)); copy(shown->names, l->names, l->used);
            shown->count = l->count; shown->used = l->used;
            sort(shown);
            return SEARCH_MORE;
        }
        search_found = l->count;
        return SEARCH_RUNS;
    }
    if (left_out(dir.name)) return SEARCH_RUNS;
    char path[PATH_MAX]; unsigned n = 0;
    if (*here) { n = str_put(path, 0, sizeof path, here); n = str_put(path, n, sizeof path, "/"); }
    n = str_put(path, n, sizeof path, dir.name);
    if (n + 1 >= sizeof path) return SEARCH_RUNS;                   /* too long for the patcher */
    game_t g;
    if (dir.type == MMCE_FS_TYPE_DIRECTORY) {
        if (pending_end + n + 1 <= PENDING_MAX) { copy(pending + pending_end, path, n + 1); pending_end += n + 1; } else library_full = 1;
    } else if (game_from_name(path, &g)) add(l, path, &g);
    return SEARCH_RUNS;
}
int playlist_make(mcfs_t *fs, const game_t *first, char to[PATH_MAX]) {
    static char list[17 * PATH_MAX]; static char found[16][PATH_MAX];
    const char *path = game_path(first), *name = path + first->title;
    unsigned cut, rest, used = 0; char folder[PATH_MAX]; mcfs_dir_t d;
    if (!disc_number(name, &cut, &rest)) return MMCE_FS_ARGUMENT;
    copy(folder, path, first->title); folder[first->title ? first->title - 1 : 0] = 0;
    for (unsigned i = 0; i < 16; ++i) found[i][0] = 0;
    int error = mcfs_opendir(fs, folder, &d);
    if (error) return error;
    while (!(error = mcfs_readdir(fs, &d))) {
        const unsigned number = has_suffix(d.name, ".mmcd") ? disc_number(d.name, 0, 0) : 0;
        if (number && same_game(name, cut, rest, d.name)) str_put(found[number - 1], 0, PATH_MAX, d.name);
    }
    (void)mcfs_closedir(fs, &d);
    if (error < 0) return error;
    for (unsigned i = 0; i < 16; ++i) if (found[i][0]) { used = str_put(list, used, sizeof list, found[i]); used = str_put(list, used, sizeof list, "\n"); }
    copy(to, path, first->title + cut);
    unsigned n = str_put(to, first->title + cut, PATH_MAX, name + rest);
    n -= 5;                                                        /* .mmcd */
    str_put(to, n, PATH_MAX, ".m3u");
    return file_write(fs, to, list, used);
}
