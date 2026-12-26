#ifndef BOOT_H
#define BOOT_H
#include "mmce/mcfs.h"
#define PAYLOAD_FILE "PV2PAYLD.BIN"
/* Both return only if it did not work: the error. */
int boot_disc(mcfs_t *fs, const char *path, void (*status)(const char *), void (*restart)(void));
int boot_program(mcfs_t *fs, const char *path, void (*status)(const char *));
#endif
