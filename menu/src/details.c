/* What an image tells about its game, asked for on the card one step at a time. Needs the card's disc
 * commands, video.c (cover into VRAM) and str.c. */
#include "details.h"
#include "mmce/mmce_disc.h"
#include "str.h"
#include "video.h"

/* Blob "XCOV" (docs/FILES.md): head, 256 colours of 15 bits, a byte a pixel. */
typedef struct { char magic[4]; uint16_t width, height; uint32_t spare[2]; } cover_head_t;
enum { NO_HANDLE = 0xff, OPEN_TRIES = 3, PALETTE_BYTES = 512, COVER_MIN = 16, CHUNK = 1024 };
details_t details;
static enum { IDLE, OPEN, ID, NAME, COVER, ROWS, CLOSE } step;
static uint8_t disc = NO_HANDLE, view = NO_HANDLE, tries;    /* view: a blob of the open image */
static uint32_t buffer[2048 / 4];

static void close_view(mcfs_t *fs) {
    if (view != NO_HANDLE) {
        mcfs_file_t f = {view};
        (void)mcfs_close(fs, &f);
    }
    view = NO_HANDLE;
}

static void close_disc(mcfs_t *fs) {
    uint8_t result;
    if (disc != NO_HANDLE) (void)mmce_fs_close_disc(fs->bus, fs->slot, disc, &result);
    disc = NO_HANDLE;
}

void details_stop(mcfs_t *fs) {
    close_view(fs);
    close_disc(fs);
    if (step != IDLE) {
        step = IDLE;
        details.path[0] = 0;
    }
}

void details_forget(void) {
    step = IDLE;
    disc = view = NO_HANDLE;
    details.path[0] = 0;
}

void details_ask(const char *path) {
    unsigned i = 0;
    while (path[i] && path[i] == details.path[i]) ++i;
    if (path[i] == details.path[i]) return;
    str_put(details.path, 0, sizeof details.path, path);
    details.id[0] = details.name[0] = 0;
    details.error = 0;
    details.known = details.width = details.height = details.rows = 0;
    step = *path ? OPEN : IDLE;
}

/* An answer got lost: the card waits for the rest of the command until it is told to stop. */
static void lost(mcfs_t *fs) { (void)mmce_fs_abort(fs->bus, fs->slot); }

static int open_view(mcfs_t *fs, const char tag[4]) {
    uint8_t result = 0;
    const int error = mmce_fs_open_disc_blob(fs->bus, fs->slot, disc, tag, MMCE_FS_BLOB_READ, &view, &result);
    if (error < 0) lost(fs);
    if (error || result) {
        view = NO_HANDLE;
        return error ? error : result;
    }
    return 0;
}

/* The bytes that came. */
static unsigned read_view(mcfs_t *fs, void *to, unsigned bytes) {
    mcfs_file_t f = {view};
    uint32_t got = 0;
    const int error = mcfs_read(fs, &f, to, bytes, &got);
    if (error < 0) lost(fs);
    return error < 0 ? 0 : got;
}

static void read_text(mcfs_t *fs, const char tag[4], char *to, unsigned room) {
    char raw[128];
    if (open_view(fs, tag)) return;
    const unsigned n = read_view(fs, raw, sizeof raw - 1);
    latin1(to, room, raw, n);
    close_view(fs);
}

static void open_image(mcfs_t *fs) {
    uint8_t result = 0;
    close_view(fs);
    if (disc != NO_HANDLE) {                             /* of the one before */
        close_disc(fs);
        return;
    }
    const int error = mmce_fs_open_disc(fs->bus, fs->slot, details.path, &disc, &result);
    if (error < 0) lost(fs);
    if (error < 0 && ++tries < OPEN_TRIES) {
        disc = NO_HANDLE;
        return;
    }
    tries = 0;
    if (error || result) {
        disc = NO_HANDLE;
        details.error = error ? error : result;
        details.known = 1;
        step = IDLE;
    } else {
        step = ID;
    }
}

static int cover_fits(const cover_head_t *head) {
    const char *const magic = head->magic;
    if (magic[0] != 'M' || magic[1] != 'C' || magic[2] != 'V' || magic[3] != '1') return 0;
    if (head->width > PICTURE_MAX_W || head->height > PICTURE_MAX_H) return 0;
    return head->width >= COVER_MIN && head->height >= COVER_MIN && !(head->width % 4u);
}

/* The head and the palette of the cover; no cover: the image is closed next. */
static void open_cover(mcfs_t *fs) {
    cover_head_t head;
    step = CLOSE;
    if (open_view(fs, "XCOV")) return;
    if (read_view(fs, &head, sizeof head) != sizeof head || !cover_fits(&head)) return;
    if (read_view(fs, buffer, PALETTE_BYTES) != PALETTE_BYTES) return;
    details.slot ^= 1u;                                  /* the one that is shown stays */
    picture_palette(details.slot, (const uint16_t *)buffer);
    details.width = head.width;
    details.height = head.height;
    step = ROWS;
}

static void read_rows(mcfs_t *fs) {
    unsigned rows = CHUNK / details.width;
    if (rows > details.height - details.rows) rows = details.height - details.rows;
    if (read_view(fs, buffer, rows * details.width) != rows * details.width) {
        details.width = 0;
        step = CLOSE;
        return;
    }
    picture_rows(details.slot, details.width, details.rows, rows, (const uint8_t *)buffer);
    details.rows += rows;
    if (details.rows == details.height) {
        details.shown_from = video_frame;
        step = CLOSE;
    }
}

int details_step(mcfs_t *fs) {
    if (step == IDLE && disc == NO_HANDLE) return 0;
    switch (step) {
    case OPEN:
        open_image(fs);
        break;
    case ID:
        read_text(fs, "GMID", details.id, sizeof details.id);
        step = NAME;
        break;
    case NAME:
        read_text(fs, "NAME", details.name, sizeof details.name);
        details.known = 1;
        step = COVER;
        break;
    case COVER:
        open_cover(fs);
        break;
    case ROWS:
        read_rows(fs);
        break;
    default:
        close_view(fs);
        close_disc(fs);
        step = IDLE;
    }
    return 1;
}
