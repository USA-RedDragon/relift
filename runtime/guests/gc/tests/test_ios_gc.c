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

static uint32_t settings_ipc(rl_gc *m, uint32_t req)
{
    const uint32_t ipc = 0xcd000000;
    rl_gc_write(m, ipc, 4, req);
    rl_gc_write(m, ipc + 4, 4, 1);
    rl_gc_write(m, ipc + 4, 4, 2);
    rl_gc_set_now(m, rl_ios_next(m->ios));
    if (rl_gc_read(m, ipc + 8, 4) != req)
        return UINT32_MAX;
    rl_gc_write(m, ipc + 4, 4, 4);
    uint8_t *p = rl_gc_ram(m, req + 4, 4);
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

TEST(wii_ios_snapshot_matches_guest_sysconf_after_live_setting_change)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "wii-aspect-XXXXXX"));
    CHECK_EQ(setenv("RELIFT_SAVE", dir.path, 1), 0);
    CHECK_EQ(setenv("RELIFT_WII_WIDESCREEN", "1", 1), 0);
    rl_settings_reset();
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m && rl_wii_ios_init(m));
    CHECK(rl_gc_widescreen(m));
    CHECK_EQ(rl_settings_set("system.widescreen", "false"), RL_SETTING_OK);
    const uint32_t req = 0x10004000;
    uint8_t *msg = rl_gc_ram(m, req, 32), *sys = rl_gc_ram(m, req + 64, 16384);
    CHECK(msg && sys);
    memcpy(sys, "/shared2/sys/SYSCONF", sizeof "/shared2/sys/SYSCONF");
    memset(msg, 0, 32);
    msg[3] = 1; msg[12] = 0x10; msg[14] = 0x40; msg[15] = 0x40; msg[19] = 1;
    uint32_t fd = settings_ipc(m, req);
    CHECK(fd < 24);
    msg[3] = 3; msg[11] = (uint8_t)fd; msg[18] = 0x40; msg[19] = 0;
    CHECK_EQ(settings_ipc(m, req), 16384);
    unsigned entry = 256u * sys[0x3ff8] + sys[0x3ff9];
    CHECK(entry < 128);
    unsigned start = 256u * sys[entry] + sys[entry + 1];
    CHECK(start + 7 < 16384);
    CHECK(!memcmp(sys + start + 1, "IPL.AR", 6));
    CHECK_EQ(sys[start + 7], 1);
    rl_wii_ios_destroy(m);
    rl_gc_destroy(m);
    unsetenv("RELIFT_SAVE");
    unsetenv("RELIFT_WII_WIDESCREEN");
    rl_settings_reset();
}
