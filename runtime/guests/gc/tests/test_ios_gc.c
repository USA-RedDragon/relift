/** @file test_ios_gc.c
 * @brief Complete the same request/ack/reply sequence as libogc in MEM2. */
#include "runner.h"
#include "ios.h"
#include "hollywood.h"
#include "gc_int.h"
#include <relift/settings.h>
#include <stdlib.h>

TEST(wii_ios_init_declares_the_wii_settings_before_it_reads_them)
{
    /* A run sets debug.ios_trace by its environment variable alone: the setting must be declared by the time IOS
     * reads it, before any NAND access declares the Wii settings. */
    rl_settings_reset();
    setenv("RELIFT_WII_IOS_TRACE", "1", 1);
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m && rl_wii_ios_init(m));
    CHECK(rl_setting_bool("debug.ios_trace"));
    unsetenv("RELIFT_WII_IOS_TRACE");
    rl_wii_ios_destroy(m);
    rl_gc_destroy(m);
    rl_settings_reset();
}

TEST(wii_ios_hollywood)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m && rl_wii_ios_init(m));
    uint32_t ipc=0xcd000000,req=0x10004000;
    uint8_t *p=rl_gc_ram(m,req,128);
    CHECK(p);
    for(unsigned fd=0;fd<2;fd++) {
        memset(p,0,128);
        p[3]=1;p[12]=0x10;p[14]=0x40;p[15]=0x40;
        memcpy(p+64,fd?"/dev/di":"/dev/fs",8);
        rl_gc_write(m,ipc,4,req);
        rl_gc_write(m,ipc+4,4,1);
        CHECK_EQ(rl_gc_read(m,ipc+4,4)&6,2);
        rl_gc_write(m,ipc+4,4,2);
        /* The reply comes 4000 time base ticks after the request. */
        CHECK_EQ(rl_gc_read(m,ipc+4,4)&6,0);
        rl_gc_set_now(m,rl_ios_next(m->ios));
        CHECK_EQ(rl_gc_read(m,ipc+4,4)&6,4);
        CHECK_EQ(rl_gc_read(m,ipc+8,4),req);
        CHECK_EQ(p[3],8);CHECK_EQ(p[7],fd);CHECK_EQ(p[11],1);
        rl_gc_write(m,ipc+4,4,4);
    }
    /* IOS_IoctlvReboot: libogc waits for a second ACK, not a reply. */
    memset(p,0,128);
    p[3]=1;p[12]=0x10;p[14]=0x40;p[15]=0x40;
    memcpy(p+64,"/dev/es",8);
    rl_gc_write(m,ipc+4,4,1);
    rl_gc_write(m,ipc+4,4,2);
    CHECK_EQ(p[7],2);
    rl_gc_write(m,ipc+4,4,4);
    memset(p,0,128);
    p[3]=7;p[11]=2;p[15]=8;p[19]=2;
    p[24]=0x10;p[26]=0x40;p[27]=0x20;
    p[32]=0x10;p[34]=0x40;p[35]=0x40;p[39]=8;
    p[40]=0x10;p[42]=0x41;p[47]=0xd8;
    p[67]=1;p[71]=36;
    rl_gc_write(m,ipc+4,4,1);
    CHECK_EQ(rl_gc_read(m,ipc+4,4)&6,2);
    rl_gc_write(m,ipc+4,4,2);
    CHECK_EQ(rl_gc_read(m,ipc+4,4)&6,2);
    rl_gc_write(m,ipc+4,4,2);
    CHECK_EQ(rl_gc_read(m,ipc+4,4)&6,0);
    CHECK_EQ(rl_gc_ram(m,0x3140,4)[1],36);
    rl_wii_ios_destroy(m);
    rl_gc_destroy(m);
}
