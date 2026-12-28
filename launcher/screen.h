#include <stdint.h>
#include "pv2_request.h"
void screen_init(void);
void screen_mode(uint32_t pal);
void screen_clear(void);
void message(const char *);
void hex_message(const char *,unsigned);
/* A message that also says below the bar what is being done. */
void stage(const char *);
/* Instead of the text (pv2_request.h, PV2_REQUEST_BAR): every message moves a bar on, towards screen_bar.limit. */
enum { SCREEN_BAR = PV2_BAR_WIDTH << 8 };
extern struct screen_bar { struct pv2_bar look; int32_t limit, now; } screen_bar;
/* Only the bar moves. */
void screen_step(void);
/* A share of what is left of it is for what comes next: one of `parts` equal ones. */
void screen_bar_part(uint32_t parts);
void digest_message(const char *,const uint8_t[32]);
#ifdef PV2_TEST_CUE   /* started without a host menu: never a bar, and no room for one beside the messages on the card */
#define BAR 0u
#else
#define BAR screen_bar.look.color
#endif
