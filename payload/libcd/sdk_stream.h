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
    uintptr_t sync_slot, ready_slot;
    /* the game's kept stream library (launcher, from detection): installed
     * as data / ready callbacks by CdRead2_95 (v2_stream.c) */
    uintptr_t st_data_ready, st_interrupt;
};
extern volatile struct cd_stream_config cd_stream_config;
/* -1 means this command is not owned by the streaming service. */
int cd_stream_control(uint8_t command, const uint8_t *parameter, uint8_t *result);
void cd_stream_reset(void);
void cd_stream_stop(void);
void cd_stream_set_location(int lba);
int cd_stream_location(void);
void cd_stream_tick(unsigned budget);
int cd_ready(int mode, uint8_t *result);
int cd_get_sector(void *destination, int words);
int cd_get_sector2(void *destination, int words);
cd_stream_callback_t cd_sync_callback(cd_stream_callback_t callback);
cd_stream_callback_t cd_ready_callback(cd_stream_callback_t callback);
cd_stream_data_callback_t cd_data_callback(cd_stream_data_callback_t callback);
#endif
