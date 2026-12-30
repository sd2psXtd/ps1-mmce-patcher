/* The folder page's list: load, sort, go into and out of folders. Needs the games card and say_now
 * (app.h). */
#include "folder.h"
#include "app.h"
#include "mmce/mmce.h"
#include "str.h"

enum { FOLDER_MAX = 1024, FOLDER_NAMES = 48 * 1024 };
typedef struct { uint32_t name; uint8_t type; } entry_t;          /* name: where in names */
static struct {
    char path[PATH_MAX];
    unsigned count;
    entry_t entry[FOLDER_MAX];
    char names[FOLDER_NAMES];
    unsigned used;
} list;

unsigned folder_count(void) { return list.count; }
int folder_is_directory(unsigned i) { return list.entry[i].type == MMCE_FS_TYPE_DIRECTORY; }
const char *folder_name(unsigned i) { return list.names + list.entry[i].name; }
const char *folder_path(void) { return list.path; }
void folder_forget(void) { list.count = 0; }

void folder_reset(void) {
    list.path[0] = 0;
    list.count = 0;
}

void folder_path_of(unsigned i, char *to, unsigned room) {
    unsigned n = 0;
    if (list.path[0]) {
        n = str_put(to, 0, room, list.path);
        n = str_put(to, n, room, "/");
    }
    str_put(to, n, room, folder_name(i));
}

/* Directories, and files that are something to start. */
static void add(const mcfs_dir_t *d) {
    game_t game;
    const unsigned n = str_len(d->name) + 1;
    if (d->name[0] == '.' || list.used + n > sizeof list.names) return;
    if (d->type != MMCE_FS_TYPE_DIRECTORY && !game_from_name(d->name, &game)) return;
    copy(list.names + list.used, d->name, n);
    list.entry[list.count].name = list.used;
    list.entry[list.count].type = d->type;
    ++list.count;
    list.used += n;
}

static int read_entries(void) {
    mcfs_dir_t d;
    int error = mcfs_opendir(&card, list.path, &d);
    list.count = list.used = 0;
    if (error) return error;
    while (list.count < FOLDER_MAX && !(error = mcfs_readdir(&card, &d))) add(&d);
    if (error > 0) error = 0;                               /* the end */
    (void)mcfs_closedir(&card, &d);
    return error;
}

/* Directories, then names: may a stay before b? */
static int in_order(unsigned a, unsigned b) {
    const int a_folder = folder_is_directory(a), b_folder = folder_is_directory(b);
    if (a_folder != b_folder) return a_folder;
    const char *x = folder_name(a), *y = folder_name(b);
    while (*x && lower((uint8_t)*x) == lower((uint8_t)*y)) {
        ++x;
        ++y;
    }
    return lower((uint8_t)*x) <= lower((uint8_t)*y);
}

/* Merges runs of growing length; the entries themselves move at the end. */
static void sort(void) {
    static uint16_t order[FOLDER_MAX], space[FOLDER_MAX];
    static entry_t sorted[FOLDER_MAX];
    const unsigned n = list.count;
    for (unsigned i = 0; i < n; ++i) order[i] = (uint16_t)i;
    for (unsigned run = 1; run < n; run *= 2) {
        for (unsigned lo = 0; lo < n; lo += 2 * run) {
            const unsigned mid = lo + run < n ? lo + run : n;
            const unsigned end = lo + 2 * run < n ? lo + 2 * run : n;
            unsigned a = lo, b = mid;
            for (unsigned k = lo; k < end; ++k) {
                int first = a < mid;
                if (first && b < end) first = in_order(order[a], order[b]);
                space[k] = order[first ? a++ : b++];
            }
        }
        copy(order, space, n * 2u);
    }
    for (unsigned i = 0; i < n; ++i) sorted[i] = list.entry[order[i]];
    copy(list.entry, sorted, n * sizeof sorted[0]);
}

void folder_load(void) {
    list.count = list.used = 0;
    say_now("Reading the folder");
    for (unsigned tries = 3; tries; --tries) {
        const int error = read_entries();
        if (error >= 0 || mmce_fs_abort(bus, card.slot)) break;      /* an answer got lost: once more */
    }
    say_nothing();
    sort();
}

void folder_enter(unsigned i) {
    const unsigned length = str_len(list.path);
    const unsigned n = length ? str_put(list.path, length, PATH_MAX, "/") : 0;
    str_put(list.path, n, PATH_MAX, folder_name(i));
    folder_load();
}

int folder_up(char left[PATH_MAX]) {
    unsigned leaf = 0;
    if (!list.path[0]) return 0;
    for (unsigned i = 0; list.path[i]; ++i) {
        if (list.path[i] == '/') leaf = i + 1;
    }
    str_put(left, 0, PATH_MAX, list.path + leaf);
    list.path[leaf ? leaf - 1 : 0] = 0;
    folder_load();
    return 1;
}

void folder_set(const char *path, unsigned title) {
    copy(list.path, path, PATH_MAX);
    list.path[title ? title - 1 : 0] = 0;
}
