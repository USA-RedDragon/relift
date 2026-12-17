/** @file test_ios.c
 * @brief IOS wire tests: physical addresses, big-endian command blocks and replies. */
#include "runner.h"
#include "ios.h"
#include "wii_settings.h"
#include "core.h"
#include "gdbstub.h"
#include <relift/settings.h>
#include <string.h>
#include <stdlib.h>
#include <ftw.h>
#include <unistd.h>

static uint8_t ram[0x8000];
static uint32_t mailbox;
static uint8_t *map(void *ctx, uint32_t addr, size_t len)
{
    (void)ctx;
    return addr < sizeof ram && len <= sizeof ram - addr ? ram + addr : NULL;
}
static bool reply(void *ctx, uint32_t addr)
{
    (void)ctx;
    if (mailbox) return false;
    mailbox = addr;
    return true;
}
static void put(unsigned offset, uint32_t value)
{
    for (int i = 3; i >= 0; --i) {
        ram[offset+i] = (uint8_t)value;
        value >>= 8;
    }
}
static uint32_t get(unsigned offset)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i) value = value * 256 + ram[offset+i];
    return value;
}
static bool read_disc(void *ctx, uint64_t offset, void *out, uint32_t n)
{
    (void)ctx;
    if (!offset && n==32) {memset(out,0,32); memcpy(out,"TEST01",6);return true;}
    if (offset==UINT64_C(0x100000004) && n==4) {memcpy(out,"wide",4);return true;}
    return false;
}
static rl_wii_ios *start(void)
{
    memset(ram,0,sizeof ram);
    mailbox = 0;
    return rl_ios_create((rl_ios_bus){.map=map,.reply=reply,.read_disc=read_disc});
}
static int call(rl_wii_ios *ios, uint32_t cmd, int fd, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e)
{
    mailbox = 0;
    uint32_t words[] = {cmd,0,(uint32_t)fd,a,b,c,d,e};
    for (unsigned i=0; i<8; i++) put(0x100+4*i,words[i]);
    rl_ios_request(ios,0x100);
    if (mailbox != 0x100 || get(0x100)!=8 || get(0x108)!=cmd) return -999;
    return (int32_t)get(0x104);
}
static int device(rl_wii_ios *ios, const char *path)
{
    memcpy(ram+0x200,path,strlen(path)+1);
    return call(ios,1,0,0x200,0,0,0,0);
}
static void vec(unsigned i,uint32_t addr,uint32_t n)
{
    put(0x300+i*8,addr);put(0x304+i*8,n);
}
static int clean_nand(const char *path,const struct stat *st,int flag,struct FTW *walk)
{
    (void)st;(void)flag;(void)walk;
    return remove(path);
}
TEST(wii_ios_stm_and_offline_devices)
{
    rl_wii_ios *s=start();
    int sd=device(s,"/dev/sdio/slot0");
    put(0x500,0xffff);
    CHECK_EQ(call(s,6,sd,11,0,0,0x500,4),0);
    CHECK_EQ(get(0x500),0);
    CHECK_EQ(device(s,"/dev/net/ip/top"),-6);
    CHECK_EQ(device(s,"/dev/net/kd/request"),-6);
    CHECK_EQ(device(s,"/dev/wc24"),-6);
    int stm=device(s,"/dev/stm/immediate");
    int event=device(s,"/dev/stm/eventhook");
    CHECK(stm>=0 && event>=0);
    put(0x300,6);put(0x308,(uint32_t)event);put(0x30c,0x1000);put(0x318,0x500);put(0x31c,4);
    mailbox=0;rl_ios_request(s,0x300);CHECK_EQ(mailbox,0);
    rl_ios_event(s,0x20000);
    CHECK_EQ(mailbox,0x300);CHECK_EQ(get(0x500),0x20000);
    CHECK_EQ(call(s,6,stm,0x2003,0,0,0,0),0);
    CHECK_EQ(rl_ios_power_request(s),0x2003);
    rl_ios_free(s);
}
#if defined(RL_DEBUG_STUB) /* rl_log_tail reads the diagnostic snapshot ring. */
TEST(wii_ios_trace_logs_each_request_and_its_reply)
{
    rl_wii_declare_settings();
    rl_settings_set("debug.ios_trace", "true");
    rl_wii_ios *s=start();
    int fd=device(s,"/dev/stm/immediate");
    CHECK(fd>=0);
    /* A reply the Broadway side cannot take yet is held, then delivered. */
    mailbox=0x999;
    memcpy(ram+0x200,"/dev/es",8);
    put(0x100,1);put(0x108,0);put(0x10c,0x200);
    rl_ios_request(s,0x100);
    mailbox=0;
    rl_ios_poll(s);
    CHECK_EQ(mailbox,0x100);
    char log[4096];
    rl_log_tail(log, sizeof log, 16);
    CHECK(strstr(log, "ios request 00000100 open fd 0 args 00000200 00000000 00000000 00000000 /dev/stm/immediate"));
    CHECK(strstr(log, "ios reply 00000100 open result"));
    CHECK(strstr(log, "ios held 00000100"));
    CHECK(strstr(log, "ios delivered 00000100"));
    rl_settings_set("debug.ios_trace", "false");
    rl_ios_free(s);
}
#endif

static uint64_t g_ticks;
static uint64_t ticks(void *ctx) { (void)ctx; return g_ticks; }

TEST(wii_ios_replies_after_the_hardware_reply_time)
{
    /* A device reply reaches Broadway about 4000 time base ticks after its request, and replies come one after
     * another (Dolphin IOS.cpp, from hardware tests): a reply raised at once lets a handler that acknowledges one
     * reply find the next one already raised, and the thread it woke never runs. */
    memset(ram,0,sizeof ram);
    mailbox=0;
    g_ticks=1000;
    rl_wii_ios *s=rl_ios_create((rl_ios_bus){.map=map,.reply=reply,.read_disc=read_disc,.ticks=ticks});
    CHECK_EQ(rl_ios_next(s),UINT64_MAX);
    memcpy(ram+0x200,"/dev/stm/immediate",19);
    put(0x100,1);put(0x108,0);put(0x10c,0x200);
    rl_ios_request(s,0x100);
    memcpy(ram+0x280,"/dev/es",8);
    put(0x140,1);put(0x148,0);put(0x14c,0x280);
    rl_ios_request(s,0x140);
    CHECK_EQ(mailbox,0);
    CHECK_EQ(rl_ios_next(s),5000);
    g_ticks=4999;rl_ios_poll(s);
    CHECK_EQ(mailbox,0);
    g_ticks=5000;rl_ios_poll(s);
    CHECK_EQ(mailbox,0x100);
    mailbox=0;
    CHECK_EQ(rl_ios_next(s),9000);
    g_ticks=8999;rl_ios_poll(s);
    CHECK_EQ(mailbox,0);
    g_ticks=9000;rl_ios_poll(s);
    CHECK_EQ(mailbox,0x140);
    CHECK_EQ(rl_ios_next(s),UINT64_MAX);
    rl_ios_free(s);
}

TEST(wii_ios_boots_the_ios_the_apploader_asks_for)
{
    /* The system menu boots the IOS a disc's TMD names before the apploader runs; the apploader records it at
     * 0x80003188 (major << 16 | minimum revision) and the SDK's OSInit panics ("Failed to run app") when 0x80003140
     * holds another major or an older revision. Version words per IOS: Dolphin VersionInfo.cpp. */
    memset(ram,0,sizeof ram);
    put(0x3188,0x00351011);
    rl_wii_ios *s=rl_ios_create((rl_ios_bus){.map=map,.reply=reply,.read_disc=read_disc});
    CHECK_EQ(get(0x3140),0x0035161f);
    rl_ios_free(s);
    /* No request (a homebrew DOL) or an IOS without a known version: IOS 58. */
    memset(ram,0,sizeof ram);
    s=rl_ios_create((rl_ios_bus){.map=map,.reply=reply,.read_disc=read_disc});
    CHECK_EQ(get(0x3140),0x003a1820);
    rl_ios_free(s);
    memset(ram,0,sizeof ram);
    put(0x3188,0x00ff0001);
    s=rl_ios_create((rl_ios_bus){.map=map,.reply=reply,.read_disc=read_disc});
    CHECK_EQ(get(0x3140),0x003a1820);
    rl_ios_free(s);
}

TEST(wii_ios_network_manager_reports_no_link)
{
    /* The console has no network: NCD's manager is there (an absent one makes libogc's net_init retry forever, as
     * while IOS loads its network module) and reports no link; the socket device stays absent. */
    rl_wii_ios *s=start();
    int fd=device(s,"/dev/net/ncd/manage");
    CHECK(fd>=0);
    put(0x400,0xffffffff);put(0x404,0xffffffff);
    vec(0,0x400,0x20);
    CHECK_EQ(call(s,7,fd,7,0,1,0x300,0),0);
    CHECK_EQ(get(0x400),0);
    CHECK_EQ(get(0x404),2); /* LINK_NONE */
    CHECK_EQ(device(s,"/dev/net/ip/top"),-6);
    rl_ios_free(s);
}
TEST(wii_ios_usb)
{
    rl_wii_ios *s=start();
    int fd=device(s,"/dev/usb/oh1/57e/305");
    CHECK(fd>=0);
    vec(0,0x400,1);ram[0x400]=0x81;vec(1,0x420,2);ram[0x421]=32;vec(2,0x500,32);
    put(0x600,7);put(0x608,(uint32_t)fd);put(0x60c,2);put(0x610,2);put(0x614,1);put(0x618,0x300);
    mailbox=0;rl_ios_request(s,0x600);CHECK_EQ(mailbox,0);
    for(unsigned i=0;i<6;i++) vec(i,0x800+i*32,2);
    vec(6,0x900,3);ram[0x900]=3;ram[0x901]=12;
    CHECK_EQ(call(s,7,fd,0,6,1,0x300,0),3);
    mailbox=0;rl_ios_poll(s);
    CHECK_EQ(mailbox,0x600);CHECK_EQ(get(0x604),6);CHECK_EQ(ram[0x500],14);
    rl_ios_free(s);
}
TEST(wii_ios_isfs)
{
    char dir[PATH_MAX];
    CHECK(t_mkdtemp(dir, sizeof dir, "ios-test-XXXXXX"));
    rl_wii_ios *s=rl_ios_create((rl_ios_bus){.map=map,.reply=reply,.read_disc=read_disc,.nand_root=dir});
    int fs=device(s,"/dev/fs");
    const char *path="/title/00010000/54455354/data/slot";
    strcpy((char *)ram+0x406,path);
    ram[0x446]=3; ram[0x449]=8;
    CHECK_EQ(call(s,6,fs,9,0x400,76,0,0),0);
    CHECK_EQ(call(s,6,fs,6,0x406,64,0x500,76),0);
    CHECK_EQ(ram[0x549],8);
    int fd=call(s,1,0,0x406,3,0,0,0);
    CHECK(fd>=0);
    put(0x600,0x12345678);
    CHECK_EQ(call(s,4,fd,0x600,4,0,0,0),4);
    CHECK_EQ(call(s,5,fd,0,0,0,0,0),0);
    CHECK_EQ(call(s,3,fd,0x700,4,0,0,0),4);
    CHECK_EQ(get(0x700),0x12345678);
    CHECK_EQ(call(s,6,fd,11,0,0,0x800,8),0);
    CHECK_EQ(get(0x800),4);CHECK_EQ(get(0x804),4);
    CHECK_EQ(call(s,2,fd,0,0,0,0,0),0);
    strcpy((char *)ram+0x900,"/title/00010000/54455354/data");
    vec(0,0x900,64);vec(1,0xa00,4);vec(2,0xb00,13);vec(3,0xa00,4);put(0xa00,1);
    CHECK_EQ(call(s,7,fs,4,2,2,0x300,0),0);
    CHECK_EQ(get(0xa00),1);CHECK(!strcmp((char *)ram+0xb00,"slot"));
    CHECK_EQ(call(s,6,fs,7,0x406,64,0,0),0);
    rl_ios_free(s);
    CHECK_EQ(nftw(dir,clean_nand,8,FTW_DEPTH|FTW_PHYS),0);
}
TEST(wii_ios_es_metadata_reload)
{
    rl_wii_ios *s=start();
    int fd=device(s,"/dev/es");
    CHECK(fd>=0);
    CHECK_EQ(get(0x3140)>>16,58);
    vec(0,0x400,8);
    CHECK_EQ(call(s,7,fd,0x20,0,1,0x300,0),0);
    CHECK_EQ(get(0x400),0x10000);CHECK(!memcmp(ram+0x404,"TEST",4));
    vec(1,0x500,4);
    CHECK_EQ(call(s,7,fd,0x12,1,1,0x300,0),0);
    CHECK_EQ(get(0x500),1);
    vec(2,0x600,0xd8);
    CHECK_EQ(call(s,7,fd,0x13,2,1,0x300,0),0);
    CHECK_EQ(get(0x610),0x10000);
    CHECK_EQ(call(s,7,fd,0x34,1,1,0x300,0),0);
    CHECK_EQ(get(0x500),0x1e4);
    vec(2,0x600,0x1e4);
    CHECK_EQ(call(s,7,fd,0x35,2,1,0x300,0),0);
    CHECK_EQ(get(0x788),58);CHECK(!memcmp(ram+0x790,"TEST",4));
    CHECK_EQ(call(s,7,fd,0x35,UINT32_MAX,3,0x300,0),-4);
    put(0x400,1);put(0x404,36);vec(1,0x600,0xd8);
    CHECK_EQ(call(s,7,fd,8,2,0,0x300,0),0);
    CHECK_EQ(get(0x3140)>>16,36);
    CHECK_EQ(call(s,2,fd,0,0,0,0,0),-4);
    rl_ios_free(s);
}
TEST(wii_ios_es_a_disc_ticket_has_no_consumption_limits)
{
    /* ES_GetConsumption(u64 ticket id, tiklimit *limits, u32 *count) (WiiBrew /dev/es): a disc title's ticket
     * carries no play-time or launch-count limits, so the call succeeds with a count of 0, also without a limits
     * buffer. */
    rl_wii_ios *s=start();
    int fd=device(s,"/dev/es");
    CHECK(fd>=0);
    vec(0,0x400,8);put(0x400,0x10000);memcpy(ram+0x404,"TEST",4);
    vec(1,0x500,0x60);vec(2,0x580,4);put(0x580,0xffffffff);
    CHECK_EQ(call(s,7,fd,0x16,1,2,0x300,0),0);
    CHECK_EQ(get(0x580),0);
    vec(1,0,0);put(0x580,0xffffffff);
    CHECK_EQ(call(s,7,fd,0x16,1,2,0x300,0),0);
    CHECK_EQ(get(0x580),0);
    vec(2,0x580,2);
    CHECK_EQ(call(s,7,fd,0x16,1,2,0x300,0),-4);
    rl_ios_free(s);
}
TEST(wii_ios_di)
{
    rl_wii_ios *s=start();
    int fd=device(s,"/dev/di");
    CHECK_EQ(call(s,6,fd,0x70,0x400,32,0x500,32),1);
    CHECK(!memcmp(ram+0x500,"TEST01",6));
    put(0x404,4);put(0x408,0x40000001);
    CHECK_EQ(call(s,6,fd,0x71,0x400,32,0x500,4),1);
    CHECK(!memcmp(ram+0x500,"wide",4));
    CHECK_EQ(call(s,6,fd,0x71,0x400,32,0x500,3),-4);
    CHECK_EQ(call(s,6,fd,0x71,0x400,32,0x7fff,4),-4);
    CHECK_EQ(call(s,6,fd,0xab,0x400,32,0,0),1);
    CHECK_EQ(call(s,6,fd,0x88,0x400,32,0x500,4),1);
    CHECK_EQ(get(0x500),2);
    rl_ios_free(s);
}
TEST(wii_ios_open_close_and_queued_replies)
{
    rl_wii_ios *ios=start();
    CHECK(ios);
    CHECK_EQ(device(ios,"/dev/fs"),0);
    CHECK_EQ(device(ios,"/dev/di"),1);
    CHECK_EQ(device(ios,"/dev/missing"),-6);
    CHECK_EQ(call(ios,2,0,0,0,0,0,0),0);
    CHECK_EQ(call(ios,2,0,0,0,0,0,0),-4);
    put(0x300,2); put(0x308,1);
    rl_ios_request(ios,0x300);
    CHECK_EQ(mailbox,0x100);
    mailbox=0;
    rl_ios_poll(ios);
    CHECK_EQ(mailbox,0x300);
    CHECK_EQ(get(0x304),0);
    CHECK_EQ(call(ios,1,0,0xfffffff0,0,0,0,0),-4);
    rl_ios_free(ios);
}
