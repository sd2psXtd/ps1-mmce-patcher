#ifndef MMCE_DISC_SERVICES_H
#define MMCE_DISC_SERVICES_H
#include <stdint.h>

#define CD_DISC_MAGIC UINT32_C(0x3144434d)
#define CD_DISC_TRACKS 99
/* Track positions are absolute disc LBAs, excluding the initial 150 frames.
 * The loader supplies TOC geometry from the CUE, never from a game title. */
struct cd_disc_config {
    uint32_t magic;
    uint32_t scratch, scratch_capacity;
    /* pv2_subq_find's address (own chunk, placed only for a disc with overrides) */
    uintptr_t subq_find;
    /* From here on it tells of the disc: a change of the disc replaces it (struct pv2_disc_record). */
    uint32_t count, lead_out, data_sectors;
    uint8_t region[4];
    /* Subchannel Q overrides (LibCrypt, the image's Q table): first and last
     * overridden LBA; a GetlocP inside that range asks the device
     * (GET_SUBQ_AT). */
    uint32_t subq_first, subq_last;
    /* Last: the launcher leaves out what the disc does not have (pv2_payload_tracks). */
    uint32_t track_lba[CD_DISC_TRACKS];
};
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
