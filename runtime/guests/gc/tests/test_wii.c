/** @file test_wii.c
 * @brief Broadway memory and Hollywood interrupt delivery.
 */
#include "runner.h"
#include <relift/frame.h>
#include "hollywood.h"
#include "wii_settings.h"
#include "core.h"
#include "gdbstub.h"
#include <relift/settings.h>
#include <string.h>

TEST(wii_mem2_bounds_and_hollywood_clock)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m != NULL);
    CHECK(rl_gc_ram(m, 0x13ffffff, 1) != NULL);
    CHECK(rl_gc_ram(m, 0x93ffffff, 1) == rl_gc_ram(m, 0xd3ffffff, 1));
    CHECK(rl_gc_ram(m, 0x93ffffff, 1) == rl_gc_ram(m, 0x13ffffff, 1));
    CHECK(!rl_gc_ram(m, 0x13ffffff, 2));
    CHECK(!rl_gc_ram(m, 0x50000000, 1));
    CHECK(!rl_gc_ram(m, 0x10000000, SIZE_MAX));
    rl_gc_write(m, 0xcd800014, 4, 1898437);
    rl_gc_set_now(m, 60750000);
    CHECK_EQ(rl_gc_read(m, 0xcd000010, 4), 1898437);
    CHECK_EQ(rl_gc_read(m, 0xcd000030, 4), 1);
    rl_gc_write(m, 0xcd0000c0, 4, 0x101);
    CHECK_EQ(rl_gc_read(m, 0x0d8000e0, 4), 0x100);
    rl_gc_destroy(m);
    m = rl_gc_create();
    CHECK(!rl_gc_ram(m, 0x90000000, 1));
    rl_gc_destroy(m);
}

TEST(wii_gather_writes_mem2_and_progressive_vi_is_double_clocked)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m != NULL);
    rl_gc_write(m, RL_GC_PI_FIFO_BASE, 4, 0x10001000);
    rl_gc_write(m, RL_GC_PI_FIFO_END, 4, 0x10001020);
    rl_gc_write(m, RL_GC_PI_FIFO_WP, 4, 0x10001000);
    for (unsigned i = 0; i < 8; i++)
        rl_gc_write(m, RL_GC_GATHER_PIPE, 4, 0x2345678);
    CHECK_EQ(rl_gc_ram(m, 0x10001000, 32)[31], 0x78);
    CHECK_EQ(rl_gc_mem1(m)[0x101f], 0);
    CHECK_EQ(rl_gc_read(m, 0xcc00206e, 2) & 1, 1);
    rl_gc_write(m, RL_GC_VI_DI0, 2, 0x1001);
    CHECK_EQ(rl_gc_vi_next(m), 2027025);
    rl_gc_write(m, 0xcc00206c, 2, 1);
    CHECK_EQ(rl_gc_vi_next(m), 1013512);
    rl_gc_destroy(m);
}

TEST(wii_reports_480p_and_widescreen_but_a_gamecube_never_does)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(!rl_gc_progressive(m));
    CHECK(!rl_gc_widescreen(m));
    rl_gc_write(m, 0xcc00206c, 2, 1);
    CHECK(rl_gc_progressive(m));
    rl_gc_write(m, 0xcc00206c, 2, 0);
    CHECK(!rl_gc_progressive(m));
    rl_gc_set_widescreen(m, true);
    CHECK(rl_gc_widescreen(m));
    rl_gc_destroy(m);
    m = rl_gc_create();
    rl_gc_write(m, 0xcc00206c, 2, 1);
    rl_gc_set_widescreen(m, true);
    CHECK(!rl_gc_progressive(m));
    CHECK(!rl_gc_widescreen(m));
    rl_gc_destroy(m);
}

TEST(wii_mirrors_the_flipper_devices_at_0xcd00)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    /* libogc on a Wii addresses EXI, SI, DI and the AI at 0xCD00xxxx. */
    rl_gc_write(m, 0xcd006800, 4, 0x234);
    CHECK_EQ(rl_gc_read(m, 0xcc006800, 4), 0x234);
    CHECK_EQ(rl_gc_read(m, 0xcd006800, 4), 0x234);
    rl_gc_write(m, 0xcd006c00, 4, 0x0042);
    CHECK_EQ(rl_gc_read(m, 0xcc006c00, 4), 0x0042);
    rl_gc_write(m, 0xcd006008, 4, 0x80);
    CHECK_EQ(rl_gc_read(m, 0xcc006008, 4), rl_gc_read(m, 0xcd006008, 4));
    rl_gc_destroy(m);
    m = rl_gc_create();
    rl_gc_write(m, 0xcd006800, 4, 0x234);
    CHECK(rl_gc_read(m, 0xcc006800, 4) != 0x234);
    rl_gc_destroy(m);
}

TEST(wii_dicfg_reports_the_debug_uart_like_dolphin)
{
    /* libogc's stdio UART writes on a Wii only when DICFG's low byte is 1 (Dolphin's value, which keeps the
     * bootrom descrambler off); a GameCube writes unless it is 0xFF. relift answers as Dolphin does on both. */
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK_EQ(rl_gc_read(m, 0xcd006024, 4) & 0xff, 1);
    rl_gc_write(m, 0xcd006024, 4, 0xff);
    CHECK_EQ(rl_gc_read(m, 0xcd006024, 4) & 0xff, 1);
    rl_gc_destroy(m);
    m = rl_gc_create();
    CHECK(((rl_gc_read(m, 0xcc006024, 4)) & 0xff) != 0xff);
    rl_gc_destroy(m);
}

TEST(wii_fields_advance_the_input_script_without_si_polls)
{
    /* A Wii program reads its Remotes over Bluetooth and may never poll SI, which is what counts the script's
     * frames on a GameCube: the machine's field clock counts them on a Wii. */
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    rl_gc_set_now(m, 0);
    const uint64_t field = RL_GC_VI_FIELD * 3u / 2u; /* the Wii's bus runs 3/2 as fast */
    rl_gc_set_now(m, 7u * field + 5u);
    CHECK_EQ(rl_script_frame(), 7);
    rl_gc_set_now(m, 9u * field);
    CHECK_EQ(rl_script_frame(), 9);
    rl_gc_destroy(m);
}

static void request(void *user, uint32_t addr) { *(uint32_t *)user = addr; }

#if defined(RL_DEBUG_STUB) /* rl_log_tail reads the diagnostic snapshot ring. */
TEST(wii_ios_trace_logs_the_ipc_interrupt_raised_masked_and_acknowledged)
{
    rl_wii_declare_settings();
    rl_settings_set("debug.ios_trace", "true");
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    uint32_t addr = 0;
    rl_gc_ipc_bind(m, &addr, request, NULL);
    /* IY1 and IY2 interrupts enabled in IPC_CTRL, but the IPC line masked in Hollywood's IRQ mask. */
    rl_gc_write(m, 0xcd000034, 4, 0);
    rl_gc_write(m, 0xcd000004, 4, 0x30);
    CHECK(rl_gc_ipc_reply(m, 0x10000100));
    rl_gc_write(m, 0xcd000034, 4, 0x40000000);
    rl_gc_write(m, 0xcd000004, 4, 0x34);
    rl_gc_write(m, 0xcd000030, 4, 0x40000000);
    char log[4096];
    rl_log_tail(log, sizeof log, 16);
    CHECK(strstr(log, "ipc reply 10000100 raised, ctrl 0x34, flags 0x40000000, mask 0, pi mask 0 (masked)"));
    CHECK(strstr(log, "ipc ctrl write 0x34 acknowledges the reply"));
    CHECK(strstr(log, "ipc flags write 0x40000000 clears the interrupt"));
    rl_settings_set("debug.ios_trace", "false");
    rl_gc_destroy(m);
}
#endif

TEST(wii_ipc_ack_and_reply_have_separate_latches)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m != NULL);
    uint32_t addr = 0;
    rl_gc_ipc_bind(m, &addr, request, NULL);
    rl_gc_write(m, RL_GC_PI_INTMR, 4, 0x4000);
    rl_gc_write(m, 0xcd000034, 4, 0);
    rl_gc_write(m, 0xcd000000, 4, 0x10000100);
    rl_gc_write(m, 0xcd000004, 4, 0x31);
    CHECK_EQ(addr, 0x10000100);
    CHECK_EQ(rl_gc_read(m, 0xd000004, 4), 0x32);
    CHECK(!rl_gc_external(m));
    rl_gc_write(m, 0xcd000034, 4, 0x40000000);
    CHECK(rl_gc_external(m));
    CHECK(!rl_gc_ipc_ack(m));
    CHECK(!rl_gc_ipc_reply(m, addr));
    rl_gc_write(m, 0xcd000004, 4, 0x32);
    rl_gc_write(m, 0xcd000030, 4, 0x40000000);
    CHECK(!rl_gc_external(m));
    CHECK(rl_gc_ipc_reply(m, addr));
    CHECK(!rl_gc_ipc_reply(m, 1));
    CHECK_EQ(rl_gc_read(m, 0xcd000008, 4), addr);
    CHECK_EQ(rl_gc_read(m, 0xcd000004, 4), 0x34);
    CHECK(rl_gc_external(m));
    rl_gc_destroy(m);
}
