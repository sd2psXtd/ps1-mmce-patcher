/* The speed of the link and files over a link that damages bytes. */
#include "card.h"
#include "link.h"
#include "str.h"
static mcfs_t fs = {.reload = 0x88};
static uint8_t data[80480], got[80480 + 1];
static void nothing_open(void) { for (unsigned i = 0; i < 4; ++i) assert(!files[i].open); }
static int right(const char *path) { return item(path) && item(path)->size == sizeof data && !memcmp(item(path)->data, data, sizeof data); }
int main(void) {
    for (unsigned i = 0; i < sizeof data; ++i) data[i] = (uint8_t)(i * 2654435761u >> 24);
    /* nothing to measure with: the standard speed; the first file that is written serves for it */
    assert(link_measure(&fs, "P.BIN", 32) && fs.reload == 0x88);
    assert(!file_write(&fs, "P.BIN", data, sizeof data) && right("P.BIN") && fs.reload == 8);
    /* every speed of a quiet and of a noisy link: the fastest one that brings no damage */
    for (unsigned quiet = 0; quiet <= 0x88; quiet += 6) {
        quiet_reads = quiet;
        assert(!link_measure(&fs, "P.BIN", 32) && fs.reload == (quiet < 8 ? 8 : quiet));
        assert(!file_same(&fs, "P.BIN", data, sizeof data));
    }
    /* writing takes less than reading: written again until it is right, and slower from the start the next time */
    quiet_reads = 24; quiet_writes = 0x50;
    assert(!link_measure(&fs, "P.BIN", 32) && fs.reload == 24);
    data[5] ^= 1; store_used = 0;
    assert(file_same(&fs, "P.BIN", data, sizeof data) == MMCE_FS_REPLY && fs.reload == 24);      /* the file's fault, not the link's */
    assert(!file_write(&fs, "Q.BIN", data, sizeof data) && right("Q.BIN") && !item("Q.BIN.new") && fs.reload == 24);
    const uint32_t before = store_used;
    assert(!file_write(&fs, "Q.BIN", data, sizeof data) && right("Q.BIN") && store_used - before == sizeof data);
    /* the link gets worse after it was measured: right all the same, and slower from then on */
    quiet_reads = 60;
    assert(!file_same(&fs, "Q.BIN", data, sizeof data) && fs.reload >= 60);
    fs.reload = 12; uint32_t bytes;
    assert(!file_read(&fs, "Q.BIN", got, sizeof got, &bytes) && bytes == sizeof data && !memcmp(got, data, sizeof data));
    /* longer or shorter than expected */
    assert(file_same(&fs, "Q.BIN", data, sizeof data - 1) == MMCE_FS_REPLY && file_same(&fs, "none", data, 1) == MMCE_FS_RESULT_NOT_FOUND);
    put("short"); assert(link_measure(&fs, "short", 32) && fs.reload == 0x88);
    /* a link that damages everything: the old file stays */
    quiet_writes = 0x100; data[6] ^= 1;
    assert(file_write(&fs, "Q.BIN", data, sizeof data) && !right("Q.BIN") && item("Q.BIN")->size == sizeof data && !item("Q.BIN.new"));
    nothing_open();
    puts("link: ok");
}
