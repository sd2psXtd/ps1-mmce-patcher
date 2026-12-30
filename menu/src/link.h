#ifndef LINK_H
#define LINK_H
/* Files over a link that protects nothing: the bytes of a file have no checksum on their way
 * (ps1-mmce-fs.md), and what the wiring takes differs from console to console; a wired controller costs
 * more than half of the speed. So the speed is measured, what is written is read again, and what has no
 * checksum of its own is read twice. */
#include "mmce/mcfs.h"
#include <stdint.h>
/* The fastest speed at which the start of this file comes back right for so many KiB. No such file: the
 * standard speed. */
int link_measure(mcfs_t *fs, const char *path, unsigned kib);
int link_slower(mcfs_t *fs);            /* 0: it is the standard speed already */
/* 0: the file is exactly this; MMCE_FS_REPLY: it is not; or an error */
int file_same(mcfs_t *fs, const char *path, const void *data, uint32_t bytes);
int file_read(mcfs_t *fs, const char *path, void *to, uint32_t room, uint32_t *bytes);
/* a new file takes the place of the old one when it is whole */
int file_write(mcfs_t *fs, const char *path, const void *data, uint32_t bytes);
#endif
