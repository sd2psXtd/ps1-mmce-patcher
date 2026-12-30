#ifndef MMCE_LAUNCH_CALIBRATION_H
#define MMCE_LAUNCH_CALIBRATION_H
#include "core.h"
#include "sio/transport.h"
/* Read-only calibration of the actual image and bus used for game reads: the fastest rate for
 * acknowledged bytes. It reads the four places as they come (disc bursts included) and then
 * compares them without bursts, which are off afterwards. checked: disc bursts are on, so what it
 * reads first has check sums; without them it reads the places twice. */
int calibrate_image(uint32_t rate, const struct reader *,const sio_bus_t *,unsigned,
                     const uint32_t positions[4],int checked,uint32_t *baud);
/* Ends whatever the card still does; 0 once it is idle, an error after about 10 s. */
int mmce_settle(const sio_bus_t *,unsigned);
uint32_t next_read_baud(uint32_t baud);
#endif
