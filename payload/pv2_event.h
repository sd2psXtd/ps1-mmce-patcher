/* BIOS B0:07 DeliverEvent(class, spec), for libcd's default callbacks
 * (v2_sdk.c, libcd/hooks.c). Inlined: each payload function is a chunk. */
#ifndef PV2_EVENT_H
#define PV2_EVENT_H
#include <stdint.h>
static inline __attribute__((always_inline)) void pv2_deliver_event(uint32_t event_class, uint32_t spec) {
    register uint32_t r4 __asm__("$4") = event_class, r5 __asm__("$5") = spec, r9 __asm__("$9") = 0x07;
    register uint32_t r2 __asm__("$2");
    __asm__ volatile("li $10,0xb0\n\tjalr $10\n\tnop" : "=r"(r2), "+r"(r4), "+r"(r5), "+r"(r9)
                     :: "$1", "$3", "$6", "$7", "$8", "$10", "$11", "$12", "$13", "$14", "$15", "$24", "$25", "$31", "memory");
    (void)r2;
}
#endif
