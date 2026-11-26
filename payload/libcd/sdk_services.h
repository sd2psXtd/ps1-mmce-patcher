#ifndef MMCE_SDK_SERVICES_H
#define MMCE_SDK_SERVICES_H
#include <stdint.h>

int cd_control_b(uint8_t command, const uint8_t *parameter, uint8_t *result);
uint8_t cd_status(void);

/* Internal hooks interface: inspect status without consuming CdSync state. */
uint8_t cd_command_status(void);

/* CdlGetTN response for a mounted image with exactly one data track. */
void cd_single_track_result(uint8_t *result);
#endif
