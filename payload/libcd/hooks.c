/* Shared foreground libcd replacement with cooperative read polling. */
#include "pv2_stub.h"
#include "pv2_event.h"
#include "hooks.h"
#ifdef MMCE_EXTRA_SDK
#include "sdk_services.h"
#endif
#include "mmce_transport.h"

#include "packet_worker.h"
#ifdef MMCE_STREAM
#include "sdk_stream.h"
#endif
#ifdef MMCE_DISC_SERVICES
#include "disc_services.h"
#endif
/* Serialized into the replaced libcd code area, outside game startup BSS. */
volatile struct mmce_config mmce_config = {0x45434d4d, 1, 0, 2352, 24};
static int debug_level = 0;
struct cd_state cd_state = {.command_result = {2}};
#define CD struct cd_state *cd = &cd_state; __asm__("" : "+r"(cd))
#ifdef PV2_STATS
static volatile uint32_t read_failures __attribute__((used));
static volatile uint32_t read_deferrals __attribute__((used));
#define COUNT(x) (++(x))
#else
#define COUNT(x) ((void)0)
#endif
#ifndef MMCE_READ_POLL_BYTES
#define MMCE_READ_POLL_BYTES 1024
#endif
#if MMCE_READ_POLL_BYTES < 1 || MMCE_READ_POLL_BYTES > 4096
#error MMCE_READ_POLL_BYTES must be between 1 and 4096
#endif
#ifdef MMCE_PACKET_WORKER
#ifndef MMCE_WORKER_PACKETS
#define MMCE_WORKER_PACKETS 2
#endif
extern void worker_invoke_callback(cd_read_callback_t,int,uint8_t*);
#ifdef PV2_DEBUG
volatile uint32_t pv2_dbg_readcb_calls;
uint32_t pv2_dbg_readcb(void){return (uint32_t)(uintptr_t)cd_state.read_callback;}
#endif
#define invalidate_completion() ((void)(cd->completion_pending=0))
/* Installed by v2_sdk.c cd_init: libcd's CdInit sets def_cbread,
 * DeliverEvent(HwCdRom, EvSpDR) at CdRead completion. */
void pv2_default_read(int status,uint8_t *result){(void)status;(void)result;pv2_deliver_event(0xf0000003u,0x40u);}
PV2_STUB(CdReadCallback, cd_read_callback)
cd_read_callback_t cd_read_callback(cd_read_callback_t callback){
 CD;cd_read_callback_t old=cd->read_callback;cd->read_callback=callback;return old;
}
void cd_dispatch_completion(void){
 CD;
 uint32_t sr=worker_lock();
 if(cd->completion_pending&&!cd->dispatching&&!cd->pumping){
  cd->completion_pending=0;
  if(cd->read_callback){
   cd_read_callback_t callback=cd->read_callback;uint32_t result[2]={(uint32_t)cd->completion_error|0x22,0};
   cd->dispatching=1;
#ifdef PV2_DEBUG
   ++pv2_dbg_readcb_calls;
#endif
   worker_invoke_callback(callback,cd->completion_error*3+2,(uint8_t*)result);cd->dispatching=0;
  }
 }
 worker_unlock(sr);
}
#endif
static int bcd(uint8_t v) { return (v >> 4) * 10 + (v & 15); }
/* Frames as minutes, seconds, frames in BCD (without the 25 divisions this took). */
void cd_bcd_time(unsigned frames, uint8_t *p) {
    static const uint16_t unit[6] = {45000, 4500, 750, 75, 10, 1};
    for (unsigned i = 0; i < 6; ++i) {
        unsigned digit = 0;
        while (frames >= unit[i]) { frames -= unit[i]; ++digit; }
        p[i / 2] = (uint8_t)(p[i / 2] << 4 | digit);
    }
}
enum { NO_LBA = -1000 };   /* no time at all; -150 to -1 are before the first track */
PV2_STUB(CdPosToInt, cd_pos_to_lba)   /* address 0 is one like others (v2_disc.c cd_search_file) */
int cd_pos_to_lba(const uint8_t *p) {
    if ((p[0]&15)>9 || (p[0]>>4)>9 || (p[1]&15)>9 ||
        (p[2]&15)>9 || bcd(p[1])>=60 || bcd(p[2])>=75) return NO_LBA;
    return (bcd(p[0])*60+bcd(p[1]))*75+bcd(p[2])-150;
}
PV2_STUB(CdIntToPos, cd_lba_to_pos)
uint8_t *cd_lba_to_pos(int lba, uint8_t *p) {
    if (!p || lba<0 || lba>=449850) return 0;
    cd_bcd_time((unsigned)lba+150, p); return p;
}
#ifdef MMCE_STREAM
int cd_stream_reading(void);
#endif
volatile uint8_t cd_playing;
/* Drive status byte: motor on (0x02), plus Read (0x20) while a CdRead or a
 * ReadN/ReadS stream is in progress, or Play (0x80), or the open lid (0x10), as the drive reports it to any command
 * (Getstat polls during a read; Gran Turismo 2 waits for the Read bit). */
static uint8_t drive_status(void) {
    unsigned reading = cd_state.remaining;
#ifdef MMCE_STREAM
    reading |= (unsigned)cd_stream_reading();
#endif
    return (uint8_t)((unsigned)(reading != 0) << 5 | 0x02 | cd_playing);
}
/* error: 1, or 0x20 for a read that has just ended, or both. 0: as the drive is now. */
void cd_make_status(uint8_t *p, int error) {
    if (!p) return;
    for (uint8_t *q=p+7;q!=p;--q) *q=0;
    *p=error?(uint8_t)(error|2):drive_status();
}
void cd_copy_reply(uint8_t *to, const uint8_t *from) {
    if (to) for (const uint8_t *end=from+8;from!=end;) *to++=*from++;
}
#define status cd_make_status
#define command_status(p) cd_copy_reply(p, cd->command_result)
PV2_STUB(CdInit, cd_init)
int cd_init(void) {
 CD;
#ifdef MMCE_PACKET_WORKER
 uint32_t sr=worker_lock();
 if(cd->pumping){worker_unlock(sr);return 0;}
 invalidate_completion();
#ifdef MMCE_BIOS_IRQ_WORKER
 cd_worker_install();
#else
 cd_worker_attach(0);
#endif
#else
 if(cd->pumping)return 0;
#endif
 /* The drive stays where it is: a ReadN without a new Setloc goes on from
  * there. Spyro (Europe) pauses its own CdRead, times out after 500 VBlanks and
  * repeats it with CdInit + CdRead; from LBA 0 it then ran the wrong data. */
 crash_mmce_cancel_read();cd->remaining=0;cd->read_error=cd->command_error=0;status(cd->command_result,0);
#ifdef MMCE_STREAM
 cd_stream_reset();
#endif
#ifdef MMCE_DISC_SERVICES
 cd_disc_reset();
#endif
#ifdef MMCE_PACKET_WORKER
 worker_unlock(sr);
#endif
 return 1;
}
PV2_STUB(CdSetDebug, cd_debug)
int cd_debug(int level) { int old=debug_level; debug_level=level; return old; }
#ifdef MMCE_EXTRA_SDK
uint8_t cd_command_status(void) { return cd_state.command_result[0]; }
int pv2_cd_mode(void);
#endif
#ifdef MMCE_STREAM
static int control_impl(uint8_t cmd, const uint8_t *p, uint8_t *result) {
#else
int cd_control(uint8_t cmd, const uint8_t *p, uint8_t *result) {
#endif
    CD;
    cd->command_error=0;
#ifdef MMCE_STREAM
    int handled=cd_stream_control(cmd,p,cd->command_result);
    if(handled>=0&&cmd!=8&&cmd!=9){
        cd->command_error=!handled;command_status(result);return handled;
    }
#endif
#ifdef MMCE_DISC_SERVICES
    int disc_handled=cd_disc_control(cmd,p,cd->command_result);
    if(disc_handled>0){command_status(result);return 1;}
    if(!disc_handled){cd->command_error=1;cmd=0;}
#endif
    switch(cmd) {
    case 2: case 0x15: case 0x16:
        /* SeekL/SeekP without parameters seek to the last Setloc target
         * (Silent Hill: Setloc, then CdControl(CdlSeekL, 0)). */
        if(!p&&cmd!=2){cd->preserve_location=1;break;}
        { int lba=p?cd_pos_to_lba(p):NO_LBA; if(lba<-150) cd->command_error=1; else {if(lba<0)lba=0;   /* before the first track: the drive takes it (Speed Racer: 00:00:00) */
            cd->preserve_location=1;cd->current_lba=lba;
#ifdef MMCE_STREAM
            cd_stream_set_location(cmd==0x15?~lba:lba);
#endif
        } }
        break;
#ifdef MMCE_EXTRA_SDK
    case 3: case 4: case 5:   /* Play, Forward, Backward: the time goes on (cd_stream_audio), Play with sound if there is room for it (cd_stream_music) */
#ifdef MMCE_STREAM
        if(p&&cmd==3){int lba=cd_pos_to_lba(p);if(lba>=0)cd_stream_set_location(lba);}   /* libcd's Play takes a position, as its ReadN: 3D Lemmings */
        cd_stream_play(0);
#endif
        cd_playing=CD_AUDIO;break;
    case 0x0d: if(p){cd->command_result[8]=p[0];cd->command_result[9]=p[1];} break;
    case 0x0b: case 0x0c: cd->command_result[10]=cmd&1; break;   /* Mute, Demute: cd_stream_sound */
#endif
#ifdef MMCE_STREAM
    case 0x0a: cd_stream_stop();   /* Stop and Pause: cd_stream_control did, and kept the sector */
    /* fall through */
    case 8: case 9: {
#else
    case 8: case 9: case 0x0a: {
        cd_playing=0;
#endif
#ifdef MMCE_PACKET_WORKER
        uint32_t sr=worker_lock();
#endif
        if(!cd->pumping){crash_mmce_cancel_read();cd->remaining=0;
#ifdef MMCE_PACKET_WORKER
            invalidate_completion();
#endif
        }
#ifdef MMCE_PACKET_WORKER
        worker_unlock(sr);
#endif
        break; }
#ifndef MMCE_STREAM
    case 0x0e: if(!p || (p[0]&0x30)) cd->command_error=1; break;
#endif
    /* Getstat, Getparam (below), and Standby and Reset, which have nothing to do. A program may go on asking
     * until the drive takes them (Grandia: Getparam, Ape Escape: Standby). No program gives commands that do not exist. */
    default: break;
    }
    status(cd->command_result,cd->command_error);
#ifdef MMCE_EXTRA_SDK
    if(cmd==0x0f){cd->command_result[1]=(uint8_t)pv2_cd_mode();cd->command_result[3]=cd->command_result[8];cd->command_result[4]=cd->command_result[9];}
#endif
#if defined(MMCE_EXTRA_SDK) && !defined(MMCE_DISC_SERVICES)
    if (cmd==0x13) cd_single_track_result(cd->command_result);
#endif
    command_status(result); return !cd->command_error;
}
#ifdef MMCE_STREAM
int cd_control(uint8_t cmd,const uint8_t *p,uint8_t *result){
 uint32_t sr=worker_lock();cd_worker_attach(0);
 int accepted=control_impl(cmd,p,result);worker_unlock(sr);return accepted;
}
#endif
PV2_STUB(CdControl, cd_control)
PV2_STUB(CdControlF, cd_control_f)
int cd_control_f(uint8_t cmd, const uint8_t *p) { return cd_control(cmd,p,0); }
PV2_STUB(CdSync, cd_sync)
#ifdef MMCE_PACKET_WORKER
void pv2_sdk_deliver(void (*invoke)(void (*)(int, uint8_t *), int, uint8_t *));
int pv2_sdk_busy(void);
#endif
int cd_sync(int mode,uint8_t *p) {
    CD;
    (void)mode;
#ifdef MMCE_PACKET_WORKER
    if (mode==1&&pv2_sdk_busy()) return 0;   /* The Hive waits until its seek is not complete yet */
    pv2_sdk_deliver(0);         /* what is complete has been reported (Wing Commander IV sets its own callback after that) */
#endif
    int state=cd->command_error?5:2;
    command_status(p);
    cd->command_error=0; /* SDK consumes DiskError; completion remains latched. */
    return state;
}
PV2_STUB(CdDataSync, cd_data_sync)
int cd_data_sync(int mode) { (void)mode; return cd_state.read_error?-1:0; }
#ifdef MMCE_PACKET_WORKER
int cd_worker_pump(int blocking,unsigned budget) {
    int mode=!blocking;
    unsigned quantum=budget;
#else
int cd_read_sync(int mode,uint8_t *p) {
#endif
    CD;
    if(!cd->pumping) {
#ifndef MMCE_PACKET_WORKER
#ifdef MMCE_IDLE_POLL
        unsigned budget=mode==2?256:MMCE_READ_POLL_BYTES;
#else
        /* 0x100: the idle hook's short step, for a frame with room for less
         * than a full poll (mmce_pipe.c cd_idle_poll); games pass 0 or 1 */
        unsigned budget=mode==0x100?256:MMCE_READ_POLL_BYTES;
#endif
#endif
#ifdef MMCE_PACKET_WORKER
        unsigned before=cd->remaining;
#endif
        cd->pumping=1;
        while(cd->remaining&&(!mode||budget)) {
            /* a budget above a sector (only with bursts): several in one step */
            unsigned length=(budget>2048?cd->remaining:1)*2048-cd->read_offset;
            if(mode&&length>budget)length=budget;
#if defined(MMCE_IDLE_POLL)
            if(mode&&length>256)length=256;
#endif
            int received=crash_mmce_read_step(mmce_config.slot,(uint8_t)mmce_config.fd,
                                 cd->read_lba*mmce_config.stride+mmce_config.user_offset+cd->read_offset,
                                 cd->read_destination+cd->read_offset,length,!mode);
            if(received==CRASH_MMCE_PENDING||received==CRASH_MMCE_BUSY) {
                COUNT(read_deferrals);if(mode)break;else continue;
            }
            if(received<0||(unsigned)received>length) {
                COUNT(read_failures);cd->read_error=1;cd->remaining=0;break;
            }
            if(mode)budget-=(unsigned)received;
            cd->read_offset+=(unsigned)received;
            /* A sector stays pending until all its bytes are available. */
            while(cd->read_offset>=2048) {
                cd->read_offset-=2048;cd->read_destination+=2048;++cd->read_lba;--cd->remaining;
                if(!cd->preserve_location)cd->current_lba=(int)cd->read_lba;
            }
        }
        if(mode&&cd->remaining&&!budget) {
            unsigned length=2048-cd->read_offset;
            if(length>MMCE_READ_POLL_BYTES)length=MMCE_READ_POLL_BYTES;
#ifdef MMCE_PACKET_WORKER
            if(length>quantum)length=quantum;
#elif defined(MMCE_IDLE_POLL)
            if(length>256)length=256;
#endif
            int e=crash_mmce_prefetch(mmce_config.slot,(uint8_t)mmce_config.fd,
                    cd->read_lba*mmce_config.stride+mmce_config.user_offset+cd->read_offset,
                    cd->read_destination+cd->read_offset,length);
            if(e<0&&e!=CRASH_MMCE_BUSY){COUNT(read_failures);cd->read_error=1;cd->remaining=0;}
        }
#ifdef MMCE_PACKET_WORKER
        if(before&&!cd->remaining){cd->completion_error=cd->read_error;cd->completion_pending=1;
#ifdef MMCE_STREAM
            cd_stream_set_location(~cd->current_lba);
#endif
        }
#endif
        __asm__ volatile("":::"memory");
        cd->pumping=0;
    }
#ifndef MMCE_PACKET_WORKER
    status(p,cd->read_error);
#endif
    return cd->read_error?-1:(int)cd->remaining;
}
#ifdef MMCE_PACKET_WORKER
int cd_read_sync(int mode,uint8_t *p){
 CD;
 int result=cd_worker_pump(!mode,MMCE_READ_POLL_BYTES);
 /* libcd: CdReady(1, p), what the drive said with the last sector, so it is still reading. Streak Hoverboard Racing
  * reads again for anything but 0x22. */
 status(p,cd->read_error|0x20);
 cd_dispatch_completion();return result;
}
static int queue_read(int count,void *destination,int mode) {
#else
int cd_read(int count,void *destination,int mode) {
#endif
    CD;
    if(cd->remaining||cd->pumping)return 0;
#ifdef MMCE_STREAM
    cd_stream_stop();
#endif
    /* The launcher has checked the image's layout. Fewer than 2^19 sectors from
     * a position below 2^19: no address and no offset (2352 bytes each) overflows. */
    const uint32_t n=(uint32_t)count, lba=(uint32_t)cd->current_lba;
#ifdef MMCE_PACKET_WORKER
    /* No sectors: libcd starts the drive and is done with the first sector, which it leaves alone (Hello Kitty's
     * Cube Frenzy moves the drive to its film that way, with no destination). */
    if (!n) {invalidate_completion();cd->read_error=0;cd->completion_error=0;cd->completion_pending=1;return 1;}
#endif
    if (((n-1u)|lba)>>19 || !destination || (mode&0x30)) {cd->read_error=1;return 0;}
    #ifdef MMCE_PACKET_WORKER
    invalidate_completion();
#endif
    cd->read_lba=lba;cd->read_offset=0;cd->read_destination=destination;cd->preserve_location=0;cd->read_error=0;
    /* Publish the request only after every field is ready for IRQ-side polls. */
    __asm__ volatile("":::"memory");
    cd->remaining=n;return 1;
}

#ifdef MMCE_IDLE_POLL
void cd_idle_poll(int target,const volatile int *counter) {
    if(*counter<target)cd_read_sync(2,0);
}
#endif

#ifdef MMCE_PACKET_WORKER
int cd_read(int count,void *destination,int mode){
 uint32_t sr=worker_lock();cd_worker_attach(0);int result=queue_read(count,destination,mode);worker_unlock(sr);return result;
}
#endif
