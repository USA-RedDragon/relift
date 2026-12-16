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
static int dispatch(rl_wii_ios *s,uint32_t cmd,uint32_t fd,const uint8_t *args)
{
    if (cmd==1) return open_path(s,word(args));
    if (fd>=NFD || !s->fd[fd]) return INVALID;
    if (cmd==2) {s->fd[fd]=UNUSED; return 0;}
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
