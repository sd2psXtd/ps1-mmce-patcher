/* What the card does between two pictures. */
#ifndef WORK_H
#define WORK_H
#include <stdint.h>
void work(uint32_t until);              /* until: in util_ticks32() time; at least one step */
#endif
