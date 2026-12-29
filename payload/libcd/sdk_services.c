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

#ifndef MMCE_STREAM
CD_STATUS_FUNCTION(&cd_state.remaining)
#endif

void cd_single_track_result(uint8_t *result) {
    if (!result) return;
    for (unsigned i = 0; i < 8; ++i) result[i] = 0;
    result[0] = 2;
    result[1] = 1; /* BCD first track. */
    result[2] = 1; /* BCD last track. */
}
