/* Both controller ports, read as one. */
#ifndef PADS_H
#define PADS_H
#include <stdint.h>
uint16_t pressed(void);                 /* buttons that went down (or repeat: directions) */
int pad_answers(unsigned port);         /* asks the controller in port 0 or 1 once */
int pads_held(void);                    /* something was held at the last pressed() */
int pads_fresh(void);                   /* it was not held long: the cursor may wrap around */
#endif
