#ifndef MMCE_SDK_STREAM_H
#define MMCE_SDK_STREAM_H
#include <stdint.h>
typedef void (*cd_stream_callback_t)(int, uint8_t *);
typedef void (*cd_stream_data_callback_t)(void);
/* Image/profile data only. Pointer fields are 32 bits in the guest ABI. */
#include "shared_config.h"
extern volatile struct cd_stream_config cd_stream_config;
void cd_overlay_check(uint32_t callback);
void cd_stream_late(void);   /* a command that nobody waits for: a read after it begins later */
int cd_stream_mdec(int held);
int cd_stream_pace(unsigned since, uint32_t works, uint32_t frame);
int cd_stream_skip(void);
int cd_stream_sound(unsigned have);
int cd_stream_music(unsigned have, unsigned budget);   /* the same, and audio tracks */
/* -1 means this command is not owned by the streaming service. */
int cd_stream_control(uint8_t command, const uint8_t *parameter, uint8_t *result);
void cd_stream_reset(void);
void cd_stream_stop(void);
/* For a file search beside a stream: stops it and returns the sector it goes on with, -1 if there is none. */
int cd_stream_suspend(void);
void cd_stream_resume(int lba);
void cd_stream_set_location(int lba);
void cd_stream_play(int track);   /* cd_stream_audio, if it is there */
void cd_stream_audio(int track);   /* CD audio from this track (0: from here); -1: another VBlank of it */
int cd_stream_location(void);
void cd_stream_tick(unsigned budget);
int cd_ready(int mode, uint8_t *result);
int cd_get_sector(void *destination, int words);
int cd_get_sector2(void *destination, int words);
cd_stream_callback_t cd_ready_callback(cd_stream_callback_t callback);
cd_stream_data_callback_t cd_data_callback(cd_stream_data_callback_t callback);
#endif
