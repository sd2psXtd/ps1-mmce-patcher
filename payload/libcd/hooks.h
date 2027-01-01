#ifndef CRASH_CD_H
#define CRASH_CD_H
#include <stdint.h>
#include "shared_config.h"
extern volatile struct mmce_config mmce_config;
/* CdRead and the drive commands. One block for the same reason as the stream's (v2_stream.c). */
struct cd_state {
    volatile uint32_t remaining;     /* sectors of a CdRead still to come */
    volatile int pumping;            /* somebody reads: nobody else may */
    volatile int current_lba, read_error, preserve_location;
    int command_error;               /* of the last command: CD_FAILED */
    uint32_t read_lba, read_offset;
    uint8_t *read_destination;
    void (*read_callback)(int, uint8_t *);
    int completion_pending, completion_error, dispatching;
    uint8_t command_result[8 + 3];   /* the last reply; Setfilter: file, channel; Mute */
};
extern struct cd_state cd_state;
#define read_remaining cd_state.remaining
#define read_pumping cd_state.pumping
/* What the drive's status byte says besides reading: CD audio (silent: the image has no way to play it; reading,
 * seeking and pausing end it), or the open lid (mmce_pipe.c pv2_change_tick, only with several discs). */
#define CD_AUDIO 0x80u
#define CD_LID 0x10u
extern volatile uint8_t cd_playing;
#define CD_PLAYING ((int8_t)cd_playing < 0)
/* The last command failed: bit 8 until CdSync has told it, the low byte (the error bit of the drive's status) until the next command. The
 * reply cannot tell it: GetlocP begins with the track and GetlocL with the minute, not with the status. Spyro 2 calls
 * CdStatus after each GetlocP, took track 1 for an error and began its music again and again. */
#define CD_FAILED 0x101
/* Eight bytes: the drive's status now (or an error), a reply for the program. to: may be 0. */
void cd_make_status(uint8_t *to, int error);
void cd_copy_reply(uint8_t *to, const uint8_t *from);
/* CdStatus: the drive as it is now, not the reply to the last command; it reports with every sector and at the end of
 * a read as well (Casper). The error of the last command stays until the next one. Sony's function changes v0 only,
 * and assembler code counts on that (The Grinch): so does this one, but for at. active: the address of a word that is
 * not 0 while a stream is read. */
#define CD_STATUS_FUNCTION(active) \
    __attribute__((naked)) uint8_t cd_status(void) { \
        __asm__(".set push\n.set noreorder\n.set noat\n" \
                "lui $2,%%hi(%0)\n lw $2,%%lo(%0)($2)\n" \
                "lui $1,%%hi(%1)\n lw $1,%%lo(%1)($1)\n nop\n" \
                "or $2,$2,$1\n sltu $2,$0,$2\n sll $2,$2,5\n" \
                "lui $1,%%hi(%2)\n lbu $1,%%lo(%2)($1)\n ori $2,$2,2\n or $2,$2,$1\n" \
                "lui $1,%%hi(%3)\n lbu $1,%%lo(%3)($1)\n" \
                "jr $31\n or $2,$2,$1\n.set pop" \
                :: "i"(&cd_state.remaining), "i"(active), "i"(&cd_playing), "i"(&cd_state.command_error)); \
    }
int cd_init(void);
int cd_control(uint8_t command, const uint8_t *parameter, uint8_t *result);
int cd_control_f(uint8_t command, const uint8_t *parameter);
int cd_sync(int mode, uint8_t *result);
int cd_read(int sectors, void *destination, int mode);
int cd_read_sync(int mode, uint8_t *result);
uint8_t *cd_lba_to_pos(int lba, uint8_t *pos);
void cd_bcd_time(unsigned frames, uint8_t *msf);
int cd_pos_to_lba(const uint8_t *pos);
int cd_debug(int level);
int cd_data_sync(int mode);
#endif
