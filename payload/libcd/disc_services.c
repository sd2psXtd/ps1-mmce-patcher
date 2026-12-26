/* ISO9660 and TOC services shared by SDK revisions; no game-specific paths. */
#include "pv2_stub.h"
#include "disc_services.h"
#include "hooks.h"
#include "mmce_transport.h"
#include "packet_worker.h"
#ifdef MMCE_STREAM
#include "sdk_stream.h"
#endif


/* Stubs served by this file (pv2_stub.h). */
PV2_STUB(CdSearchFile, cd_search_file)
PV2_STUB(CdGetToc, cd_get_toc)
PV2_STUB(CdGetToc2, cd_get_toc2)
PV2_STUB(CdDiskReady, cd_disk_ready)
PV2_STUB(CdGetDiskType, cd_disk_ready)
PV2_STUB(CdMix, cd_mix)

volatile struct cd_disc_config cd_disc_config = {.magic=CD_DISC_MAGIC,.count=1};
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
static unsigned search_busy;
#ifdef MMCE_STREAM
static uint32_t searched;   /* sector of the directory that the last search ended in */
#endif

static uint32_t le32(const uint8_t *p){return p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static uint32_t be32(const uint8_t *p){return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];}
static unsigned upper(unsigned c){return c>='a'&&c<='z'?c-'a'+'A':c;}
static unsigned bcd(unsigned n){return n/10*16+n%10;}
static int unbcd(unsigned n){return (n&15)>9||(n>>4)>9?-1:(int)((n>>4)*10+(n&15));}
static int sector(uint32_t lba){
    uint8_t *directory_sector=scratch();if(!directory_sector)return -1;
    if(lba>=(cd_disc_config.data_sectors?cd_disc_config.data_sectors:1u<<19))return -1;
    int received;
    /* A burst that went wrong half way leaves the pieces before it (or nothing yet: PENDING, 0): the sector once more. */
    do received=crash_mmce_read_step(mmce_config.slot,(uint8_t)mmce_config.fd,
            lba*mmce_config.stride+mmce_config.user_offset,directory_sector,2048,1);
    while((unsigned)received<2048||received==CRASH_MMCE_BUSY);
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
static int find(struct cd_file *out,const char *path){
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
#ifdef MMCE_STREAM
        if(!*end)searched=directory.lba;
#endif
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
                    /* The last name may be a directory's: libcd keeps every entry (16 Tales looks up "\\MOVIES"). */
                    if((*end&&!(p[25]&2))||record(p,&e,*end?sectors:cd_disc_config.lead_out))return 0;
                    found=1;break;
                }
                pos+=n;
            }
        }
        if(!found)return 0;
        if(!*end){
            if(!cd_lba_to_pos((int)e.lba,out->pos))return 0;
            out->pos[3]=0;out->size=e.size;
            for(unsigned i=0;i<16;++i)out->name[i]=i<15&&i<length?path[i]:0;
            return 1;
        }
        path=end+1;
    }
    return 0;
}
/* A CdRead waits meanwhile. libcd has the last directory in RAM and leaves the drive alone for a file in it, so a
 * program may look one up while it streams (Broken Sword II): then the stream goes on. For any other
 * directory libcd reads the disc, which ends a stream. */
struct cd_file *cd_search_file(struct cd_file *out,const char *path){
    if(!out||!path)return 0;
#ifdef MMCE_PACKET_WORKER
    uint32_t sr=worker_lock();
#endif
    if(search_busy||read_pumping){
#ifdef MMCE_PACKET_WORKER
        worker_unlock(sr);
#endif
        return 0;
    }
    search_busy=1;
#ifdef MMCE_STREAM
    const uint32_t before=searched;
    const int stream=cd_stream_suspend();
#endif
    read_pumping=1;
    crash_mmce_cancel_read();
#ifdef MMCE_PACKET_WORKER
    worker_unlock(sr);
#endif
    const int found=find(out,path);
#ifdef MMCE_PACKET_WORKER
    sr=worker_lock();
#endif
#ifdef MMCE_STREAM
    if(stream>=0&&before&&searched==before)cd_stream_resume(stream);
#endif
    read_pumping=search_busy=0;
#ifdef MMCE_PACKET_WORKER
    worker_unlock(sr);
#endif
    /* libcd returns an entry of its own table, never what the caller gave: Vanguard Bandits searches again as long as the
     * two are the same. The caller's own is there a second time, 2 MB further. */
    return found?(struct cd_file *)((uintptr_t)out^0x200000u):0;
}
int cd_get_toc(uint8_t *positions){
    if(!positions||!cd_disc_config.lead_out)return 0;
    for(unsigned i=0;i<=cd_disc_config.count;++i){
        uint8_t *p=positions+4*i;p[2]=p[3]=0;
        uint8_t pos[4];uint32_t lba=i?cd_disc_config.track_lba[i-1]:cd_disc_config.lead_out;
        if(!cd_lba_to_pos((int)lba,pos))return 0;p[0]=pos[0];p[1]=pos[1];
    }
    return (int)cd_disc_config.count;
}
/* libcd ignores the session number too: it asks GetTN without a parameter. */
int cd_get_toc2(int session,uint8_t *positions){(void)session;return cd_get_toc(positions);}
/* CdGetDiskType too: it reads sector 16 and looks for "CD001", and the mounted image is a data disc (CdlCdromFormat). */
int cd_disk_ready(int mode){
    (void)mode;return cd_playing&CD_LID?CD_LID:2;   /* CdlStatShellOpen; CdlComplete */
}
int cd_disc_location(int lba,uint8_t out[8]){
    if(!out||lba<0||(cd_disc_config.lead_out&&(uint32_t)lba>=cd_disc_config.lead_out))return 0;
    unsigned track=0;while(track+1<cd_disc_config.count&&cd_disc_config.track_lba[track+1]<=(uint32_t)lba)++track;
    if(!cd_lba_to_pos(lba,out+5))return 0;
    /* Track-relative position starts at 00:00:00, unlike absolute MSF. The two seconds before a track
     * are its pause (index 0, the time counts down). CdGetToc gives whole seconds, so a game that seeks
     * to a track lands there, and Tomb Raider plays only after it has seen index 0. */
    unsigned time=(unsigned)lba-cd_disc_config.track_lba[track];
    out[1]=1;
    if(track+1<cd_disc_config.count&&cd_disc_config.track_lba[track+1]-(unsigned)lba<=150u){
        time=cd_disc_config.track_lba[++track]-(unsigned)lba;out[1]=0;
    }
    cd_bcd_time(time,out+2);
    out[0]=(uint8_t)bcd(track+1);
    /* LibCrypt: the device's Q for an overridden sector, through a pointer so
     * the lookup is placed only for a disc that has overrides. */
    if(cd_disc_config.subq_find)((void(*)(int,uint8_t*))cd_disc_config.subq_find)(lba,out);
    return 1;
}
int cd_disc_id(uint8_t out[8]){
    if(!out||!cd_disc_config.region[0])return 0;
    out[0]=2;out[1]=0;out[2]=0x20;out[3]=0;
    for(unsigned i=0;i<4;++i)out[i+4]=cd_disc_config.region[i];return 1;
}
int cd_disc_control(uint8_t cmd,const uint8_t *p,uint8_t *out){
    if(cmd!=0x13&&cmd!=0x14)return -1;
    if(!out)return 0;
    for(unsigned i=0;i<8;++i)out[i]=0;out[0]=2;
    if(cmd==0x13){out[1]=1;out[2]=(uint8_t)bcd(cd_disc_config.count);return 1;}
    if(!p)return 0;int track=unbcd(*p);if(track<0||(unsigned)track>cd_disc_config.count)return 0;
    uint32_t lba=track?cd_disc_config.track_lba[track-1]:cd_disc_config.lead_out;
    if(!track&&!lba)return 0;
    uint8_t pos[4];if(!cd_lba_to_pos((int)lba,pos))return 0;
    out[1]=pos[0];out[2]=pos[1];return 1;
}
int cd_mix(const uint8_t *volumes){
    /* The drive's own registers, as libcd does it: they also hold for the sound that the CPU writes (cd_stream_sound).
       It always returns 1, and games retry until it does (Jumping Flash!: while (!CdMix(&atv));). */
    volatile uint8_t *cd=(volatile uint8_t *)(uintptr_t)0xbf801800u;
    __asm__("" : "+r"(cd));
    const uint8_t a=volumes[0],b=volumes[1],c=volumes[2],d=volumes[3];
    __asm__("" :: "r"(a),"r"(b),"r"(c),"r"(d));
    cd[0]=2;cd[2]=a;cd[3]=b;
    cd[0]=3;cd[1]=c;cd[2]=d;cd[3]=0x20;
    return 1;
}
void cd_disc_reset(void){search_busy=0;}
