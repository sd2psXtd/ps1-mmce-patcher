/* The launcher's choice of burst rates against a link that loses a share of the pieces, by rate and clock mode. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "burst_probe.c"

static double loss[64][16];
static uint8_t sector[2048], header[15];
static unsigned at;
static uint32_t ticks;
uint32_t util_ticks32(void) { return ticks; }
bool sio_wait_status(uint32_t mask, uint32_t wanted) { (void)mask; (void)wanted; return true; }
static int bus_select(void *ctx, unsigned slot) { (void)ctx; (void)slot; at = 0; return 0; }
static void bus_deselect(void *ctx) { (void)ctx; }
static int bus_baud(void *ctx, uint16_t reload) { (void)ctx; (void)reload; return 0; }
static int bus_xfer(void *ctx, uint8_t tx, uint8_t *rx, int ack) {
    (void)ctx; (void)ack;
    *rx = at == 2 ? 0x5a : at < sizeof header ? 0 : 1;
    if (at < sizeof header) header[at] = tx;
    ++at;
    return 0;
}
int burst_rx(uint32_t *data, uint32_t bytes, uint32_t seed, unsigned speed) {
    unsigned lead = (speed & BURST_MISSED) != 0, mode = speed >> 12;
    int bad = (double)rand() / RAND_MAX < loss[speed & 0xfffu][mode];
    (void)seed;
    if (bytes != 256u + 4u * lead || (header[11] >> 4) != mode) { fputs("burst probe: wrong request\n", stderr); exit(1); }
    memcpy(data + lead, sector + header[14]++ * 256u, 256);
    if (bad) ((uint8_t *)(data + lead))[rand() % 256] ^= 1;
    ticks += 4000;
    return bad;
}
static uint16_t ladder[BURST_LADDER];
static uint32_t probe_from(unsigned rate) {
    static uint32_t sample[1 + 512];
    static const sio_bus_t bus = {.select = bus_select, .deselect = bus_deselect, .xfer = bus_xfer, .set_baud = bus_baud};
    return probe_burst(rate, &bus, 0, 1, 1000, 0x88, sector, (uint8_t *)(sample + 1), ladder);
}
static uint32_t probe(void) { return probe_from(0); }
static void all(double v) { for (unsigned r = 0; r < 64; ++r) for (unsigned m = 0; m < 16; ++m) loss[r][m] = v; }
static void die(const char *what) { fprintf(stderr, "burst probe: %s (%04x %04x %04x)\n", what, ladder[0], ladder[1], ladder[2]); exit(1); }
int main(void) {
    for (unsigned i = 0; i < sizeof sector; ++i) sector[i] = (uint8_t)rand();
    all(0);
    if (probe() != 1 || ladder[0] != 3 || ladder[1] != 4 || (ladder[6] & 0xfffu) != 10) die("a clean link");
    if (probe_from(5) != 1 || (ladder[0] & 0xfffu) != 8 || (ladder[1] & 0xfffu) != 10) die("a careful start");
    all(1);
    if (probe() || ladder[0]) die("a dead link");
    all(0);   /* the console without a controller: reload 3 only without hysteresis */
    loss[3][0] = 1; for (unsigned m = 13; m < 16; ++m) loss[3][m] = loss[4][m] = 1;
    if (probe() != 1 || ladder[0] != 0x8003 || ladder[1] != 4) die("reload 3 in its own mode");
    /* a wired controller: reload 5 loses one piece in 200 in its best mode, a quarter in another */
    unsigned best = 0;
    for (unsigned n = 0; n < 1000; ++n) {
        all(1);
        loss[5][13] = 0.25; loss[5][14] = 0.005; loss[6][13] = loss[7][13] = loss[8][13] = 0.005; loss[10][8] = loss[12][8] = loss[12][0] = 0.01;
        if (!probe()) die("no rate found");
        best += ladder[0] == 0xe005 && ladder[1] == 0xd006 && ladder[2] == 0xd007;
        for (unsigned i = 1; i < BURST_LADDER; ++i) if (ladder[i] && (ladder[i] & 0xfffu) <= (ladder[i - 1] & 0xfffu)) die("order");
    }
    if (best < 970) die("the best rate is missed too often");
    puts("burst probe tests passed");
    return 0;
}
