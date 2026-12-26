#include "link.h"
#include "library.h"
#include "str.h"
enum { STANDARD = 0x88, FASTEST = 8, PROBE = 4096 };
static uint8_t part[2 * PROBE];
static uint16_t writing;                /* the speed that writing takes, if slower than reading */
static int measured;
static void speed(mcfs_t *fs, unsigned reload) { (void)mcfs_set_speed(fs, (uint16_t)(reload < STANDARD ? reload : STANDARD), SIO_BLOCK_ACK_LAST, 1); }
static int same(const uint8_t *a, const uint8_t *b, unsigned n) { while (n && *a == *b) { ++a; ++b; --n; } return !n; }
int link_slower(mcfs_t *fs) {
    if (fs->reload >= STANDARD) return 0;
    speed(fs, (fs->reload + fs->reload / 4u + 1u) & ~1u);
    return 1;
}
/* So much of the file from there on into `part`. */
static int read_part(mcfs_t *fs, mcfs_file_t *file, uint32_t from, unsigned n) {
    uint32_t got = 0;
    int error = mcfs_seek(fs, file, from, MCFS_SEEK_SET);
    if (!error) error = mcfs_read(fs, file, part, n, &got);
    return error && error != MMCE_FS_RESULT_EOF ? error : got == n ? 0 : MMCE_FS_REPLY;
}
int link_measure(mcfs_t *fs, const char *path, unsigned kib) {
    static uint8_t right[PROBE];
    mcfs_file_t file = {0xff};
    speed(fs, STANDARD); writing = 0; measured = 0;
    int error = mcfs_open(fs, path, MMCE_FS_OPEN_READ, &file);
    if (error) return error;
    error = read_part(fs, &file, 0, PROBE);
    copy(right, part, PROBE);
    if (!error) error = read_part(fs, &file, 0, PROBE);
    if (!error && !same(right, part, PROBE)) error = MMCE_FS_REPLY;
    for (unsigned reload = FASTEST; !error; reload += 2) {
        unsigned good = 0;
        if (reload >= STANDARD) { speed(fs, STANDARD); break; }
        (void)mcfs_set_speed(fs, (uint16_t)reload, SIO_BLOCK_ACK_LAST, 0);        /* a lost byte is a failure here */
        while (good < kib && !read_part(fs, &file, 0, PROBE) && same(right, part, PROBE)) good += PROBE / 1024;
        if (good >= kib) { speed(fs, reload); break; }
        speed(fs, STANDARD);
        error = mmce_fs_abort(fs->bus, fs->slot);
    }
    if (error) speed(fs, STANDARD);
    (void)mcfs_close(fs, &file);
    measured = !error;
    return error;
}
int file_same(mcfs_t *fs, const char *path, const void *data, uint32_t bytes) {
    const uint8_t *want = data; mcfs_file_t file = {0xff}; uint32_t got = 0;
    int error = mcfs_open(fs, path, MMCE_FS_OPEN_READ, &file);
    if (error) return error;
    for (uint32_t at = 0; at < bytes && !error; at += sizeof part) {
        const unsigned n = bytes - at < sizeof part ? bytes - at : sizeof part, was = fs->reload;
        error = read_part(fs, &file, at, n);
        if (!error && !same(part, want + at, n)) error = MMCE_FS_REPLY;
        if (error == MMCE_FS_REPLY && was < STANDARD) {                          /* the file, or the way? */
            speed(fs, STANDARD);
            error = read_part(fs, &file, at, n);
            if (!error && !same(part, want + at, n)) error = MMCE_FS_REPLY;
            speed(fs, was);
            if (!error) (void)link_slower(fs);
        }
    }
    if (!error) { (void)mcfs_read(fs, &file, part, 1, &got); if (got) error = MMCE_FS_REPLY; }
    const int closed = mcfs_close(fs, &file);
    return error ? error : closed;
}
int file_read(mcfs_t *fs, const char *path, void *to, uint32_t room, uint32_t *bytes) {
    for (;;) {
        mcfs_file_t file = {0xff};
        int error = mcfs_open(fs, path, MMCE_FS_OPEN_READ, &file);
        if (error) return error;
        *bytes = 0;
        error = mcfs_read(fs, &file, to, room, bytes);
        const int closed = mcfs_close(fs, &file);
        if (error == MMCE_FS_RESULT_EOF) error = 0;
        if (!error) error = closed;
        if (!error) error = *bytes == room ? 0 : file_same(fs, path, to, *bytes);   /* a file as long as there is room is too long */
        if (error != MMCE_FS_REPLY || fs->reload >= STANDARD) return error;
        speed(fs, STANDARD);
    }
}
int file_write(mcfs_t *fs, const char *path, const void *data, uint32_t bytes) {
    char temp[PATH_MAX + 8]; int error;
    str_put(temp, str_put(temp, 0, sizeof temp, path), sizeof temp, ".new");
    for (;;) {
        mcfs_file_t file = {0xff}; uint32_t written = 0;
        const unsigned reading = fs->reload, now = writing > reading ? writing : reading;
        (void)mcfs_unlink(fs, temp);
        error = mcfs_open(fs, temp, MMCE_FS_OPEN_WRITE | MMCE_FS_OPEN_CREATE | MMCE_FS_OPEN_EXCLUSIVE, &file);
        if (error) return error;
        speed(fs, now);
        error = mcfs_write(fs, &file, data, bytes, &written);
        speed(fs, reading);
        if (!error && written != bytes) error = MMCE_FS_REPLY;
        if (error < 0) (void)mmce_fs_abort(fs->bus, fs->slot);
        const int closed = mcfs_close(fs, &file);
        if (!error) error = closed;
        if (!error) error = file_same(fs, temp, data, bytes);
        if ((error != MMCE_FS_REPLY && error != MMCE_FS_TRANSPORT) || now >= STANDARD) break;
        writing = (uint16_t)(2 * now < STANDARD ? 2 * now : STANDARD);
    }
    if (!error) { error = mcfs_unlink(fs, path); if (error == MMCE_FS_RESULT_NOT_FOUND) error = 0; }
    if (!error) error = mcfs_rename(fs, temp, path);
    else (void)mcfs_unlink(fs, temp);
    if (!error && !measured && bytes >= PROBE) (void)link_measure(fs, path, 32);     /* a card that had nothing to measure with */
    return error;
}
