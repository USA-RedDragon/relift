/** @file ios.c
 * @brief IOS IPC. Command blocks are in guest RAM, never host structs.
 * Wire format: WiiBrew IPC and libogc ios.c. */
#include "ios.h"
#include <stdlib.h>
#include <string.h>

enum { NFD=24, QUEUE=64, INVALID=-4, NOENT=-6, FULL=-5 };
typedef enum { UNUSED, FS, DI } device;
struct rl_wii_ios {
    rl_ios_bus bus;
    device fd[NFD];
    uint32_t replies[QUEUE];
    uint32_t drive_error;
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
static int dispatch(rl_wii_ios *s,uint32_t cmd,uint32_t fd,const uint8_t *args)
{
    if (cmd==1) return open_path(s,word(args));
    if (fd>=NFD || !s->fd[fd]) return INVALID;
    if (cmd==2) {s->fd[fd]=UNUSED; return 0;}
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
    if(s) s->bus=bus;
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
