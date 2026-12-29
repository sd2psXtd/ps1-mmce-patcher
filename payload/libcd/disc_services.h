#ifndef MMCE_DISC_SERVICES_H
#define MMCE_DISC_SERVICES_H
#include <stdint.h>

/* Track positions are absolute disc LBAs, excluding the initial 150 frames.
 * The loader supplies TOC geometry from the CUE, never from a game title. */
#include "shared_config.h"
/* Replaces out (GetlocP bytes) with the device's Q when the sector has an
 * override (mmce_pipe.c). */
void pv2_subq_find(int lba, uint8_t out[8]);
extern volatile struct cd_disc_config cd_disc_config;
struct cd_file { uint8_t pos[4]; uint32_t size; char name[16]; };
struct cd_file *cd_search_file(struct cd_file *, const char *);
int cd_get_toc(uint8_t *positions);
int cd_get_toc2(int session, uint8_t *positions);
int cd_disk_ready(int mode);
int cd_mix(const uint8_t *volumes);
int cd_disc_control(uint8_t, const uint8_t *, uint8_t *);
int cd_disc_location(int lba, uint8_t out[8]);
int cd_disc_id(uint8_t out[8]);
void cd_disc_reset(void);
#endif
