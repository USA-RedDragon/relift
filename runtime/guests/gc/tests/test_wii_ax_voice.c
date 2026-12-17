/* Synthetic Wii AX PBs, authored in guest word order. */
#include "runner.h"
#include "gc_int.h"
#include "wii_ax.h"

#include <stdlib.h>

static void put(uint8_t *p, unsigned word, uint16_t value)
{
    p[2 * word] = (uint8_t)(value >> 8);
    p[2 * word + 1] = (uint8_t)value;
}

static uint16_t get(const uint8_t *p, unsigned word)
{
    return (uint16_t)((uint16_t)p[2 * word] << 8 | p[2 * word + 1]);
}

static void addr(uint8_t *p, unsigned word, uint32_t value)
{
    put(p, word, (uint16_t)(value >> 16));
    put(p, word + 1, (uint16_t)value);
}

TEST(wii_ax_voice_pcm16_mem2_one_shot_and_writeback)
{
    uint8_t *mem1 = calloc(1, RL_GC_MEM1_SIZE);
    CHECK(mem1);
    rl_gc *m = rl_gc_create_model_on(RL_GC_WII, mem1, NULL);
    CHECK(m);
    m->owns_mem1 = true;
    m->dsp_hash = 0x347112ba;
    rl_wii_ax ax = {0};
    uint8_t *p = mem1 + 0x100;
    put(p, 4, 2);
    put(p, 7, 1);
    put(p, 8, 1);
    put(p, 10, 0x8000);
    put(p, 53, 0x8000);
    put(p, 56, 10);
    addr(p, 57, 0x08000040);
    addr(p, 59, 0x08000021);
    addr(p, 61, 0x08000020);
    put(p, 79, 0x0800);
    put(m->mem2 + 0x40, 0, 1024);
    put(m->mem2 + 0x40, 1, (uint16_t)-2048);
    CHECK(rl_wii_ax_voices(m, &ax, 0x80000100));
    CHECK_EQ(ax.bus[0][0], 1024);
    CHECK_EQ(ax.bus[0][1], -2048);
    for (unsigned i = 2; i < 96; i++)
        CHECK_EQ(ax.bus[0][i], 0);
    CHECK_EQ(get(p, 8), 0);
    CHECK_EQ(get(p, 61), 0x0800);
    CHECK_EQ(get(p, 62), 0x0040);
    CHECK_EQ(get(p, 81), (uint16_t)-2048);
    CHECK_EQ(get(p, 82), 1024);
    CHECK_EQ(get(p, 41), 0);
    rl_gc_destroy(m);
}

TEST(wii_ax_voice_rejects_alias_cycles_and_out_of_ram_blocks)
{
    uint8_t *mem1 = calloc(1, RL_GC_MEM1_SIZE);
    CHECK(mem1);
    rl_gc *m = rl_gc_create_model_on(RL_GC_WII, mem1, NULL);
    CHECK(m);
    m->owns_mem1 = true;
    m->dsp_hash = 0x347112ba;
    rl_wii_ax ax = {0};
    addr(mem1 + 0x100, 0, 0xc0000100);
    CHECK(!rl_wii_ax_voices(m, &ax, 0x80000100));
    CHECK(!rl_wii_ax_voices(m, &ax, RL_GC_MEM1_SIZE - 2));
    CHECK(!rl_wii_ax_voices(m, &ax, 0x101));
    CHECK(rl_wii_ax_voices(m, &ax, 0));
    rl_gc_destroy(m);
}

static rl_gc *wii(void)
{
    uint8_t *mem1 = calloc(1, RL_GC_MEM1_SIZE);
    if (!mem1)
        return NULL;
    rl_gc *m = rl_gc_create_model_on(RL_GC_WII, mem1, NULL);
    if (m)
        m->owns_mem1 = true;
    else
        free(mem1);
    return m;
}

static void voice(uint8_t *p, unsigned env, uint16_t format, uint16_t gain,
                  uint32_t start, uint32_t end)
{
    put(p, 4, 2);
    put(p, 7, 1);
    put(p, 8, 1);
    put(p, 10, 0x8000);
    put(p, env, 0x8000);
    put(p, env + 3, format);
    addr(p, env + 4, start);
    addr(p, env + 6, end);
    addr(p, env + 8, start);
    put(p, env + 26, gain);
}

TEST(wii_ax_voice_all_layouts_pcm8_and_legacy_updates)
{
    static const uint32_t hashes[] = {
        0xfa450138, 0x7699af32, 0xd9c4bf34, 0xadbc06bd, 0x347112ba, 0x4cc52064,
    };
    static const unsigned lengths[] = {149, 149, 144, 144, 150, 150};
    rl_gc *m = wii();
    CHECK(m);
    for (unsigned j = 0; j < sizeof hashes / sizeof *hashes; j++) {
        const unsigned env = j < 2 ? 58 : 53;
        rl_wii_ax ax = {0};
        m->dsp_hash = hashes[j];
        /* Ending exactly at RAM's edge detects an accidental full-layout read. */
        uint8_t *p = m->mem2 + RL_GC_MEM2_SIZE - 2 * lengths[j];
        for (unsigned k = 0; k < lengths[j]; k++)
            put(p, k, 0);
        voice(p, env, 0x19, 0x100, 0x400, 0x401);
        put(p, env + 2, 1);
        m->mem1[0x400] = 0x20;
        m->mem1[0x401] = 0xc0;
        if (j < 2) {
            put(p, 54, 1);
            addr(p, 56, 0x80000600);
            put(m->mem1 + 0x600, 0, 58);
            put(m->mem1 + 0x600, 1, 0x4000);
        }
        uint32_t pb_addr = 0x94000000u - 2 * lengths[j];
        CHECK(rl_wii_ax_voices(m, &ax, pb_addr));
        CHECK_EQ(ax.bus[0][0], 8192);
        CHECK_EQ(ax.bus[0][1], -16384);
        CHECK_EQ(ax.bus[0][31], -16384);
        CHECK_EQ(ax.bus[0][32], j < 2 ? 4096 : 8192);
        CHECK_EQ(ax.bus[0][95], j < 2 ? -8192 : -16384);
        CHECK_EQ(get(p, env), j < 2 ? 0x4000 : 0x8000);
        CHECK_EQ(get(p, 41), (uint16_t)(j < 2 ? -8192 : -16384));
        CHECK_EQ(get(p, env + 9), 0x400);
    }
    m->dsp_hash = 0xfedcba98;
    rl_wii_ax ax = {0};
    CHECK(!rl_wii_ax_voices(m, &ax, 0));
    rl_gc_destroy(m);
}

TEST(wii_ax_voice_linear_uses_history_and_fraction_without_coefficients)
{
    rl_gc *m = wii();
    CHECK(m);
    m->dsp_hash = 0x347112ba;
    uint8_t *p = m->mem1 + 0x100;
    for (uint16_t mode = 0; mode < 2; mode++) {
        rl_wii_ax ax = {0};
        voice(p, 53, 10, 0x800, 0x400, 0x400);
        put(p, 4, mode);
        put(p, 55, 1);
        addr(p, 83, 0x00008000);
        put(p, 85, 0x4000);
        for (unsigned i = 0; i < 4; i++)
            put(p, 86 + i, (uint16_t)(400 * (i + 1)));
        put(m->mem1 + 0x800, 0, 2000);
        CHECK(rl_wii_ax_voices(m, &ax, 0x100));
        CHECK_EQ(ax.bus[0][0], 700);  /* 400 + (800 - 400) * 3/4 */
        CHECK_EQ(ax.bus[0][1], 900);
        CHECK_EQ(ax.bus[0][5], 1700);
        CHECK_EQ(ax.bus[0][95], 2000);
        CHECK_EQ(get(p, 85), 0x4000);
        CHECK_EQ(get(p, 89), 2000);
        CHECK_EQ(get(p, 62), 0x400);
    }
    rl_gc_destroy(m);
}

TEST(wii_ax_voice_adpcm_loop_resets_history_only_for_nonstream)
{
    rl_gc *m = wii();
    CHECK(m);
    m->dsp_hash = 0x347112ba;
    uint8_t *p = m->mem1 + 0x100;
    for (unsigned stream = 0; stream < 2; stream++) {
        rl_wii_ax ax = {0};
        voice(p, 53, 0, 0, 0x20000082, 0x20000083);
        put(p, 9, (uint16_t)stream);
        put(p, 55, 1);
        put(p, 63, 2048); /* output is prior sample plus scaled nibble */
        put(p, 80, 1);
        put(p, 81, 10);
        put(p, 82, 9);
        put(p, 90, 2);
        put(p, 91, 100);
        put(p, 92, 99);
        m->mem2[0x41] = 0x2f;
        CHECK(rl_wii_ax_voices(m, &ax, 0x100));
        CHECK_EQ(ax.bus[0][0], 14);
        CHECK_EQ(ax.bus[0][1], 12);
        CHECK_EQ(ax.bus[0][2], stream ? 20 : 108);
        CHECK_EQ(ax.bus[0][3], stream ? 16 : 104);
        CHECK_EQ(ax.bus[0][95], stream ? 200 : 104);
        CHECK_EQ(get(p, 62), 0x82);
        CHECK_EQ(get(p, 80), 2);
        CHECK_EQ(get(p, 81), stream ? 200 : 100);
        CHECK_EQ(get(p, 82), stream ? 204 : 99);
    }
    rl_gc_destroy(m);
}

TEST(wii_ax_voice_mixes_all_regular_and_remote_sends_with_ramps)
{
    static const unsigned regular_gain[] = {10, 12, 26, 14, 16, 28, 18, 20, 30, 22, 24, 32};
    static const unsigned regular_dpop[] = {41, 45, 49, 42, 46, 50, 43, 47, 51, 44, 48, 52};
    static const unsigned remote_dpop[] = {125, 129, 126, 130, 127, 131, 128, 132};
    rl_gc *m = wii();
    CHECK(m);
    m->dsp_hash = 0x4cc52064;
    rl_wii_ax ax = {0};
    uint8_t *p = m->mem1 + 0x100;
    voice(p, 53, 10, 0x800, 0x400, 0x400);
    put(p, 53, 0x4000);
    put(p, 55, 1);
    put(m->mem1 + 0x800, 0, 16384);
    addr(p, 6, 0x7fff001fu);
    for (unsigned bus = 0; bus < 12; bus++) {
        put(p, regular_gain[bus], (uint16_t)(0x4000 + 4 * bus));
        put(p, regular_gain[bus] + 1, (uint16_t)-4);
    }
    put(p, 107, 1);
    put(p, 108, 0x9b66); /* each pair enables, by fixed gain or gain ramp */
    for (unsigned bus = 0; bus < 8; bus++) {
        put(p, 109 + bus * 2, (uint16_t)(0x2000 + 4 * bus));
        put(p, 110 + bus * 2, 8);
    }
    for (unsigned i = 0; i < 4; i++)
        put(p, 134 + i, 8192);
    ax.bus[0][0] = INT32_MAX;
    CHECK(rl_wii_ax_voices(m, &ax, 0x100));
    CHECK_EQ(ax.bus[0][0], INT32_MIN + 4095);
    for (unsigned bus = 0; bus < 12; bus++) {
        CHECK_EQ(ax.bus[bus][1], 4095 + bus);
        CHECK_EQ(ax.bus[bus][95], 4001 + bus);
        CHECK_EQ(get(p, regular_gain[bus]), 0x4000 + 4 * bus - 96 * 4);
        CHECK_EQ(get(p, regular_dpop[bus]), 4001 + bus);
    }
    for (unsigned bus = 0; bus < 8; bus++) {
        unsigned ramp = (0x9b66u >> (bus * 2)) & 2;
        CHECK_EQ(ax.bus[12 + bus][0], 2048 + bus);
        CHECK_EQ(ax.bus[12 + bus][17], 2048 + bus + (ramp ? 34 : 0));
        CHECK_EQ(ax.bus[12 + bus][18], 0);
        CHECK_EQ(get(p, 109 + bus * 2), 0x2000 + 4 * bus + (ramp ? 144 : 0));
        CHECK_EQ(get(p, remote_dpop[bus]), 2048 + bus + (ramp ? 34 : 0));
    }
    CHECK_EQ(get(p, 133), 0xfffa);
    CHECK_EQ(get(p, 137), 8192);
    rl_gc_destroy(m);
}

TEST(wii_ax_voice_cascades_lpf_and_biquad_then_filters_remote_only)
{
    rl_gc *m = wii();
    CHECK(m);
    m->dsp_hash = 0x347112ba;
    rl_wii_ax ax = {0};
    uint8_t *p = m->mem1 + 0x100;
    voice(p, 53, 10, 0x800, 0x400, 0x400);
    put(m->mem1 + 0x800, 0, 16000);
    put(p, 93, 1);
    put(p, 95, 0x4000);
    put(p, 96, 0x4000); /* y = (x + last y) / 2 */
    put(p, 97, 2);
    put(p, 102, 0x2000);
    put(p, 103, 0x1000); /* y = x/2 + prior x/4 */
    put(p, 107, 1);
    put(p, 108, 1);
    put(p, 109, 0x8000);
    put(p, 138, 2);
    put(p, 143, 0x2000); /* remote y = x/2 */
    CHECK(rl_wii_ax_voices(m, &ax, 0x100));
    CHECK_EQ(ax.bus[0][0], 4000);
    CHECK_EQ(ax.bus[0][1], 4000);
    CHECK_EQ(ax.bus[0][2], 2000);
    CHECK_EQ(ax.bus[0][3], 1000);
    CHECK_EQ(ax.bus[0][4], 500);
    CHECK_EQ(ax.bus[12][0], 1666); /* 2000 - 1000 * (21845/65536), rounded down */
    CHECK_EQ(get(p, 94), 0);
    CHECK_EQ(get(p, 98), 0);
    CHECK_EQ(get(p, 100), 0);
    CHECK_EQ(get(p, 139), 0);
    CHECK_EQ(get(p, 141), 0);
    rl_gc_destroy(m);
}

TEST(wii_ax_voice_itd_delays_main_only_and_preserves_guest_history)
{
    rl_gc *m = wii();
    CHECK(m);
    m->dsp_hash = 0x347112ba;
    rl_wii_ax ax = {0};
    uint8_t *p = m->mem1 + 0x100;
    voice(p, 53, 10, 0x800, 0x400, 0x45f);
    for (unsigned i = 0; i < 96; i++)
        put(m->mem1 + 0x800, i, (uint16_t)(1000 + i));
    put(p, 6, 1);
    put(p, 7, 3);
    put(p, 12, 0x8000);
    put(p, 14, 0x8000);
    put(p, 34, 1);
    addr(p, 35, 0x90000600);
    put(p, 37, 2);
    put(p, 39, 2);
    put(p, 40, 1);
    put(m->mem2 + 0x600, 30, 900);
    put(m->mem2 + 0x600, 31, 901);
    CHECK(rl_wii_ax_voices(m, &ax, 0x100));
    CHECK_EQ(ax.bus[0][0], 900);
    CHECK_EQ(ax.bus[0][1], 901);
    CHECK_EQ(ax.bus[0][2], 1000);
    CHECK_EQ(ax.bus[1][95], 1094);
    CHECK_EQ(ax.bus[3][0], 1000);
    CHECK_EQ(get(p, 37), 2);
    CHECK_EQ(get(p, 38), 1);
    CHECK_EQ(get(m->mem2 + 0x600, 0), 1064);
    CHECK_EQ(get(m->mem2 + 0x600, 31), 1095);
    rl_gc_destroy(m);
}

TEST(wii_ax_voice_validated_chain_mixes_two_banks_and_rejects_overlap)
{
    rl_gc *m = wii();
    CHECK(m);
    m->dsp_hash = 0xadbc06bd;
    uint8_t *p = m->mem1 + 0x100;
    uint8_t *q = m->mem2 + 0x200;
    rl_wii_ax ax = {0};
    voice(p, 53, 0x19, 0x100, 0x800, 0x800);
    voice(q, 53, 0x19, 0x100, 0x801, 0x801);
    put(p, 54, (uint16_t)-1);
    put(p, 55, 1);
    put(q, 55, 1);
    m->mem1[0x800] = 8;
    m->mem1[0x801] = 0xfc;
    addr(p, 0, 0x90000200);
    CHECK(rl_wii_ax_voices(m, &ax, 0x100));
    CHECK_EQ(ax.bus[0][0], 1024);
    CHECK_EQ(ax.bus[0][95], 1018);
    CHECK_EQ(get(p, 53), 0x7fa0);
    CHECK_EQ(get(q, 41), (uint16_t)-1024);
    addr(p, 0, 0x102);
    CHECK(!rl_wii_ax_voices(m, &ax, 0x100));
    CHECK_EQ(ax.bus[0][0], 1024);
    rl_gc_destroy(m);
}

TEST(wii_ax_voice_caps_chains_and_refuses_unknown_active_fields)
{
    rl_gc *m = wii();
    CHECK(m);
    m->dsp_hash = 0xadbc06bd;
    rl_wii_ax ax = {0};
    for (unsigned i = 1; i <= 128; i++)
        addr(m->mem1 + i * 0x200, 0, (i + 1) * 0x200);
    CHECK(!rl_wii_ax_voices(m, &ax, 0x200));
    addr(m->mem1 + 128 * 0x200, 0, 0);
    CHECK(rl_wii_ax_voices(m, &ax, 0x200));
    uint8_t *p = m->mem1 + 0x200;
    addr(p, 0, 0);
    voice(p, 53, 123, 0x100, 0x100, 0x100);
    CHECK(!rl_wii_ax_voices(m, &ax, 0x200));
    voice(p, 53, 0x19, 0x100, 0x100, 0x100);
    put(p, 97, 1); /* undocumented legacy short HPF */
    CHECK(!rl_wii_ax_voices(m, &ax, 0x200));
    CHECK_EQ(get(p, 8), 1);
    CHECK_EQ(ax.bus[0][0], 0);
    rl_gc_destroy(m);
}

TEST(wii_ax_voice_adpcm_switches_predictor_at_frame_header)
{
    rl_gc *m = wii();
    CHECK(m);
    m->dsp_hash = 0x347112ba;
    rl_wii_ax ax = {0};
    uint8_t *p = m->mem1 + 0x100;
    voice(p, 53, 0, 0, 0x100f, 0x1013);
    put(p, 69, 1024); /* predictor 3: add half the preceding sample */
    m->mem1[0x807] = 0x03;
    m->mem1[0x808] = 0x31;
    m->mem1[0x809] = 0x4c;
    CHECK(rl_wii_ax_voices(m, &ax, 0x100));
    CHECK_EQ(ax.bus[0][0], 3);
    CHECK_EQ(ax.bus[0][1], 10);
    CHECK_EQ(ax.bus[0][2], -3);
    CHECK_EQ(ax.bus[0][3], 0);
    CHECK_EQ(get(p, 80), 0x31);
    CHECK_EQ(get(p, 81), (uint16_t)-3);
    CHECK_EQ(get(p, 82), 10);
    CHECK_EQ(get(p, 62), 0x100f);
    CHECK_EQ(get(p, 8), 0);
    rl_gc_destroy(m);
}

TEST(wii_ax_voice_remote_lpf_has_independent_history)
{
    rl_gc *m = wii();
    CHECK(m);
    m->dsp_hash = 0x347112ba;
    rl_wii_ax ax = {0};
    uint8_t *p = m->mem1 + 0x100;
    voice(p, 53, 10, 0x800, 0x400, 0x400);
    put(p, 55, 1);
    put(m->mem1 + 0x800, 0, 4096);
    put(p, 107, 1);
    put(p, 108, 1);
    put(p, 109, 0x8000);
    put(p, 138, 1);
    put(p, 140, 0x2000);
    CHECK(rl_wii_ax_voices(m, &ax, 0x100));
    CHECK_EQ(ax.bus[0][0], 4096);
    CHECK_EQ(ax.bus[0][95], 4096);
    CHECK_EQ(ax.bus[12][0], 1024);
    CHECK_EQ(ax.bus[12][17], 1024);
    CHECK_EQ(get(p, 139), 1024);
    CHECK_EQ(get(p, 137), 1024);
    CHECK_EQ(get(p, 94), 0);
    rl_gc_destroy(m);
}

TEST(wii_ax_voice_adpcm_header_end_wrap_bypasses_stop_and_restore)
{
    rl_gc *m = wii();
    CHECK(m);
    m->dsp_hash = 0x347112ba;
    uint8_t *p = m->mem1 + 0x100;
    m->mem1[0x807] = 0x23;
    m->mem1[0x808] = 0x31; /* must not be loaded by the header-end path */
    for (unsigned half = 0; half < 2; half++) {
        rl_wii_ax ax = {0};
        voice(p, 53, 0, 0, 0x100e, 0x1010 + half);
        addr(p, 61, 0x100f);
        put(p, 55, (uint16_t)half); /* no-stop behavior even in one-shot mode */
        put(p, 63, 2048);
        put(p, 80, 1);
        put(p, 81, 10);
        put(p, 82, 8);
        put(p, 90, 7);
        put(p, 91, 1000);
        put(p, 92, 999);
        CHECK(rl_wii_ax_voices(m, &ax, 0x100));
        CHECK_EQ(ax.bus[0][0], 16);
        CHECK_EQ(ax.bus[0][1], half ? 20 : 22);
        CHECK_EQ(ax.bus[0][95], half ? 490 : 586);
        CHECK_EQ(get(p, 62), 0x100f);
        CHECK_EQ(get(p, 80), 1);
        CHECK_EQ(get(p, 81), half ? 490 : 586);
        CHECK_EQ(get(p, 82), half ? 486 : 580);
        CHECK_EQ(get(p, 8), 1);
    }
    rl_gc_destroy(m);
}

TEST(wii_ax_voice_adpcm_frame_end_fetches_header_before_one_shot_stop)
{
    rl_gc *m = wii();
    CHECK(m);
    m->dsp_hash = 0x347112ba;
    rl_wii_ax ax = {0};
    uint8_t *p = m->mem1 + 0x100;
    voice(p, 53, 0, 0, 0x100e, 0x100f);
    addr(p, 61, 0x100f);
    put(p, 80, 0xa1);
    m->mem1[0x807] = 0x03;
    m->mem1[0x808] = 0xb4;
    CHECK(rl_wii_ax_voices(m, &ax, 0x100));
    CHECK_EQ(ax.bus[0][0], 6);
    CHECK_EQ(ax.bus[0][1], 0);
    CHECK_EQ(get(p, 62), 0x100e);
    CHECK_EQ(get(p, 80), 0xb4); /* automatic fetch retains bit 7 */
    CHECK_EQ(get(p, 81), 6);
    CHECK_EQ(get(p, 8), 0);
    rl_gc_destroy(m);
}

TEST(wii_ax_voice_adpcm_explicit_header_nibbles_are_addressable)
{
    rl_gc *m = wii();
    CHECK(m);
    m->dsp_hash = 0x347112ba;
    rl_wii_ax ax = {0};
    uint8_t *p = m->mem1 + 0x100;
    voice(p, 53, 0, 0, 0x1000, 0x1002);
    put(p, 80, 0x81); /* guest-written predictor register keeps seven bits */
    m->mem1[0x800] = 0x23;
    m->mem1[0x801] = 0x40;
    CHECK(rl_wii_ax_voices(m, &ax, 0x100));
    CHECK_EQ(ax.bus[0][0], 4);
    CHECK_EQ(ax.bus[0][1], 6);
    CHECK_EQ(ax.bus[0][2], 8);
    CHECK_EQ(ax.bus[0][3], 0);
    CHECK_EQ(get(p, 62), 0x1000);
    CHECK_EQ(get(p, 80), 1);
    CHECK_EQ(get(p, 8), 0);
    rl_gc_destroy(m);
}

TEST(wii_ax_voice_depop_tracks_last_contribution_and_preserves_stopped_state)
{
    rl_gc *m = wii();
    CHECK(m);
    m->dsp_hash = 0x347112ba;
    rl_wii_ax ax = {0};
    uint8_t *p = m->mem1 + 0x100;
    voice(p, 53, 0x19, 0x100, 0x800, 0x800);
    put(p, 55, 1);
    put(p, 107, 1);
    put(p, 108, 1);
    put(p, 109, 0x8000);
    m->mem1[0x800] = 32;
    put(p, 41, 0x1234);  /* main left is enabled */
    put(p, 45, 0x5678);  /* main right is disabled */
    put(p, 125, 0x2345); /* remote main 0 is enabled */
    put(p, 129, 0x6789); /* remote aux 0 is disabled */
    CHECK(rl_wii_ax_voices(m, &ax, 0x100));
    CHECK_EQ(get(p, 41), 8192);
    CHECK_EQ(get(p, 45), 0);
    CHECK_EQ(get(p, 125), 8192);
    CHECK_EQ(get(p, 129), 0);
    put(p, 8, 0);
    put(p, 45, 0x5678);
    put(p, 129, 0x6789);
    CHECK(rl_wii_ax_voices(m, &ax, 0x100));
    CHECK_EQ(get(p, 41), 8192);
    CHECK_EQ(get(p, 45), 0x5678);
    CHECK_EQ(get(p, 125), 8192);
    CHECK_EQ(get(p, 129), 0x6789);
    rl_gc_destroy(m);
}
