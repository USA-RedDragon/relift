/**
 * @file test_progconst.c
 * @brief Program constant patches (relift/progconst.h): the stage hash, naming a program by its key prefix or its
 * stage hash (learned later), the bank and word, a mod that is off, and a value the function leaves alone.
 */
#include "runner.h"

#include <relift/progconst.h>

#include <string.h>

#define KEY_A "383a0591896100db64e441989d0b4dfa1d0dba2769a3afb8eb19911aec631509"
#define KEY_B "8a839d0845585daaa923b0e0a33cf472272de11714ff0e206a2edb590ca080f8"

static float doubled(float v) { return v > 0.0f ? v * 2.0f : v; }
static float halved(float v) { return v > 0.0f ? v / 2.0f : v; }

TEST(progconst_stage_hash_is_fnv1a_over_the_control_section_then_the_code)
{
    uint8_t control[0xd8], code[40];
    for (unsigned i = 0; i < sizeof control; i++)
        control[i] = (uint8_t)(i * 7 + 1);
    for (unsigned i = 0; i < sizeof code; i++)
        code[i] = (uint8_t)(i * 13 + 5);
    CHECK_EQ(rl_stage_hash(control, code, sizeof code), 0x2ca64b344d7bbebdull);
    CHECK_EQ(rl_stage_hash(control, code, 0), 0x1c1cd5599374e915ull);
}

TEST(progconst_patches_the_named_programs_bank_and_word_only)
{
    float bank[100];
    uint8_t *b = (uint8_t *)bank;
    rl_prog_consts_reset();
    CHECK_EQ(rl_prog_const_add("383a0591", 3, 75, doubled, -1), 0);
    CHECK_EQ(rl_prog_const_add("stage:43ec86f35fd937b9", 3, 46, halved, -1), 0);
    CHECK_EQ(rl_prog_const_add("stage:43ec86f35fd937b9", 3, 47, halved, -1), 0);
    CHECK_EQ(rl_prog_const_add("stage:43ec86f35fd937b9", 3, 90, doubled, 40), 0);
    CHECK_EQ(rl_prog_const_add("stage:zz", 3, 1, doubled, -1), -1);
    CHECK_EQ(rl_prog_const_add("abc", 3, 1, doubled, -1), -1);
    CHECK_EQ(rl_prog_const_count(), 4);
    for (int i = 0; i < 100; i++)
        bank[i] = 22.0f;
    bank[47] = -1.0f;
    CHECK(rl_prog_const_wants(KEY_A, 3));
    CHECK(!rl_prog_const_wants(KEY_A, 4));
    CHECK(!rl_prog_const_wants(KEY_B, 3));
    CHECK_EQ(rl_prog_const_apply(KEY_A, 3, b, sizeof bank), 1);
    CHECK(bank[75] == 44.0f);
    CHECK(bank[46] == 22.0f);
    CHECK_EQ(rl_prog_const_apply(KEY_B, 3, b, sizeof bank), 0);
    rl_prog_const_learn(KEY_B, 0x43ec86f35fd937b9ull);
    CHECK(rl_prog_const_wants(KEY_B, 3));
    CHECK_EQ(rl_prog_const_apply(KEY_B, 3, b, sizeof bank), 1);
    CHECK(bank[46] == 11.0f);
    CHECK(bank[47] == -1.0f);
    CHECK(bank[90] == 22.0f);
    CHECK_EQ(rl_prog_const_apply(KEY_A, 3, b, 75 * 4), 0);
    rl_prog_consts_reset();
    CHECK(!rl_prog_const_wants(KEY_A, 3));
}
