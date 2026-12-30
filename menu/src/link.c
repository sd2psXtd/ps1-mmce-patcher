/* Measuring the speed of the link and files over it (link.h). Needs the card's file system and str.c. */
#include "link.h"
#include "library.h"
#include "str.h"

enum { STANDARD = 0x88, FASTEST = 8, PROBE = 4096, NO_FILE = 0xff };
static uint8_t part[2 * PROBE];
static uint16_t writing;                /* the speed that writing takes, if slower than reading */
static int measured;

static void speed(mcfs_t *fs, unsigned reload) {
    (void)mcfs_set_speed(fs, (uint16_t)(reload < STANDARD ? reload : STANDARD), SIO_BLOCK_ACK_LAST, 1);
}

static int same(const uint8_t *a, const uint8_t *b, unsigned n) {
    while (n && *a == *b) {
        ++a;
        ++b;
        --n;
    }
    return !n;
}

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
    if (error && error != MMCE_FS_RESULT_EOF) return error;
    return got == n ? 0 : MMCE_FS_REPLY;
}

/* Tries faster speeds first, until `kib` KiB in a row come back as `right`. */
static int fastest(mcfs_t *fs, mcfs_file_t *file, const uint8_t *right, unsigned kib) {
    int error = 0;
    for (unsigned reload = FASTEST; !error; reload += 2) {
        unsigned good = 0;
        if (reload >= STANDARD) {
            speed(fs, STANDARD);
            break;
        }
        /* a lost byte is a failure here */
        (void)mcfs_set_speed(fs, (uint16_t)reload, SIO_BLOCK_ACK_LAST, 0);
        while (good < kib && !read_part(fs, file, 0, PROBE) && same(right, part, PROBE)) good += PROBE / 1024;
        if (good >= kib) {
            speed(fs, reload);
            break;
        }
        speed(fs, STANDARD);
        error = mmce_fs_abort(fs->bus, fs->slot);
    }
    return error;
}

int link_measure(mcfs_t *fs, const char *path, unsigned kib) {
    static uint8_t right[PROBE];
    mcfs_file_t file = {NO_FILE};
    speed(fs, STANDARD);
    writing = 0;
    measured = 0;
    int error = mcfs_open(fs, path, MMCE_FS_OPEN_READ, &file);
    if (error) return error;
    error = read_part(fs, &file, 0, PROBE);
    copy(right, part, PROBE);
    if (!error) error = read_part(fs, &file, 0, PROBE);
    if (!error && !same(right, part, PROBE)) error = MMCE_FS_REPLY;
    if (!error) error = fastest(fs, &file, right, kib);
    if (error) speed(fs, STANDARD);
    (void)mcfs_close(fs, &file);
    measured = !error;
    return error;
}

/* Is the part of the file from `at` on as wanted? If not at this speed, the standard one tells whose fault
 * it is. */
static int part_same(mcfs_t *fs, mcfs_file_t *file, uint32_t at, const uint8_t *want, unsigned n) {
    const unsigned was = fs->reload;
    int error = read_part(fs, file, at, n);
    if (!error && !same(part, want, n)) error = MMCE_FS_REPLY;
    if (error == MMCE_FS_REPLY && was < STANDARD) {                          /* the file, or the way? */
        speed(fs, STANDARD);
        error = read_part(fs, file, at, n);
        if (!error && !same(part, want, n)) error = MMCE_FS_REPLY;
        speed(fs, was);
        if (!error) (void)link_slower(fs);
    }
    return error;
}

int file_same(mcfs_t *fs, const char *path, const void *data, uint32_t bytes) {
    const uint8_t *want = data;
    mcfs_file_t file = {NO_FILE};
    uint32_t got = 0;
    int error = mcfs_open(fs, path, MMCE_FS_OPEN_READ, &file);
    if (error) return error;
    for (uint32_t at = 0; at < bytes && !error; at += sizeof part) {
        const unsigned n = bytes - at < sizeof part ? bytes - at : sizeof part;
        error = part_same(fs, &file, at, want + at, n);
    }
    if (!error) {                                        /* nothing behind the end? */
        (void)mcfs_read(fs, &file, part, 1, &got);
        if (got) error = MMCE_FS_REPLY;
    }
    const int closed = mcfs_close(fs, &file);
    return error ? error : closed;
}

int file_read(mcfs_t *fs, const char *path, void *to, uint32_t room, uint32_t *bytes) {
    for (;;) {
        mcfs_file_t file = {NO_FILE};
        int error = mcfs_open(fs, path, MMCE_FS_OPEN_READ, &file);
        if (error) return error;
        *bytes = 0;
        error = mcfs_read(fs, &file, to, room, bytes);
        const int closed = mcfs_close(fs, &file);
        if (error == MMCE_FS_RESULT_EOF) error = 0;
        if (!error) error = closed;
        /* a file as long as there is room is too long */
        if (!error) error = *bytes == room ? 0 : file_same(fs, path, to, *bytes);
        if (error != MMCE_FS_REPLY || fs->reload >= STANDARD) return error;
        speed(fs, STANDARD);
    }
}

/* Writes the whole file at the speed for writing and reads it back. *opened 0: there is no new file. */
static int write_new(mcfs_t *fs, const char *path, const void *data, uint32_t bytes, unsigned now,
                     int *opened) {
    mcfs_file_t file = {NO_FILE};
    uint32_t written = 0;
    const unsigned reading = fs->reload;
    (void)mcfs_unlink(fs, path);
    int error = mcfs_open(fs, path, MMCE_FS_OPEN_WRITE | MMCE_FS_OPEN_CREATE | MMCE_FS_OPEN_EXCLUSIVE, &file);
    *opened = !error;
    if (error) return error;
    speed(fs, now);
    error = mcfs_write(fs, &file, data, bytes, &written);
    speed(fs, reading);
    if (!error && written != bytes) error = MMCE_FS_REPLY;
    if (error < 0) (void)mmce_fs_abort(fs->bus, fs->slot);
    const int closed = mcfs_close(fs, &file);
    if (!error) error = closed;
    if (!error) error = file_same(fs, path, data, bytes);
    return error;
}

int file_write(mcfs_t *fs, const char *path, const void *data, uint32_t bytes) {
    char temp[PATH_MAX + 8];
    int error;
    str_put(temp, str_put(temp, 0, sizeof temp, path), sizeof temp, ".new");
    for (;;) {
        const unsigned reading = fs->reload, now = writing > reading ? writing : reading;
        int opened;
        error = write_new(fs, temp, data, bytes, now, &opened);
        if (!opened) return error;
        if ((error != MMCE_FS_REPLY && error != MMCE_FS_TRANSPORT) || now >= STANDARD) break;
        writing = (uint16_t)(2 * now < STANDARD ? 2 * now : STANDARD);
    }
    if (!error) {
        error = mcfs_unlink(fs, path);
        if (error == MMCE_FS_RESULT_NOT_FOUND) error = 0;
    }
    if (!error) {
        error = mcfs_rename(fs, temp, path);
    } else {
        (void)mcfs_unlink(fs, temp);
    }
    /* a card that had nothing to measure with */
    if (!error && !measured && bytes >= PROBE) (void)link_measure(fs, path, 32);
    return error;
}
