/* Optional synchronous libcd services; no optical-controller accesses. */
#include "hooks.h"
#include "sdk_services.h"

int cd_control_b(uint8_t command, const uint8_t *parameter, uint8_t *result) {
    if (!cd_control(command, parameter, result)) return 0;
    return cd_sync(0, result) == 2;
}

uint8_t cd_status(void) { return cd_command_status(); }

void cd_single_track_result(uint8_t *result) {
    if (!result) return;
    for (unsigned i = 0; i < 8; ++i) result[i] = 0;
    result[0] = 2;
    result[1] = 1; /* BCD first track. */
    result[2] = 1; /* BCD last track. */
}
