/* Synthetic Wii AX wire-format tests. */
#include "wii_ax.h"
#include "gc_int.h"
#include "runner.h"

#include <limits.h>
#include <stdlib.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static const uint32_t known[] = {
    0xfa450138, 0x7699af32, 0xd9c4bf34, 0xadbc06bd, 0x347112ba, 0x4cc52064,
};

TEST(wii_ax_protocol_known_images)
{
    for (unsigned i = 0; i < COUNT(known); i++) {
        CHECK(rl_wii_ax_known(known[i]));
        CHECK(!rl_wii_ax_known(known[i] ^ 1));
    }
    CHECK(!rl_wii_ax_known(0));
    CHECK(!rl_wii_ax_known(0x4e8a8b21));
}

TEST(wii_ax_protocol_end_depends_on_the_image)
{
    uint8_t cmd[] = {0, 0x0e, 0xff, 0xff, 0, 0x0f};
    rl_gc *m = calloc(1, sizeof *m);
    CHECK(m != NULL);
    m->model = RL_GC_WII;
    m->mem1 = cmd;
    rl_wii_ax ax = {0};
    CHECK(!rl_wii_ax_list(m, &ax, 0, 1));
    for (unsigned i = 0; i < COUNT(known); i++) {
        m->dsp_hash = known[i];
        CHECK_EQ(rl_wii_ax_list(m, &ax, 0, 1), i >= 2);
        CHECK_EQ(rl_wii_ax_list(m, &ax, 4, 1), i < 2);
        if (i >= 2)
            CHECK(rl_wii_ax_list(m, &ax, 0, 3)); /* Ignore padding after END. */
    }
    free(m);
}

static void wire_word(uint8_t *dst, unsigned index, uint16_t word)
{
    dst[2 * index] = (uint8_t)(word >> 8);
    dst[2 * index + 1] = (uint8_t)word;
}

TEST(wii_ax_protocol_bounds_both_ram_banks)
{
    rl_gc *m = calloc(1, sizeof *m);
    CHECK(m != NULL);
    m->model = RL_GC_WII;
    m->dsp_hash = 0xadbc06bd;
    m->mem1 = calloc(1, RL_GC_MEM1_SIZE);
    m->mem2 = calloc(1, RL_GC_MEM2_SIZE);
    CHECK(m->mem1 != NULL && m->mem2 != NULL);
    wire_word(m->mem1, 0, 0x0e);
    wire_word(m->mem1 + RL_GC_MEM1_SIZE - 2, 0, 0x0e);
    wire_word(m->mem2 + RL_GC_MEM2_SIZE - 2, 0, 0x0e);
    rl_wii_ax ax = {0};
    CHECK(rl_wii_ax_list(m, &ax, 0x80000000, 512));
    CHECK(!rl_wii_ax_list(m, &ax, 0x80000000, 513));
    CHECK(!rl_wii_ax_list(m, &ax, 0x80000000, UINT_MAX));
    CHECK(!rl_wii_ax_list(m, &ax, 0x80000000, 0));
    CHECK(!rl_wii_ax_list(m, &ax, 0x80000001, 1));
    CHECK(!rl_wii_ax_list(m, &ax, 0x40000000, 1));
    CHECK(rl_wii_ax_list(m, &ax, 0x817ffffe, 1));
    CHECK(!rl_wii_ax_list(m, &ax, 0x817ffffe, 2));
    CHECK(rl_wii_ax_list(m, &ax, 0x93fffffe, 1));
    CHECK(rl_wii_ax_list(m, &ax, 0x13fffffe, 1));
    CHECK(rl_wii_ax_list(m, &ax, 0xd3fffffe, 1));
    CHECK(!rl_wii_ax_list(m, &ax, 0x93fffffe, 2));
    CHECK(!rl_wii_ax_list(m, &ax, 0x94000000, 1));
    CHECK(!rl_wii_ax_list(m, &ax, 0xfffffffe, 1));
    free(m->mem2);
    m->mem2 = NULL;
    CHECK(!rl_wii_ax_list(m, &ax, 0x93fffffe, 1));
    free(m->mem1);
    free(m);
}

TEST(wii_ax_protocol_rejects_unknown_opcode)
{
    uint8_t cmd[] = {0, 0x10, 0, 0x0e, 0, 0x0f};
    rl_gc *m = calloc(1, sizeof *m);
    CHECK(m != NULL);
    m->model = RL_GC_WII;
    m->mem1 = cmd;
    rl_wii_ax ax = {0};
    for (unsigned i = 0; i < COUNT(known); i++) {
        m->dsp_hash = known[i];
        CHECK(!rl_wii_ax_list(m, &ax, 0, COUNT(cmd) / 2));
        wire_word(cmd, 0, 0xffff);
        CHECK(!rl_wii_ax_list(m, &ax, 0, COUNT(cmd) / 2));
        wire_word(cmd, 0, 0x10);
    }
    free(m);
}

#ifndef RELIFT_WII_AX_PROTOCOL_ISOLATED
TEST(wii_ax_protocol_real_output_can_overlap_the_list)
{
    uint8_t ram[2048];
    rl_gc *m = calloc(1, sizeof *m);
    CHECK(m != NULL);
    m->model = RL_GC_WII;
    m->mem1 = ram;
    for (unsigned i = 0; i < COUNT(known); i++) {
        m->dsp_hash = known[i];
        memset(ram, 0, sizeof ram);
        uint8_t *cmd = ram + 0x100;
        wire_word(cmd, 0, 1);
        wire_word(cmd, 1, 0x8000);
        wire_word(cmd, 2, 0x0300);
        wire_word(cmd, 3, i < 2 ? 0x0c : 0x0b);
        unsigned end = 4;
        if (i > 2)
            wire_word(cmd, end++, 0x8000);
        wire_word(cmd, end++, 0x8000);
        wire_word(cmd, end++, 0x0100); /* Surround output overwrites the command list. */
        wire_word(cmd, end++, 0x8000);
        wire_word(cmd, end++, 0x0600);
        wire_word(cmd, end++, i < 2 ? 0x0f : 0x0e);
        wire_word(ram + 0x300, 1, 0x1234);
        wire_word(ram + 0x300, 190, 0xffff);
        wire_word(ram + 0x300, 191, 0xfdde);

        rl_wii_ax ax = {0};
        CHECK(rl_wii_ax_list(m, &ax, 0x80000100, end));
        CHECK_EQ(ax.syncs, 1);
        static const uint8_t first[] = {0x12, 0x34, 0x12, 0x34};
        static const uint8_t last[] = {0xfd, 0xde, 0xfd, 0xde};
        CHECK_EQ(memcmp(ram + 0x600, first, sizeof first), 0);
        CHECK_EQ(memcmp(ram + 0x600 + 95 * 4, last, sizeof last), 0);
        for (unsigned j = 0; j < end * 2; j++)
            CHECK_EQ(cmd[j], 0);
    }
    free(m);
}
#else
/* Standalone link against the real parser and RAM resolver; record calls at
 * the voice/mixer boundary without depending on their DSP implementation. */
static unsigned calls, seen_op, seen_words, voice_calls;
static uint16_t seen_args[13];
static uint32_t seen_pb;
static bool dispatch_ok = true;

bool rl_wii_ax_command(rl_gc *m, rl_wii_ax *ax, unsigned op, const uint16_t *args, unsigned words)
{
    (void)m;
    (void)ax;
    calls++;
    seen_op = op;
    seen_words = words;
    if (words > COUNT(seen_args))
        abort();
    memcpy(seen_args, args, words * sizeof *args);
    return dispatch_ok;
}

bool rl_wii_ax_voices(rl_gc *m, rl_wii_ax *ax, uint32_t address)
{
    (void)m;
    (void)ax;
    voice_calls++;
    seen_pb = address;
    return dispatch_ok;
}

TEST(wii_ax_protocol_mixer_argument_widths_and_values)
{
    static const struct {
        uint8_t op, words;
    } commands[] = {
        {0, 2}, {1, 2}, {2, 2}, {3, 2},
        {5, 5}, {6, 5}, {7, 5}, {8, 13}, {9, 13}, {10, 4},
        {11, 5}, {12, 5}, {13, 8},
    };
    uint8_t cmd[30];
    rl_gc *m = calloc(1, sizeof *m);
    CHECK(m != NULL);
    m->model = RL_GC_WII;
    m->mem2 = cmd;
    rl_wii_ax ax = {0};
    for (unsigned i = 0; i < COUNT(known); i++) {
        bool old = i < 2;
        m->dsp_hash = known[i];
        for (unsigned j = 0; j < COUNT(commands); j++) {
            unsigned op = commands[j].op;
            bool implicit_volume = (old || i == 2) && (op == 11 || op == 12);
            unsigned width = commands[j].words - implicit_volume;
            wire_word(cmd, 0, (uint16_t)(op + (old && op >= 5)));
            for (unsigned k = 0; k < width; k++)
                wire_word(cmd, k + 1, (uint16_t)(0xa120 + k));
            wire_word(cmd, width + 1, old ? 0x0f : 0x0e);

            calls = 0;
            for (unsigned words = 1; words <= width; words++) {
                CHECK(!rl_wii_ax_list(m, &ax, 0x90000000, words));
                CHECK_EQ(calls, 0);
            }
            CHECK(!rl_wii_ax_list(m, &ax, 0x90000000, width + 1)); /* Missing END. */
            CHECK_EQ(calls, 0); /* Bad list syntax must not touch DSP state. */
            CHECK(rl_wii_ax_list(m, &ax, 0x90000000, width + 2));
            CHECK_EQ(calls, 1);
            CHECK_EQ(seen_op, op);
            CHECK_EQ(seen_words, commands[j].words);
            if (implicit_volume)
                CHECK_EQ(seen_args[0], 0x8000);
            for (unsigned k = 0; k < width; k++)
                CHECK_EQ(seen_args[k + implicit_volume], 0xa120 + k);
        }
    }
    free(m);
}

TEST(wii_ax_protocol_process_address_and_callee_failures)
{
    uint8_t cmd[] = {0, 4, 0x90, 0x12, 0x34, 0x56, 0, 5, 0, 0x0f};
    rl_gc *m = calloc(1, sizeof *m);
    CHECK(m != NULL);
    m->model = RL_GC_WII;
    m->mem1 = cmd;
    rl_wii_ax ax = {0};
    for (unsigned i = 0; i < COUNT(known); i++) {
        bool old = i < 2;
        m->dsp_hash = known[i];
        wire_word(cmd, 3, old ? 5 : 0x0e);
        voice_calls = calls = 0;
        CHECK(!rl_wii_ax_list(m, &ax, 0, 2));
        CHECK_EQ(voice_calls, 0);
        CHECK(rl_wii_ax_list(m, &ax, 0, old ? 5 : 4));
        CHECK_EQ(voice_calls, 1);
        CHECK_EQ(calls, 0);
        CHECK_EQ(seen_pb, 0x90123456);
        dispatch_ok = false;
        bool ok = rl_wii_ax_list(m, &ax, 0, old ? 5 : 4);
        dispatch_ok = true;
        CHECK(!ok);
    }
    wire_word(cmd, 0, 1);
    dispatch_ok = false;
    bool ok = rl_wii_ax_list(m, &ax, 0, 4);
    dispatch_ok = true;
    CHECK(!ok);
    CHECK_EQ(calls, 1);
    free(m);
}
static struct { const char *name; t_fn *fn; } tests[32];
static unsigned ntests;

void t_register(const char *name, t_fn *fn)
{
    if (ntests >= COUNT(tests))
        abort();
    tests[ntests].name = name;
    tests[ntests++].fn = fn;
}

void t_fail(const char *file, int line, const char *expr, unsigned long long a, unsigned long long b, int has_values)
{
    fprintf(stderr, "%s:%d: %s", file, line, expr);
    if (has_values)
        fprintf(stderr, " (%llx != %llx)", a, b);
    fputc('\n', stderr);
    exit(1);
}

int main(int argc, char **argv)
{
    unsigned ran = 0;
    for (unsigned i = 0; i < ntests; i++) {
        if (argc > 1 && !strstr(tests[i].name, argv[1]))
            continue;
        tests[i].fn();
        printf("PASS %s\n", tests[i].name);
        ran++;
    }
    printf("%u Wii AX protocol tests passed\n", ran);
    return ran ? 0 : 1;
}
#endif