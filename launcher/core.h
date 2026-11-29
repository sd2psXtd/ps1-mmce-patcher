#ifndef MMCE_LAUNCH_CORE_H
#define MMCE_LAUNCH_CORE_H
#include <stdint.h>
#include <stddef.h>
#define NAME_CAP 240
struct cue_image { char path[NAME_CAP]; uint32_t stride, offset; };
struct extent { uint32_t lba, size; };
typedef int (*read_at_fn)(void *, uint32_t, void *, uint32_t);
struct reader { read_at_fn read; void *ctx; uint32_t size; };
struct iso { struct reader image; uint32_t stride, offset; uint8_t sector[2048]; };
struct sha256 { uint32_t h[8]; uint64_t bytes; uint8_t block[64]; unsigned used; };
struct call_patch { uint32_t address, before, after; };
struct literal { uint32_t address, value; };
struct target { const char *id; uint8_t sha[32]; uint32_t file_size, base, size, entry, start, end, config, baud, ack;
 const uint8_t *payload; uint32_t payload_size;
 const struct call_patch *calls; uint32_t call_count;
 const struct literal *literals; uint32_t literal_count;
 const struct call_patch *veneers; uint32_t veneer_count;
};
/* KUSEG-linked EXEs (base 0x00010000-0x001fffff: same RAM) are normalised to
 * their KSEG0 alias for loading and analysis; kuseg records it (the game
 * starts at its linked KUSEG entry). */
struct exe_header { uint32_t entry,gp,base,size,bss,bss_size,stack,kuseg; };
int cue_parse(const char *,struct cue_image *);
int path_safe(const char *);
int iso_find(struct iso *, const char *, struct extent *);
int iso_read(struct iso *,struct extent,uint32_t,void *,uint32_t);
int boot_parse(const char *,char *,size_t);
void sha_init(struct sha256 *);
void sha_update(struct sha256 *,const void *,size_t);
void sha_final(struct sha256 *,uint8_t[32]);
int exe_header_parse(const uint8_t *,uint32_t,struct exe_header *);
/* Validate a boot EXE and return its direct or staging address in load.
 * The caller supplies the complete PS-X EXE header. */
int pv2_boot_header_parse(const uint8_t *, uint32_t file_size, struct exe_header *, uint32_t *load);
int apply_target(const struct target *,uint8_t *,const struct exe_header *,unsigned,uint8_t,uint32_t,uint32_t,uint32_t,uint32_t);
uint32_t le32(const uint8_t *);
#endif
