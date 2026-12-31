/** @file test_pix1_pack.c
 * @brief Authored PIX1 wire records and refusal boundaries. */
#include "pix1_pack.h"
#include "runner.h"

static const uint32_t payload[] = { 101, 102, 201, 202 };
static const rl_pix1_range grants[] = {
    { 0x100001000ULL, 8, 33, payload }, { 0x100008000ULL, 8, 34, payload + 2 }
};
static const rl_pix1_pair views[] = {
    { 2, { 1, 2, 3, 4, 5, 6, 7, 8 }, { 9, 10, 11, 12 }, 101, 57 },
    { 1, { 1, 2, 3, 4, 5, 6, 7, 8 }, { 9, 10, 11, 13 }, 102, 58 }
};
static const rl_pix1_source draw = {
    .users = { [4] = 0x1000, 1, 8, 0x30000000, 0x8000, 1, 8, 0x30000000, [31] = 99 },
    .written = 0x80000ff0, .range_capacity = 4, .slot_capacity = 3, .use_count = 2,
    .range_count = 2, .pair_count = 2, .max_storage_bytes = 272, .ranges = grants, .pairs = views
};

TEST(orbis_pix1_wire)
{
    const uint32_t header[68] = {
        [4] = 0x1000, 1, 8, 0x30000000, 0x8000, 1, 8, 0x30000000, [31] = 99,
        [34] = 2, 4, 48, [42] = 2, 68, 1, 3,
        [48] = 0x1000, 1, 8, 7, 0, 0x8000, 1, 8, 7, 8
    };
    const uint32_t directory[42] = {
        2, 1, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12,
        1, 1, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 13
    };
    rl_pix1_packed out;
    memset(&out, 0xff, sizeof out);
    uint32_t memory[5] = { [4] = 404 };
    CHECK(!rl_pix1_pack(&draw, memory, sizeof memory, &out));
    CHECK(out.header_words == 68 && out.directory_words == 42 && out.memory_bytes == 16);
    CHECK(!memcmp(header, out.header, sizeof header));
    CHECK(!memcmp(directory, out.directory, sizeof directory));
    CHECK(!memcmp(memory, payload, sizeof payload) && memory[4] == 404);
    CHECK(!out.fault && out.slot_count == 2 && !out.slots[2].view);
    CHECK(out.slots[0].view == 101 && out.slots[1].view == 102 && out.slots[1].version == 58);
    CHECK(out.versions[0] == 33 && out.versions[1] == 34);
    rl_pix1_source s = { .max_storage_bytes = 192 };
    const uint32_t inert[48] = { [42] = 2, 48, 1 };
    CHECK(!rl_pix1_pack(&s, memory, 4, &out));
    CHECK(!memcmp(out.header, inert, sizeof inert) && out.header_words == 48);
    CHECK(!out.directory_words && !out.slot_count && out.memory_bytes == 4 && !memory[0]);
}

#define REFUSE(change, why) do {                                                \
    s = draw;                                                                   \
    memcpy(r, grants, sizeof r);                                                \
    memcpy(p, views, sizeof p);                                                 \
    s.ranges = r;                                                               \
    s.pairs = p;                                                                \
    change;                                                                     \
    const char *reason = rl_pix1_pack(&s, memory, sizeof memory, &out);           \
    CHECK(reason && !strcmp(reason, "PIX1 " why));                              \
    CHECK(!memcmp(&out, &before, sizeof out) && !memcmp(memory, zeros, sizeof zeros)); \
} while (0)

TEST(orbis_pix1_refuse)
{
    rl_pix1_source s;
    rl_pix1_range r[2];
    rl_pix1_pair p[2];
    rl_pix1_packed out, before;
    memset(&out, 0xaa, sizeof out);
    memcpy(&before, &out, sizeof out);
    uint32_t memory[4] = { 0 }, zeros[4] = { 0 };
    REFUSE(r[1].addr = r[0].addr - 4, "unsorted");
    REFUSE(r[1].addr = r[0].addr + 4, "overlap");
    REFUSE(s.range_count = 0, "empty");
    REFUSE(r[0].bytes = 0, "empty");
    REFUSE(r[0].addr++, "misaligned");
    REFUSE(r[0].bytes--, "misaligned");
    REFUSE(r[1].addr = (1ULL << 48) - 4, "past 48 bits");
    REFUSE(r[1].addr = UINT64_MAX - 3, "past 48 bits");
    REFUSE(s.range_capacity = 1, "row limit");
    REFUSE(s.range_capacity = 65, "row limit");
    REFUSE(s.slot_capacity = 1, "slot limit");
    REFUSE(s.slot_capacity = 17, "slot limit");
    REFUSE(s.max_storage_bytes--, "device limit");
    REFUSE(s.slot_capacity = 5, "device limit");
    REFUSE(r[1].bytes = 268, "device limit");
    REFUSE(r[1].bytes = 0xfffffff8, "packed overflow");
    REFUSE(r[1].bytes = 12, "short buffer");
    REFUSE(r[0].copy = NULL, "missing copy");
    REFUSE(s.ranges = NULL, "missing input");
    REFUSE(s.pairs = NULL, "missing input");
    REFUSE(s.users[30] = 1, "nonzero padding");
    REFUSE(p[1].use_id = 0, "use ID");
    REFUSE(p[1].use_id = 3, "use ID");
    REFUSE(s.use_count = 0, "use ID");
    REFUSE(p[1].view = 0, "missing view");
    REFUSE(p[1] = p[0]; p[1].sampler[3]++, "duplicate use");
    REFUSE(p[1] = p[0]; p[1].image[7]++, "duplicate use");
    REFUSE(p[1] = p[0]; p[1].view++, "duplicate use");
    REFUSE(p[1] = p[0]; p[1].version++, "duplicate use");
    p[1] = p[0];
    s.slot_capacity = 1;
    r[1].addr = (1ULL << 48) - 8;
    CHECK(!rl_pix1_pack(&s, memory, sizeof memory, &out));
    CHECK(out.slot_count == 1 && out.directory_words == 14 && out.header[54] == 0xffff);
    r[1].addr = r[0].addr + 8;
    CHECK(!rl_pix1_pack(&s, memory, sizeof memory, &out));
}
