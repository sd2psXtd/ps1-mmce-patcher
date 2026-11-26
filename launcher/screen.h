#include <stdint.h>
void screen_init(void);
void screen_clear(void);
void message(const char *);
void hex_message(const char *,unsigned);
void digest_message(const char *,const uint8_t[32]);
