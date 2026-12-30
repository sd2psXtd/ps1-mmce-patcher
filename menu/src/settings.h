/* The settings page. */
#ifndef SETTINGS_H
#define SETTINGS_H
#include <stdint.h>
unsigned settings_count(void);          /* rows of the page, headings too */
void settings_input(uint16_t press);    /* after the cursor has moved up or down */
void settings_draw(void);
int settings_action(void);              /* the chosen row is something to do, not a value */
#endif
