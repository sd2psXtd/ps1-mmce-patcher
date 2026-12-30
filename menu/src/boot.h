#ifndef BOOT_H
#define BOOT_H
#include "mmce/mcfs.h"
#include "pv2_request.h"
#define PAYLOAD_FILE "PV2PAYLD.BIN"
enum { BOOT_BAR_W = PV2_BAR_WIDTH, BOOT_BAR_H = PV2_BAR_HEIGHT };
typedef struct { uint32_t color, back, text; int x, y; } boot_bar_t;      /* on the picture that is shown */
enum { BOOT_REFUSED = -100 };           /* the console has a BIOS that the loader does not know */
/* Both return only if it did not work: the error. */
/* flags: PV2_REQUEST_CAREFUL, PV2_REQUEST_PREPARE; bar: instead of the patcher's messages */
int boot_disc(mcfs_t *fs, const char *path, uint32_t flags, void (*status)(const char *), void (*restart)(void),
              const boot_bar_t *bar);
int boot_program(mcfs_t *fs, const char *path, void (*status)(const char *));      /* status may be 0 */
#endif
