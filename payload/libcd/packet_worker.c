/* BIOS PAD adapter. No timers, exception vector replacement or IRQ policy edits. */
#include "hooks.h"
#include "packet_worker.h"
#include "mmce_transport.h"
#ifdef MMCE_STREAM
#include "sdk_stream.h"
#endif
#ifndef MMCE_WORKER_PACKETS
#define MMCE_WORKER_PACKETS 2
#endif
struct pad_node { struct pad_node *next; void (*handler)(int); int (*verifier)(void); uint32_t padding; };
volatile uint32_t mmce_worker_installed;
extern volatile uint32_t read_remaining;
extern volatile int read_pumping;
extern int worker_bios_start_pad(void);
uint32_t mmce_game_gp;
#ifndef WORKER_REG16
#define WORKER_REG16(at) (*(volatile uint16_t*)(uintptr_t)(at))
#define WORKER_REG32(at) (*(volatile uint32_t*)(uintptr_t)(at))
#endif
#ifdef MMCE_BIOS_IRQ_WORKER
extern int worker_bios_enqueue(int,void*),worker_bios_dequeue(int,void*);
static int cd_irq_verifier(void){return (WORKER_REG32(0xbf801070)&WORKER_REG16(0xbf801074)&1)!=0;}
static void cd_irq_handler(int reason){
 (void)reason;
 if((WORKER_REG16(0xbf80104a)&2)||(WORKER_REG16(0xbf801074)&0x80))return;
 WORKER_REG16(0xbf80104a)|=0x10;WORKER_REG32(0xbf801070)=~UINT32_C(0x80);
 cd_worker_tick();
}
static struct pad_node worker_node={0,cd_irq_handler,cd_irq_verifier,0};
void cd_worker_attach(int fresh){
 (void)fresh;
 /* Use the BIOS registration ABI. A newly initialized PAD driver can move
    ahead of us and ACK VBlank; requeue our own node before it on submission. */
 uint32_t table=WORKER_REG32(0x80000100);
 if((table&3)||(table&0x1fffffff)<0x500||(table&0x1fffffff)>0xffe0||WORKER_REG32(0x80000104)!=32)return;
 struct pad_node *head=*(struct pad_node**)(uintptr_t)(table+16);
 if(head==&worker_node)return;
 if(mmce_worker_installed)worker_bios_dequeue(2,&worker_node);
 worker_bios_enqueue(2,&worker_node);
 mmce_worker_installed=(uint32_t)(uintptr_t)&worker_node;
}
void cd_worker_install(void){
 __asm__ volatile("move %0,$gp":"=r"(mmce_game_gp));
 cd_worker_attach(1);
}
#else
static void (*pad_handler)(int);
static void cd_pad_handler(int reason){
 pad_handler(reason);
 /* A card operation can outlive the PAD handler. Never clear its pending IRQ
    or take its selected bus. PAD polling itself leaves IRQ7 masked. */
 if((WORKER_REG16(0xbf80104a)&2)||(WORKER_REG16(0xbf801074)&0x80)) return;
 /* Discard only the completed PAD transaction's masked ACK latch. */
 WORKER_REG16(0xbf80104a)|=0x10;WORKER_REG32(0xbf801070)=~UINT32_C(0x80);
 cd_worker_tick();
}
static int kernel_pointer(uint32_t p){return !(p&3)&&(p&0x1fffffff)>=0x500&&(p&0x1fffffff)<=0xfff0;}
void cd_worker_attach(int fresh){
 uint32_t table=WORKER_REG32(0x80000100);
 if(kernel_pointer(table)&&WORKER_REG32(0x80000104)==32){
  struct pad_node *node=*(struct pad_node**)(uintptr_t)(table+16);
  if(kernel_pointer((uint32_t)(uintptr_t)node)&&node->handler&&node->verifier&&
     (fresh||(uint32_t)(uintptr_t)node==mmce_worker_installed)){
   if(node->handler!=cd_pad_handler){
    pad_handler=node->handler;
    __asm__ volatile("":::"memory");node->handler=cd_pad_handler;
   }
   mmce_worker_installed=(uint32_t)(uintptr_t)node;
  }
 }
}
int cd_start_pad(void){
 __asm__ volatile("move %0,$gp":"=r"(mmce_game_gp));
 int result=worker_bios_start_pad();uint32_t sr=worker_lock();
 cd_worker_attach(1);worker_unlock(sr);return result;
}
#endif
void cd_worker_tick(void){
 if(read_pumping)return;
 mmce_irq_active=1;
 if(read_remaining){
  /* Bound interrupt work; a larger foreground request is deferred intact.
     Slower links use one block even in the two-block build. */
  unsigned bytes=mmce_baud>0x12?256:MMCE_WORKER_PACKETS*256;
  cd_worker_pump(0,bytes);
 }
 cd_dispatch_completion();
#ifdef MMCE_STREAM
 cd_stream_tick(mmce_baud>0x12?256:MMCE_WORKER_PACKETS*256);
#endif
 mmce_irq_active=0;
}
