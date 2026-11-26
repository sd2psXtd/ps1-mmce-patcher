#ifndef PV2_MMCE_DISC_H
#define PV2_MMCE_DISC_H
/* Launcher adapters over the ps1-mmce reference library (mmce/mmce_fs.h,
 * mmce/mmce.h): the disc image extension and two MMCE controls, with the
 * launcher's return conventions. The library applies the per-slot payload
 * rate and ACK policy (mmce_fs_set_baud / mmce_fs_set_read_ack). */
#include <stdint.h>
#include "sio/transport.h"

enum { PV2_DISC_UNSUPPORTED = 1 };

/* 0 ok (*handle set), PV2_DISC_UNSUPPORTED for a device without the disc
 * extension, <0 transport error, or 0x100 | device result code. */
int pv2_disc_open(const mc_link_t *bus, unsigned slot, const char *cue_path, uint8_t *handle);
int pv2_disc_close(const mc_link_t *bus, unsigned slot, uint8_t handle);
/* track 0: *a = first, *b = last, *lba = lead-out; else *a = type, *lba = INDEX 01. */
int pv2_disc_toc(const mc_link_t *bus, unsigned slot, uint8_t handle, uint8_t track,
                 uint8_t *a, uint8_t *b, uint32_t *lba);
/* Blocking read of count DATA sectors (2048 bytes each) at lba; 0 only when
 * every byte arrived. */
int pv2_disc_read(const mc_link_t *bus, unsigned slot, uint8_t handle, uint32_t lba,
                  uint32_t count, uint8_t *dst);

/* MMCE control 0x21 (game ID, echo verified) and 0x20 (ping): 0 ok, <0 error. */
int pv2_set_game_id(const mc_link_t *bus, unsigned slot, const char *id);
int pv2_ping(const mc_link_t *bus, unsigned slot);

/* A struct reader over the mounted disc: byte offset = lba * 2048 + n. */
struct pv2_disc_reader { const mc_link_t *bus; unsigned slot; uint8_t handle; };
int pv2_disc_reader_read(void *ctx, uint32_t at, void *dst, uint32_t length);
#endif
