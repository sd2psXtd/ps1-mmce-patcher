/* Optional synchronous libcd services; no optical-controller accesses. */
#include "pv2_stub.h"
#include "hooks.h"
#include "sdk_services.h"

/* Stubs served by this file (pv2_stub.h). */
PV2_STUB(CdControlB, cd_control_b)
PV2_STUB(CdStatus, cd_status)

int cd_control_b(uint8_t command, const uint8_t *parameter, uint8_t *result) {
    if (!cd_control(command, parameter, result)) return 0;
    return cd_sync(0, result) == 2;
}

/* What the drive said last. It says something at every sector and at the end of a read as well (Casper waits for a plain
 * 2 after CdRead), so that is the drive as it is now; the error of the last command stays until the next one. */
uint8_t cd_status(void) {
    uint8_t now[8];
    cd_make_status(now, 0);
    return now[0] | (cd_command_status() & 1u);
}

void cd_single_track_result(uint8_t *result) {
    if (!result) return;
    for (unsigned i = 0; i < 8; ++i) result[i] = 0;
    result[0] = 2;
    result[1] = 1; /* BCD first track. */
    result[2] = 1; /* BCD last track. */
}
