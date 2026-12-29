/* libcd's own driver level (CD_cw, CD_sync ...), stream variant only.
 *
 * Sony's extended CD library (libds) is a command queue of its own on top of
 * these functions, driven from the VBlank callback; some games call one or two
 * of them directly. The launcher hooks a driver function only where kept code
 * calls it (libcd_layout.c, driver_name). libds stores its two callbacks
 * straight into the library's variables, which are the resident's too then
 * (image_facts.h, callback_slots).
 *
 * A command without waiting completes at the next interrupt, as on the drive
 * (v2_sdk.c complete_deferred): libds arms its state machine after CD_cw
 * returned. */
#include "pv2_stub.h"
#include "hooks.h"
#include "disc_services.h"
#include "sdk_stream.h"

typedef void (*pv2_cd_callback)(int, uint8_t *);
int cd_control(uint8_t cmd, const uint8_t *param, uint8_t *result);
int cd_control_f(uint8_t cmd, const uint8_t *param);
void pv2_sdk_forget(void);
void cd_stream_no_movie(void);
pv2_cd_callback pv2_cd_sync_callback(pv2_cd_callback cb);

PV2_STUB(CD_init, pv2_drv_init)
PV2_STUB(CD_initvol, pv2_drv_init_volume)
PV2_STUB(CD_cw, pv2_drv_cw)
PV2_STUB(CD_sync, cd_sync)
PV2_STUB(CD_ready, cd_ready)
PV2_STUB(CD_flush, pv2_sdk_forget)
PV2_STUB(CD_vol, pv2_drv_volume)
PV2_STUB(CD_getsector, pv2_drv_get_sector)
PV2_STUB(CD_getsector2, pv2_drv_get_sector)
PV2_STUB(CD_datasync, cd_data_sync)
PV2_STUB(CD_set_test_parmnum, pv2_drv_nothing)

/* CdInit without its default callbacks. */
int pv2_drv_init(void) {
    const int done = cd_init();
    pv2_cd_sync_callback(0);
    return done ? 0 : -1;
}
/* CD_initvol without the drive's mixer: full SPU main volume where there is none, and the SPU on. */
int pv2_drv_init_volume(void) {
    volatile uint16_t *spu = (volatile uint16_t *)0xbf801d80u;
    __asm__("" : "+r"(spu));
    if (!spu[0x1c] && !spu[0x1d]) spu[0] = spu[1] = 0x3fff;   /* current / set volume, left and right */
    spu[0x18] = spu[0x19] = 0x3fff;                           /* CD audio */
    spu[0x15] = 0xc001;                                       /* SPUCNT */
    return 0;
}
int pv2_drv_cw(uint8_t cmd, const uint8_t *param, uint8_t *result, int no_wait) {
    if (cmd == 6 || cmd == 0x1b) cd_stream_no_movie();
    /* Of the commands with a place only Setloc takes one here; CdControl has sent it before the others. The pointer that comes with
     * them may lead to anything by now (Star Wars Episode I: libds, a stack that is gone). */
    if ((unsigned)(1 << 3 | 1 << 6 | 3 << 0x15 | 1 << 0x1b) >> (cmd & 31u) & 1u) param = 0;
    if (no_wait) { cd_control_f(cmd, param); return 0; }
    return cd_control(cmd, param, result) ? 0 : -1;
}
int pv2_drv_volume(const uint8_t *volumes) { cd_mix(volumes); return 0; }
int pv2_drv_get_sector(void *destination, int words) { return cd_get_sector(destination, words) - 1; }
int pv2_drv_nothing(void) { return 0; }
