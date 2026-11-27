#include "calibration.h"
#include "mmce/mmce_fs.h"
#include "screen.h"
static uint8_t reference[4][4096],sample[4096];
static int equal(const uint8_t *a,const uint8_t *b,unsigned n){
 for(unsigned i=0;i<n;++i)if(a[i]!=b[i])return 0;
 return 1;
}
/* An A/B build must validate its requested reload and stay there, including
   on the boot EXE re-read. Normal launchers retain the full speed search. */
#ifdef PV2_TEST_RELOAD
#if PV2_TEST_RELOAD < 0x08 || PV2_TEST_RELOAD > 0x88 || (PV2_TEST_RELOAD & 1)
#error PV2_TEST_RELOAD must be an even reload from 0x08 through 0x88
#endif
uint32_t next_read_baud(uint32_t baud){(void)baud;return 0;}
#else
uint32_t next_read_baud(uint32_t baud){return baud<0x88?baud+2:0;}
#endif
static int recover(const mc_link_t *bus,unsigned slot){
 mmce_fs_set_baud(slot,0x88);return mmce_fs_abort(bus,slot);
}
int calibrate_image(const struct reader *image,const mc_link_t *bus,unsigned slot,
                     const uint32_t positions[4],uint32_t *baud){
 mmce_fs_set_read_ack(slot,SIO_BLOCK_ACK_LAST);mmce_fs_set_baud(slot,0x88);
 message("CALIBRATING PIPELINE WITH ACK");
 /* Compare a second standard-speed pass before trusting the reference. */
 for(unsigned i=0;i<4;++i){
  if(positions[i]>image->size||sizeof sample>image->size-positions[i]||
     image->read(image->ctx,positions[i],reference[i],sizeof sample))return -1;
 }
 for(unsigned i=0;i<4;++i)
  if(image->read(image->ctx,positions[i],sample,sizeof sample)||
     !equal(sample,reference[i],sizeof sample))return -1;
 /* Test every even reload. In particular, 0x12 must not be skipped between
    failing 0x10 and passing 0x22. Each pass validates 64 KiB: random 512-byte
    gameplay-sized reads, 1 KiB reads, and 4 KiB sequential transfers. */
#ifdef PV2_TEST_RELOAD
 for(uint32_t rate=PV2_TEST_RELOAD;rate;rate=next_read_baud(rate)){
#else
 for(uint32_t rate=0x08;rate<=0x88;rate+=2){
#endif
  hex_message("TESTING BAUD RELOAD ",rate);
  for(unsigned trial=0;trial<2;++trial){
   int good=1;mmce_fs_set_baud(slot,(uint16_t)rate);
   for(unsigned repeat=0;repeat<2&&good;++repeat){
    for(unsigned turn=0;turn<4&&good;++turn){unsigned i=(turn*3+repeat)&3;
     unsigned chunk=repeat?1024:512;
     for(unsigned at=0;at<4096&&good;at+=chunk)
      if(image->read(image->ctx,positions[i]+at,sample,chunk)||!equal(sample,reference[i]+at,chunk))good=0;
    }
    for(unsigned i=0;i<4&&good;++i)
     if(image->read(image->ctx,positions[i],sample,4096)||!equal(sample,reference[i],4096))good=0;
   }
   if(good){*baud=rate;return 0;}
   if(recover(bus,slot))return -2;
  }
 }
 return -3;
}
