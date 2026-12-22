/**
 * @file test_si.c
 * @brief Pad probe, visible interrupts and automatic sampling over SI.
 */
#include "gc.h"
#include "input_wire.h"
#include "runner.h"
#include <relift/pad_audio.h>
#include <relift/ports.h>

#define SI 0xcc006400u
#define CSR (SI + 0x34)
#define SR (SI + 0x38)

TEST(gc_si_probes_a_wired_pad_and_reports_missing_channels)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    rl_gc_write(m, RL_GC_PI_INTMR, 4, 8);
    rl_gc_write(m, SI + 0x80, 4, 0);
    rl_gc_write(m, CSR, 4, 0xc0010301);
    rl_gc_set_now(m, 10000);
    CHECK_EQ(rl_gc_read(m, SI + 0x80, 4) >> 8, 0x090000);
    CHECK(rl_gc_external(m));
    rl_gc_write(m, CSR, 4, 0xc0000000);
    CHECK(!rl_gc_external(m));
    rl_gc_write(m, SI + 0x80, 4, 0x41000000);
    rl_gc_write(m, CSR, 4, 0xc0010a01);
    rl_gc_set_now(m, 20000);
    CHECK_EQ(rl_gc_read(m, SI + 0x80, 4) & 65535, 0x8080);
    CHECK_EQ(rl_gc_read(m, SI + 0x84, 4), 0x80800000);
    rl_gc_write(m, SI + 0x80, 4, 0);
    rl_gc_write(m, CSR, 4, 0xc0010303);
    rl_gc_set_now(m, 30000);
    CHECK_EQ(rl_gc_read(m, CSR, 4) & 0xa0000001, 0xa0000000);
    CHECK_EQ(rl_gc_read(m, SR, 4), 0x80000);
    rl_gc_write(m, SR, 4, 0x80000);
    CHECK_EQ(rl_gc_read(m, SR, 4), 0);
    rl_gc_destroy(m);
}

TEST(gc_si_poll_reads_host_and_script_and_drives_rumble)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    rl_input_snapshot s = {0};
    s.pads[0].connected = true;
    s.pads[0].buttons = 1u << RL_BTN_SOUTH;
    s.pads[0].lx = 32767;
    s.pads[0].ry = -32767;
    rl_input_publish(&s);
    CHECK(rl_ports_set_script("0+4:p1.start,0+4:p1.l=0.5"));
    rl_gc_write(m, RL_GC_PI_INTMR, 4, 8);
    rl_gc_write(m, SI, 4, 0x400301);
    rl_gc_write(m, SR, 4, 0x80000000);
    rl_gc_write(m, CSR, 4, 0x08000000);
    rl_gc_write(m, SI + 0x30, 4, 0x80);
    rl_gc_set_now(m, RL_GC_VI_FIELD);
    CHECK(rl_gc_external(m));
    CHECK_EQ(rl_gc_read(m, SR, 4), 0x20000000);
    CHECK_EQ(rl_gc_read(m, SI + 4, 4), 0x1180ff80);
    CHECK_EQ(rl_gc_read(m, SI + 8, 4), 0x80018000);
    CHECK(!rl_gc_external(m));
    CHECK(rl_pad_haptics_get(0, 0).low_amp > 0);
    rl_gc_write(m, SI, 4, 0x400302);
    rl_gc_write(m, SR, 4, 0x80000000);
    CHECK(rl_pad_haptics_get(0, 0).low_amp == 0);
    rl_gc_destroy(m);
}

TEST(gc_si_scripted_wire_packets)
{
    static const uint32_t expected[] = {0x00808080, 0x0280ff80, 0x03800180, 0x00808080};
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    CHECK(rl_ports_set_script(input_wire_script));
    rl_gc_write(m, SI + 12, 4, 0x400300);
    rl_gc_write(m, SI + 0x30, 4, 0x40);
    for (unsigned i = 0; i < sizeof expected / sizeof *expected; ++i) {
        input_wire_publish(i);
        rl_gc_set_now(m, (uint64_t)i * RL_GC_VI_FIELD + 1);
        CHECK_EQ(rl_gc_read(m, SI + 16, 4), expected[i]);
        CHECK_EQ(rl_gc_read(m, SI + 20, 4), 0x80800000);

        rl_gc_write(m, SI + 0x80, 4, 0x40030000);
        rl_gc_write(m, CSR, 4, 0xc0080303);
        CHECK_EQ(rl_gc_read(m, SI + 0x80, 4), expected[i]);
        CHECK_EQ(rl_gc_read(m, SI + 0x84, 4), 0x80800000);
    }
    rl_gc_destroy(m);
}
