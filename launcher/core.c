#include "core.h"
static int upper(int c) { return c>='a'&&c<='z'?c-32:c; }
static int eq(const char *a,const char *b) { while(*a&&upper(*a)==upper(*b)){++a;++b;}return !*a&&!*b; }
static const char *space(const char *p) { while(*p==' '||*p=='\t')++p;return p; }
static int token(const char **s,char *out,unsigned cap) {
 const char *p=space(*s);unsigned n=0;int quoted=*p=='"';if(quoted)++p;
 while(*p&&*p!='\r'&&*p!='\n'&&(quoted?*p!='"':*p!=' '&&*p!='\t')) {
  if(n+1>=cap)return -1;out[n++]=*p++;
 }
 if(quoted){if(*p!='"')return -1;++p;}out[n]=0;*s=p;return n?0:-1;
}
int path_safe(const char *s) {
 if(!*s||*s=='/'||*s=='\\')return 0;
 unsigned n=0,component=0;const char *start=s;
 for(;;++s){int c=(unsigned char)*s;if(!c||c=='/'||c=='\\'){
   if(!component||(component==1&&start[0]=='.')||(component==2&&start[0]=='.'&&start[1]=='.'))return 0;
   if(!c)return 1;start=s+1;component=0;
  }else {if(c<32||c==':'||c=='"'||++n>=NAME_CAP)return 0;++component;}
 }
}
int cue_parse(const char *text,struct cue_image *out) {
 unsigned files=0,tracks=0,index=0;char command[32],a[NAME_CAP],b[40];
 out->path[0]=0;out->stride=out->offset=0;
 for(const char *p=text;*p;){const char *end=p;while(*end&&*end!='\r'&&*end!='\n')++end;
  const char *q=p;if(token(&q,command,sizeof command)==0){
   if(eq(command,"FILE")){if(++files!=1||token(&q,a,sizeof a)||token(&q,b,sizeof b)||!eq(b,"BINARY")||!path_safe(a))return -1;
    unsigned i=0;do{out->path[i]=a[i]=='\\'?'/':a[i];}while(a[i++]);
   }else if(eq(command,"TRACK")){if(files!=1||++tracks!=1||token(&q,a,sizeof a)||!eq(a,"01")||token(&q,b,sizeof b))return -1;
    if(eq(b,"MODE2/2352")){out->stride=2352;out->offset=24;}
    else if(eq(b,"MODE1/2352")){out->stride=2352;out->offset=16;}
    else if(eq(b,"MODE1/2048")){out->stride=2048;out->offset=0;}else return -1;
   }else if(eq(command,"INDEX")){if(tracks!=1||token(&q,a,sizeof a)||token(&q,b,sizeof b))return -1;
    if(eq(a,"01")){if(index++||!eq(b,"00:00:00"))return -1;}
    else if(!eq(a,"00")||!eq(b,"00:00:00"))return -1;
   }else if(eq(command,"PREGAP")||eq(command,"POSTGAP"))return -1;
  }
  p=end;while(*p=='\r'||*p=='\n')++p;
 }
 return files==1&&tracks==1&&index==1&&out->stride?0:-1;
}
uint32_t le32(const uint8_t *p){return p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static void put32(uint8_t *p,uint32_t v){for(unsigned i=0;i<4;++i)p[i]=(uint8_t)(v>>(i*8));}
static uint32_t be32(const uint8_t *p){return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];}
static int sector(struct iso *iso,uint32_t lba,void *out) {
 if(lba>=iso->image.size/iso->stride)return -1;
 return iso->image.read(iso->image.ctx,lba*iso->stride+iso->offset,out,2048);
}
static int record(struct iso *iso,const uint8_t *p,struct extent *e){
 e->lba=le32(p+2);e->size=le32(p+10);
 if(e->lba!=be32(p+6)||e->size!=be32(p+14)||p[1]||p[26]||p[27]||(p[25]&0x80))return -1;
 uint32_t sectors=iso->image.size/iso->stride;
 return e->lba>sectors||(e->size/2048+(e->size%2048!=0))>sectors-e->lba?-1:0;
}
int iso_read(struct iso *iso,struct extent e,uint32_t offset,void *output,uint32_t length){
 if(offset>e.size||length>e.size-offset)return -1;uint8_t *dst=output;
 while(length){uint32_t within=offset%2048,n=2048-within;if(n>length)n=length;
  if(!within&&n==2048){if(sector(iso,e.lba+offset/2048,dst))return -1;}
  else {if(sector(iso,e.lba+offset/2048,iso->sector))return -1;for(uint32_t i=0;i<n;++i)dst[i]=iso->sector[within+i];}
  offset+=n;dst+=n;length-=n;
 }return 0;
}
static int name_equal(const uint8_t *p,unsigned n,const char *s,unsigned len){
 if(n!=len){if(n!=len+2||p[len]!=';'||p[len+1]!='1')return 0;}
 for(unsigned i=0;i<len;++i)if(upper(p[i])!=upper(s[i]))return 0;return 1;
}
int iso_find(struct iso *iso,const char *path,struct extent *result){
 if(!path_safe(path)||sector(iso,16,iso->sector))return -1;
 static const uint8_t magic[7]={1,'C','D','0','0','1',1};
 for(unsigned i=0;i<7;++i)if(iso->sector[i]!=magic[i])return -1;
 if(iso->sector[156]<34||!(iso->sector[181]&2)||record(iso,iso->sector+156,result))return -1;
 for(unsigned depth=0;*path&&depth<16;++depth){const char *end=path;while(*end&&*end!='/'&&*end!='\\')++end;unsigned len=(unsigned)(end-path);int found=0;
  struct extent directory=*result;if(directory.size>256*1024)return -1;
  for(uint32_t off=0;off<directory.size&&!found;off+=2048){if(sector(iso,directory.lba+off/2048,iso->sector))return -1;
   uint32_t limit=directory.size-off;if(limit>2048)limit=2048;
   for(uint32_t pos=0;pos<limit;){const uint8_t *p=iso->sector+pos;unsigned n=p[0];if(!n)break;
    if(n<34||n>limit-pos||33u+p[32]>n)return -1;
    if(name_equal(p+33,p[32],path,len)){if((*end&&!(p[25]&2))||(!*end&&(p[25]&2))||record(iso,p,result))return -1;found=1;break;}pos+=n;
   }
  }
  if(!found)return -1;path=*end?end+1:end;
 }
 return *path?-1:0;
}
int boot_parse(const char *text,char *out,size_t cap){
 for(const char *p=text;*p;){const char *end=p;while(*end&&*end!='\r'&&*end!='\n')++end;const char *q=space(p);
  if(end-q>=4&&upper(q[0])=='B'&&upper(q[1])=='O'&&upper(q[2])=='O'&&upper(q[3])=='T'){
   q=space(q+4);if(*q=='='){q=space(q+1);const char *prefix="CDROM:";unsigned i=0;while(prefix[i]&&q<end&&upper(*q)==prefix[i]){++q;++i;}
    if(!prefix[i]){while(q<end&&(*q=='/'||*q=='\\'))++q;const char *tail=end;while(tail>q&&(tail[-1]==' '||tail[-1]=='\t'))--tail;
     size_t n=(size_t)(tail-q);if(!n||n>=cap)return -1;for(size_t j=0;j<n;++j)out[j]=q[j]=='\\'?'/':q[j];out[n]=0;return path_safe(out)?0:-1;
    }
   }
  }p=end;while(*p=='\r'||*p=='\n')++p;
 }return -1;
}
/* KUSEG image (base 0x00010000-0x001fffff): entry/base/bss to their KSEG0
 * alias, same RAM; h->kuseg remembers it. */
static void kuseg_normalise(struct exe_header *h){
 h->kuseg=h->base>=0x00010000u&&h->base<0x00200000u;
 if(!h->kuseg)return;
 h->base|=0x80000000u;if(h->entry<0x00200000u)h->entry|=0x80000000u;
 if(h->bss_size&&h->bss<0x00200000u)h->bss|=0x80000000u;
}
int exe_header_parse(const uint8_t *p,uint32_t file_size,struct exe_header *h){
 const char *magic="PS-X EXE";for(unsigned i=0;i<8;++i)if(p[i]!=(uint8_t)magic[i])return -1;
 h->entry=le32(p+16);h->gp=le32(p+20);h->base=le32(p+24);h->size=le32(p+28);h->bss=le32(p+40);h->bss_size=le32(p+44);
 kuseg_normalise(h);
 uint32_t sp=le32(p+48),add=le32(p+52);if(add>UINT32_MAX-sp)return -1;h->stack=sp?sp+add:0x801ffff0;
 if(!h->size||(h->size&3)||(h->base&3)||(h->entry&3)||h->base<0x80010000||h->base>=0x801c0000||h->size>0x801c0000-h->base||file_size<2048||h->size>file_size-2048||h->entry<h->base||h->entry>=h->base+h->size||h->stack<0x801f8000||h->stack>0x80200000)return -1;
 if(h->bss_size&&(h->bss<0x80010000||h->bss>=0x801c0000||h->bss_size>0x801c0000-h->bss))return -1;
 return 0;
}

#define EXE_STAGE_TOP 0x801c0000u
#define EXE_HIGH_LIMIT 0x801f8000u
int pv2_boot_header_parse(const uint8_t *p, uint32_t file_size, struct exe_header *h, uint32_t *load) {
    if (file_size < 2048u) return -1;
    if (!exe_header_parse(p, file_size, h)) {
        *load = h->base;
#ifdef PV2_FORCE_STAGE   /* test builds: exercise the staged start with any EXE */
        if (h->size <= EXE_STAGE_TOP - 0x80010000u) *load = (EXE_STAGE_TOP - h->size) & ~15u;
#endif
        return 0;
    }
    static const char magic[] = "PS-X EXE";
    for (unsigned i = 0; i < 8; ++i) if (p[i] != (uint8_t)magic[i]) return -1;
    h->entry = le32(p + 16); h->gp = le32(p + 20); h->base = le32(p + 24); h->size = le32(p + 28);
    h->bss = le32(p + 40); h->bss_size = le32(p + 44);
    kuseg_normalise(h);
    uint32_t sp = le32(p + 48), add = le32(p + 52);
    if (add > 0xffffffffu - sp) return -1;
    h->stack = sp ? sp + add : 0x801ffff0u;
    if (!h->size || (h->size & 3u) || (h->base & 3u) || (h->entry & 3u) || h->base < 0x80010000u ||
        h->base >= EXE_HIGH_LIMIT || h->size > EXE_HIGH_LIMIT - h->base || h->size > EXE_STAGE_TOP - 0x80010000u ||
        h->size > file_size - 2048u || h->entry < h->base || h->entry >= h->base + h->size ||
        h->stack < 0x801f8000u || h->stack > 0x80200000u)
        return -1;
    if (h->bss_size && (h->bss < 0x80010000u || h->bss >= EXE_HIGH_LIMIT || h->bss_size > EXE_HIGH_LIMIT - h->bss))
        return -1;
    *load = (EXE_STAGE_TOP - h->size) & ~15u;
    return 0;
}

int apply_target(const struct target *t,uint8_t *memory,const struct exe_header *h,unsigned slot,uint8_t fd,uint32_t stride,uint32_t offset,uint32_t baud,uint32_t ack){
 if(h->base!=t->base||h->size!=t->size||h->entry!=t->entry||slot>1||t->start<t->base||t->end>0x801f8000||(t->start<0x801f0000&&t->end>0x801c0000)||t->start>=t->end||(t->start<t->base+t->size&&t->end>t->base+t->size)||t->payload_size>t->end-t->start||t->config<t->start||t->config+20>t->start+t->payload_size||!((stride==2048&&offset==0)||(stride==2352&&(offset==16||offset==24))))return -1;
 if(h->bss_size&&t->start>=t->base+t->size&&h->bss+h->bss_size>t->start)return -1;
 if(t->baud<t->start||t->baud+4>t->start+t->payload_size||baud<0x08||baud>0x88||(baud&1)||t->ack<t->start||t->ack+4>t->start+t->payload_size||ack!=1)return -1;
 for(uint32_t i=0;i<t->call_count;++i){const struct call_patch *p=t->calls+i;if(p->address<t->base||p->address>t->base+t->size-4||le32(memory+p->address-t->base)!=p->before)return -1;}
 for(uint32_t i=0;i<t->literal_count;++i){const struct literal *p=t->literals+i;if(p->address<t->base||p->address>t->base+t->size-4||le32(memory+p->address-t->base)!=p->value)return -1;}
 for(uint32_t i=0;i<t->veneer_count;++i){const struct call_patch *p=t->veneers+i;if(p->address<t->base||p->address>t->base+t->size-4||le32(memory+p->address-t->base)!=p->before)return -1;}
 for(uint32_t i=0;i<t->end-t->start;++i)memory[t->start-t->base+i]=i<t->payload_size?t->payload[i]:0;
 for(uint32_t i=0;i<t->call_count;++i)put32(memory+t->calls[i].address-t->base,t->calls[i].after);
 for(uint32_t i=0;i<t->veneer_count;++i)put32(memory+t->veneers[i].address-t->base,t->veneers[i].after);
 uint8_t *c=memory+t->config-t->base;put32(c,0x45434d4d);put32(c+4,slot);put32(c+8,fd);put32(c+12,stride);put32(c+16,offset);put32(memory+t->baud-t->base,baud);put32(memory+t->ack-t->base,ack);return 0;
}
