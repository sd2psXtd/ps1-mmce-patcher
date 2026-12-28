#ifndef MMCE_SDK_STREAM_H
#define MMCE_SDK_STREAM_H
#include <stdint.h>
typedef void (*cd_stream_callback_t)(int, uint8_t *);
typedef void (*cd_stream_data_callback_t)(void);
/* Image/profile data only. Pointer fields are 32 bits in the guest ABI. */
struct cd_stream_config {
    uint32_t magic;
    uintptr_t buffer;
    uint32_t capacity;
    uint32_t read_mode;    /* what CdRead adds to the mode it is asked for: CdlModeSize1, or nothing (launcher) */
    uintptr_t ready_slot;   /* the ready callback: ours, or the program's CD_cbready if it sets that itself (launcher: image_facts.h) */
    /* the game's kept stream library (launcher, from detection): installed
     * as data / ready callbacks by CdRead2_95 (v2_stream.c) */
    uintptr_t st_data_ready, st_interrupt;
    uintptr_t ds_reading;   /* libds: the word that is 1 while a DsRead runs, else a word never 1 (launcher) */
    uintptr_t overlay_check;   /* cd_overlay_check (own chunk), 0: no room, and the program has the movie player itself */
    uintptr_t audio;   /* cd_stream_audio (own chunk), 0: a disc without audio tracks */
    uintptr_t mdec;   /* cd_stream_mdec (own chunk), 0: no room */
    uintptr_t sound;   /* cd_stream_sound (own chunk), 0: no room, or a drive without Sound Map (emulators) */
    uint32_t music;    /* 2: sound is cd_stream_music (own chunk), 0: it is not, so audio tracks are silent */
    uintptr_t skip;    /* cd_stream_skip (own chunk), 0: no room */
    uint16_t sector_lines[2];   /* lines in 53.3 ms, in 1/16, with 60 and with 50 pictures a second: the console's video clock (launcher) */
    uintptr_t pace;    /* cd_stream_pace (own chunk, with mdec), 0: the program has Sony's movie player */
};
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
