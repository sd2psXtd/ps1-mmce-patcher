/* A card in memory: the mcfs_* calls the launcher uses. */
#include "mmce/mcfs.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef struct { char path[256]; int folder; uint32_t size; uint8_t *data; } item_t;
static item_t items[400]; static unsigned item_count; static uint8_t store[4 << 20]; static uint32_t store_used;
static struct { int open; unsigned item; uint32_t at; } files[4];
static struct { int open; char path[256]; unsigned at; } dirs[4];
static int broken;                                             /* the card is gone */
static unsigned quiet_reads, quiet_writes;                     /* below these reloads a byte in 5000 arrives damaged */
static uint32_t carried;
static void noise(void *data, uint32_t length, int damaged) { for (uint32_t i = 0; i < length; ++i) if (++carried % 5000 == 0 && damaged) ((uint8_t *)data)[i] ^= 0x10; }
int mcfs_set_speed(mcfs_t *fs, uint16_t reload, sio_block_ack_t read_ack, int fallback) { fs->reload = reload; fs->read_ack = read_ack; fs->fallback = fallback; return 0; }
int mmce_fs_abort(const sio_bus_t *bus, unsigned slot) { (void)bus; (void)slot; return broken; }
static item_t *item(const char *path) {
    for (unsigned i = 0; i < item_count; ++i) if (!strcasecmp(items[i].path, path)) return &items[i];
    return 0;
}
static void put(const char *path) {                            /* a path that ends with a slash is a folder */
    item_t *t = &items[item_count++]; const size_t n = strlen(path);
    assert(item_count < 400); strcpy(t->path, path); t->folder = path[n - 1] == '/';
    if (t->folder) t->path[n - 1] = 0;
}
static int parent_is(const char *path, const char *folder) {
    const char *slash = strrchr(path, '/'); const size_t n = slash ? (size_t)(slash - path) : 0;
    return strlen(folder) == n && !strncasecmp(path, folder, n);
}
int mcfs_opendir(mcfs_t *fs, const char *path, mcfs_dir_t *dir) {
    (void)fs; if (broken) return -1;
    if (*path && (!item(path) || !item(path)->folder)) return MMCE_FS_RESULT_NOT_FOUND;
    for (unsigned i = 0; i < 4; ++i) if (!dirs[i].open) { dirs[i].open = 1; dirs[i].at = 0; strcpy(dirs[i].path, path); dir->handle = (uint8_t)i; return 0; }
    assert(!"directories left open"); return 1;
}
int mcfs_readdir(mcfs_t *fs, mcfs_dir_t *dir) {
    (void)fs; if (broken) return -1;
    assert(dirs[dir->handle].open);
    while (dirs[dir->handle].at < item_count) {
        const item_t *t = &items[dirs[dir->handle].at++];
        if (!*t->path || !parent_is(t->path, dirs[dir->handle].path)) continue;
        const char *slash = strrchr(t->path, '/'); strcpy(dir->name, slash ? slash + 1 : t->path);
        dir->type = t->folder ? MMCE_FS_TYPE_DIRECTORY : MMCE_FS_TYPE_FILE; dir->size = t->size; return 0;
    }
    return MMCE_FS_RESULT_EOF;
}
int mcfs_closedir(mcfs_t *fs, mcfs_dir_t *dir) { (void)fs; assert(dirs[dir->handle].open); dirs[dir->handle].open = 0; return 0; }
int mcfs_open(mcfs_t *fs, const char *path, unsigned mode, mcfs_file_t *file) {
    (void)fs; if (broken) return -1;
    if (mode & MMCE_FS_OPEN_CREATE) {
        const char *slash = strrchr(path, '/'); char folder[256]; snprintf(folder, sizeof folder, "%.*s", slash ? (int)(slash - path) : 0, path);
        if (*folder && !item(folder)) return MMCE_FS_RESULT_NOT_FOUND;
        if (item(path)) return MMCE_FS_RESULT_EXISTS;
        put(path); item(path)->data = store + store_used;
    }
    if (!item(path) || item(path)->folder) return MMCE_FS_RESULT_NOT_FOUND;
    for (unsigned i = 0; i < 4; ++i) if (!files[i].open) { files[i].open = 1; files[i].at = 0; files[i].item = (unsigned)(item(path) - items); file->handle = (uint8_t)i; return 0; }
    assert(!"files left open"); return 1;
}
int mcfs_close(mcfs_t *fs, mcfs_file_t *file) { (void)fs; assert(files[file->handle].open); files[file->handle].open = 0; return 0; }
int mcfs_read(mcfs_t *fs, mcfs_file_t *file, void *data, uint32_t length, uint32_t *got) {
    item_t *t = &items[files[file->handle].item]; uint32_t *at = &files[file->handle].at; const uint32_t asked = length;
    if (length > t->size - *at) length = t->size - *at;
    if (length) memcpy(data, t->data + *at, length);
    noise(data, length, fs->reload < quiet_reads);
    *at += length; *got = length; return length < asked ? MMCE_FS_RESULT_EOF : 0;
}
int mcfs_write(mcfs_t *fs, mcfs_file_t *file, const void *data, uint32_t length, uint32_t *got) {
    item_t *t = &items[files[file->handle].item];
    assert(store_used + length <= sizeof store); memcpy(store + store_used, data, length);
    noise(store + store_used, length, fs->reload < quiet_writes);
    store_used += length; t->size += length; *got = length; return 0;
}
int mcfs_seek(mcfs_t *fs, mcfs_file_t *file, int64_t offset, unsigned whence) { (void)fs; assert(!whence && files[file->handle].open); files[file->handle].at = (uint32_t)offset; return 0; }
int mcfs_unlink(mcfs_t *fs, const char *path) { (void)fs; if (!item(path)) return MMCE_FS_RESULT_NOT_FOUND; memset(item(path), 0, sizeof(item_t)); return 0; }
int mcfs_mkdir(mcfs_t *fs, const char *path) { (void)fs; char p[256]; if (item(path)) return MMCE_FS_RESULT_EXISTS; snprintf(p, sizeof p, "%s/", path); put(p); return 0; }
int mcfs_rename(mcfs_t *fs, const char *from, const char *to) { (void)fs; if (item(to)) return MMCE_FS_RESULT_EXISTS; assert(item(from)); strcpy(item(from)->path, to); return 0; }
