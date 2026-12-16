/** @file test_ios.c
 * @brief IOS wire tests: physical addresses, big-endian command blocks and replies. */
#include "runner.h"
#include "ios.h"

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
