/* SPDX-License-Identifier: MIT */
#ifndef CRASH_MMCE_TRANSPORT_H
#define CRASH_MMCE_TRANSPORT_H
#include <stdint.h>
#include "sio/transport.h"
extern volatile uint32_t mmce_baud,mmce_ack;
/* No transaction was selected and no bytes transferred; a poll may defer. */
enum { CRASH_MMCE_BUSY = -16, CRASH_MMCE_PENDING = 0 };
/* The loader supplies an already open MFS1 file handle. No open/close or card
 * switching is performed. This is a byte-addressed backing image, not an OS FD.
 * Call only in foreground code, never an interrupt/callback or active SIO use.
 * Reads are synchronous and briefly suspend CPU interrupts for bus ownership. */
/* Caller-owned bus variant performs no hardware/interrupt management. */
int crash_mmce_read_at_bus(const sio_bus_t *bus, unsigned slot, uint8_t fd,
                           uint32_t offset, void *destination, uint32_t length);
int crash_mmce_read_at(unsigned slot, uint8_t fd, uint32_t offset,
                       void *destination, uint32_t length);
/* Cooperative variant returns completed byte count, zero for pending, or an
 * error. Reuse identical offset/destination while pending; length may increase
 * for a blocking wait. Cancel discards a request and defers device abort. */
int crash_mmce_read_step(unsigned slot, uint8_t fd, uint32_t offset, void *destination, uint32_t length, int blocking);
int crash_mmce_read_step_bus(const sio_bus_t *, unsigned, uint8_t, uint32_t, void *, uint32_t);
/* Submit seek/read metadata only; never receive payload into destination.
 * The device can fetch bytes while the game runs between foreground polls. */
int crash_mmce_prefetch(unsigned, uint8_t, uint32_t, void *, uint32_t);
int crash_mmce_prepare_read_bus(const sio_bus_t *, unsigned, uint8_t, uint32_t, void *, uint32_t);
void crash_mmce_cancel_read(void);
const sio_bus_t *crash_mmce_bus(void);
/* PV2_DEBUG_MORE: events of the stream. Together, because each variable of its own is one of the PV2_MAX_CHUNKS chunks. */
struct pv2_dbg_stream { uint32_t ready_fired, get_words, unannounced, get_refused, last_cb, last_ev; };
extern volatile struct pv2_dbg_stream pv2_dbg_stream;

#endif
