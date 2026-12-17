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
        CHECK_EQ(m->wii_ax.mail_count, 0);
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
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10002);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0);
    CHECK_EQ(m->dsp_control & 0x80, 0);
    rl_gc_set_now(m, 208);
    CHECK_EQ(m->dsp_control & 0x80, 0);
    rl_gc_set_now(m, 209);
    CHECK_EQ(m->dsp_control & 0x80, 0x80);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 6, 2), 0);
    rl_gc_destroy(m);
}

TEST(wii_ax_mail_early_polled_empty_tasks_keep_their_irq_deadlines)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m != NULL);
    m->dsp_hash = 0x4cc52064;
    const uint64_t start = 256 - 209 - 1; /* Deadlines straddle a wheel wrap. */
    ax_word(m, 0x10000000, 14);
    rl_gc_set_now(m, start);
    rl_gc_write(m, AX_DSP, 4, 0xbabe0001);
    rl_gc_write(m, AX_DSP, 4, 0x10000000);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10002);
    rl_gc_write(m, AX_DSP, 4, 0xcdd10003);
    rl_gc_set_now(m, start + 1);
    rl_gc_write(m, AX_DSP, 4, 0xbabe0001);
    rl_gc_write(m, AX_DSP, 4, 0x10000000);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10002);
    rl_gc_set_now(m, start + 208);
    CHECK_EQ(m->dsp_control & 0x80, 0);
    rl_gc_set_now(m, start + 209);
    CHECK_EQ(m->dsp_control & 0x80, 0x80);
    rl_gc_write(m, AX_DSP + 10, 2, 0x80);
    CHECK_EQ(m->dsp_control & 0x80, 0);
    CHECK_EQ(rl_gc_audio_next(m), start + 210);
    rl_gc_set_now(m, start + 210);
    CHECK_EQ(m->dsp_control & 0x80, 0x80);
    rl_gc_destroy(m);
}

TEST(wii_ax_mail_reset_discards_unread_replies_and_delayed_irq)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m != NULL);
    m->dsp_hash = 0x4cc52064;
    ax_word(m, 0x10000000, 14);
    rl_gc_write(m, AX_DSP, 4, 0xbabe0001);
    rl_gc_write(m, AX_DSP, 4, 0x10000000);
    rl_gc_write(m, AX_DSP, 4, 0xcdd10000);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 2), 0xdcd1);
    rl_gc_write(m, AX_DSP, 4, 0xcdd10002);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0);
    rl_gc_set_now(m, 209);
    CHECK_EQ(m->dsp_control & 0x80, 0);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0);
    rl_gc_set_now(m, rl_gc_ticks(m, RL_GC_DSP_BOOT_DELAY));
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), RL_GC_DSP_BOOT_MAIL);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0);
    rl_gc_destroy(m);
}

TEST(wii_ax_mail_word_reads_consume_one_reply)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m != NULL);
    m->dsp_hash = 0x4cc52064;
    unsigned words = ax_mail_list(m, m->dsp_hash);
    rl_gc_write(m, AX_DSP, 4, 0xbabe0000 | words);
    rl_gc_write(m, AX_DSP, 4, 0x10000000);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 2), 0xdcd1);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10004);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10004);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10002);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0);
    rl_gc_destroy(m);
}

TEST(wii_ax_mail_early_continue_and_resume_preserve_old_replies)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m != NULL);
    m->dsp_hash = 0x4cc52064;
    unsigned words = ax_mail_list(m, m->dsp_hash);
    ax_word(m, 0x10000200, 14);
    rl_gc_write(m, AX_DSP, 4, 0xbabe0000 | words);
    rl_gc_write(m, AX_DSP, 4, 0x10000000);
    rl_gc_write(m, AX_DSP, 4, 0xcdd10003); /* CONTINUE does not reply. */
    rl_gc_write(m, AX_DSP, 4, 0xbabe0001);
    rl_gc_write(m, AX_DSP, 4, 0x10000200);
    rl_gc_write(m, AX_DSP, 4, 0xcdd10000);
    rl_gc_write(m, AX_DSP, 4, 0xbabe0001);
    rl_gc_write(m, AX_DSP, 4, 0x10000200);

    const uint32_t replies[] = {0xdcd10004, 0xdcd10004, 0xdcd10002, 0xdcd10002, 0xdcd10001, 0xdcd10002};
    for (unsigned i = 0; i < sizeof replies / sizeof *replies; i++) {
        CHECK_EQ(m->dsp_control & 0x80, 0x80);
        rl_gc_write(m, AX_DSP + 10, 2, 0x80);
        CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), replies[i]);
    }
    CHECK_EQ(m->dsp_control & 0x80, 0);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0);
    rl_gc_destroy(m);
}

TEST(wii_ax_mail_reserves_list_replies_before_mixing)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m != NULL);
    m->dsp_hash = 0x4cc52064;
    unsigned words = ax_mail_list(m, m->dsp_hash);
    ax_word(m, 0x10000200, 14);
    for (unsigned i = 0; i < RL_WII_AX_MAIL_CAPACITY / 2; i++) {
        rl_gc_write(m, AX_DSP, 4, 0xbabe0001);
        rl_gc_write(m, AX_DSP, 4, 0x10000200);
        rl_gc_write(m, AX_DSP, 4, 0xcdd10000);
    }
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10002);

    /* Two free slots do not fit two SYNCs plus YIELD. */
    uint8_t *out = rl_gc_ram(m, 0x10002000, 4);
    memset(out, 0xa5, 4);
    rl_gc_write(m, AX_DSP, 4, 0xbabe0000 | words);
    rl_gc_write(m, AX_DSP, 4, 0x10000000);
    const uint8_t sentinel[] = {0xa5, 0xa5, 0xa5, 0xa5};
    CHECK_EQ(memcmp(out, sentinel, sizeof sentinel), 0);
    CHECK(!m->wii_ax.initialized);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10001);

    /* Exactly three free slots fit, including across the ring's wrap. */
    rl_gc_write(m, AX_DSP, 4, 0xbabe0000 | words);
    rl_gc_write(m, AX_DSP, 4, 0x10000000);
    const uint8_t pcm[] = {0x7f, 0xff, 0x4e, 0x20};
    CHECK_EQ(memcmp(out, pcm, sizeof pcm), 0);
    rl_gc_write(m, AX_DSP, 4, 0xcdd10000);
    for (unsigned i = 1; i < RL_WII_AX_MAIL_CAPACITY / 2; i++) {
        CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10002);
        CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10001);
    }
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10004);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10004);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10002);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10001);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0);
    rl_gc_destroy(m);
}
