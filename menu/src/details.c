#include "details.h"
#include "mmce/mmce_disc.h"
#include "str.h"
#include "video.h"
/* Blob "XCOV" (docs/FILES.md): head, 256 colours of 15 bits, a byte a pixel. */
typedef struct { char magic[4]; uint16_t width, height; uint32_t spare[2]; } cover_head_t;
details_t details;
static enum { IDLE, OPEN, ID, NAME, COVER, ROWS, CLOSE } step;
static uint8_t disc = 0xff, view = 0xff, tries;
static uint32_t buffer[2048 / 4];
static void close_view(mcfs_t *fs) { if (view != 0xff) { mcfs_file_t f = {view}; (void)mcfs_close(fs, &f); } view = 0xff; }
void details_stop(mcfs_t *fs) {
    uint8_t result;
    close_view(fs);
    if (disc != 0xff) (void)mmce_fs_close_disc(fs->bus, fs->slot, disc, &result);
    disc = 0xff;
    if (step != IDLE) { step = IDLE; details.path[0] = 0; }
}
void details_forget(void) { step = IDLE; disc = view = 0xff; details.path[0] = 0; }
void details_ask(const char *path) {
    unsigned i = 0;
    while (path[i] && path[i] == details.path[i]) ++i;
    if (path[i] == details.path[i]) return;
    str_put(details.path, 0, sizeof details.path, path);
    details.id[0] = details.name[0] = 0; details.error = 0; details.known = details.width = details.height = details.rows = 0;
    step = *path ? OPEN : IDLE;
}
/* An answer got lost: the card waits for the rest of the command until it is told to stop. */
static void lost(mcfs_t *fs) { (void)mmce_fs_abort(fs->bus, fs->slot); }
static int open_view(mcfs_t *fs, const char tag[4]) {
    uint8_t result = 0;
    const int error = mmce_fs_open_disc_blob(fs->bus, fs->slot, disc, tag, MMCE_FS_BLOB_READ, &view, &result);
    if (error < 0) lost(fs);
    if (error || result) { view = 0xff; return error ? error : result; }
    return 0;
}
static unsigned read_view(mcfs_t *fs, void *to, unsigned bytes) {
    mcfs_file_t f = {view}; uint32_t got = 0;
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
int details_step(mcfs_t *fs) {
    uint8_t result = 0;
    if (step == IDLE && disc == 0xff) return 0;
    if (step == OPEN) {
        close_view(fs);
        if (disc != 0xff) { (void)mmce_fs_close_disc(fs->bus, fs->slot, disc, &result); disc = 0xff; return 1; }   /* of the one before */
        const int error = mmce_fs_open_disc(fs->bus, fs->slot, details.path, &disc, &result);
        if (error < 0) lost(fs);
        if (error < 0 && ++tries < 3) { disc = 0xff; return 1; }
        tries = 0;
        if (error || result) { disc = 0xff; details.error = error ? error : result; details.known = 1; step = IDLE; } else step = ID;
        return 1;
    }
    switch (step) {
    case ID: read_text(fs, "GMID", details.id, sizeof details.id); step = NAME; break;
    case NAME: read_text(fs, "NAME", details.name, sizeof details.name); details.known = 1; step = COVER; break;
    case COVER: {
        cover_head_t head;
        step = CLOSE;
        if (open_view(fs, "XCOV")) break;
        if (read_view(fs, &head, sizeof head) != sizeof head || head.magic[0] != 'M' || head.magic[1] != 'C' || head.magic[2] != 'V' || head.magic[3] != '1' ||
            head.width > PICTURE_MAX_W || head.height > PICTURE_MAX_H || head.width < 16 || head.height < 16 || head.width % 4u) break;
        if (read_view(fs, buffer, 512) != 512) break;
        details.slot ^= 1u;
        picture_palette(details.slot, (const uint16_t *)buffer);
        details.width = head.width; details.height = head.height; step = ROWS;
        break;
    }
    case ROWS: {
        unsigned rows = 1024u / details.width;
        if (rows > details.height - details.rows) rows = details.height - details.rows;
        if (read_view(fs, buffer, rows * details.width) != rows * details.width) { details.width = 0; step = CLOSE; break; }
        picture_rows(details.slot, details.width, details.rows, rows, (const uint8_t *)buffer);
        details.rows += rows;
        if (details.rows == details.height) { details.shown_from = video_frame; step = CLOSE; }
        break;
    }
    default:
        close_view(fs);
        if (disc != 0xff) (void)mmce_fs_close_disc(fs->bus, fs->slot, disc, &result);
        disc = 0xff; step = IDLE;
    }
    return 1;
}
