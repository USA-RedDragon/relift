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

TEST(wii_ax_mail_unknown_task_keeps_waiting_and_task_prefix_is_not_significant)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m != NULL);
    m->dsp_hash = 0x4cc52064;
    ax_word(m, 0x10000000, 14);
    rl_gc_write(m, AX_DSP, 4, 0xbabe0001);
    rl_gc_write(m, AX_DSP, 4, 0x10000000);
    rl_gc_write(m, AX_DSP, 4, 0xcdd1ffff);
    CHECK(m->ax_yield);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10002);
    rl_gc_write(m, AX_DSP, 4, 0x12340000); /* Low word RESUME. */
    CHECK(!m->ax_yield);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10001);
    rl_gc_destroy(m);
}

static void ax_upload_tuple(rl_gc *m, uint32_t address, unsigned count)
{
    const uint32_t fields[] = {0, 0, 0, address, 11, 0, 0, 0, 0, 0};
    for (unsigned i = 0; i < count; i++)
        rl_gc_write(m, AX_DSP, 4, fields[i]);
}

TEST(wii_ax_mail_nested_replacements_retire_unread_transport_and_keep_the_first_task)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m != NULL);
    const uint8_t images[][11] = {
        {2, 1, 1, 4, 6, 1, 2, 2, 0, 1, 4},
        {1, 0, 6, 4, 3, 4, 2, 1, 1, 2, 7},
        {2, 6, 5, 5, 5, 7, 0, 0, 3, 2, 7},
    };
    for (unsigned i = 0; i < 3; i++)
        memcpy(rl_gc_ram(m, 0x10000400 + i * 0x100, 11), images[i], 11);
    m->dsp_hash = 0x4cc52064;
    ax_word(m, 0x10000200, 14);
    rl_gc_write(m, AX_DSP, 4, 0xbabe0001);
    rl_gc_write(m, AX_DSP, 4, 0x10000200); /* Unread delayed YIELD. */
    rl_gc_write(m, AX_DSP, 4, 0xcdd10003);
    unsigned words = ax_mail_list(m, m->dsp_hash);
    rl_gc_write(m, AX_DSP, 4, 0xbabe0000 | words);
    rl_gc_write(m, AX_DSP, 4, 0x10000000); /* Unread SYNC/SYNC/YIELD ring. */
    CHECK_EQ(m->wii_ax.mail_count, 3);
    CHECK_EQ(m->ax_irq, 209);
    m->wii_ax.bus[2][7] = 12345;
    const unsigned image[] = {1, 2, 0};
    const uint32_t hashes[] = {0x347112ba, 0xadbc06bd, 0x4cc52064};
    for (unsigned i = 0; i < 3; i++) {
        rl_gc_write(m, AX_DSP, 4, 0xcdd10001);
        ax_upload_tuple(m, 0x10000400 + image[i] * 0x100, 10);
        CHECK_EQ(m->dsp_hash, hashes[i]);
        CHECK_EQ(m->dsp_suspended_hash, i == 2 ? 0 : 0x4cc52064);
        CHECK_EQ(m->wii_ax.mail_count, 0);
        CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), i == 2 ? 0xdcd10001 : 0xdcd10000);
        CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0);
        rl_gc_write(m, AX_DSP + 10, 2, 0x80);
        rl_gc_set_now(m, 209 * (i + 1));
        CHECK_EQ(m->dsp_control & 0x80, 0);
        if (i < 2) {
            m->wii_ax.initialized = true;
            m->wii_ax.bus[2][7] = -(int32_t)i - 1;
            rl_gc_write(m, AX_DSP, 4, 0xbabe0001);
            rl_gc_write(m, AX_DSP, 4, 0x10000200);
        }
    }
    CHECK(m->wii_ax.initialized);
    CHECK_EQ(m->wii_ax.bus[2][7], 12345);
    rl_gc_destroy(m);
}

TEST(wii_ax_mail_hardware_reset_cancels_a_partial_upload_and_suspended_task)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m != NULL);
    const uint8_t image[] = {1, 0, 6, 4, 3, 4, 2, 1, 1, 2, 7};
    memcpy(rl_gc_ram(m, 0x10000500, 11), image, 11);
    m->dsp_hash = 0x4cc52064;
    m->wii_ax.bus[2][7] = 12345;
    ax_word(m, 0x10000200, 14);
    rl_gc_write(m, AX_DSP, 4, 0xbabe0001);
    rl_gc_write(m, AX_DSP, 4, 0x10000200);
    rl_gc_write(m, AX_DSP, 4, 0xcdd10001);
    ax_upload_tuple(m, 0x10000500, 10);
    CHECK_EQ(m->dsp_suspended_hash, 0x4cc52064);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10000);
    rl_gc_write(m, AX_DSP, 4, 0xbabe0001);
    rl_gc_write(m, AX_DSP, 4, 0x10000200);
    rl_gc_write(m, AX_DSP, 4, 0xcdd10001);
    ax_upload_tuple(m, 0x10000500, 5);
    CHECK_EQ(m->dsp_upload_step, 6);
    rl_gc_write(m, AX_DSP + 10, 2, 1); /* Hardware reset, not mailbox data. */
    CHECK_EQ(m->dsp_hash, 0);
    CHECK_EQ(m->dsp_suspended_hash, 0);
    CHECK_EQ(m->dsp_upload_step, 0);
    CHECK_EQ(m->dsp_suspended_ax.bus[2][7], 0);
    CHECK_EQ(m->wii_ax.mail_count, 0);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0);
    rl_gc_set_now(m, rl_gc_ticks(m, RL_GC_DSP_BOOT_DELAY));
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), RL_GC_DSP_BOOT_MAIL);
    CHECK_EQ(m->dsp_control & 0x80, 0);
    rl_gc_destroy(m);
}

TEST(wii_ax_mail_new_ucode_commits_after_the_tuple_and_restores_the_old_task)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m != NULL);
    /* Synthetic Ector preimages, not executable instruction images. */
    const uint8_t original[] = {2, 1, 1, 4, 6, 1, 2, 2, 0, 1, 4};
    const uint8_t replacement[] = {1, 0, 6, 4, 3, 4, 2, 1, 1, 2, 7};
    memcpy(rl_gc_ram(m, 0x10000400, 11), original, 11);
    memcpy(rl_gc_ram(m, 0x10000500, 11), replacement, 11);
    m->dsp_hash = 0x4cc52064;
    m->wii_ax.initialized = true;
    m->wii_ax.bus[2][7] = 12345;
    ax_word(m, 0x10000000, 14);
    rl_gc_write(m, AX_DSP, 4, 0xbabe0001);
    rl_gc_write(m, AX_DSP, 4, 0x10000000);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10002);
    rl_gc_write(m, AX_DSP, 4, 0xcdd10001);
    ax_upload_tuple(m, 0x10000500, 9);
    CHECK_EQ(m->dsp_hash, 0x4cc52064);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0);
    rl_gc_write(m, AX_DSP, 4, 0);
    CHECK_EQ(m->dsp_hash, 0x347112ba);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10000);
    CHECK(!m->wii_ax.initialized);
    CHECK_EQ(m->wii_ax.bus[2][7], 0);
    rl_gc_write(m, AX_DSP + 10, 2, 0x80);
    rl_gc_set_now(m, 209);
    CHECK_EQ(m->dsp_control & 0x80, 0); /* Retired task's delayed IRQ was cancelled. */
    m->wii_ax.bus[2][7] = -42;
    rl_gc_write(m, AX_DSP, 4, 0xbabe0001);
    rl_gc_write(m, AX_DSP, 4, 0x10000000);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10002);
    rl_gc_write(m, AX_DSP, 4, 0xcdd10001);
    ax_upload_tuple(m, 0x10000400, 10);
    CHECK_EQ(m->dsp_hash, 0x4cc52064);
    CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10001);
    CHECK(m->wii_ax.initialized);
    CHECK_EQ(m->wii_ax.bus[2][7], 12345);
    rl_gc_destroy(m);
}

TEST(wii_ax_mail_rejected_upload_preserves_the_task_and_unread_mail)
{
    for (unsigned invalid = 0; invalid < 5; invalid++) {
        rl_gc *m = rl_gc_create_model(RL_GC_WII);
        CHECK(m != NULL);
        const uint8_t image[] = {1, 0, 6, 4, 3, 4, 2, 1, 1, 2, 7};
        memcpy(rl_gc_ram(m, 0x10000500, 11), image, 11);
        m->dsp_hash = 0x4cc52064;
        m->wii_ax.initialized = true;
        m->wii_ax.bus[2][7] = 12345;
        ax_word(m, 0x10000000, 14);
        rl_gc_write(m, AX_DSP, 4, 0xbabe0001);
        rl_gc_write(m, AX_DSP, 4, 0x10000000);
        rl_gc_write(m, AX_DSP, 4, 0xcdd10001);
        uint32_t fields[] = {0, 0, 0, 0x10000500, 11, 0, 0, 0, 0, 0};
        if (invalid == 0) fields[1] = 32; /* Unsupported DSP-private download. */
        if (invalid == 1) fields[8] = 32; /* Unsupported DSP-private upload. */
        if (invalid == 2) fields[3] = 0x10000600; /* Unknown fingerprint. */
        if (invalid == 3) fields[3] = 0xcdd10002; /* Data, never a RESET command. */
        if (invalid == 4) fields[4] = 0;
        for (unsigned i = 0; i < 10; i++)
            rl_gc_write(m, AX_DSP, 4, fields[i]);
        CHECK_EQ(m->dsp_hash, 0x4cc52064);
        CHECK_EQ(m->dsp_suspended_hash, 0);
        CHECK(m->ax_yield);
        CHECK(m->wii_ax.initialized);
        CHECK_EQ(m->wii_ax.bus[2][7], 12345);
        CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10002);
        rl_gc_write(m, AX_DSP, 4, 0xcdd10000);
        CHECK_EQ(rl_gc_read(m, AX_DSP + 4, 4), 0xdcd10001);
        rl_gc_destroy(m);
    }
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
