#include "calibration.h"
#include "mmce/mmce_fs.h"
#include "mmce_disc.h"
#include "screen.h"
static uint8_t reference[4][4096] __attribute__((aligned(4))), sample[4096] __attribute__((aligned(4)));
static int equal(const uint8_t *a, const uint8_t *b, unsigned n) {
    for (unsigned i = 0; i < n; ++i)
        if (a[i] != b[i]) return 0;
    return 1;
}
/* An A/B build must validate its requested reload and stay there, including
   on the boot EXE re-read. Normal launchers retain the full speed search. */
#ifdef PV2_TEST_RELOAD
#if PV2_TEST_RELOAD < 0x08 || PV2_TEST_RELOAD > 0x88 || (PV2_TEST_RELOAD & 1)
#error PV2_TEST_RELOAD must be an even reload from 0x08 through 0x88
#endif
uint32_t next_read_baud(uint32_t baud) {
    (void)baud;
    return 0;
}
#else
uint32_t next_read_baud(uint32_t baud) { return baud < 0x88 ? baud + 2 : 0; }
#endif
/* One ABORT waits about half a second. The card can be busy for longer (an SD
   card tidying up after large writes stopped two starts), so wait up to 20. */
int mmce_settle(const sio_bus_t *bus, unsigned slot) {
    int error = -1;
    for (unsigned tries = 0; tries < 20 && error; ++tries) error = mmce_fs_abort(bus, slot);
    return error;
}
static int recover(const sio_bus_t *bus, unsigned slot) {
    mmce_fs_set_baud(slot, 0x88);
    return mmce_settle(bus, slot);
}
/* 64 KiB as the launcher and a game without bursts read them: single sectors and pairs, each
   place four times. Returns the sectors that were right before the first wrong one, TRIAL if all are. */
enum { TRIAL = 32 };
static unsigned trial(const struct reader *image, const uint32_t positions[4]) {
    unsigned good = 0;
    for (unsigned turn = 0; good < TRIAL; ++turn) {
        unsigned i = (turn * 3 + turn / 4) & 3, chunk = turn & 4 ? 4096 : 2048;
        for (unsigned at = 0; at < 4096; at += chunk, good += chunk / 2048)
            if (image->read(image->ctx, positions[i] + at, sample, chunk) || !equal(sample, reference[i] + at, chunk)) return good;
    }
    return good;
}
int calibrate_image(const struct reader *image, const sio_bus_t *bus, unsigned slot, const uint32_t positions[4], int checked,
                    uint32_t *baud) {
    mmce_fs_set_read_ack(slot, SIO_BLOCK_ACK_LAST);
    mmce_fs_set_baud(slot, 0x88);
    message("CALIBRATING PIPELINE WITH ACK");
    for (unsigned i = 0; i < 4; ++i) {
        if (positions[i] > image->size || sizeof sample > image->size - positions[i] ||
            image->read(image->ctx, positions[i], reference[i], sizeof sample))
            return -1;
    }
    pv2_disc_use_bursts(0, 0, 0); /* from here on it is about the acknowledged bytes */
                                  /* Test every even reload. In particular, 0x12 must not be skipped between
                                     failing 0x10 and passing 0x22. A rate that is too fast fails in its first sectors; one that
                                     fails later gets a second chance: that may have been something else. */
#ifdef PV2_TEST_RELOAD
    for (uint32_t rate = PV2_TEST_RELOAD; rate; rate = next_read_baud(rate)) {
#else
    for (uint32_t rate = 0x08; rate <= 0x88; rate += 2) {
#endif
        for (unsigned tries = 0, good = TRIAL / 4; tries < 2 && good >= TRIAL / 4; ++tries) {
            mmce_fs_set_baud(slot, (uint16_t)rate);
            good = trial(image, positions);
            if (good == TRIAL) {
                *baud = rate;
                return 0;
            }
            if (recover(bus, slot)) return -2;
        }
        /* A rate that reads the reference four times has confirmed it; only after one that does not,
           read it a second time (0.75 s). */
        for (unsigned i = 0; i < 4 && !checked; ++i)
            if (image->read(image->ctx, positions[i], sample, sizeof sample) || !equal(sample, reference[i], sizeof sample)) return -1;
        checked = 1;
    }
    return -3;
}
