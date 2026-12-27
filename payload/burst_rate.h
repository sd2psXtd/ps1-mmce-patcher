/* SPDX-License-Identifier: MIT */
/* Rates of disc bursts (pv2_burst_step, launcher/burst_probe.c), fastest first,
 * as SIO0 reloads: 3 4 5 6 7 8 10 12 15 18 22 27 33 (1270 to 125 KiB/s). Slower ones
 * would not be faster than READ_SECTORS, which acknowledges every byte. */
#ifndef PV2_BURST_RATE_H
#define PV2_BURST_RATE_H
enum { BURST_RATES = 13, BURST_LADDER = 8, BURST_MISSED = 0x3000 };
/* What works on this console, fastest first, zeros at the end (probe_burst; pv2_session.ladder).
 * Low 12 bits: the reload. The others: how the card follows the clock, the request's high format
 * nibble (sd2psx doc/ps1-mmce-burst.md). With BURST_MISSED bits it sends that many bits early, for
 * the clock pulses it misses after a rest: a zero word comes before each piece, and the clock must
 * not rest within one. */
static inline unsigned burst_reload(unsigned rate) {
    unsigned reload = 3;
    while (rate--) reload += reload / 4u + (reload < 4u);
    return reload;
}
#endif
