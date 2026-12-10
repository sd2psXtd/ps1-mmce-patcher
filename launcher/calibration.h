#ifndef MMCE_LAUNCH_CALIBRATION_H
#define MMCE_LAUNCH_CALIBRATION_H
#include "core.h"
#include "sio/transport.h"
/* Read-only calibration of the actual image and bus used for game reads. */
int calibrate_image(const struct reader *,const sio_bus_t *,unsigned,
                     const uint32_t positions[4],uint32_t *baud);
uint32_t next_read_baud(uint32_t baud);
#endif
