#include "runner.h"
#include "hollywood.h"
#include "wii_ax.h"

static void write_word(rl_gc *m, uint32_t address, uint32_t value)
{
    uint8_t *p = rl_gc_ram(m, address, 4);
    for (unsigned i = 0; i < 4; ++i)
        p[i] = (uint8_t)(value >> (24 - 8 * i));
}

static void write_half(rl_gc *m, uint32_t addr, uint16_t value)
{
    uint8_t *p = rl_gc_ram(m, addr, 2);
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)value;
}

static uint32_t read_fixture(rl_gc *m, uint32_t addr, unsigned bytes)
{
    const uint8_t *p = rl_gc_ram(m, addr, bytes);
    uint32_t value = 0;
    for (unsigned i = 0; i < bytes; ++i)
        value = (value << 8) + p[i];
    return value;
}

TEST(wii_ax_setup_loads_signed_ramps_on_all_twenty_buses)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m);
    rl_wii_ax ax = { 0 };
    const uint16_t args[] = { 0x9000, 0x1000 };
    for (unsigned b = 0; b < 20; ++b) {
        uint32_t addr = 0x90001000 + 6 * b;
        write_word(m, addr, (uint32_t)(-100 - (int)b));
        write_half(m, addr + 4, 0xfff9);
        ax.bus[b][95] = 876;
    }
    write_word(m, 0x90001000, 0x80000000u);
    write_word(m, 0x90001006, 0);
    CHECK(rl_wii_ax_command(m, &ax, 0, args, 2));
    CHECK_EQ(ax.bus[0][1], INT32_MAX - 6);
    CHECK_EQ(ax.bus[1][95], 0);
    for (unsigned b = 2; b < 20; ++b) {
        CHECK_EQ(ax.bus[b][0], -100 - (int)b);
        unsigned last = b < 12 ? 95 : 17;
        CHECK_EQ(ax.bus[b][last], -100 - (int)b - 7 * (int)last);
        if (b >= 12)
            CHECK_EQ(ax.bus[b][95], 876);
    }
    CHECK_EQ(ax.main_volume, 0x8000);
    for (unsigned b = 0; b < 3; ++b)
        CHECK_EQ(ax.aux_volume[b], 0x8000);
    rl_gc_destroy(m);
}

TEST(wii_ax_rejects_truncated_unknown_and_outside_ram_commands)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m);
    rl_wii_ax ax = { 0 };
    const uint16_t args[] = { 0x917f, 0xfffc };
    CHECK(!rl_wii_ax_command(m, &ax, 0, args, 1));
    const uint16_t crossing[] = { 0x817f, 0xfffc };
    CHECK(!rl_wii_ax_command(m, &ax, 0, crossing, 2));
    CHECK(!rl_wii_ax_command(m, &ax, 4, args, 2));
    CHECK(!rl_wii_ax_command(m, &ax, 14, args, 2));
    CHECK(!rl_wii_ax_command(m, &ax, 0xffff, args, 2));
    CHECK(!rl_wii_ax_command(m, &ax, 0, NULL, 2));
    CHECK_EQ(ax.syncs, 0);
    CHECK(!ax.initialized);
    rl_gc_destroy(m);
}

TEST(wii_ax_lr_commands_add_and_subtract_planar_words_with_wrap)
{
    rl_gc *m = rl_gc_create();
    CHECK(m);
    rl_wii_ax ax = { 0 };
    const uint16_t args[] = { 0xc000, 0x1000 };
    for (unsigned i = 0; i < 96; ++i) {
        write_word(m, 0x1000 + 4 * i, 17);
        write_word(m, 0x1180 + 4 * i, (uint32_t)-11);
    }
    write_word(m, 0x1000, 0x80000000);
    ax.bus[0][0] = -1;
    ax.bus[1][0] = -1;
    ax.bus[2][95] = 42;
    CHECK(!rl_wii_ax_command(m, &ax, 1, args, 1));
    CHECK_EQ(ax.bus[0][0], -1);
    CHECK(rl_wii_ax_command(m, &ax, 1, args, 2));
    CHECK_EQ(ax.bus[0][0], INT32_MAX);
    CHECK_EQ(ax.bus[1][0], INT32_MAX);
    CHECK_EQ(ax.bus[0][95], 17);
    CHECK_EQ(ax.bus[1][95], 17);
    CHECK(rl_wii_ax_command(m, &ax, 2, args, 2));
    CHECK_EQ(ax.bus[0][0], -1);
    CHECK_EQ(ax.bus[1][0], -1);
    CHECK_EQ(ax.bus[0][95], 0);
    CHECK_EQ(ax.bus[1][95], 34);
    CHECK(rl_wii_ax_command(m, &ax, 3, args, 2));
    CHECK_EQ(ax.bus[0][0], INT32_MAX);
    CHECK_EQ(ax.bus[1][0], 10);
    CHECK_EQ(ax.bus[0][95], 17);
    CHECK_EQ(ax.bus[1][95], 45);
    CHECK_EQ(ax.bus[2][95], 42);
    rl_gc_destroy(m);
}

TEST(wii_ax_aux_returns_use_independent_volume_history_and_planar_uploads)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m);
    rl_wii_ax ax = { 0 };
    for (unsigned id = 0; id < 3; ++id) {
        uint16_t args[] = { 0x8000 - 96 * (id + 1), 0x9000, 0x2000, 0x8000, 0x3000 };
        for (unsigned ch = 0; ch < 3; ++ch) {
            for (unsigned i = 0; i < 96; ++i) {
                ax.bus[3 + 3 * id + ch][i] = -30 - 10 * (int)id - (int)ch;
                ax.bus[ch][i] = 100;
                write_word(m, 0x3000 + 384 * ch + 4 * i, ch * 0x8000 + 0x8000);
            }
        }
        CHECK(!rl_wii_ax_command(m, &ax, 5 + id, args, 4));
        CHECK(rl_wii_ax_command(m, &ax, 5 + id, args, 5));
        for (unsigned ch = 0; ch < 3; ++ch) {
            CHECK_EQ(read_fixture(m, 0x2000 + 384 * ch + 380 + 0x10000000, 4), (uint32_t)(-30 - 10 * (int)id - (int)ch));
            CHECK_EQ(ax.bus[ch][0], 100 + (ch + 1) * (0x8000 - (id + 1)));
            CHECK_EQ(ax.bus[ch][95], 100 + (ch + 1) * args[0]);
        }
        CHECK_EQ(ax.aux_volume[id], args[0]);
        args[1] = 0;
        args[2] = 0;
        args[0] += 96;
        CHECK(rl_wii_ax_command(m, &ax, 5 + id, args, 5));
        CHECK_EQ(ax.bus[0][95], 100 + 2 * args[0] - 96);
    }
    const uint16_t bad[] = { 0x8000, 0x9000, 0x2000, 0x817f, 0xfffc };
    write_half(m, 0x10002000, 0xaced);
    CHECK(!rl_wii_ax_command(m, &ax, 5, bad, 5));
    CHECK_EQ(read_fixture(m, 0x10002000, 2), 0xaced);
    rl_gc_destroy(m);
}

TEST(wii_ax_lrsc_routes_four_returns_and_saves_auxiliary_planes)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m);
    for (unsigned aux = 0; aux < 2; ++aux) {
        rl_wii_ax ax = { 0 };
        uint16_t args[] = { 0x8000 - 96, 0x9000, 0x1000, 0xc000, 0x2000,
                            0x8000, 0x3000, 0x8000, 0x3200,
                            0x8000, 0x3400, 0x8000, 0x3600 };
        for (unsigned b = 0; b < 12; ++b)
            for (unsigned i = 0; i < 96; ++i)
                ax.bus[b][i] = 11 * (int)b;
        for (unsigned ch = 0; ch < 4; ++ch)
            for (unsigned i = 0; i < 96; ++i)
                write_word(m, 0x3000 + 512 * ch + 4 * i, (uint32_t)(-(int)(ch + 1) * 32768));
        CHECK(!rl_wii_ax_command(m, &ax, 8 + aux, args, 12));
        args[11] = 0x4000;
        write_half(m, 0x10001000, 0xfeee);
        CHECK(!rl_wii_ax_command(m, &ax, 8 + aux, args, 13));
        CHECK_EQ(read_fixture(m, 0x10001000, 2), 0xfeee);
        CHECK(!ax.initialized);
        args[11] = 0x8000;
        CHECK(rl_wii_ax_command(m, &ax, 8 + aux, args, 13));
        for (unsigned ch = 0; ch < 3; ++ch)
            CHECK_EQ(read_fixture(m, 0x10001000 + 384 * ch + 380, 4), 11 * (3 + 3 * aux + ch));
        CHECK_EQ(read_fixture(m, 0x2000 + 380, 4), 110 + 11 * aux);
        const int expected_first[] = { -32767, -65523, -98279, -130969 };
        const int expected_last[] = { -32672, -65333, -97994, -130589 };
        const unsigned dest[] = { 0, 1, 2, 9 };
        for (unsigned ch = 0; ch < 4; ++ch) {
            CHECK_EQ(ax.bus[dest[ch]][0], expected_first[ch]);
            CHECK_EQ(ax.bus[dest[ch]][95], expected_last[ch]);
        }
        CHECK_EQ(ax.bus[3 + 3 * aux][95], -131072);
        CHECK_EQ(ax.aux_volume[aux], 0x7fa0);
    }
    rl_gc_destroy(m);
}

TEST(wii_ax_compressor_uses_attack_and_reverse_release_envelopes)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m);
    rl_wii_ax ax = { 0 };
    const uint16_t args[] = { 100, 2, 0x9000, 0x4000 };
    const unsigned pages[] = { 0, 2, 11, 12 };
    const uint16_t gains[] = { 0x4000, 0x2000, 0x6000, 0x1000 };
    for (unsigned p = 0; p < 4; ++p)
        for (unsigned i = 0; i < 96; ++i)
            write_half(m, 0x10004000 + 192 * pages[p] + 2 * i, gains[p]);
    ax.bus[0][95] = -100;
    ax.bus[1][0] = 99;
    ax.bus[2][95] = 888;
    CHECK(!rl_wii_ax_command(m, &ax, 10, args, 3));
    CHECK(rl_wii_ax_command(m, &ax, 10, args, 4));
    CHECK_EQ(ax.bus[0][95], -100);
    CHECK_EQ(ax.release, 0);
    ax.bus[0][95] = INT32_MIN;
    CHECK(rl_wii_ax_command(m, &ax, 10, args, 4));
    CHECK_EQ(ax.bus[0][95], -1073741824);
    CHECK_EQ(ax.bus[1][0], 49);
    CHECK_EQ(ax.release, 2);
    CHECK(rl_wii_ax_command(m, &ax, 10, args, 4));
    CHECK_EQ(ax.bus[0][95], -268435456);
    CHECK_EQ(ax.bus[1][0], 12);
    CHECK_EQ(ax.release, 2);
    ax.bus[0][95] = -65;
    const uint16_t bad[] = { 100, 2, 0xffff, 0xff00 };
    CHECK(!rl_wii_ax_command(m, &ax, 10, bad, 4));
    CHECK_EQ(ax.bus[0][95], -65);
    CHECK_EQ(ax.release, 2);
    CHECK(rl_wii_ax_command(m, &ax, 10, args, 4));
    CHECK_EQ(ax.bus[0][95], -9);
    CHECK_EQ(ax.release, 1);
    CHECK(rl_wii_ax_command(m, &ax, 10, args, 4));
    CHECK_EQ(ax.bus[0][95], -7);
    CHECK_EQ(ax.release, 0);
    CHECK(rl_wii_ax_command(m, &ax, 10, args, 4));
    CHECK_EQ(ax.bus[0][95], -7);
    CHECK_EQ(ax.bus[2][95], 888);
    rl_gc_destroy(m);
}

TEST(wii_ax_stereo_output_applies_volume_and_emits_right_then_left)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m);
    rl_wii_ax ax = { 0 };
    const uint16_t args[] = { 0x7fa0, 0x817f, 0xfe80, 0xd000, 0x5000 };
    ax.bus[0][0] = INT32_MAX;
    ax.bus[1][0] = INT32_MIN;
    ax.bus[0][95] = 32768;
    ax.bus[1][95] = -32768;
    ax.bus[2][0] = 0x654321ab;
    ax.bus[2][95] = -87654;
    CHECK(!rl_wii_ax_command(m, &ax, 11, args, 4));
    CHECK_EQ(ax.syncs, 0);
    CHECK(rl_wii_ax_command(m, &ax, 11, args, 5));
    CHECK_EQ(read_fixture(m, 0x10005000, 4), 0x80007fff);
    CHECK_EQ(read_fixture(m, 0x1000517c, 4), 0x80607fa0);
    CHECK_EQ(read_fixture(m, 0x017ffe80, 4), 0x654321ab);
    CHECK_EQ(read_fixture(m, 0x017ffffc, 4), (uint32_t)-87654);
    CHECK_EQ(ax.bus[0][95], 32672);
    CHECK_EQ(ax.bus[1][95], -32672);
    CHECK_EQ(ax.bus[2][95], -87654);
    CHECK_EQ(ax.main_volume, 0x7fa0);
    CHECK_EQ(ax.syncs, 1);
    rl_gc_destroy(m);
}

TEST(wii_ax_dpl2_outputs_raw_surround_and_auxc_left_planes)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m);
    rl_wii_ax ax = { 0 };
    uint16_t args[] = { 0x8060, 0x817f, 0xfe80, 0x8000, 0x5000 };
    ax.bus[2][0] = 0x12345678;
    ax.bus[9][0] = INT32_MIN;
    ax.bus[9][95] = INT32_MAX;
    CHECK(!rl_wii_ax_command(m, &ax, 12, args, 4));
    CHECK(!rl_wii_ax_command(m, &ax, 12, args, 5));
    CHECK_EQ(read_fixture(m, 0x017ffe80, 4), 0);
    CHECK_EQ(ax.syncs, 0);
    CHECK(!ax.initialized);
    args[1] = 0x9000;
    args[2] = 0x6000;
    write_word(m, 0x5000 + 384, 0xfeedface);
    CHECK(rl_wii_ax_command(m, &ax, 12, args, 5));
    CHECK_EQ(read_fixture(m, 0x10006000, 4), 0x12345678);
    CHECK_EQ(read_fixture(m, 0x10006180, 4), 0x80000000);
    CHECK_EQ(read_fixture(m, 0x100062fc, 4), 0x7fffffff);
    CHECK_EQ(read_fixture(m, 0x5000 + 384, 4), 0xfeedface);
    CHECK_EQ(ax.syncs, 1);
    ax.bus[0][0] = 16384;
    ax.bus[1][0] = -16384;
    args[0] = 0x8000;
    CHECK(rl_wii_ax_command(m, &ax, 12, args, 5));
    CHECK_EQ(read_fixture(m, 0x5000, 4), 0xbfd0402f);
    CHECK_EQ(ax.syncs, 2);
    rl_gc_destroy(m);
}

TEST(wii_ax_remote_output_saturates_only_four_main_channels)
{
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    CHECK(m);
    rl_wii_ax ax = { 0 };
    uint16_t args[] = { 0x8000, 0x6000, 0xc000, 0x6100, 0x9000, 0x6200, 0x93ff, 0xfffe };
    const uint32_t output[] = { 0x6000, 0x6100, 0x10006200, 0x10006300 };
    for (unsigned i = 0; i < 4; ++i) {
        ax.bus[12 + 2 * i][0] = INT32_MAX;
        ax.bus[12 + 2 * i][1] = -40000;
        ax.bus[12 + 2 * i][17] = -310 - (int)i;
        ax.bus[12 + 2 * i + 1][17] = 4321;
        write_half(m, output[i] + 34, 0xd000);
        write_half(m, output[i] + 36, 0xe000);
    }
    CHECK(!rl_wii_ax_command(m, &ax, 13, args, 7));
    CHECK(!rl_wii_ax_command(m, &ax, 13, args, 8));
    CHECK_EQ(read_fixture(m, output[0] + 34, 2), 0xd000);
    args[6] = 0x9000;
    args[7] = 0x6300;
    CHECK(rl_wii_ax_command(m, &ax, 13, args, 8));
    for (unsigned i = 0; i < 4; ++i) {
        CHECK_EQ(read_fixture(m, output[i], 4), 0x7fff8000);
        CHECK_EQ(read_fixture(m, output[i] + 34, 2), 0xfeca - i);
        CHECK_EQ(read_fixture(m, output[i] + 36, 2), 0xe000);
    }
    CHECK_EQ(ax.syncs, 0);
    rl_gc_destroy(m);
}
