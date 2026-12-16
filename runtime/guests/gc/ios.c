/** @file ios.c
 * @brief IOS IPC. Command blocks are in guest RAM, never host structs.
 * Wire format: WiiBrew IPC and libogc ios.c. */
#include "ios.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { NFD=24, QUEUE=64, INVALID=-4, NOENT=-6, FULL=-5 };
typedef enum { UNUSED, FS, DI, ES } device;
struct rl_wii_ios {
    rl_ios_bus bus;
    device fd[NFD];
    uint32_t replies[QUEUE];
    uint32_t drive_error, version;
    uint64_t title;
    unsigned head, count;
};

static uint32_t word(const uint8_t *p)
{
    return (uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 | (uint32_t)p[2]<<8 | p[3];
}
static void store(uint8_t *p, uint32_t v)
{
    p[0]=(uint8_t)(v>>24); p[1]=(uint8_t)(v>>16); p[2]=(uint8_t)(v>>8); p[3]=(uint8_t)v;
}
static uint8_t *span(rl_wii_ios *s,uint32_t addr,size_t n)
{
    return s->bus.map(s->bus.ctx,addr,n);
}
static int open_path(rl_wii_ios *s,uint32_t addr)
{
    const char *path=(const char *)span(s,addr,64);
    if (!path || !memchr(path,0,64)) return INVALID;
    device type;
    if (!strcmp(path,"/dev/di")) type=DI;
    else if (!strcmp(path,"/dev/fs")) type=FS;
    else if (!strcmp(path,"/dev/es")) type=ES;
    else return NOENT;
    for (int i=0;i<NFD;i++) {
        if (!s->fd[i]) {s->fd[i]=type; return i;}
    }
    return FULL;
}
typedef struct { uint8_t *p; uint32_t n; } buffer;
static int disc(rl_wii_ios *s,uint32_t op,buffer in,buffer out)
{
    if(in.n<12) return INVALID;
    bool mounted=s->bus.read_disc!=NULL;
    switch(op) {
    case 0x70: case 0x71: case 0x8d: {
        uint32_t len=op==0x70?32:word(in.p+4);
        uint64_t offset=op==0x70?0:(uint64_t)word(in.p+8)*4;
        if(!len || len>out.n) return INVALID;
        if(mounted && s->bus.read_disc(s->bus.ctx,offset,out.p,len)) return 1;
        s->drive_error=mounted?0x52100:0x3023a00;
        return 2;
    }
    case 0x12:
        if(out.n<32) return INVALID;
        memset(out.p,0,32); return 1;
    case 0x7a: case 0x88: case 0x95: case 0x96: case 0xe0: {
        if(out.n<4) return INVALID;
        uint32_t value=0;
        if(op==0x88) value=mounted?2:1;
        if(op==0x7a) value=!mounted;
        if(op==0xe0) {value=s->drive_error; s->drive_error=0;}
        store(out.p,value);return 1;
    }
    case 0xab: case 0x79: return mounted?1:2;
    case 0x7e: case 0x7f: case 0x85: case 0x86: case 0x89: case 0x8a: case 0x8c: case 0xdd: case 0xe3: return 1;
    default: return INVALID;
    }
}
static void store64(uint8_t *p,uint64_t value)
{
    store(p,(uint32_t)(value>>32));store(p+4,(uint32_t)value);
}
static void reload(rl_wii_ios *s,uint32_t version)
{
    s->version=version;
    memset(s->fd,0,sizeof s->fd);
    s->drive_error=0;
    uint8_t *info=span(s,0x3140,8);
    if(info) {store(info,(version<<16)|6176);store(info+4,0x08221000);}
}
/* Only a structural description of the selected partition. No signed content,
 * issuer, key material or ticket from the host is consumed or generated. */
enum { TMD_SIZE=0x1e4, VIEW_SIZE=0x5c, TICKET_VIEW=0xd8 };
static int metadata(rl_wii_ios *s,uint64_t title,buffer dst,bool view)
{
    unsigned size=view?VIEW_SIZE:TMD_SIZE;
    if(dst.n<size) return INVALID;
    memset(dst.p,0,size);
    if(!view) store(dst.p,0x10001);
    uint8_t *fields=dst.p+(view?4:0x184);
    store64(fields,UINT64_C(0x100000000)|s->version);
    store64(fields+8,title);
    store(fields+16,1);
    return 0;
}
static int es(rl_wii_ios *s,uint32_t op,buffer *v,unsigned ni,unsigned no)
{
    buffer out=no?v[ni]:(buffer){0};
    uint64_t title=s->title;
    if(op==8 || (op>=0x12 && op<=0x15) || op==0x1d || op==0x21 || op==0x34 || op==0x35) {
        if(!ni || v[0].n<8) return INVALID;
        title=(uint64_t)word(v[0].p)<<32|word(v[0].p+4);
    }
    bool system=title>>32==1 && (uint32_t)title>=3 && (uint32_t)title<256;
    if(title!=s->title && !system && op!=0x12) return -106;
    switch(op) {
    case 8:
        if(ni!=2 || no || v[1].n<TICKET_VIEW) return INVALID;
        reload(s,system?(uint32_t)title:s->version);return 0;
    case 0x21:return 0;
    case 0x0d:case 0x0f:case 0x20:
        if(out.n<8) return INVALID;
        store64(out.p,title);return 0;
    case 0x1d:
        if(out.n<30) return INVALID;
        snprintf((char *)out.p,30,"/title/%08x/%08x/data",(unsigned)(title>>32),(unsigned)title);return 0;
    case 0x13:case 0x1b:
        if(out.n<TICKET_VIEW || (op==0x13 && (ni!=2 || v[1].n<4 || !word(v[1].p)))) return INVALID;
        memset(out.p,0,TICKET_VIEW);store64(out.p+16,title);return 0;
    case 0x15:case 0x1a:case 0x35:case 0x3a:
        return metadata(s,title,out,op==0x15 || op==0x1a);
    default:break;
    }
    if(out.n<4) return INVALID;
    uint32_t result;
    switch(op) {
    case 7:result=0;break;
    case 0x0c:case 0x0e:result=1;break;
    case 0x12:result=system || title==s->title;break;
    case 0x14:case 0x19:result=VIEW_SIZE;break;
    case 0x34:case 0x39:result=TMD_SIZE;break;
    default:return INVALID;
    }
    store(out.p,result);return 0;
}
static int vectors(rl_wii_ios *s,device type,const uint8_t *args)
{
    uint32_t op=word(args),ni=word(args+4),no=word(args+8);
    buffer v[16]={0};
    if(ni>16 || no>16-ni) return INVALID;
    uint8_t *table=span(s,word(args+12),(ni+no)*8);
    if(!table && ni+no) return INVALID;
    for(unsigned i=0;i<ni+no;i++) {
        v[i].n=word(table+i*8+4);
        v[i].p=span(s,word(table+i*8),v[i].n);
        if(v[i].n && !v[i].p) return INVALID;
    }
    if(type==ES) return es(s,op,v,ni,no);
    if(type==DI && op==0x8b && ni==3 && no==2 && v[4].n>=4) {
        if(!s->bus.read_disc || metadata(s,s->title,v[3],false)) return 2;
        store(v[4].p,0);return 1;
    }
    return INVALID;
}
static int dispatch(rl_wii_ios *s,uint32_t cmd,uint32_t fd,const uint8_t *args)
{
    if (cmd==1) return open_path(s,word(args));
    if (fd>=NFD || !s->fd[fd]) return INVALID;
    if (cmd==2) {s->fd[fd]=UNUSED; return 0;}
    if(cmd==7) return vectors(s,s->fd[fd],args);
    if(cmd==6) {
        uint32_t a=word(args+8),b=word(args+16);
        buffer in={span(s,word(args+4),a),a},out={span(s,word(args+12),b),b};
        if ((a&&!in.p)||(b&&!out.p)) return INVALID;
        if(s->fd[fd]==DI) return disc(s,word(args),in,out);
    }
    return INVALID;
}
rl_wii_ios *rl_ios_create(rl_ios_bus bus)
{
    rl_wii_ios *s=calloc(1,sizeof *s);
    if(s) {
        s->bus=bus;
        uint8_t id[32]={0};
        if(bus.read_disc && bus.read_disc(bus.ctx,0,id,sizeof id)) s->title=UINT64_C(0x1000000000000)|word(id);
        reload(s,58);
    }
    return s;
}
void rl_ios_free(rl_wii_ios *s) {free(s);}
void rl_ios_poll(void *user)
{
    rl_wii_ios *s=user;
    if (s->count && s->bus.reply(s->bus.ctx,s->replies[s->head])) {
        s->head=(s->head+1)%QUEUE;
        s->count--;
    }
}
void rl_ios_request(void *user,uint32_t addr)
{
    rl_wii_ios *s=user;
    uint8_t *p=span(s,addr,32);
    if(!p || s->count==QUEUE) return;
    uint32_t cmd=word(p);
    int result=dispatch(s,cmd,word(p+8),p+12);
    store(p,8); store(p+4,(uint32_t)result); store(p+8,cmd);
    s->replies[(s->head+s->count++)%QUEUE]=addr;
    rl_ios_poll(s);
}
