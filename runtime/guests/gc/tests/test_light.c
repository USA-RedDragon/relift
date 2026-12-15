/**
 * @file test_light.c
 * @brief Light DSP protocol: no INIT IRQ, polled ACKs, then one IRQ per sync.
 */
#include "runner.h"
#include "gc_int.h"

#include <string.h>

#define DSP 0xcc005000u

static uint32_t receive(rl_gc *m)
{
    uint32_t hi = rl_gc_read(m, DSP + 4, 2);
    return hi << 16 | rl_gc_read(m, DSP + 6, 2);
}

TEST(gc_light_upload_and_frame_handshake)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    /* Synthetic bytes with Ector fingerprint 42f64ac4, not DSP firmware. */
    const uint8_t image[] = {2,1,0,2,7,5,4,4,5,3,0};
    memcpy(m->mem1 + 0x4000, image, sizeof image);
    const uint32_t upload[] = {0x80f3a001, 0x4000, 0x80f3a002, sizeof image, 0x80f3d001, 0};
    for (unsigned i = 0; i < sizeof upload / sizeof *upload; i++)
        rl_gc_write(m, DSP, 4, upload[i]);
    CHECK_EQ(m->dsp_hash, 0x42f64ac4);
    CHECK_EQ(receive(m), 0x88881111);
    rl_gc_write(m, DSP, 4, 0x80000000);
    CHECK_EQ(receive(m), 0x80000062);
    rl_gc_write(m, DSP, 4, 0x83000000);
    CHECK(!m->dsp_mail);
    rl_gc_write(m, DSP, 4, 0x81000001);
    for (unsigned i = 0; i < 4; i++) {
        CHECK(!m->dsp_mail);
        rl_gc_write(m, DSP, 4, 0x80002000 + i * 0x1000);
    }
    CHECK_EQ(receive(m), 0x80000064);
    rl_gc_write(m, DSP, 4, 0x8c000000);
    rl_gc_write(m, DSP, 4, 0xcdd10002);
    CHECK(!m->dsp_mail);
    rl_gc_write(m, DSP, 4, 0);
    CHECK_EQ(receive(m), 0x8000007a);
    rl_gc_write(m, DSP, 4, 0x82024000);
    rl_gc_write(m, DSP, 4, 0x80008000);
    CHECK(!m->dsp_mail);
    rl_gc_write(m, DSP, 4, 0x80009000);
    CHECK_EQ(receive(m), 0x80000062);
    CHECK_EQ(m->dsp_control & 0x80, 0);
    for (unsigned i = 0; i < 2; i++) {
        rl_gc_write(m, DSP, 4, 0);
        CHECK(!m->dsp_mail);
        CHECK_EQ(m->dsp_control & 0x80, 0x80);
        rl_gc_write(m, DSP + 10, 2, 0x80);
    }
    rl_gc_write(m, DSP, 4, 0x80000000);
    CHECK_EQ(receive(m), 0x80000062);
    rl_gc_destroy(m);
}
