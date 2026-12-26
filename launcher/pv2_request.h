#ifndef PV2_REQUEST_H
#define PV2_REQUEST_H
/* Launch request from a host menu (MMCE Suite) to the patcher launcher.
 *
 * The host copies the launcher image (loader.bin, linked at
 * PV2_LAUNCHER_ADDRESS) into RAM, writes this request, flushes the I-cache and
 * jumps to PV2_LAUNCHER_ADDRESS with any stack (the launcher sets its own).
 * The launcher copies the request out before it uses that RAM and clears the
 * magic. Without a valid request it searches both MMCE roots for a CUE.
 *
 * The request shares its address with the ps1-exe-loader request
 * (PSX_LOADER_REQUEST_ADDRESS), which has no magic: a launcher started through
 * the generic EXE loader therefore ignores it. */
#include <stdint.h>

#define PV2_LAUNCHER_ADDRESS 0x801c0000u
#define PV2_LAUNCHER_LIMIT 0x801f0c00u     /* image + BSS end (exclusive) */
#define PV2_LAUNCHER_LOW 0x801bb000u       /* NOLOAD calibration buffers */
#define PV2_REQUEST_ADDRESS 0x801f8000u
#define PV2_REQUEST_MAGIC 0x52325650u      /* "PV2R" */
#define PV2_REQUEST_PATH 240u              /* = launcher NAME_CAP */

struct pv2_request {
    uint32_t magic, check;                 /* check = ~magic ^ slot */
    uint32_t slot;                         /* 0 or 1 */
    char cue[PV2_REQUEST_PATH];            /* NUL-terminated CUE path on that slot's MMCE */
};

#endif
