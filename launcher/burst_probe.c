#include "burst_probe.h"
#include "sio/registers.h"
#include "sio/sio.h"
#include "util/time.h"

enum { PIECE = 256, PIECES = 2048 / PIECE, ROUNDS = 8, SEED = 0x31425344,
       PIECE_TICKS = 4 * 4234 /* 4 ms per 256 bytes; at the slowest rate they take 2.1 */,
       TOO_SLOW = 100 * 4234 /* a MiSTer SNAC port: 1.8 ms per byte without /ACK */, NO_BURSTS = -2 };
/* Where to read and how. reload: of the acknowledged bytes; way: the ladder entry for the bursts (burst_rate.h). */
struct source { const sio_bus_t *bus; unsigned slot; uint8_t disc; uint16_t reload; unsigned way, piece, format; };   /* format: 0 DATA, 1 RAW_NOSYNC (one piece only) */
int burst_rx(uint32_t *data, uint32_t bytes, uint32_t seed, unsigned speed);

/* `count` sectors from `lba`, the first one from piece `at` on, in one request; 0: one piece.
 * Returns the pieces received, 0 if the device is busy, -1 after an error, or
 * NO_BURSTS: this device or console cannot do it at any rate. With `bad` it
 * counts pieces with wrong sums there and goes on, without it ends before one
 * (-1 if it is the first). */
static int read_pieces(const struct source *s, uint32_t lba, unsigned at, unsigned count, uint8_t *to, unsigned *bad) {
    const sio_bus_t *bus = s->bus;
    /* a5: short /ACK delay, up to reload 0x20 (begin_transaction) */
    const uint8_t bytes[14] = {0x81, 0x28, 0x18, s->reload <= 0x20 ? 0xa5 : 0, s->disc, (uint8_t)(lba >> 24), (uint8_t)(lba >> 16), (uint8_t)(lba >> 8),
                               (uint8_t)lba, (uint8_t)(count >> 8), (uint8_t)(count + !count), (uint8_t)((s->way >> 8 & 0xf0u) | s->format), (uint8_t)(s->piece >> 8), (uint8_t)s->piece};
    unsigned per_sector = 2048u / s->piece, all = count ? count * per_sector - at : 1u;
    uint8_t reply = 0;
    int received = -1;
    if (bus->select(bus->ctx, s->slot)) return -1;
    for (unsigned i = 0; i < sizeof bytes; ++i) {
        if (i == 3 && bus->set_baud(bus->ctx, s->reload)) goto out;
        if (bus->xfer(bus->ctx, bytes[i], &reply, 1) || (i == 2 ? reply != 0x5a : i > 2 && reply)) {
            if (i == 3 && reply == 0xff) received = NO_BURSTS;
            goto out;
        }
    }
    if (bus->xfer(bus->ctx, (uint8_t)at, &reply, 1) || reply) goto out;
    received = 0;
    while ((unsigned)received < all) {
        uint32_t started, piece = at % per_sector;
        if (bus->xfer(bus->ctx, 0, &reply, 1)) { received = -1; break; }
        if (reply != 1) { if (reply != 0xf0) received = -1; break; }
        unsigned lead = (s->way & BURST_MISSED) != 0;   /* a zero word first */
        uint32_t *data = (uint32_t *)(void *)(to + at * s->piece) - lead, before = *data;
        started = util_ticks32();
        int wrong = burst_rx(data, s->piece + 4u * lead,
                             SEED ^ ((lba + at / per_sector) | piece << 20 | s->format << 26 | (uint32_t)s->disc << 28), s->way);
        started = util_ticks32() - started;
        if (lead) *data = before;
        if (started > TOO_SLOW) { received = NO_BURSTS; break; }
        if (started > PIECE_TICKS * (s->piece / 256u) || !sio_wait_status(SIO_STAT_ACK_LOW, 0)) { received = -1; break; }
        if (wrong && !bad) { if (!received) received = -1; break; }
        if (wrong) ++*bad;
        ++at; ++received;
    }
out:
    bus->deselect(bus->ctx);
    return received;
}

/* A rate goes on the list with the clock mode that lost the fewest pieces, if that is no more than one of sixteen:
 * the payload copes with more, and the best rate must not be lost for the whole game to one piece. The first one
 * found is what the game will use, so it is tried longer; the others are a reserve. */
uint32_t probe_burst(const sio_bus_t *bus, unsigned slot, uint8_t disc, uint32_t lba, uint16_t reload,
                     const uint8_t *reference, uint8_t *sample, uint16_t ladder[BURST_LADDER]) {
    static const uint8_t modes[2][6] = {{0, 8, 12, 13, 14, 15}, {8, 0, 12, 13, 14, 15}};
    unsigned found = 0;
    for (unsigned i = 0; i < BURST_LADDER; ++i) ladder[i] = 0;
    if (!bus->set_baud || disc > 15u) return 0;   /* the payload keeps the handle in 4 bits */
    for (unsigned rate = 0; rate < BURST_RATES && found < BURST_LADDER - 1u; ++rate) {
        const unsigned rounds = found ? 2u : ROUNDS;
        unsigned least = rounds * PIECES / 16u + 1u;
        for (unsigned mode = 0; mode < sizeof modes[0] && least; ++mode) {
            const struct source from = {bus, slot, disc, reload,
                                        burst_reload(rate) | (unsigned)modes[found && rate >= 6u][mode] << 12, PIECE, 0};
            unsigned bad = 0;
            for (unsigned round = 0; round < rounds && bad < least; ++round) {
                const unsigned before = bad, limit = least < round + 2u ? least : round + 2u;
                for (unsigned at = 0, busy = 0; at < PIECES && bad < limit;) {
                    int n = read_pieces(&from, lba, at, 1, sample, &bad);
                    if (n == NO_BURSTS || (!n && ++busy > 2000u)) return 0;
                    if (n < 0) ++bad; else at += (unsigned)n;
                }
                if (bad >= limit) bad = least;
                for (unsigned i = 0; i < 2048u && bad == before; ++i) if (sample[i] != reference[i]) return 0;   /* the checksum missed it */
            }
            if (bad < least) { least = bad; ladder[found] = (uint16_t)from.way; }
        }
        found += ladder[found] != 0;
    }
    return found ? disc : 0;
}

uint32_t burst_read(const sio_bus_t *bus, unsigned slot, uint32_t burst, const uint16_t *ladder, uint32_t lba, uint32_t count,
                    uint16_t reload, uint8_t *to) {
    struct source from = {bus, slot, (uint8_t)(burst & 15u), reload, 0, count ? 2048 : PIECE, 0};
    unsigned failed = 0, busy = 0;
    uint32_t done = 0;
    while (done < count + !count && (from.way = ladder[(burst >> 14) + failed / 4u]) && busy < 5000u) {
        uint32_t n = count - done < 16u ? count - done : 16u;
        int got = read_pieces(&from, lba + done, 0, n, to + done * 2048u, 0);
        if (got < 0) ++failed;
        else if (!got) ++busy;
        else { done += (uint32_t)got; busy = 0; if (failed) --failed; }
    }
    return done;
}

int burst_sound(const sio_bus_t *bus, unsigned slot, uint32_t burst, const uint16_t *ladder, uint16_t reload, uint8_t *to) {
    struct source from = {bus, slot, (uint8_t)(burst & 15u), reload, 0, PIECE, 1};
    unsigned failed = 0, busy = 0;
    while (failed < 8u && busy < 5000u) {   /* older firmware refuses it */
        from.way = ladder[burst >> 14];
        const int got = read_pieces(&from, 0x60000, 0, 0, to, 0);
        if (got > 0) return to[6] == 0x64 && to[7] == 1;   /* the first sectors of the disc are data: silent, but a sound sector */
        if (got < 0) ++failed; else ++busy;
    }
    return 0;
}
