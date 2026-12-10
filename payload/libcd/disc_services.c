/* ISO9660 and TOC services shared by SDK revisions; no game-specific paths. */
#include "pv2_stub.h"
#include "disc_services.h"
#include "hooks.h"
#include "mmce_transport.h"
#include "packet_worker.h"
#ifdef MMCE_STREAM
#include "sdk_stream.h"
#endif
#include <limits.h>

/* Stubs served by this file (pv2_stub.h). */
PV2_STUB(CdSearchFile, cd_search_file)
PV2_STUB(CdGetToc, cd_get_toc)
PV2_STUB(CdDiskReady, cd_disk_ready)
PV2_STUB(CdMix, cd_mix)

volatile struct cd_disc_config cd_disc_config = {CD_DISC_MAGIC,1,0,0,{0},{0},0,0,0,0,0};
extern volatile uint32_t read_remaining;
extern volatile int read_pumping;
static uint8_t *scratch(void){
    uint32_t p=cd_disc_config.scratch,n=cd_disc_config.scratch_capacity,physical=p&0x1fffffffu;
    /* KSEG0 RAM; the stream variant's buffer may sit in reclaimed kernel RAM */
    if(p<0x80000000u||p>=0x80200000u||(p&3)||n<2048||n>0x200000u-physical)return 0;
#ifdef MMCE_DISC_TEST
    extern uint8_t *cd_disc_test_scratch(void);return cd_disc_test_scratch();
#else
    return (uint8_t *)(uintptr_t)p;
#endif
}
volatile uint8_t cd_disc_mix[4]={0x80,0,0x80,0};
static unsigned search_busy;

static uint32_t le32(const uint8_t *p){return p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static uint32_t be32(const uint8_t *p){return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];}
static unsigned upper(unsigned c){return c>='a'&&c<='z'?c-'a'+'A':c;}
static unsigned bcd(unsigned n){return n/10*16+n%10;}
static int unbcd(unsigned n){return (n&15)>9||(n>>4)>9?-1:(int)((n>>4)*10+(n&15));}
static int geometry(void){
    unsigned n=cd_disc_config.count;
    if(cd_disc_config.magic!=CD_DISC_MAGIC||!n||n>CD_DISC_TRACKS||cd_disc_config.track_lba[0])return 0;
    for(unsigned i=1;i<n;++i)if(cd_disc_config.track_lba[i]<=cd_disc_config.track_lba[i-1])return 0;
    return !cd_disc_config.lead_out||cd_disc_config.lead_out>cd_disc_config.track_lba[n-1];
}
static int sector(uint32_t lba){
    uint8_t *directory_sector=scratch();if(!directory_sector)return -1;
    unsigned stride=mmce_config.stride,offset=mmce_config.user_offset;
    if(mmce_config.magic!=0x45434d4d||mmce_config.slot>1||mmce_config.fd>255||
       !((stride==2048&&!offset)||(stride==2352&&(offset==16||offset==24)))||
       (cd_disc_config.data_sectors&&lba>=cd_disc_config.data_sectors)||
       lba>(UINT32_MAX-offset-2048)/stride)return -1;
    int received;
    do {received=crash_mmce_read_step(mmce_config.slot,(uint8_t)mmce_config.fd,
            lba*stride+offset,directory_sector,2048,1);}
    while(received==CRASH_MMCE_PENDING||received==CRASH_MMCE_BUSY);
    return received==2048?0:-1;
}
struct extent {uint32_t lba,size;};
static int record(const uint8_t *p,struct extent *e,uint32_t sectors){
    e->lba=le32(p+2);e->size=le32(p+10);
    uint32_t n=e->size/2048+(e->size%2048!=0);
    return p[1]||p[26]||p[27]||(p[25]&0x80)||e->lba!=be32(p+6)||e->size!=be32(p+14)||
           e->lba>sectors||n>sectors-e->lba;
}
/* libcd's _cmp is strncmp(record, name, 12): only the first 12 characters
 * count (PO'ed asks for "ACCOLADL.VAG;1;1"). Accepted besides: the exact name,
 * with or without ";1", in any case. */
static int equal_name(const uint8_t *p,unsigned n,const char *s,unsigned length){
    unsigned i;
    if(n>=12&&length>=12){
        for(i=0;i<12;++i)if(upper(p[i])!=upper((uint8_t)s[i]))break;
        if(i==12)return 1;
    }
    if(n!=length&&(n!=length+2||p[length]!=';'||p[length+1]!='1'))return 0;
    for(i=0;i<length;++i)if(upper(p[i])!=upper((uint8_t)s[i]))return 0;
    return 1;
}
static struct cd_file *find(struct cd_file *out,const char *path){
    uint8_t *directory_sector=scratch();if(!directory_sector)return 0;
    while(*path=='/'||*path=='\\')++path;
    if(!*path||sector(16))return 0;
    static const uint8_t magic[7]={1,'C','D','0','0','1',1};
    for(unsigned i=0;i<7;++i)if(directory_sector[i]!=magic[i])return 0;
    uint32_t sectors=le32(directory_sector+80);
    if(!sectors||sectors!=be32(directory_sector+84))return 0;
    if(cd_disc_config.data_sectors&&sectors>cd_disc_config.data_sectors)sectors=cd_disc_config.data_sectors;
    struct extent e;
    if(directory_sector[156]<34||!(directory_sector[181]&2)||record(directory_sector+156,&e,sectors))return 0;
    cd_disc_config.data_sectors=sectors;
    if(cd_disc_config.count==1&&!cd_disc_config.lead_out)cd_disc_config.lead_out=sectors;
    for(unsigned depth=0;depth<16;++depth){
        const char *end=path;unsigned length=0;
        while(*end&&*end!='/'&&*end!='\\'){
            if(++length>31||*end==':'||(uint8_t)*end<32)return 0;
            ++end;
        }
        if(!length||(length==1&&path[0]=='.')||(length==2&&path[0]=='.'&&path[1]=='.'))return 0;
        struct extent directory=e;int found=0;
        if(directory.size>256*1024)return 0;
        for(uint32_t off=0;off<directory.size&&!found;off+=2048){
            if(sector(directory.lba+off/2048))return 0;
            uint32_t limit=directory.size-off;if(limit>2048)limit=2048;
            for(uint32_t pos=0;pos<limit;){
                const uint8_t *p=directory_sector+pos;unsigned n=p[0];if(!n)break;
                if(n<34||n>limit-pos||33u+p[32]>n)return 0;
                if(equal_name(p+33,p[32],path,length)){
                    /* A file may lie in a later (CD-DA) track, as libcd
                     * allows (Tekken 2: TEKKEN2.DA): bound it by the disc's
                     * lead-out (always set by the launcher; set above for a
                     * one-track disc); sector() still refuses data reads
                     * there. Directories stay inside the volume. */
                    if(((*end!=0)!=((p[25]&2)!=0))||record(p,&e,*end?sectors:cd_disc_config.lead_out))return 0;
                    found=1;break;
                }
                pos+=n;
            }
        }
        if(!found)return 0;
        if(!*end){
            uint8_t pos[4]={0};if(!cd_lba_to_pos((int)e.lba,pos))return 0;
            for(unsigned i=0;i<4;++i)out->pos[i]=pos[i];out->size=e.size;
            unsigned i=0;while(i<15&&i<length){out->name[i]=path[i];++i;}
            while(i<16)out->name[i++]=0;
            return out;
        }
        path=end+1;
    }
    return 0;
}
struct cd_file *cd_search_file(struct cd_file *out,const char *path){
    if(!out||!path)return 0;
#ifdef MMCE_PACKET_WORKER
    uint32_t sr=worker_lock();
#endif
    if(search_busy||read_remaining||read_pumping){
#ifdef MMCE_PACKET_WORKER
        worker_unlock(sr);
#endif
        return 0;
    }
    search_busy=read_pumping=1;
#ifdef MMCE_STREAM
    cd_stream_stop();
#endif
#ifdef MMCE_PACKET_WORKER
    worker_unlock(sr);
#endif
    struct cd_file *result=find(out,path);
#ifdef MMCE_PACKET_WORKER
    sr=worker_lock();
#endif
    read_pumping=search_busy=0;
#ifdef MMCE_PACKET_WORKER
    worker_unlock(sr);
#endif
    return result;
}
int cd_get_toc(uint8_t *positions){
    if(!positions||!geometry())return 0;
    if(!cd_disc_config.lead_out)return 0;
    for(unsigned i=0;i<=cd_disc_config.count;++i){
        uint8_t *p=positions+4*i;p[2]=p[3]=0;
        uint8_t pos[4];uint32_t lba=i?cd_disc_config.track_lba[i-1]:cd_disc_config.lead_out;
        if(!cd_lba_to_pos((int)lba,pos))return 0;p[0]=pos[0];p[1]=pos[1];
    }
    return (int)cd_disc_config.count;
}
int cd_disk_ready(int mode){
    (void)mode;
    uint32_t stride=mmce_config.stride,offset=mmce_config.user_offset;
    return mmce_config.magic==0x45434d4d&&mmce_config.slot<=1&&mmce_config.fd<=255&&
        ((stride==2048&&!offset)||(stride==2352&&(offset==16||offset==24)))?2:5;
}
int cd_disc_location(int lba,uint8_t out[8]){
    if(!out||lba<0||!geometry()||(cd_disc_config.lead_out&&(uint32_t)lba>=cd_disc_config.lead_out))return 0;
    unsigned track=0;while(track+1<cd_disc_config.count&&cd_disc_config.track_lba[track+1]<=(uint32_t)lba)++track;
    uint8_t rel[4],abs[4];
    if(!cd_lba_to_pos(lba,abs)||!cd_lba_to_pos(lba-(int)cd_disc_config.track_lba[track],rel))return 0;
    /* Track-relative position starts at 00:00:00, unlike absolute MSF. */
    unsigned frames=(unsigned)lba-cd_disc_config.track_lba[track];
    rel[0]=(uint8_t)bcd(frames/4500);rel[1]=(uint8_t)bcd(frames/75%60);rel[2]=(uint8_t)bcd(frames%75);
    out[0]=(uint8_t)bcd(track+1);out[1]=1;
    for(unsigned i=0;i<3;++i){out[i+2]=rel[i];out[i+5]=abs[i];}
    /* LibCrypt: the device's Q for an overridden sector, through a pointer so
     * the lookup is placed only for a disc that has overrides. */
    if(cd_disc_config.subq_find)((void(*)(int,uint8_t*))cd_disc_config.subq_find)(lba,out);
    return 1;
}
int cd_disc_id(uint8_t out[8]){
    if(!out||!geometry()||!cd_disc_config.region[0])return 0;
    out[0]=2;out[1]=0;out[2]=0x20;out[3]=0;
    for(unsigned i=0;i<4;++i)out[i+4]=cd_disc_config.region[i];return 1;
}
int cd_disc_control(uint8_t cmd,const uint8_t *p,uint8_t *out){
    if(cmd!=0x13&&cmd!=0x14)return -1;
    if(!geometry()||!out)return 0;
    for(unsigned i=0;i<8;++i)out[i]=0;out[0]=2;
    if(cmd==0x13){out[1]=1;out[2]=(uint8_t)bcd(cd_disc_config.count);return 1;}
    if(!p)return 0;int track=unbcd(*p);if(track<0||(unsigned)track>cd_disc_config.count)return 0;
    uint32_t lba=track?cd_disc_config.track_lba[track-1]:cd_disc_config.lead_out;
    if(!track&&!lba)return 0;
    uint8_t pos[4];if(!cd_lba_to_pos((int)lba,pos))return 0;
    out[1]=pos[0];out[2]=pos[1];return 1;
}
int cd_mix(const uint8_t *volumes){
    if(!volumes)return 0;
    for(unsigned i=0;i<4;++i)cd_disc_mix[i]=volumes[i];
    /* The shared PCM/CDDA backend can apply this matrix when attached.
       Do not touch the physical optical controller's indexed registers.
       libcd's CdMix always returns 1, and games retry until it does
       (Jumping Flash!: while (!CdMix(&atv));), so the call succeeds like
       the other silent CD-DA commands (v2_sdk.c audio_command). */
    return 1;
}
void cd_disc_reset(void){search_busy=0;}
