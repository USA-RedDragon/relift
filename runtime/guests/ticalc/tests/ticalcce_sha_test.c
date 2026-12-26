/**
 * @file ticalcce_sha_test.c
 * @brief The CE SHA-256 unit. Expected values: FIPS PUB 180-2 appendices B.1 and B.2 test vectors;
 * register layout from WikiTI 84PCE:Ports:2000.
 */
#include "runner.h"
#include "ticalcce_sha.h"

static ticalcce_sha s;

static void put_word(unsigned i, uint32_t v)
{
    for (unsigned b = 0; b < 4; b++)
        ticalcce_sha_write(&s, 0x10 + 4 * i + b, (uint8_t)(v >> (8 * b)), true);
}

static uint32_t state_word(unsigned i)
{
    uint32_t v = 0;
    for (unsigned b = 0; b < 4; b++)
        v |= (uint32_t)ticalcce_sha_read(&s, 0x60 + 4 * i + b) << (8 * b);
    return v;
}

static void load_block(const uint8_t *m)
{
    for (unsigned i = 0; i < 16; i++)
        put_word(i, (uint32_t)m[4 * i] << 24 | (uint32_t)m[4 * i + 1] << 16 | (uint32_t)m[4 * i + 2] << 8 | m[4 * i + 3]);
}

TEST(ce_sha_abc_vector)
{
    uint8_t m[64] = {'a', 'b', 'c', 0x80};
    m[63] = 24;
    ticalcce_sha_init(&s);
    load_block(m);
    ticalcce_sha_write(&s, 0, TICALCCE_SHA_HASH, true);
    static const uint32_t want[8] = {0xba7816bf, 0x8f01cfea, 0x414140de, 0x5dae2223, 0xb00361a3, 0x96177a9c, 0xb410ff61, 0xf20015ad};
    for (unsigned i = 0; i < 8; i++)
        CHECK_EQ(state_word(i), want[i]);
}

TEST(ce_sha_two_block_vector)
{
    static const char msg[] = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    uint8_t b1[64], b2[64] = {0};
    memcpy(b1, msg, 56);
    b1[56] = 0x80;
    memset(b1 + 57, 0, 7);
    memset(b2, 0, 64);
    b2[62] = 0x01;
    b2[63] = 0xC0;
    ticalcce_sha_init(&s);
    load_block(b1);
    ticalcce_sha_write(&s, 0, TICALCCE_SHA_HASH, true);
    load_block(b2);
    ticalcce_sha_write(&s, 0, TICALCCE_SHA_HASH | TICALCCE_SHA_CONTINUE, true);
    static const uint32_t want[8] = {0x248d6a61, 0xd20638b8, 0xe5c02693, 0x0c3e6039, 0xa33ce459, 0x64ff2167, 0xf6ecedd4, 0x19db06c1};
    for (unsigned i = 0; i < 8; i++)
        CHECK_EQ(state_word(i), want[i]);
}

TEST(ce_sha_compress_function_matches_the_abc_vector)
{
    uint32_t st[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint32_t blk[16] = {0x61626380, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x18};
    ticalcce_sha_compress(st, blk);
    CHECK_EQ(st[0], 0xba7816bf);
    CHECK_EQ(st[7], 0xf20015ad);
}

TEST(ce_sha_state_mirror_and_block_readback)
{
    uint8_t m[64] = {'a', 'b', 'c', 0x80};
    m[63] = 24;
    ticalcce_sha_init(&s);
    load_block(m);
    CHECK_EQ(ticalcce_sha_read(&s, 0x10), 0x80);
    CHECK_EQ(ticalcce_sha_read(&s, 0x13), 'a');
    ticalcce_sha_write(&s, 0, TICALCCE_SHA_HASH, true);
    uint32_t mirror = 0;
    for (unsigned b = 0; b < 4; b++)
        mirror |= (uint32_t)ticalcce_sha_read(&s, 0x0C + b) << (8 * b);
    CHECK_EQ(mirror, 0xf20015ad);
}

TEST(ce_sha_init_bit_loads_the_initial_value)
{
    ticalcce_sha_init(&s);
    ticalcce_sha_write(&s, 0, TICALCCE_SHA_INIT, true);
    CHECK_EQ(state_word(0), 0x6a09e667);
    CHECK_EQ(state_word(7), 0x5be0cd19);
    CHECK_EQ(ticalcce_sha_read(&s, 0), TICALCCE_SHA_INIT);
}

TEST(ce_sha_does_nothing_while_the_flash_is_locked)
{
    ticalcce_sha_init(&s);
    ticalcce_sha_write(&s, 0, TICALCCE_SHA_INIT | TICALCCE_SHA_HASH, false);
    CHECK_EQ(state_word(0), 0);
}
