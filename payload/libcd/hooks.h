#ifndef CRASH_CD_H
#define CRASH_CD_H
#include <stdint.h>
struct mmce_config { uint32_t magic, slot, fd, stride, user_offset; };
extern volatile struct mmce_config mmce_config;
int cd_init(void);
int cd_control(uint8_t command, const uint8_t *parameter, uint8_t *result);
int cd_control_f(uint8_t command, const uint8_t *parameter);
int cd_sync(int mode, uint8_t *result);
int cd_read(int sectors, void *destination, int mode);
int cd_read_sync(int mode, uint8_t *result);
uint8_t *cd_lba_to_pos(int lba, uint8_t *pos);
int cd_pos_to_lba(const uint8_t *pos);
int cd_debug(int level);
int cd_data_sync(int mode);
#endif
