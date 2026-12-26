/* Where the VBlank tick may use the bus (game_code): in the program, in the
 * resident, in a ROM function that returns to the program, and while the BIOS
 * waits for an event of the CD. Not in the rest of the BIOS: it may be driving
 * the memory card. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static uint32_t event_class;
static uint32_t block(uint32_t at) { assert(at == 0x8000e000u); return event_class; }
#define R32(at) block(at)
#define KEEP(v) __asm__("" : "+r"(v))
static volatile uint8_t idle_restore_point;
static int own_pc(uint32_t epc) { return epc >= 0x80006000u && epc < 0x80007000u; }
volatile uint32_t pv2_irq_save[24];
#include "game_code.inc"

static int at(uint32_t epc, uint32_t ra) { pv2_irq_save[19] = ra; return game_code(epc); }
int main(void) {
    pv2_irq_save[1] = 1;                                                /* $v0: no event */
    /* the program, in each segment; its return address does not matter */
    assert(at(0x80010000u, 0) && at(0x801fffffu, 0) && at(0x00012345u, 0xbfc01000u) && at(0xa0100000u, 0));
    assert(at(0x80006010u, 0));                                         /* the resident */
    /* the kernel in RAM: never, whoever called it */
    assert(!at(0x80001ee8u, 0x80012000u) && !at(0x000005f4u, 0x80012000u) && !at(0xa000e000u, 0x80012000u) && !at(0x80200000u, 0x80012000u));
    /* the ROM: memset for the program, but not what other parts of the BIOS called */
    assert(at(0xbfc02bb0u, 0x80012000u) && at(0xbfc02bb0u, 0x00012000u) && at(0xbfc7fffcu, 0x801f0000u));
    assert(!at(0xbfc02bb0u, 0xbfc03000u) && !at(0xbfc02bb0u, 0x80001ee8u) && !at(0xbfc02bb0u, 0x000005f4u) && !at(0xbfc02bb0u, 0));
    /* waits in the BIOS for an event of the CD, or of the card */
    pv2_irq_save[1] = 0xa000e000u & 0x8000ffffu;
    event_class = 0xf0000003u; assert(at(0x80001ee8u, 0xbfc03000u));
    event_class = 0xf4000001u; assert(!at(0x80001ee8u, 0xbfc03000u));
    pv2_irq_save[1] = 1; idle_restore_point = 1;
    assert(at(0x80001ee8u, 0));
    puts("where the tick may work: ok");
    return 0;
}
