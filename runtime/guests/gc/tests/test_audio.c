/**
 * @file test_audio.c
 * @brief DMA, timing and interrupts on the GameCube audio buses.
 */
#include "runner.h"
#include "gc_int.h"
#include "relift/audio.h"

#include <string.h>

#define DSP 0xcc005000u
#define CSR (DSP + 10)
#define AI 0xcc006c00u

TEST(gc_aesnd_voice_wraps_and_saturates_before_the_output_dma)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    m->dsp_hash = 0x002e5e41;
    uint8_t *pb = rl_gc_mem1(m) + 0x100;
    pb[2] = 2; /* output at 0x200 */
    pb[7] = pb[15] = 16; /* ARAM address in halfwords */
    pb[11] = 17;
    pb[23] = 1; /* 1.0, fixed point */
    pb[32] = pb[34] = 1;
    pb[40] = 0x40;
    pb[43] = 3;
    m->aram[32] = 0x50;
    m->aram[34] = 0xb0;
    rl_gc_write(m, DSP, 4, 0xface0080);
    rl_gc_write(m, DSP, 4, 0x100);
    rl_gc_write(m, DSP, 4, 0xface0010);
    CHECK_EQ(rl_gc_read(m, DSP + 6, 2), 4);
    CHECK_EQ(pb[41], 0x10);
    CHECK_EQ(pb[15], 16);
    CHECK_EQ(pb[28], 0x50);
    CHECK_EQ(pb[30], 0xb0);
    rl_gc_write(m, DSP, 4, 0xface0020);
    CHECK_EQ(rl_gc_read(m, DSP + 6, 2), 4);
    CHECK_EQ(rl_gc_mem1(m)[0x204], 0);
    rl_gc_write(m, DSP, 4, 0xface0100);
    const uint8_t samples[] = {0xb0, 0, 0x50, 0, 0x80, 0, 0x7f, 0xff};
    CHECK_EQ(memcmp(rl_gc_mem1(m) + 0x200, samples, sizeof samples), 0);
    rl_gc_destroy(m);
}

TEST(gc_dsp_rom_consumes_cpu_mail_on_low_write_and_replies_to_bad_opcodes)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    rl_gc_write(m, DSP, 2, 0x80f3);
    rl_gc_write(m, DSP + 2, 2, 0xa001);
    CHECK_EQ(rl_gc_read(m, DSP, 2) & 0x8000, 0);
    rl_gc_write(m, DSP, 4, 0x1000);
    CHECK_EQ(rl_gc_read(m, DSP + 4, 2), 0);
    rl_gc_write(m, DSP, 4, 0x12345678);
    CHECK_EQ(rl_gc_read(m, DSP + 4, 2), 0xfeee);
    CHECK_EQ(rl_gc_read(m, DSP + 6, 2), 0x5678);
    CHECK_EQ(rl_gc_read(m, DSP + 4, 2), 0);
    rl_gc_destroy(m);
}

TEST(gc_ais_counts_at_the_stream_rate_and_interrupts_on_crossing)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    rl_gc_write(m, RL_GC_PI_INTMR, 4, 0x20);
    rl_gc_write(m, AI + 12, 4, 4);
    rl_gc_write(m, AI, 4, 0x27);
    rl_gc_set_now(m, 3371);
    CHECK_EQ(rl_gc_read(m, AI + 8, 4), 3);
    CHECK_EQ(rl_gc_audio_next(m), 3372);
    CHECK(!rl_gc_external(m));
    rl_gc_set_now(m, 4200);
    CHECK(rl_gc_external(m));
    rl_gc_write(m, AI, 4, 0x0e);
    CHECK(!rl_gc_external(m));
    rl_gc_set_now(m, 8000);
    CHECK_EQ(rl_gc_read(m, AI + 8, 4), 4);
    rl_gc_write(m, AI, 4, 0x25);
    CHECK_EQ(rl_gc_read(m, AI, 4), 5);
    rl_gc_set_now(m, 10529);
    CHECK_EQ(rl_gc_read(m, AI + 8, 4), 2);
    rl_gc_destroy(m);
}

TEST(gc_aid_clock_keeps_its_phase_while_dma_is_disabled)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    rl_audio_set_backend(rl_audio_null_backend());
    rl_gc_set_now(m, 15000);
    CHECK(m->audio != NULL);
    CHECK_EQ(m->dsp_control & 8, 0);
    CHECK_EQ(rl_gc_audio_next(m), UINT64_MAX);
    rl_gc_write(m, DSP + 0x36, 2, 0x8003);
    rl_gc_set_now(m, 20231);
    CHECK_EQ(rl_gc_read(m, DSP + 0x3a, 2), 2);
    rl_gc_set_now(m, 20232);
    CHECK_EQ(rl_gc_read(m, DSP + 0x3a, 2), 1);
    rl_gc_write(m, DSP + 0x36, 2, 0);
    rl_gc_set_now(m, 35000);
    CHECK_EQ(rl_gc_read(m, DSP + 0x3a, 2), 1);
    rl_gc_write(m, DSP + 0x36, 2, 0x8003);
    rl_gc_set_now(m, 40464);
    CHECK_EQ(rl_gc_read(m, DSP + 0x3a, 2), 1);
    rl_gc_destroy(m);
    rl_audio_set_backend(NULL);
}

TEST(gc_aid_latches_a_buffer_and_reloads_the_next_on_block_completion)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    rl_audio_set_backend(rl_audio_null_backend());
    rl_gc_write(m, RL_GC_PI_INTMR, 4, 0x40);
    rl_gc_write(m, CSR, 2, 0x10);
    rl_gc_write(m, DSP + 0x30, 4, 0x8000020f);
    rl_gc_write(m, DSP + 0x36, 2, 0x8002);
    CHECK_EQ(rl_gc_read(m, DSP + 0x3a, 2), 1);
    CHECK_EQ(rl_gc_read(m, DSP + 0x30, 4), 0x200);
    rl_gc_set_now(m, 17);
    CHECK(rl_gc_external(m));
    rl_gc_write(m, CSR, 2, 0x18);
    rl_gc_write(m, DSP + 0x36, 2, 0x8003);
    rl_gc_set_now(m, 10116);
    CHECK_EQ(rl_gc_read(m, DSP + 0x3a, 2), 0);
    CHECK(!rl_gc_external(m));
    rl_gc_set_now(m, 20232);
    CHECK(rl_gc_external(m));
    CHECK_EQ(rl_gc_read(m, DSP + 0x3a, 2), 2);
    rl_gc_write(m, CSR, 2, 0x18);
    rl_gc_write(m, AI, 4, 2);
    rl_gc_set_now(m, 40463);
    CHECK(!rl_gc_external(m));
    rl_gc_set_now(m, 40464);
    CHECK(rl_gc_external(m));
    rl_gc_write(m, DSP + 0x36, 2, 0);
    CHECK_EQ(rl_gc_audio_next(m), UINT64_MAX);
    rl_gc_destroy(m);
    rl_audio_set_backend(NULL);
}

TEST(wii_aid_keeps_mem2_address_bits_when_programmed_and_reloaded)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m != NULL);
    rl_audio_set_backend(rl_audio_null_backend());
    rl_gc_write(m, DSP + 0x30, 4, 0x9000021f);
    CHECK_EQ(rl_gc_read(m, DSP + 0x30, 4), 0x10000200);
    rl_gc_write(m, DSP + 0x36, 2, 0x8002);
    CHECK_EQ(m->aid_addr, 0x10000200);
    CHECK(rl_gc_ram(m, m->aid_addr, 32) == m->mem2 + 0x200);
    rl_gc_write(m, DSP + 0x30, 2, 0xd3ff);
    rl_gc_write(m, DSP + 0x32, 2, 0xffef);
    CHECK_EQ(rl_gc_read(m, DSP + 0x30, 4), 0x13ffffe0);
    CHECK_EQ(m->aid_addr, 0x10000200); /* the active buffer remains latched */
    rl_gc_set_now(m, rl_gc_ticks(m, 10116));
    CHECK_EQ(m->aid_addr, 0x10000220);
    rl_gc_set_now(m, rl_gc_ticks(m, 20232));
    CHECK_EQ(m->aid_addr, 0x13ffffe0);
    CHECK(rl_gc_ram(m, m->aid_addr, 32) == m->mem2 + RL_GC_MEM2_SIZE - 32);
    rl_gc_destroy(m);
    rl_audio_set_backend(NULL);
}

TEST(gc_aram_transfers_both_ways_and_interrupts_after_the_last_line)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    uint8_t *ram = rl_gc_mem1(m);
    for (unsigned i = 0; i < 64; i++)
        ram[0x100 + i] = (uint8_t)(i + 1);
    rl_gc_write(m, RL_GC_PI_INTMR, 4, 0x40);
    rl_gc_write(m, DSP + 0x20, 4, 0x8000011f);
    rl_gc_write(m, DSP + 0x24, 4, 0xfffe0);
    rl_gc_write(m, DSP + 0x28, 4, 65);
    CHECK_EQ(rl_gc_read(m, CSR, 2) & 0x200, 0x200);
    CHECK_EQ(rl_gc_read(m, DSP + 0x16, 2), 1);
    CHECK_EQ(rl_gc_read(m, DSP + 0x20, 4), 0x140);
    CHECK_EQ(rl_gc_read(m, DSP + 0x24, 4), 0x100020);
    CHECK_EQ(rl_gc_read(m, DSP + 0x28, 4), 0);
    rl_gc_set_now(m, 40);
    CHECK_EQ(rl_gc_read(m, CSR, 2) & 0x220, 0x200);
    rl_gc_set_now(m, 41);
    CHECK_EQ(rl_gc_read(m, CSR, 2) & 0x220, 0x20);
    CHECK(!rl_gc_external(m));
    rl_gc_write(m, CSR, 2, 0x40);
    CHECK(rl_gc_external(m));
    rl_gc_write(m, CSR, 2, 0x60);
    CHECK(!rl_gc_external(m));
    rl_gc_write(m, DSP + 0x22, 2, 0x200);
    rl_gc_write(m, DSP + 0x24, 4, 0xfffe0);
    rl_gc_write(m, DSP + 0x28, 2, 0x8000);
    rl_gc_write(m, DSP + 0x2a, 2, 64);
    rl_gc_set_now(m, 82);
    CHECK(rl_gc_external(m));
    CHECK_EQ(memcmp(ram + 0x100, ram + 0x200, 64), 0);
    CHECK_EQ(ram[0x240], 0);
    rl_gc_destroy(m);
}

TEST(gc_advance_matches_set_now_at_every_tick_around_device_deadlines)
{
    rl_gc *a = rl_gc_create(), *b = rl_gc_create();
    CHECK(a != NULL && b != NULL);
    rl_audio_set_backend(rl_audio_null_backend());
    rl_gc *ms[2] = {a, b};
    for (int i = 0; i < 2; i++) {
        rl_gc_write(ms[i], RL_GC_PI_INTMR, 4, 0x20);
        rl_gc_write(ms[i], AI + 12, 4, 4);
        rl_gc_write(ms[i], AI, 4, 0x27);
        rl_gc_write(ms[i], DSP + 0x36, 2, 0x8003);
    }
    for (uint64_t tb = 1; tb < 30000; tb++) {
        rl_gc_set_now(a, tb);
        rl_gc_advance(b, tb);
        CHECK_EQ(a->now, b->now);
        CHECK(b->due > tb);
        CHECK_EQ(a->dsp_control, b->dsp_control);
        CHECK_EQ(a->aid_next, b->aid_next);
        CHECK_EQ(a->ais_phase, b->ais_phase);
        CHECK_EQ(rl_gc_external(a), rl_gc_external(b));
        CHECK_EQ(memcmp(a->stored + 0x6c00, b->stored + 0x6c00, 16), 0);
        if (tb == 12001) {
            for (int i = 0; i < 2; i++) {
                rl_gc_write(ms[i], AI, 4, 0x0e);
                rl_gc_write(ms[i], AI, 4, 0x27);
            }
        }
    }
    rl_gc_destroy(a);
    rl_gc_destroy(b);
    rl_audio_set_backend(NULL);
}
