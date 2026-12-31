#include "ps_bufhost.h"
#include "ps_desc_record.h"
#include "runner.h"

#include <string.h>

typedef struct fixture {
    uint32_t view[33 + 14 * 16], memory[80], launch[8];
    rl_ps_buf_recipe recipe[16];
    rl_ps_buf_copy copy[16];
    rl_ps_buf_view v;
} fixture;

static void setup(fixture *f)
{
    *f = (fixture){
        .launch = { 0x2000, 1, 5, 0x31014fac },
        .view = { 7, 3, 0, 9, 64 },
        .recipe = { { .site = 41 }, { .site = 52 } }
    };
    f->v = (rl_ps_buf_view){
        .launch = f->launch, .user_words = 8, .sites = 1, .uses = 1,
        .recipe = f->recipe, .copies = f->copy, .data = f->view, .data_words = 47,
        .memory = f->memory, .capacity = 80
    };
}

static rl_ps_request claim(uint32_t attempt, uint32_t site)
{
    return (rl_ps_request){ 1, 2, 7, 3, attempt, site, 0, 0, 0, 0, 0, 0 };
}

static const uint8_t bytes[5] = { 10, 20, 30, 40, 50 };

static rl_ps_buf_error answer(fixture *f, unsigned index)
{
    rl_ps_request q = claim(f->view[2], f->recipe[index].site);
    rl_ps_buf_copy *copy = &f->copy[index];
    rl_ps_buf_error err = rl_ps_buf_request(&f->v, &q, &copy->need);
    if (err)
        return err;
    copy->data = bytes;
    copy->length = sizeof bytes;
    ++f->view[2];
    ++f->v.repeats;
    for (size_t i = 0; i < f->v.uses; ++i)
        if (f->copy[i].data)
            f->copy[i].validated_attempt = f->view[2];
    return RL_PS_BUF_OK;
}

TEST(ps_bufhost_cold)
{
    fixture f;
    setup(&f);
    memset(f.memory, 0xaa, sizeof f.memory);
    memset(f.view + 33, 0xaa, 14 * sizeof(uint32_t));
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_OK);
    CHECK_EQ(f.v.used, 64);
    for (unsigned i = 0; i < 64; ++i)
        CHECK_EQ(f.memory[i], 0);
    for (unsigned i = 33; i < 47; ++i)
        CHECK_EQ(f.view[i], 0);
    CHECK_EQ(answer(&f, 0), RL_PS_BUF_OK);
    CHECK_EQ(f.copy[0].need.va, UINT64_C(0x100002000));
    CHECK_EQ(f.copy[0].need.bytes, 5);
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_OK);
    const uint32_t record[] = { 1, 7, 3, 1, 41, 9, 0x2000, 1, 5, 0x31014fac, 64, 5, 0, 5 };
    CHECK(!memcmp(f.view + 33, record, sizeof record));
    CHECK(!memcmp(f.memory, record + 10, 16));
    CHECK_EQ(f.v.used, 66);
    const uint8_t expected[] = { 10, 20, 30, 40, 50, 0, 0, 0 };
    CHECK(!memcmp(f.memory + 64, expected, sizeof expected));
    CHECK_EQ(f.memory[66], 0xaaaaaaaa);
}

TEST(ps_bufhost_replace)
{
    fixture f;
    setup(&f);
    CHECK_EQ(answer(&f, 0), RL_PS_BUF_OK);
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_OK);
    CHECK_EQ(f.memory[0], 64);
    ++f.view[2];
    ++f.v.repeats;
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_STALE);
    f.copy[0].validated_attempt = 2;
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_OK);
    f.launch[0] += 4;
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_STALE);
    CHECK_EQ(f.v.used, 0);
    f.copy[0] = (rl_ps_buf_copy){ 0 };
    ++f.view[0];
    f.view[2] = 0;
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_OK);
    CHECK_EQ(f.memory[0], 0);
    CHECK_EQ(f.view[33], 0);
    CHECK_EQ(f.v.used, 64);
}

TEST(ps_bufhost_shared)
{
    fixture f;
    setup(&f);
    f.v.uses = 2;
    f.v.data_words += 14;
    CHECK_EQ(answer(&f, 0), RL_PS_BUF_OK);
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_OK);
    CHECK_EQ(f.memory[4], 0);
    CHECK_EQ(f.view[47], 0);
    CHECK_EQ(answer(&f, 1), RL_PS_BUF_OK);
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_OK);
    CHECK_EQ(f.memory[0], 64);
    CHECK_EQ(f.memory[4], 66);
    CHECK_EQ(f.view[36], 2);
    CHECK_EQ(f.view[50], 2);
    CHECK_EQ(f.view[51], 52);
    CHECK(!memcmp(f.memory + 64, f.memory + 66, 8));
    f.copy[1].need.attempt = 0;
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_DUPLICATE);
    CHECK_EQ(f.v.used, 0);
}

TEST(ps_bufhost_extent)
{
    fixture f;
    setup(&f);
    CHECK_EQ(answer(&f, 0), RL_PS_BUF_OK);
    f.copy[0].data = NULL;
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_UNMAPPED);
    f.copy[0].data = bytes;
    f.copy[0].length = 4;
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_LENGTH);
    f.copy[0].length = 6;
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_LENGTH);
    f.copy[0].length = 5;
    f.v.capacity = 65;
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_LIMIT);
    f.v.capacity = 66;
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_OK);
    f.v.uses = 16;
    f.v.data_words = 33 + 14 * 16;
    for (unsigned i = 1; i < 16; ++i)
        f.recipe[i].site = 41 + i;
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_OK);
    CHECK_EQ(f.memory[63], 0);
    CHECK_EQ(f.view[33 + 14 * 16 - 1], 0);
    f.v.uses = 17;
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_LIMIT);
    f.v.uses = 1;
    f.v.data_words = 46;
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_LENGTH);
}

TEST(ps_bufhost_invalid)
{
    fixture f;
    setup(&f);
    rl_ps_buf_need need;
    rl_ps_request q = claim(0, 41);
    f.launch[2] = 0;
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_OK);
    CHECK_EQ(f.view[33], 2);
    CHECK_EQ(f.memory[0], 0);
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_EMPTY);
    f.launch[2] = 5;
    f.launch[1] |= 1u << 31;
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_SWIZZLE);
    f.launch[1] = 1;
    f.launch[3] |= 1u << 23;
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_CONTROL);
    f.launch[3] = 0x21014fac;
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_LAYOUT);
    f.launch[3] = 0x31014fac;
    f.launch[0] = 0xfffffffc;
    f.launch[1] = 65535;
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_ADDRESS);
    f.launch[2] = 4;
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_OK);
    f.launch[0] = 0;
    f.launch[2] = 65;
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_LIMIT);
}

TEST(ps_bufhost_mtbuf)
{
    fixture f;
    setup(&f);
    f.launch[1] = 16 << 16;
    f.launch[2] = 2;
    f.launch[3] = 0x11000fac;
    f.recipe[0].kind = 3;
    f.recipe[0].end = 12;
    rl_ps_request q = claim(0, 41);
    rl_ps_buf_need need;
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_CONTROL);
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_OK);
    CHECK_EQ(f.view[33], RL_PS_DESC_INVALID);
    CHECK_EQ(f.v.used, RL_PS_BUF_DIRECTORY);
    f.launch[3] = 0x110146da;
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_OK);
    CHECK_EQ(need.bytes, 28);
    CHECK_EQ(need.descriptor[3], f.launch[3]);
    f.recipe[0].kind = 2;
    f.recipe[0].end = 0;
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_CONTROL);
}

TEST(ps_bufhost_payload)
{
    fixture f;
    setup(&f);
    f.recipe[0].source = (rl_ps_source){ 1, 4 };
    f.recipe[0].descriptor = 12;
    f.launch[2] = 0x4000;
    f.launch[3] = 0;
    f.view[2] = f.v.repeats = 1;
    rl_ps_request q = claim(1, 41);
    rl_ps_buf_need need;
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_OK);
    CHECK_EQ(f.view[33], 0);
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_MISSING);
    uint32_t slot[] = { 1, 1, 7, 3, 1, 0, 2, 9, 0, 0x4000, 0, 8,
                        0, 0, 0, 0, 0x3000, 0x00100000, 2, 0x1103efac };
    memcpy(f.view + 5, slot, sizeof slot);
    f.recipe[0].kind = 2;
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_OK);
    CHECK_EQ(need.va, 0x3000);
    CHECK_EQ(need.bytes, 24);
    f.recipe[0].kind = 3;
    f.recipe[0].end = 12;
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_OK);
    CHECK_EQ(need.bytes, 28);
    f.recipe[0].kind = 0;
    f.recipe[0].end = 20;
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_LAYOUT);
    f.recipe[0].end = 4;
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_OK);
    CHECK_EQ(need.bytes, 20);
    uint8_t data[20] = { [19] = 17 };
    f.copy[0] = (rl_ps_buf_copy){ need, data, sizeof data, 2 };
    f.view[2] = f.view[9] = f.v.repeats = 2;
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_OK);
    const uint32_t dir[] = { 64, 20, 16, 2 };
    CHECK(!memcmp(f.memory, dir, sizeof dir));
    CHECK(!memcmp(f.memory + 64, data, sizeof data));
    f.view[24] ^= 1;
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_STALE);
    f.view[16] = 4;
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_SOURCE);
    f.view[16] = 8;
    ++f.view[12];
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_SOURCE);
}

TEST(ps_bufhost_request)
{
    fixture f;
    setup(&f);
    rl_ps_buf_need need;
    rl_ps_request q = claim(0, 41);
    q.lo = f.launch[0];
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_CLAIM);
    q.lo = 0;
    ++q.epoch_hi;
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_CLAIM);
    q = claim(0, 42);
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_CLAIM);
    CHECK_EQ(answer(&f, 0), RL_PS_BUF_OK);
    q = claim(1, 41);
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_DUPLICATE);
    ++f.view[3];
    CHECK_EQ(rl_ps_buf_pack(&f.v), RL_PS_BUF_STALE);
    setup(&f);
    f.v.repeats = 32;
    q = claim(0, 41);
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_LIMIT);
    f.view[2] = 32;
    q = claim(32, 41);
    CHECK_EQ(rl_ps_buf_request(&f.v, &q, &need), RL_PS_BUF_LIMIT);
}
