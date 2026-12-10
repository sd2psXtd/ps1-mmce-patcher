/* Shared foreground libcd replacement with cooperative read polling. */
#include "pv2_stub.h"
#include "pv2_event.h"
#include "hooks.h"
#ifdef MMCE_EXTRA_SDK
#include "sdk_services.h"
#endif
#include "mmce_transport.h"
#include <limits.h>
#include "packet_worker.h"
#ifdef MMCE_STREAM
#include "sdk_stream.h"
#endif
#ifdef MMCE_DISC_SERVICES
#include "disc_services.h"
#endif
/* Serialized into the replaced libcd code area, outside game startup BSS. */
volatile struct mmce_config mmce_config = {0x45434d4d, 1, 0, 2352, 24};
static volatile int current_lba __attribute__((used)) = 0;
static volatile int read_error __attribute__((used)) = 0;
static int debug_level = 0;
static int command_error = 0;
volatile uint32_t read_remaining;
static uint32_t read_lba;
static uint32_t read_offset;
static uint8_t *read_destination;
volatile int read_pumping;
static volatile int preserve_location;
static volatile uint32_t read_failures __attribute__((used));
static volatile uint32_t read_deferrals __attribute__((used));
static uint8_t command_result[8] = {2};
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
static cd_read_callback_t read_callback;
static int completion_pending,completion_error,dispatching;
#ifdef PV2_DEBUG
volatile uint32_t pv2_dbg_readcb_calls;
uint32_t pv2_dbg_readcb(void){return (uint32_t)(uintptr_t)read_callback;}
#endif
static void invalidate_completion(void){completion_pending=0;}
/* Installed by v2_sdk.c cd_init: libcd's CdInit sets def_cbread,
 * DeliverEvent(HwCdRom, EvSpDR) at CdRead completion. */
void pv2_default_read(int status,uint8_t *result){(void)status;(void)result;pv2_deliver_event(0xf0000003u,0x40u);}
PV2_STUB(CdReadCallback, cd_read_callback)
cd_read_callback_t cd_read_callback(cd_read_callback_t callback){
 cd_read_callback_t old=read_callback;read_callback=callback;return old;
}
void cd_dispatch_completion(void){
 uint32_t sr=worker_lock();
 if(completion_pending&&!dispatching&&!read_pumping){
  completion_pending=0;
  if(read_callback){
   cd_read_callback_t callback=read_callback;uint8_t result[8]={0};result[0]=completion_error?3:2;
   dispatching=1;
#ifdef PV2_DEBUG
   ++pv2_dbg_readcb_calls;
#endif
   worker_invoke_callback(callback,completion_error?5:2,result);dispatching=0;
  }
 }
 worker_unlock(sr);
}
#endif
static int bcd(uint8_t v) { return (v >> 4) * 10 + (v & 15); }
static uint8_t to_bcd(unsigned v) { return (uint8_t)((v / 10) * 16 + v % 10); }
PV2_STUB(CdPosToInt, cd_pos_to_lba)
int cd_pos_to_lba(const uint8_t *p) {
    if (!p || (p[0]&15)>9 || (p[0]>>4)>9 || (p[1]&15)>9 ||
        (p[2]&15)>9 || bcd(p[1])>=60 || bcd(p[2])>=75) return -1;
    return (bcd(p[0])*60+bcd(p[1]))*75+bcd(p[2])-150;
}
PV2_STUB(CdIntToPos, cd_lba_to_pos)
uint8_t *cd_lba_to_pos(int lba, uint8_t *p) {
    if (!p || lba<0 || lba>=449850) return 0;
    unsigned frames=(unsigned)lba+150;
    p[0]=to_bcd(frames/4500); p[1]=to_bcd((frames/75)%60);
    p[2]=to_bcd(frames%75); return p;
}
#ifdef MMCE_STREAM
int cd_stream_reading(void);
#endif
/* Drive status byte: motor on (0x02), plus Read (0x20) while a CdRead or a
 * ReadN/ReadS stream is in progress, as the drive reports it to any command
 * (Getstat polls during a read; Gran Turismo 2 waits for the Read bit). */
static uint8_t drive_status(void) {
    int reading = read_remaining != 0;
#ifdef MMCE_STREAM
    reading = reading || cd_stream_reading();
#endif
    return (uint8_t)(reading ? 0x22 : 0x02);
}
static void status(uint8_t *p, int error) {
    if (p) { for (unsigned i=0;i<8;++i) p[i]=0; p[0]=(uint8_t)(error?3:drive_status()); }
}
static void command_status(uint8_t *p) {
    if (p) for (unsigned i=0;i<8;++i) p[i]=command_result[i];
}
PV2_STUB(CdInit, cd_init)
int cd_init(void) {
#ifdef MMCE_PACKET_WORKER
 uint32_t sr=worker_lock();
 if(read_pumping){worker_unlock(sr);return 0;}
 invalidate_completion();
#ifdef MMCE_BIOS_IRQ_WORKER
 cd_worker_install();
#else
 cd_worker_attach(0);
#endif
#else
 if(read_pumping)return 0;
#endif
 crash_mmce_cancel_read();read_remaining=0;current_lba=0;read_error=command_error=0;status(command_result,0);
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
uint8_t cd_command_status(void) { return command_result[0]; }
#endif
#ifdef MMCE_STREAM
static int control_impl(uint8_t cmd, const uint8_t *p, uint8_t *result) {
#else
int cd_control(uint8_t cmd, const uint8_t *p, uint8_t *result) {
#endif
    command_error=0;
#ifdef MMCE_STREAM
    int handled=cd_stream_control(cmd,p,command_result);
    if(handled>=0&&cmd!=8&&cmd!=9){
        command_error=!handled;command_status(result);return handled;
    }
#endif
#ifdef MMCE_DISC_SERVICES
    int disc_handled=cd_disc_control(cmd,p,command_result);
    if(disc_handled>=0){
        command_error=!disc_handled;if(command_error)status(command_result,1);
        command_status(result);return disc_handled;
    }
#endif
    switch(cmd) {
    case 2: case 0x15: case 0x16:
        /* SeekL/SeekP without parameters seek to the last Setloc target
         * (Silent Hill: Setloc, then CdControl(CdlSeekL, 0)). */
        if(!p&&cmd!=2){preserve_location=1;break;}
        { int lba=cd_pos_to_lba(p); if(lba<0) command_error=1; else {preserve_location=1;current_lba=lba;
#ifdef MMCE_STREAM
            cd_stream_set_location(lba);
#endif
        } }
        break;
    case 1: break;
    case 8: case 9: case 0x0a: {
#ifdef MMCE_PACKET_WORKER
        uint32_t sr=worker_lock();
#endif
        if(!read_pumping){crash_mmce_cancel_read();read_remaining=0;
#ifdef MMCE_PACKET_WORKER
            invalidate_completion();
#endif
        }
#ifdef MMCE_PACKET_WORKER
        worker_unlock(sr);
#endif
        break; }
    case 0x0e: if(!p || (p[0]&0x30)) command_error=1; break;
#ifdef MMCE_EXTRA_SDK
    case 0x13: break; /* GetTN: this backend models a single data track. */
#endif
    default: command_error=1; break;
    }
    status(command_result,command_error);
#if defined(MMCE_EXTRA_SDK) && !defined(MMCE_DISC_SERVICES)
    if (cmd==0x13) cd_single_track_result(command_result);
#endif
    command_status(result); return !command_error;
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
int cd_sync(int mode,uint8_t *p) {
    (void)mode;
    int state=command_error?5:2;
    command_status(p);
    command_error=0; /* SDK consumes DiskError; completion remains latched. */
    return state;
}
PV2_STUB(CdDataSync, cd_data_sync)
int cd_data_sync(int mode) { (void)mode; return read_error?-1:0; }
#ifdef MMCE_PACKET_WORKER
int cd_worker_pump(int blocking,unsigned budget) {
    int mode=!blocking;
    unsigned quantum=budget;
#else
int cd_read_sync(int mode,uint8_t *p) {
#endif
    if(!read_pumping) {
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
        unsigned before=read_remaining;
#endif
        read_pumping=1;
        while(read_remaining&&(!mode||budget)) {
            unsigned length=2048-read_offset;
            if(mode&&length>budget)length=budget;
#if defined(MMCE_IDLE_POLL)
            if(mode&&length>256)length=256;
#endif
            int received=crash_mmce_read_step(mmce_config.slot,(uint8_t)mmce_config.fd,
                                 read_lba*mmce_config.stride+mmce_config.user_offset+read_offset,
                                 read_destination+read_offset,length,!mode);
            if(received==CRASH_MMCE_PENDING||received==CRASH_MMCE_BUSY) {
                ++read_deferrals;if(mode)break;else continue;
            }
            if(received<0||(unsigned)received>length) {
                ++read_failures;read_error=1;read_remaining=0;break;
            }
            if(mode)budget-=(unsigned)received;
            read_offset+=(unsigned)received;
            /* A sector stays pending until all its bytes are available. */
            if(read_offset==2048) {
                read_offset=0;read_destination+=2048;++read_lba;--read_remaining;
                if(!preserve_location)current_lba=(int)read_lba;
            }
        }
        if(mode&&read_remaining&&!budget) {
            unsigned length=2048-read_offset;
            if(length>MMCE_READ_POLL_BYTES)length=MMCE_READ_POLL_BYTES;
#ifdef MMCE_PACKET_WORKER
            if(length>quantum)length=quantum;
#elif defined(MMCE_IDLE_POLL)
            if(length>256)length=256;
#endif
            int e=crash_mmce_prefetch(mmce_config.slot,(uint8_t)mmce_config.fd,
                    read_lba*mmce_config.stride+mmce_config.user_offset+read_offset,
                    read_destination+read_offset,length);
            if(e<0&&e!=CRASH_MMCE_BUSY){++read_failures;read_error=1;read_remaining=0;}
        }
#ifdef MMCE_PACKET_WORKER
        if(before&&!read_remaining){completion_error=read_error;completion_pending=1;
#ifdef MMCE_STREAM
            cd_stream_set_location(current_lba);
#endif
        }
#endif
        __asm__ volatile("":::"memory");
        read_pumping=0;
    }
#ifndef MMCE_PACKET_WORKER
    status(p,read_error);
#endif
    return read_error?-1:(int)read_remaining;
}
#ifdef MMCE_PACKET_WORKER
int cd_read_sync(int mode,uint8_t *p){
 int result=cd_worker_pump(!mode,MMCE_READ_POLL_BYTES);status(p,read_error);
 cd_dispatch_completion();return result;
}
static int queue_read(int count,void *destination,int mode) {
#else
int cd_read(int count,void *destination,int mode) {
#endif
    if(read_remaining||read_pumping)return 0;
#ifdef MMCE_STREAM
    cd_stream_stop();
#endif
    uint32_t stride=mmce_config.stride, offset=mmce_config.user_offset;
    uint32_t slot=mmce_config.slot, fd=mmce_config.fd;
    if (mmce_config.magic!=0x45434d4d || slot>1 || fd>255 || count<=0 ||
        !destination || current_lba<0 || (mode&0x30) ||
        !((stride==2048 && offset==0) || (stride==2352 && (offset==24 || offset==16)))) {read_error=1;return 0;}
    /* Reject address/offset overflow before writing any destination bytes. */
    uint32_t n=(uint32_t)count, lba=(uint32_t)current_lba;
    if (n>UINT32_MAX/2048 || n>INT_MAX-lba ||
        (uintptr_t)destination>UINTPTR_MAX-n*2048 ||
        lba>UINT32_MAX/stride || n>(UINT32_MAX-offset)/stride-lba) {read_error=1;return 0;}
    #ifdef MMCE_PACKET_WORKER
    invalidate_completion();
#endif
    read_lba=lba;read_offset=0;read_destination=destination;preserve_location=0;read_error=0;
    /* Publish the request only after every field is ready for IRQ-side polls. */
    __asm__ volatile("":::"memory");
    read_remaining=n;return 1;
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
