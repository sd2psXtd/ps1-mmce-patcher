/* pv2_file_step and the ABORT of a cancelled read (payload/mmce_pipe.c, cut out
 * by test.sh) against a model of READ_AT / POLL / ABORT. The card answers an
 * ABORT with BUSY until its other core has stopped the read; a read asked for
 * before that is lost. NFS III stopped loading for good on the PS1 that way. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MMCE_FS_POLL_LIMIT = 1000, MMCE_FS_TRANSPORT = -1, MMCE_FS_REPLY = -2, MMCE_FS_ARGUMENT = -3, CRASH_MMCE_BUSY = -16, CRASH_MMCE_PENDING = 0 };
typedef struct {
    uint8_t *data;
    uint32_t offset, requested, total;
    uint16_t sequence, idle_polls;
    uint8_t handle, asked, prepare_only;
} mmce_fs_read_state_t;
static struct { uint32_t stride, user_offset, fd; } mmce_config = {2352, 24, 9};
static uint32_t rx_stop;
static void die(const char *why) { fprintf(stderr, "file step: %s\n", why); exit(1); }

/* ---- card ---- */
static int reading, stopping, slow, aborts, aborted_reads;
static uint8_t raw(uint32_t at) { return (uint8_t)((at * 2654435761u) >> 13 ^ at); }
static int abort_step(unsigned slot) {
    if (slot) die("slot");
    ++aborts;
    if (reading) { reading = 0; stopping = slow; ++aborted_reads; }
    if (stopping) { --stopping; return 1; }
    return 0;
}
static int read_at_step(unsigned slot, mmce_fs_read_state_t *s) {
    if (slot || s->handle != 9) die("arguments");
    if (!s->asked) {
        if (stopping) die("a read was started while the card still stopped the last one");
        reading = 1; s->asked = 1;
        return 1;
    }
    if (!reading) return MMCE_FS_REPLY;   /* POLL without a read */
    uint32_t n = s->requested - s->total;
    if (n > 256) n = 256;
    for (uint32_t i = 0; i < n; ++i) s->data[s->total + i] = raw(s->offset + s->total + i);
    s->total += n;
    if (s->total == s->requested) { reading = 0; s->asked = 2; }
    return 1;
}
#include "file_step.inc"

int main(void) {
    static uint8_t buffer[2352];
    srand(1);
    for (int i = 0; i < 20000; ++i) {
        uint32_t offset = (uint32_t)(rand() % 60000) * 2352u + 24u, length = (uint32_t)(1 + rand() % 8) * 256u, done = 0;
        slow = rand() % 4;
        int cancel = rand() % 3 ? -1 : rand() % 6, before = aborted_reads;
        memset(buffer, 0, sizeof buffer);
        for (int steps = 0; done < length; ++steps) {
            if (steps > 100) die("a read does not end");
            if (steps == cancel) { crash_mmce_cancel_read(); done = 0; }
            uint32_t part = length - done < 512 ? length - done : 512;
            if (rand() % 40 == 0) {                 /* pv2_burst_step wants the link: nothing may be left behind */
                int left;
                while ((left = pv2_file_step(0, 9, 0, 0, 0, 0)) == CRASH_MMCE_BUSY) { }
                if (left || reading || stopping) die("the link is not free");
                done = 0; before = aborted_reads;
            }
            int got = pv2_file_step(0, 9, offset + done, buffer + done, part, 0);
            if (got == CRASH_MMCE_BUSY) continue;
            if (got < 0) die("a read failed");
            done += (uint32_t)got;
        }
        for (uint32_t k = 0; k < length; ++k) if (buffer[k] != raw(offset + k)) die("data");
        if (aborted_reads > before + 2) die("reads were cancelled that nobody cancelled");
        crash_mmce_cancel_read();
    }
    puts("file step tests passed");
    return 0;
}
