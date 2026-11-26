#ifndef CRASH_PACKET_WORKER_H
#define CRASH_PACKET_WORKER_H
#include <stdint.h>
typedef void (*cd_read_callback_t)(int,uint8_t *);
#ifdef MMCE_PACKET_WORKER
static inline uint32_t worker_lock(void){
#ifdef MMCE_WORKER_TEST
 return worker_test_lock();
#else
 uint32_t sr,masked;
 __asm__ volatile("mfc0 %0,$12\n\tnop":"=r"(sr));masked=sr&~1u;
 __asm__ volatile("mtc0 %0,$12\n\tnop\n\tnop"::"r"(masked):"memory");return sr;
#endif
}
static inline void worker_unlock(uint32_t sr){
#ifdef MMCE_WORKER_TEST
 worker_test_unlock(sr);
#else
 __asm__ volatile("mtc0 %0,$12\n\tnop\n\tnop"::"r"(sr):"memory");
#endif
}
int cd_worker_pump(int blocking,unsigned budget);
void cd_dispatch_completion(void);
void cd_worker_tick(void);
int cd_start_pad(void);
void cd_worker_attach(int fresh);
void cd_worker_install(void);
cd_read_callback_t cd_read_callback(cd_read_callback_t);
#endif
#endif
