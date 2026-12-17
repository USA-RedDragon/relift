/** @file test_wii_ax_mail.c
 * @brief Real Wii AX command lists through the DSP task mailbox.
 */
#include "runner.h"
#include "gc_int.h"
#include <string.h>

#define AX_DSP 0xcc005000u

static void ax_word(rl_gc *m, uint32_t at, uint16_t value)
{
    uint8_t *p = rl_gc_ram(m, at, 2);
    CHECK(p != NULL);
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)value;
}

static unsigned ax_mail_list(rl_gc *m, uint32_t hash)
{
    bool old = hash == 0xfa450138 || hash == 0x7699af32;
    bool fixed = old || hash == 0xd9c4bf34;
    uint16_t list[32];
    unsigned n = 0;
    list[n++] = 0; list[n++] = 0x1000; list[n++] = 0x300;
    list[n++] = old ? 11 : 10;
    list[n++] = 0xffff; list[n++] = 0; list[n++] = 0; list[n++] = 0;
    for (unsigned output = 0; output < 2; output++) {
        list[n++] = old ? 12 : 11;
        if (!fixed) list[n++] = 0x8000;
        list[n++] = 0x1000; list[n++] = 0x1000;
        list[n++] = 0x1000; list[n++] = 0x2000;
    }
    list[n++] = old ? 15 : 14;
    for (unsigned i = 0; i < n; i++)
        ax_word(m, 0x10000000 + 2 * i, list[i]);
    /* Constant left/right planes in the twenty-bus setup table. */
    ax_word(m, 0x10000302, 20000);
    ax_word(m, 0x10000308, 40000);
    return n;
}

TEST(wii_ax_mail_queues_each_output_sync_before_yield_and_resume)
{
    static const uint32_t hashes[] = {0xfa450138, 0x7699af32, 0xd9c4bf34, 0xadbc06bd, 0x347112ba, 0x4cc52064};
    for (unsigned variant = 0; variant < sizeof hashes / sizeof *hashes; variant++) {
        rl_gc *m = rl_gc_create_model(RL_GC_WII);
        CHECK(m != NULL);
        m->dsp_hash = hashes[variant];
        unsigned words = ax_mail_list(m, hashes[variant]);
        rl_gc_write(m, AX_DSP, 4, 0xbabe0000 | words);
        rl_gc_write(m, AX_DSP, 4, 0x10000000);
        const uint8_t expect[] = {0x7f, 0xff, 0x4e, 0x20};
        CHECK_EQ(memcmp(rl_gc_ram(m, 0x10002000, 4), expect, 4), 0);
        if (variant & 1)
            rl_gc_write(m, AX_DSP, 4, 0xcdd10000); /* an early resume must queue, not overwrite SYNC */
        for (unsigned sync = 0; sync < 2; sync++) {
            CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 2), 0xdcd1);
            CHECK_EQ(rl_gc_read(m, AX_DSP + 6, 2), 4);
        }
        CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 2), 0xdcd1);
        CHECK_EQ(rl_gc_read(m, AX_DSP + 6, 2), 2);
        if (!(variant & 1))
            rl_gc_write(m, AX_DSP, 4, 0xcdd10000);
        CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 2), 0xdcd1);
        CHECK_EQ(rl_gc_read(m, AX_DSP + 6, 2), 1);
        CHECK(m->wii_ax.initialized);
        rl_gc_dsp_reset(m);
        CHECK(!m->wii_ax.initialized);
        CHECK(!m->wii_ax.pending_yield);
        CHECK_EQ(m->wii_ax.bus[0][0], 0);
        rl_gc_destroy(m);
    }
}
TEST(wii_ax_mail_empty_task_yield_is_visible_before_its_irq)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m != NULL);
    m->dsp_hash = 0x4cc52064;
    ax_word(m, 0x10000000, 14);
    rl_gc_write(m, AX_DSP + 10, 2, 0x80);
    rl_gc_write(m, AX_DSP, 4, 0xbabe0001);
    rl_gc_write(m, AX_DSP, 4, 0x10000000);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 2), 0xdcd1);
    CHECK_EQ(m->dsp_control & 0x80, 0);
    rl_gc_set_now(m, 208);
    CHECK_EQ(m->dsp_control & 0x80, 0);
    rl_gc_set_now(m, 209);
    CHECK_EQ(m->dsp_control & 0x80, 0x80);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 6, 2), 2);
    rl_gc_destroy(m);
}
