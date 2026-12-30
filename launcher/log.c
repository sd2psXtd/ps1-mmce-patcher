/* Messages on the screen (and in test builds on the card's USB serial),
 * warnings, and the stop with a reason. */
#define PV2_LOG_C
#include "launcher.h"
#include "sio/sio.h"
#ifdef PV2_TEST_SERIAL
int serial_ready;
static void serial_line(const char *s) {
    const sio_bus_t *bus = sio_bus_default();
    uint8_t r, n = 0;
    while (s[n] && n < 60u) ++n;
    if (!serial_ready || !bus || bus->select(bus->ctx, PV2_TEST_SLOT)) return;
    int e = bus->xfer(bus->ctx, 0x81, &r, 1) || bus->xfer(bus->ctx, 0x26, &r, 1) ||
            bus->xfer(bus->ctx, 0, &r, 1) || bus->xfer(bus->ctx, n, &r, 1);
    for (uint8_t i = 0; !e && i < n; ++i) e = bus->xfer(bus->ctx, (uint8_t)s[i], &r, i + 1u < n);
    bus->deselect(bus->ctx);
}
void logged_message(const char *s) { message(s); serial_line(s); }
void logged_stage(const char *s) { stage(s); serial_line(s); }
static void hex_line(char *b, const char *s, unsigned v) {
    unsigned n = 0;
    while (*s && n < 52) b[n++] = *s++;
    for (int i = 28; i >= 0; i -= 4) b[n++] = "0123456789abcdef"[(v >> i) & 15];
    b[n] = 0;
}
void logged_hex_message(const char *s, unsigned v) {
    char b[61];
    hex_line(b, s, v);
    message(b);
    serial_line(b);
}
void placement_hex(const char *s, unsigned v) {
    char b[61];
    hex_line(b, s, v);
    serial_line(b);
}
#define message logged_message
#endif

_Noreturn void die(const char *s) {
    if (preparing) back_to_host(s);
    if (BAR) { screen_bar.look.color = 0; screen_init(); }
    message("STOPPED - NO PATCH APPLIED / NOT STARTED");
    message(s);   /* reason last, so it stays visible after scrolling */
    for (;;) { }
}
const char *const warning_text[WARN_COUNT] = {
    "MODULE REFUSED (READS WILL FAIL)", "MODULE SKIPPED: ENTRY RETURNS AT ONCE", "MODULE NOT PACKED (LIMIT)",
    "MODULE LIBCRYPT CHECKS WILL FAIL: NO ROOM", "A PROGRAM ON THIS DISC CANNOT BE LOADED: NO ROOM",
    "A PROGRAM CANNOT CHANGE THE DISC: NO ROOM",
    "LIBCRYPT CHECKS WILL FAIL: NO ROOM",
    "SUBCHANNEL OVERRIDES IGNORED: OLD FIRMWARE", "GAME ID NOT SENT",
    "A DISC OF THE PLAYLIST CANNOT BE USED",
};
uint32_t warnings;
void warn(unsigned which) { warnings |= 1u << which; message(warning_text[which]); }
