/* MMCE files and image blobs, and the payload file PV2PAYLD.BIN. */
#include "launcher.h"
int read_file(void *context, uint32_t at, void *dst, uint32_t length) {
    struct file *f = context; uint64_t pos = 0; uint8_t result = 0xff;
    int e = mmce_fs_seek_file(f->bus, f->slot, f->fd, at, 0, &pos, &result);
    if (e || result || pos != at) return -1;
    for (uint8_t *to = dst; length;) {   /* a request of the MMCE is 1 MiB at most */
        uint32_t n = length < 0x80000u ? length : 0x80000u, got = 0;
        e = mmce_fs_read_file(f->bus, f->slot, f->fd, to, n, &got, &result);
        if (e || (result != MMCE_FS_RESULT_OK && result != MMCE_FS_RESULT_EOF) || got != n) return -1;
        to += n; length -= n;
    }
    return 0;
}
EARLY int file_size(struct file *f, uint32_t *size) {
    uint64_t pos = 0; uint8_t r = 0xff;
    if (mmce_fs_seek_file(f->bus, f->slot, f->fd, 0, 2, &pos, &r) || r || pos > UINT32_MAX) return -1;
    *size = (uint32_t)pos; return 0;
}
int close_file(struct file *f) {
    uint8_t r = 0xff; return mmce_fs_close_file(f->bus, f->slot, f->fd, &r) || r ? -1 : 0;
}
/* Payload bytes are not part of the launcher image: PV2PAYLD.BIN (payload/
 * build.py) sits at the root of the card holding the CUE (the MMCE Suite
 * keeps it there). Each of its parts (the payload variants, the module starter) is read when it is
 * needed first, compared with the sums of this build, and stays below the pack's buffers, so that
 * a resident costs no card access. A program that needs that room (take_payload_room) takes it, and
 * from then on the chunks come from the file, straight to their places; so they do if the copy in
 * RAM is not what it was. */
const char payload_name[] = "PV2PAYLD.BIN";
static const sio_bus_t *payload_bus;
static unsigned payload_slot;
#define PAYLOAD_RAM ((uint8_t *)(uintptr_t)(PACK_BUFFERS - ((payload_size + 2047u) & ~2047u)))
static int payload_room = 1;           /* PAYLOAD_RAM is free or holds parts */
static uint32_t payload_read;          /* bit n: part n is in PAYLOAD_RAM */
static uint32_t payload_checked;       /* bit n: part n in the file is this build's */
static const uint8_t *payload_bytes;   /* byte 0 of the file, as far as a copy is in RAM (struct file without a bus) */
static uint32_t part_bytes(unsigned part) { return payload_part[part + 1u] - payload_part[part]; }
static int part_sums(unsigned part, const uint32_t sum[2]) {
    return sum[0] == payload_part_sum[part][0] && sum[1] == payload_part_sum[part][1];
}
static int part_in_ram(unsigned part) {
    uint32_t sum[2];
    if (!payload_room || !(payload_read >> part & 1u)) return 0;
    sum_words(PAYLOAD_RAM + payload_part[part], part_bytes(part), sum);
    return part_sums(part, sum);
}
#ifdef PV2_TEST_PAYLOAD_RAM
/* Test builds only: the EXE also carries the payload file at this address;
 * if it is this build's, it is written to the card first. */
static void install_test_payload(const sio_bus_t *bus, unsigned slot) {
    const uint8_t *blob = (const uint8_t *)(uintptr_t)PV2_TEST_PAYLOAD_RAM;
    uint8_t fd = 0, result = 0xff;
    uint32_t sum[2];
    sum_words(blob, payload_size, sum);
    if (sum[0] != payload_sum[0] || sum[1] != payload_sum[1]) { message("TEST PAYLOAD: NOT THIS BUILD"); return; }
    int oe = 0;
    for (unsigned tries = 0; tries < 5; ++tries) {
        result = 0xff;
        oe = mmce_fs_open_file(bus, slot, 0x19, payload_name, &fd, &result);
        if (!oe && !result) break;
        if (bus->wait_us) bus->wait_us(bus->ctx, 200000);
        (void)mmce_fs_abort(bus, slot);
    }
    if (oe || result) {
        hex_message("TEST PAYLOAD: OPEN FAILED ", ((uint32_t)(oe & 0xffff) << 16) | result);
        return;
    }
    for (uint32_t at = 0; at < payload_size;) {
        uint32_t n = payload_size - at < 2048u ? payload_size - at : 2048u, written = 0;
        if (mmce_fs_write_file(bus, slot, fd, blob + at, n, &written, &result) || result || written != n) {
            message("TEST PAYLOAD: WRITE FAILED"); break;
        }
        at += n;
    }
    struct file f = {bus, slot, fd};
    (void)close_file(&f);
    message("TEST PAYLOAD WRITTEN");
}
#endif
EARLY void check_payload_file(const sio_bus_t *bus, unsigned slot) {
    struct file f = {bus, slot, 0}; uint8_t result = 0xff; uint32_t size = 0;
#ifdef PV2_TEST_PAYLOAD_RAM
    install_test_payload(bus, slot);
#endif
    if (mmce_fs_open_file(bus, slot, 0, payload_name, &f.fd, &result) || result) die(ONCE("PV2PAYLD.BIN NOT FOUND AT CARD ROOT"));
    if (file_size(&f, &size) || size != payload_size) die(ONCE("PV2PAYLD.BIN IS FROM ANOTHER BUILD"));
    if (close_file(&f)) die(ONCE("PV2PAYLD.BIN CLOSE FAILED"));
    payload_bus = bus; payload_slot = slot;
}
int open_payload(struct file *f, unsigned part) {
    const uint32_t at = payload_part[part], n = part_bytes(part);
    uint8_t result = 0xff;
    payload_bytes = PAYLOAD_RAM;
    f->bus = 0;
    if (part_in_ram(part)) return 0;
    if (!payload_bus || mmce_fs_open_file(payload_bus, payload_slot, 0, payload_name, &f->fd, &result) || result) return -1;
    f->bus = payload_bus; f->slot = payload_slot;
    if (payload_room) {
        payload_read |= 1u << part;
        if (!read_file(f, at, PAYLOAD_RAM + at, n) && part_in_ram(part)) { payload_checked |= 1u << part; (void)close_payload(f); f->bus = 0; return 0; }
        payload_read &= ~(1u << part);
    }
    if (!(payload_checked >> part & 1u)) {   /* in small pieces: there is no room for all of it */
        uint32_t sum[2] = SUM_START(n);
        for (uint32_t done = 0, now; done < n; done += now) {
            now = n - done < 2048u ? n - done : 2048u;
            if (read_file(f, at + done, disc.sector, now)) return -1;
            sum_more(disc.sector, now, sum);
        }
        if (!part_sums(part, sum)) die("PV2PAYLD.BIN IS FROM ANOTHER BUILD");
        payload_checked |= 1u << part;
    }
    return 0;
}
/* Its bytes at..at+n into room at once; read_payload then takes them from there. */
int payload_ahead(struct file *f, uint32_t at, uint8_t *room, uint32_t n) {
    if (!f->bus) return 0;
    if (read_file(f, at, room, n) || close_file(f)) return -1;
    f->bus = 0; payload_bytes = room - at;
    return 0;
}
int read_payload(void *file, uint32_t at, uint8_t *to, uint32_t n) {
    if (((struct file *)file)->bus) return read_file(file, at, to, n);
    for (const uint8_t *from = payload_bytes + at, *end = from + n; from < end;) *to++ = *from++;
    return 0;
}
int close_payload(struct file *f) { return f->bus ? close_file(f) : 0; }
void take_payload_room(struct pv2_range r) {
    if (r.end > (uintptr_t)PAYLOAD_RAM && r.start < PACK_BUFFERS) payload_room = 0;
}
/* 0 open, 1 the device has no blob views (OPEN_DISC_BLOB unknown), -1 error. */
int no_blob_views;
int open_blob(const char tag[4], uint8_t access, uint8_t *fd) {
    uint8_t result = 0xff;
    int e = mmce_fs_open_disc_blob(g.bus, g.slot, disc_handle, tag, access, fd, &result);
    if (e == MMCE_FS_UNSUPPORTED) return 1;
    return e || result ? -1 : 0;
}
uint32_t write_fail;   /* error << 16 | result << 8 | written & 0xff of the last failed write */
int write_all(uint8_t fd, const uint8_t *data, uint32_t bytes) {
    while (bytes) {
        uint32_t n = bytes > 4096 ? 4096 : bytes, written = 0; uint8_t result = 0xff;
        int e = mmce_fs_write_file(g.bus, g.slot, fd, data, n, &written, &result);
        if (e || result || written != n) {
            write_fail = ((uint32_t)(e & 0xffff) << 16) | ((uint32_t)result << 8) | (written & 0xffu);
            return -1;
        }
        data += n; bytes -= n;
    }
    return 0;
}
