/* What the companion app has to know about this console to prepare games for it. */
#ifndef CONSOLE_H
#define CONSOLE_H
#include "mmce/mcfs.h"
void console_note(mcfs_t *fs);          /* writes it to the card, if it is not there already */
#endif
