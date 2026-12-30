/* Reading both pads, directions that repeat while they are held. Needs the SIO bus (app.h). */
#include "pads.h"
#include "app.h"

enum {
    PAD_RELOAD = 0x88,                  /* the standard speed of the port */
    REPLY_MIN = 5,
    REPLY_MAX = 9,
    STICK_LOW = 0x30,
    STICK_HIGH = 0xd0,
    ID_MOUSE = 1,
    ID_STICKS = 5,
    ID_ANALOG = 7,
    REPEAT_AFTER = 20,                  /* pictures */
    REPEAT_FAST_AFTER = 80,
    REPEAT_SLOW = 5,
    REPEAT_FAST = 2
};
static uint16_t held_before;
static unsigned held_for;

/* The bytes of a reply, from its second one; 0: nothing there. */
static unsigned reply_length(uint8_t id) {
    if (id == 0xff) return 0;
    const unsigned n = 3u + 2u * (id & 15u);
    if (n > REPLY_MAX) return REPLY_MAX;
    return n < REPLY_MIN ? REPLY_MIN : n;
}

/* The left stick as directions. */
static uint16_t stick(uint8_t x, uint8_t y) {
    uint16_t held = 0;
    if (x < STICK_LOW) held |= LEFT;
    if (x > STICK_HIGH) held |= RIGHT;
    if (y < STICK_LOW) held |= UP;
    if (y > STICK_HIGH) held |= DOWN;
    return held;
}

/* Asks a controller; the bytes of its reply, 0: there was none. */
static unsigned ask(unsigned port, uint8_t reply[REPLY_MAX]) {
    static const uint8_t request[REPLY_MIN] = {1, 0x42, 0, 0, 0};
    if (bus->set_baud(bus->ctx, PAD_RELOAD)) return 0;
    int error = bus->select(bus->ctx, port);
    unsigned bytes = REPLY_MIN;
    for (unsigned i = 0; !error && i < bytes; ++i) {
        error = bus->xfer(bus->ctx, i < REPLY_MIN ? request[i] : 0, &reply[i], 1);
        if (i == 1 && !error) bytes = reply_length(reply[1]);
        if (error && i + 1 == bytes) error = 0;             /* no acknowledge after the last byte */
    }
    bus->deselect(bus->ctx);
    return error || !bytes || reply[2] != 0x5a ? 0 : bytes;
}

int pad_answers(unsigned port) {
    uint8_t reply[REPLY_MAX];
    return ask(port, reply) != 0;
}

/* The buttons that are held; the left stick counts as directions. */
static uint16_t pad(unsigned port) {
    uint8_t reply[REPLY_MAX] = {0xff, 0xff, 0xff, 0xff, 0xff, 0x80, 0x80, 0x80, 0x80};
    if (!ask(port, reply)) return 0;
    const unsigned id = reply[1] >> 4;
    if (id == ID_MOUSE) return 0;
    uint16_t held = (uint16_t)~(reply[3] | reply[4] << 8);
    if (id == ID_ANALOG || id == ID_STICKS) held |= stick(reply[7], reply[8]);
    return held;
}

uint16_t pressed(void) {
    uint16_t held = pad(0) | pad(1);
    if ((held & (L2 | R2)) == (L2 | R2)) held = 0;          /* a video adapter's menu is open (PS1Digital) */
    if ((held & (UP | DOWN)) == (UP | DOWN)) held &= (uint16_t)~(UP | DOWN);
    if ((held & (LEFT | RIGHT)) == (LEFT | RIGHT)) held &= (uint16_t)~(LEFT | RIGHT);
    uint16_t press = held & (uint16_t)~held_before;
    held_for = held == held_before ? held_for + 1 : 0;
    const uint16_t repeats = held & (UP | DOWN | LEFT | RIGHT);
    if (repeats && held_for > REPEAT_AFTER) {
        const unsigned every = held_for > REPEAT_FAST_AFTER ? REPEAT_FAST : REPEAT_SLOW;
        if (held_for % every == 0) press |= repeats;
    }
    held_before = held;
    return press;
}

int pads_held(void) { return held_before != 0; }
int pads_fresh(void) { return held_for < 2; }
