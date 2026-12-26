#ifndef PV2_BURST_PROBE_H
#define PV2_BURST_PROBE_H
#include <stdint.h>
#include "sio/transport.h"
#include "payload/burst_rate.h"
/* Can this console and MMCE device use READ_SECTORS_BURST for the mounted disc
 * (payload/mmce_pipe.c, pv2_burst_step)? Reads one data sector again and again
 * at the burst rates, fastest first, and compares it with reference. The first
 * seven that are clean go to ladder (payload/burst_rate.h). A rate that fails is
 * tried again in the clock modes for a slow SCK (a wired controller on the same
 * lines). The slow end of the ladder has the mode that works with and without a
 * controller, if both do: one may be plugged in during the game.
 * Returns pv2_session.burst, or 0: the device does not know the command, a byte
 * without /ACK takes too long (MiSTer SNAC), or no rate is clean. sample: 2048
 * bytes, the word before it is changed for a moment; both word aligned. */
uint32_t probe_burst(const sio_bus_t *bus, unsigned slot, uint8_t disc, uint32_t lba, uint16_t reload,
                     const uint8_t *reference, uint8_t *sample, uint16_t ladder[BURST_LADDER]);
/* Reads DATA sectors of that disc into word aligned memory. Every sector is
 * checked; bad ones are asked for again, after repeated failures at a slower
 * rate. burst, ladder: what probe_burst found. Returns the number of good sectors from the first one on: less than
 * count if the device keeps failing (then use mmce_fs_read_sectors). count 0: only the first 256 bytes
 * of the sector, 1 if they are there. */
uint32_t burst_read(const sio_bus_t *bus, unsigned slot, uint32_t burst, const uint16_t *ladder, uint32_t lba, uint32_t count,
                    uint16_t reload, uint8_t *to);
/* Does the device make sound sectors of audio tracks (ps1-mmce-burst.md)? to: 256 bytes, word aligned, and the word before. */
int burst_sound(const sio_bus_t *bus, unsigned slot, uint32_t burst, const uint16_t *ladder, uint16_t reload, uint8_t *to);
#endif
