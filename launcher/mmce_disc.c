#include "mmce_disc.h"
#include "mmce/mmce.h"
#include "mmce/mmce_disc.h"
#include "burst_probe.h"

/* Library return + device result -> launcher convention. Call the library
 * first and pass its return value: an argument list that both makes the call
 * and reads `result` has no defined evaluation order. */
static int status(int error, uint8_t result) {
    if (error == MMCE_FS_UNSUPPORTED) return PV2_DISC_UNSUPPORTED;
    if (error) return error < 0 ? error : -1;
    return result ? 0x100 | result : 0;
}

int pv2_disc_open(const sio_bus_t *bus, unsigned slot, const char *image_path, uint8_t *handle) {
    uint8_t result = MMCE_FS_RESULT_INTERNAL;
    int error = mmce_fs_open_disc(bus, slot, image_path, handle, &result);
    return status(error, result);
}

int pv2_disc_close(const sio_bus_t *bus, unsigned slot, uint8_t handle) {
    uint8_t result = MMCE_FS_RESULT_INTERNAL;
    int error = mmce_fs_close_disc(bus, slot, handle, &result);
    return status(error, result);
}

int pv2_disc_change(const sio_bus_t *bus, unsigned slot, uint8_t handle, uint8_t number) {
    uint8_t result = MMCE_FS_RESULT_INTERNAL;
    int error = mmce_fs_change_disc(bus, slot, handle, number, &result);
    return status(error, result);
}

int pv2_disc_toc(const sio_bus_t *bus, unsigned slot, uint8_t handle, uint8_t track,
                 uint8_t *a, uint8_t *b, uint32_t *lba) {
    uint8_t result = MMCE_FS_RESULT_INTERNAL;
    mmce_fs_toc_t toc;
    int e = mmce_fs_get_toc(bus, slot, handle, track, &toc, &result);
    e = status(e, result);
    if (e) return e;
    *a = toc.first; *b = toc.last; *lba = toc.lba;
    return 0;
}

int pv2_disc_subq(const sio_bus_t *bus, unsigned slot, uint8_t handle, uint16_t index,
                  uint32_t *lba, uint8_t q[10], uint16_t *count) {
    uint8_t result = MMCE_FS_RESULT_INTERNAL;
    mmce_fs_subq_t subq;
    int error = mmce_fs_get_subq(bus, slot, handle, index, &subq, &result);
    *count = 0;
    if (error == MMCE_FS_UNSUPPORTED) return PV2_DISC_UNSUPPORTED;
    if (error) return error < 0 ? error : -1;
    if (result == MMCE_FS_RESULT_OK || result == MMCE_FS_RESULT_RANGE) *count = subq.count;
    if (result) return 0x100 | result;
    *lba = subq.lba;
    for (unsigned i = 0; i < 10; ++i) q[i] = subq.q[i];
    return 0;
}

static uint32_t disc_burst;
static const uint16_t *disc_ladder;
static uint16_t disc_reload;
void pv2_disc_use_bursts(uint32_t burst, const uint16_t *ladder, uint16_t reload) { disc_burst = burst; disc_ladder = ladder; disc_reload = reload; }
int pv2_disc_read(const sio_bus_t *bus, unsigned slot, uint8_t handle, uint32_t lba,
                  uint32_t count, uint8_t *dst) {
    uint8_t result = MMCE_FS_RESULT_INTERNAL;
    uint32_t received = 0;
    if (count > 0xffffu) return -30;
    if (disc_burst && handle == (disc_burst & 15u) && !((uintptr_t)dst & 3u)) {
        uint32_t n = burst_read(bus, slot, disc_burst, disc_ladder, lba, count, disc_reload, dst);
        if (!count) return n ? 0 : -30;
        lba += n; count -= n; dst += n * 2048u;
        if (!count) return 0;
    }
    if (!count) return -30;
    int e = mmce_fs_read_sectors(bus, slot, handle, lba, (uint16_t)count, MMCE_FS_SECTOR_DATA,
                                 dst, &received, &result);
    e = status(e, result);
    if (e) return e;
    return received == count * 2048u ? 0 : 0x100 | MMCE_FS_RESULT_EOF;
}

int pv2_disc_reader_read(void *ctx, uint32_t at, void *dst, uint32_t length) {
    const struct pv2_disc_reader *d = ctx;
    uint8_t *out = dst;
    while (length) {
        uint32_t lba = at / 2048u, within = at % 2048u;
        if (!within && length >= 2048u) {
            uint32_t n = length / 2048u;
            if (n > 448u) n = 448u;
            if (pv2_disc_read(d->bus, d->slot, d->handle, lba, n, out)) return -1;
            out += n * 2048u; at += n * 2048u; length -= n * 2048u;
        } else {
            uint32_t n = 2048u - within;
            if (n > length) n = length;
            if (pv2_disc_read(d->bus, d->slot, d->handle, lba, 1, d->sector)) return -1;
            for (uint32_t i = 0; i < n; ++i) out[i] = d->sector[within + i];
            out += n; at += n; length -= n;
        }
    }
    return 0;
}

int pv2_set_game_id(const sio_bus_t *bus, unsigned slot, const char *id) {
    return mmce_set_game_id(bus, slot, id) ? -1 : 0;
}

int pv2_ping(const sio_bus_t *bus, unsigned slot) {
    return mmce_control_command(bus, slot, MMCE_PING) ? -1 : 0;
}
