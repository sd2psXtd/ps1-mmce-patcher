/* SPDX-License-Identifier: MIT
 * Kernel installer for stub modules (kinstall.c): fixed layout shared by the
 * launcher (writes the blob, its parameters and the cell) and the payload
 * (publishes whether a started module may return to the serving resident). */
#ifndef PV2_KINSTALL_H
#define PV2_KINSTALL_H
#include <stdint.h>
/* Reserved kernel RAM [PV2_KI_BASE, 0x80010000), cut from every image's kernel
 * RAM: the blob (code, then ki_params), and the cell at its top. */
#define PV2_KI_BASE 0x8000f200u   /* 3.5 KiB: ~3 KiB code, ki_params, the cell */
#define PV2_KI_CELL 0x8000fff8u    /* [0] installer entry (launcher), [1] module may return (resident) */
#define PV2_KI_SEGS 8u             /* = launcher MODULE_SEGS (pack segment blob) */
#define PV2_KI_ENTRIES 16u         /* = PV2_REDIRECTS */
struct pv2_ki_entry { uint32_t pack_offset, config_off, session_off; };   /* pack_offset 0 + config_off 0: none */
struct pv2_ki_params {
    uint32_t slot, pack_fd;
    uint32_t vector[4];            /* exception vector (0x80000080) the launcher found; [0] 0 = leave */
    uint32_t config[5], session[4];   /* per-boot values copied into the segments (mmce_config, pv2_session) */
    struct pv2_ki_entry e[PV2_KI_ENTRIES];
};
#endif
