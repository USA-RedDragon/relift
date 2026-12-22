/** @file ios.c
 * @brief IOS IPC. Command blocks are in guest RAM, never host structs.
 * Wire format: WiiBrew IPC and libogc ios.c. */
#include "ios.h"
#include "wii_nand.h"
#include "wii_bt.h"
#include "core.h"
#include <relift/settings.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { NFD=24, QUEUE=64, INVALID=-4, NOENT=-6, FULL=-5 };
/* A device takes about 4000 time base ticks to reply to a request, and replies reach Broadway one at a time
 * (Dolphin IOS.cpp, IPCReply's default delay and m_last_reply_time, from hardware tests). */
enum { REPLY_TICKS=4000 };
typedef enum { UNUSED, FS, DI, ES, FILE_HANDLE, STM, HOOK, SD, USB, NCD } device;
enum { DEFERRED=INT32_MIN };
typedef struct { uint8_t *data; uint32_t size,addr,fd; uint8_t endpoint; } waiting;
struct rl_wii_ios {
    rl_ios_bus bus;
    device fd[NFD];
    rl_wii_nand *nand;
    int file[NFD];
    rl_wii_bt *bt;
    waiting pending[3];
    uint32_t power;
    bool reboot;
    uint32_t replies[QUEUE];
    /* When each queued reply may reach Broadway (time base ticks), and when the last one does. */
    uint64_t due[QUEUE], last_due;
    uint32_t drive_error, version;
    uint64_t title;
    unsigned head, count;
    /* debug.ios_trace: log each request, its reply, and when a reply waits for the Broadway side. */
    bool trace;
    uint32_t held;
};

static const char *const command_names[] = {"?", "open", "close", "read", "write", "seek", "ioctl", "ioctlv"};
static const char *command_name(uint32_t cmd) { return cmd < 8 ? command_names[cmd] : "?"; }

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
static rl_wii_nand *storage(rl_wii_ios *s)
{
    if(!s->nand) s->nand=rl_wii_nand_mount(s->bus.nand_root,(uint32_t)s->title,s->bus.widescreen);
    return s->nand;
}
static int open_path(rl_wii_ios *s,uint32_t addr,uint32_t mode)
{
    const char *path=(const char *)span(s,addr,64);
    if (!path || !memchr(path,0,64)) return INVALID;
    device type;
    if (!strcmp(path,"/dev/di")) type=DI;
    else if (!strcmp(path,"/dev/fs")) type=FS;
    else if (!strcmp(path,"/dev/es")) type=ES;
    else if(!strcmp(path,"/dev/stm/immediate") || !strcmp(path,"/dev/stm")) type=STM;
    else if(!strcmp(path,"/dev/stm/eventhook")) type=HOOK;
    else if(!strcmp(path,"/dev/sdio/slot0") || !strcmp(path,"/dev/sdio")) type=SD;
    else if(!strcmp(path,"/dev/usb/oh1") || !strcmp(path,"/dev/usb/oh1/57e/305") || !strcmp(path,"/dev/usb/oh1/057e/0305")) type=USB;
    else if(!strcmp(path,"/dev/net/ncd/manage")) type=NCD;
    else if(path[0]=='/' && strncmp(path,"/dev/",5)) type=FILE_HANDLE;
    else return NOENT;
    for (int i=0;i<NFD;i++) {
        if(s->fd[i]) continue;
        if(type==FILE_HANDLE) {
            if(!storage(s)) return -101;
            int file=rl_wii_nand_open(s->nand,path,(int)mode);
            if(file<0) return file;
            s->file[i]=file;
        }
        s->fd[i]=type;return i;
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
/* Each IOS's version word at 0x80003140 (major << 16 | revision), from Dolphin's VersionInfo.cpp. */
static const uint32_t versions[]={
    0x40003,0x9040a,0xb000a,0xc020e,0xd0408,0xe0408,0xf0408,0x110408,0x14000c,0x15040f,0x16050e,0x1c070f,
    0x1e0a10,0x1f0e18,0x210e18,0x220e18,0x230e18,0x240e18,0x25161f,0x26101c,0x280911,0x290e17,0x2b0e17,
    0x2d0e17,0x2e0e17,0x30101c,0x321319,0x331219,0x34161d,0x35161f,0x37161f,0x38161e,0x39171f,0x3a1820,
    0x3b2421,0x3c181e,0x3d161e,0x3e191e,0x461a1f,0x501b20};
static uint32_t version_word(uint32_t major)
{
    for(unsigned i=0;i<sizeof versions/sizeof *versions;i++) if(versions[i]>>16==major) return versions[i];
    return 0;
}
static void reload(rl_wii_ios *s,uint32_t version)
{
    if(s->nand) {rl_wii_nand_free(s->nand);s->nand=NULL;}
    if(s->bt) {rl_wii_bt_destroy(s->bt);s->bt=NULL;}
    memset(s->pending,0,sizeof s->pending);
    s->count=s->head=s->power=0;
    s->version=version;
    memset(s->fd,0,sizeof s->fd);
    s->drive_error=0;
    uint8_t *info=span(s,0x3140,8);
    uint32_t known=version_word(version);
    if(info) {store(info,known ? known : version<<16);store(info+4,0x08221000);}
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
        reload(s,system?(uint32_t)title:s->version);
        s->reboot=s->bus.ack!=NULL;return 0;
    case 0x21:return 0;
    case 0x16:
        /* GetConsumption(ticket id, limits, count): a disc ticket has no limits. */
        if(ni!=1 || no!=2 || v[2].n<4) return INVALID;
        store(v[2].p,0);return 0;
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
static const char *filename(buffer b,unsigned offset)
{
    if(offset>=b.n) return NULL;
    const char *p=(const char *)b.p+offset;
    unsigned n=b.n-offset;
    return memchr(p,0,n<64?n:64)?p:NULL;
}
static int isfs(rl_wii_nand *nand,uint32_t op,buffer in,buffer out)
{
    if(!nand) return -101;
    if(op==13) return 0;
    if(op==2 && out.n>=28) {
        const uint32_t stats[]={0x4000,0x7bc0,0,0,0x300,0x17ff,0};
        for(unsigned i=0;i<7;i++) store(out.p+i*4,stats[i]);
        return 0;
    }
    bool attr=op==3 || op==5 || op==9;
    const char *path=filename(in,attr?6:0);
    if(!path) return -101;
    if(attr && in.n>=74) {
        rl_wii_attr a={.uid=word(in.p),.gid=(uint16_t)(word(in.p+2)),.owner=in.p[70],.group=in.p[71],.other=in.p[72],.attr=in.p[73]};
        if(op==5) return rl_wii_nand_setattr(nand,path,&a);
        return rl_wii_nand_create(nand,path,op==3,&a);
    }
    if(op==6 && out.n>=74) {
        rl_wii_attr a;
        int result=rl_wii_nand_getattr(nand,path,&a);
        if(result) return result;
        memmove(out.p+6,path,strlen(path)+1);
        store(out.p,a.uid);out.p[4]=(uint8_t)(a.gid>>8);out.p[5]=(uint8_t)a.gid;
        out.p[70]=a.owner;out.p[71]=a.group;out.p[72]=a.other;out.p[73]=a.attr;
        return 0;
    }
    if(op==7) return rl_wii_nand_delete(nand,path);
    if(op==8 && filename(in,64)) return rl_wii_nand_rename(nand,path,filename(in,64));
    return -101;
}
static int directory(rl_wii_nand *nand,uint32_t op,buffer *v,unsigned ni,unsigned no)
{
    if(!nand || !ni || !filename(v[0],0)) return -101;
    const char *path=filename(v[0],0);
    if(op==12 && ni==1 && no==2 && v[1].n>=4 && v[2].n>=4) {
        uint32_t blocks,inodes;
        int result=rl_wii_nand_usage(nand,path,&blocks,&inodes);
        if(!result){store(v[1].p,blocks);store(v[2].p,inodes);}
        return result;
    }
    if(op!=4 || ni!=no || ni>2 || v[ni+no-1].n<4) return -101;
    uint32_t count=0;
    if(ni==2) {
        if(v[1].n<4) return -101;
        count=word(v[1].p);
        if(count>v[2].n/13) return -101;
    }
    int result=rl_wii_nand_list(nand,path,ni==2?(char *)v[2].p:NULL,&count);
    if(!result) store(v[ni+no-1].p,count);
    return result;
}
static int usb(rl_wii_ios *s,uint32_t fd,uint32_t addr,uint32_t op,buffer *v,unsigned ni,unsigned no)
{
    if(op>2 || ni!=(op?2u:6u) || no!=1 || !v[0].n || !v[ni].n) return INVALID;
    uint8_t ep=op?v[0].p[0]:0;
    if((op==2 && ep!=0x81) || (op==1 && ep!=2 && ep!=0x82)) return INVALID;
    if(!s->bt) s->bt=rl_wii_bt_create();
    if(!s->bt) return FULL;
    waiting *w=&s->pending[ep==0x81?1:2];
    if(ep>=0x80 && w->data) return -8;
    int result=rl_wii_bt_transfer(s->bt,ep,v[ni].p,v[ni].n);
    if(result || ep<0x80) return result;
    *w=(waiting){v[ni].p,v[ni].n,addr,fd,ep};
    return DEFERRED;
}
static int vectors(rl_wii_ios *s,uint32_t fd,uint32_t addr,const uint8_t *args)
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
    device type=s->fd[fd];
    if(type==USB) return usb(s,fd,addr,op,v,ni,no);
    if(type==NCD) {
        /* The console has no network. GetLinkStatus (7): result 0, link LINK_NONE (2, Dolphin's WiiNetConfig.h).
         * The socket device /dev/net/ip/top is absent, so libogc's net_init ends with an error at once. */
        if(op!=7 || ni!=0 || no!=1 || v[0].n<8) return INVALID;
        store(v[0].p,0);store(v[0].p+4,2);return 0;
    }
    if(type==FS) return directory(storage(s),op,v,ni,no);
    if(type==ES) return es(s,op,v,ni,no);
    if(type==DI && op==0x8b && ni==3 && no==2 && v[4].n>=4) {
        if(!s->bus.read_disc || metadata(s,s->title,v[3],false)) return 2;
        store(v[4].p,0);return 1;
    }
    return INVALID;
}
static void complete(rl_wii_ios *s,uint32_t addr,uint32_t cmd,int result)
{
    if(s->trace) rl_log(RL_LOG_INFO,"wii-ios","ios reply %08x %s result %d",addr,command_name(cmd),result);
    uint8_t *p=span(s,addr,32);
    store(p,8); store(p+4,(uint32_t)result); store(p+8,cmd);
    uint64_t due=0;
    if(s->bus.ticks) {
        uint64_t now=s->bus.ticks(s->bus.ctx);
        due=(now>s->last_due ? now : s->last_due)+REPLY_TICKS;
        s->last_due=due;
    }
    s->due[(s->head+s->count)%QUEUE]=due;
    s->replies[(s->head+s->count++)%QUEUE]=addr;
}
static void finish(rl_wii_ios *s,waiting *w,int result)
{
    complete(s,w->addr,w->endpoint?7:6,result);
    *w=(waiting){0};
}
void rl_ios_event(rl_wii_ios *s,uint32_t event)
{
    waiting *w=&s->pending[0];
    if(!w->data || s->count==QUEUE) return;
    store(w->data,event);finish(s,w,0);rl_ios_poll(s);
}
uint32_t rl_ios_power_request(const rl_wii_ios *s) {return s->power;}
static int stm(rl_wii_ios *s,uint32_t fd,uint32_t addr,uint32_t op,buffer out)
{
    waiting *w=&s->pending[0];
    if(s->fd[fd]==HOOK) {
        if(op!=0x1000 || out.n<4) return INVALID;
        if(w->data) return -8;
        *w=(waiting){out.p,out.n,addr,fd,0};return DEFERRED;
    }
    switch(op) {
    case 0x2001:case 0x2002:case 0x2003:case 0x2004:s->power=op;return 0;
    case 0x3002:
        if(!w->data) return NOENT;
        store(w->data,0);finish(s,w,0);return 0;
    case 0x3001:case 0x7001:if(out.n<4) return INVALID;store(out.p,0);return 0;
    case 0x5001:case 0x6001:case 0x6002:return 0;
    default:return INVALID;
    }
}
static int dispatch(rl_wii_ios *s,uint32_t addr,uint32_t cmd,uint32_t fd,const uint8_t *args)
{
    if (cmd==1) return open_path(s,word(args),word(args+4));
    if (fd>=NFD || !s->fd[fd]) return INVALID;
    bool file=s->fd[fd]==FILE_HANDLE;
    if (cmd==2) {
        for(unsigned i=0;i<3;i++) if(s->pending[i].data && s->pending[i].fd==fd) finish(s,&s->pending[i],-4);
        s->fd[fd]=UNUSED; return file?rl_wii_nand_close(s->nand,s->file[fd]):0;}
    if(file && cmd==5) return rl_wii_nand_seek(s->nand,s->file[fd],(int32_t)word(args),(int)word(args+4));
    if(file && (cmd==3 || cmd==4)) {
        uint32_t n=word(args+4);
        uint8_t *p=span(s,word(args),n);
        if(!p) return INVALID;
        return cmd==3?rl_wii_nand_read(s->nand,s->file[fd],p,n):rl_wii_nand_write(s->nand,s->file[fd],p,n);
    }
    if(cmd==7) return vectors(s,fd,addr,args);
    if(cmd==6) {
        uint32_t a=word(args+8),b=word(args+16);
        buffer in={span(s,word(args+4),a),a},out={span(s,word(args+12),b),b};
        if ((a&&!in.p)||(b&&!out.p)) return INVALID;
        if(s->fd[fd]==STM || s->fd[fd]==HOOK) return stm(s,fd,addr,word(args),out);
        if(s->fd[fd]==SD && word(args)==11 && out.n>=4) {store(out.p,0);return 0;}
        if(s->fd[fd]==DI) return disc(s,word(args),in,out);
        if(s->fd[fd]==FS) return isfs(storage(s),word(args),in,out);
        if(file && word(args)==11 && out.n>=8) {
            uint32_t size,pos;
            int result=rl_wii_nand_stat(s->nand,s->file[fd],&size,&pos);
            if(!result){store(out.p,size);store(out.p+4,pos);}
            return result;
        }
    }
    return INVALID;
}
rl_wii_ios *rl_ios_create(rl_ios_bus bus)
{
    rl_wii_ios *s=calloc(1,sizeof *s);
    if(s) {
        s->bus=bus;
        s->trace=rl_setting_bool("debug.ios_trace");
        uint8_t id[32]={0};
        if(bus.read_disc && bus.read_disc(bus.ctx,0,id,sizeof id)) s->title=UINT64_C(0x1000000000000)|word(id);
        /* The IOS the system menu would have booted from the disc's TMD, which the apploader records at 0x3188;
         * IOS 58 when there is no request (a homebrew DOL) or the IOS is unknown. */
        uint8_t *asked=span(s,0x3188,4);
        uint32_t major=asked ? word(asked)>>16 : 0;
        reload(s,major && version_word(major) ? major : 58);
    }
    return s;
}
void rl_ios_free(rl_wii_ios *s) {if(s && s->nand) rl_wii_nand_free(s->nand);if(s && s->bt) rl_wii_bt_destroy(s->bt);free(s);}
void rl_ios_poll(void *user)
{
    rl_wii_ios *s=user;
    if(s->reboot) {s->reboot=!s->bus.ack(s->bus.ctx);return;}
    if(s->bt) {
        if(s->bus.milliseconds) rl_wii_bt_tick(s->bt,s->bus.milliseconds(s->bus.ctx));
        for(unsigned i=1;i<3 && s->count<QUEUE;i++) {
            waiting *w=&s->pending[i];
            if(!w->data) continue;
            int result=rl_wii_bt_transfer(s->bt,w->endpoint,w->data,w->size);
            if(result) finish(s,w,result);
        }
    }
    bool due = s->count && (!s->bus.ticks || s->bus.ticks(s->bus.ctx) >= s->due[s->head]);
    if (due && s->bus.reply(s->bus.ctx,s->replies[s->head])) {
        if(s->trace) rl_log(RL_LOG_INFO,"wii-ios","ios delivered %08x",s->replies[s->head]);
        s->held=0;
        s->head=(s->head+1)%QUEUE;
        s->count--;
    } else if (due && s->trace && s->held!=s->replies[s->head]) {
        /* Once per reply: the IPC registers still hold the last request or an unacknowledged reply. */
        s->held=s->replies[s->head];
        rl_log(RL_LOG_INFO,"wii-ios","ios held %08x (%u queued)",s->held,s->count);
    }
}
uint64_t rl_ios_next(const rl_wii_ios *s) {return s->count ? s->due[s->head] : UINT64_MAX;}
void rl_ios_request(void *user,uint32_t addr)
{
    rl_wii_ios *s=user;
    uint8_t *p=span(s,addr,32);
    if(!p || s->count>QUEUE-4) return;
    uint32_t cmd=word(p);
    if(s->trace) {
        const char *path=cmd==1 ? (const char *)span(s,word(p+12),64) : NULL;
        rl_log(RL_LOG_INFO,"wii-ios","ios request %08x %s fd %u args %08x %08x %08x %08x%s%.64s",addr,command_name(cmd),
               word(p+8),word(p+12),word(p+16),word(p+20),word(p+24),path ? " " : "",path && memchr(path,0,64) ? path : "");
    }
    int result=dispatch(s,addr,cmd,word(p+8),p+12);
    if(result!=DEFERRED && !s->reboot) complete(s,addr,cmd,result);
    rl_ios_poll(s);
}
