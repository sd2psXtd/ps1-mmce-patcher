#ifndef PV2_MMCE_DISC_H
#define PV2_MMCE_DISC_H
/* Launcher adapters over the ps1-mmce reference library (mmce/mmce_fs.h,
 * mmce/mmce.h): the experimental disc image commands and two MMCE controls, with the
 * launcher's return conventions. The library applies the per-slot payload
 * rate and ACK policy (mmce_fs_set_baud / mmce_fs_set_read_ack). */
#include <stdint.h>
#include "sio/transport.h"

enum { PV2_DISC_UNSUPPORTED = 1 };

/* 0 ok (*handle set), PV2_DISC_UNSUPPORTED for a device without the
 * experimental disc commands, <0 transport error, or 0x100 | device result code. */
int pv2_disc_open(const sio_bus_t *bus, unsigned slot, const char *image_path, uint8_t *handle);
int pv2_disc_close(const sio_bus_t *bus, unsigned slot, uint8_t handle);
/* Another disc of the playlist (number from 1), handles and views stay. Results as pv2_disc_open. */
int pv2_disc_change(const sio_bus_t *bus, unsigned slot, uint8_t handle, uint8_t number);
/* track 0: *a = first, *b = last, *lba = lead-out; else *a = type, *lba = INDEX 01. */
int pv2_disc_toc(const sio_bus_t *bus, unsigned slot, uint8_t handle, uint8_t track,
                 uint8_t *a, uint8_t *b, uint32_t *lba);
/* Subchannel Q override entry index (GET_SUBQ): 0 with *lba / q[10] set, or
 * nonzero; *count is the disc's entry count (0 when the device has no
 * override file or no GET_SUBQ). */
int pv2_disc_subq(const sio_bus_t *bus, unsigned slot, uint8_t handle, uint16_t index,
                  uint32_t *lba, uint8_t q[10], uint16_t *count);
/* From now on pv2_disc_read reads this disc in checked bursts (burst_probe.h)
 * where it can. burst: what probe_burst returned; 0: never (default). reload: the calibrated rate. */
void pv2_disc_use_bursts(uint32_t burst, const uint16_t *ladder, uint16_t reload);
/* Blocking read of count DATA sectors (2048 bytes each) at lba; 0 only when
 * every byte arrived. count 0: the first 256 bytes of the sector, only with bursts. */
int pv2_disc_read(const sio_bus_t *bus, unsigned slot, uint8_t handle, uint32_t lba,
                  uint32_t count, uint8_t *dst);

/* MMCE control 0x21 (game ID, echo verified) and 0x20 (ping): 0 ok, <0 error. */
int pv2_set_game_id(const sio_bus_t *bus, unsigned slot, const char *id);
int pv2_ping(const sio_bus_t *bus, unsigned slot);

/* A struct reader over the mounted disc: byte offset = lba * 2048 + n. */
struct pv2_disc_reader { const sio_bus_t *bus; unsigned slot; uint8_t handle; uint8_t *sector; };   /* sector: 2048 bytes, for parts of one */
int pv2_disc_reader_read(void *ctx, uint32_t at, void *dst, uint32_t length);
#endif
