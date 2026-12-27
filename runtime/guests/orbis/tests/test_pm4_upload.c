/**
 * @file test_pm4_upload.c
 * @brief Command processor writes followed by an indirect dispatch and a
 * generation-specific completion fence in the same synthetic guest buffer.
 */
#include "pm4.h"
#include "runner.h"

#include <string.h>

enum { WORDS = 256, GROUPS = 128, FENCE = 160 };
static const uint64_t base = UINT64_C(0x123400010000);
static uint32_t mem[WORDS];

static bool mapped(uint64_t addr, size_t n)
{
    return addr >= base && addr - base <= sizeof mem && n <= sizeof mem - (addr - base);
}

static bool read_mem(uint64_t addr, void *dst, size_t n)
{
    if (!mapped(addr, n))
        return false;
    memcpy(dst, (const uint8_t *)mem + (addr - base), n);
    return true;
}

static bool write_mem(uint64_t addr, const void *src, size_t n)
{
    if (!mapped(addr, n))
        return false;
    memcpy((uint8_t *)mem + (addr - base), src, n);
    return true;
}

static uint32_t hdr(uint32_t opcode, uint32_t n) { return 0xC0000000u | ((n - 1) << 16) | (opcode << 8); }

static bool consume(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet, const rl_orbis_pm4_dispatch *d)
{
    (void)packet;
    (void)p;
    *(rl_orbis_pm4_dispatch *)user = *d;
    return mem[FENCE] == 0;
}

static rl_orbis_pm4 *make(const rl_orbis_pm4_profile *profile, rl_orbis_pm4_callbacks cb)
{
    rl_orbis_pm4 *p = rl_orbis_pm4_new(profile, cb);
    if (p) {
        p->read = read_mem;
        p->write = write_mem;
    }
    return p;
}

TEST(pm4_write_data_feeds_the_next_indirect_dispatch)
{
    const rl_orbis_pm4_profile *profiles[] = { &rl_orbis_pm4_gfx7, &rl_orbis_pm4_gfx10 };
    for (unsigned i = 0; i < 2; i++) {
        rl_orbis_pm4_dispatch d = { 0 };
        rl_orbis_pm4 *p = make(profiles[i], (rl_orbis_pm4_callbacks){ .user = &d, .dispatch = consume });
        CHECK(p != NULL);
        uint32_t w[] = {
            hdr(0x37, 6), (5u << 8) | (1u << 20), (uint32_t)base + GROUPS * 4, (uint32_t)(base >> 32), 7, 11, 13,
            hdr(RL_PM4_SET_BASE, 3) | 2, 1, (uint32_t)base, (uint32_t)(base >> 32),
            hdr(RL_PM4_DISPATCH_INDIRECT, 2) | 2, GROUPS * 4, 1,
        };
        memset(mem, 0, sizeof mem);
        memcpy(mem, w, sizeof w);
        uint32_t lo = (uint32_t)base + FENCE * 4, hi = (uint32_t)(base >> 32);
        uint32_t eop[] = { hdr(0x47, 5), 0x514, lo, hi | (2u << 29), 0x89abcdef, 0x12345678 };
        uint32_t release[] = { hdr(0x49, 7), 0x514, 2u << 29, lo, hi, 0x89abcdef, 0x12345678, 0 };
        size_t n = i ? sizeof release : sizeof eop;
        memcpy(mem + sizeof w / 4, i ? release : eop, n);
        CHECK(rl_orbis_pm4_run(p, base, (sizeof w + n) / 4));
        CHECK_EQ(mem[FENCE], 0x89abcdef);
        CHECK_EQ(mem[FENCE + 1], 0x12345678);
        CHECK_EQ(d.x, 7);
        CHECK_EQ(d.y, 11);
        CHECK_EQ(d.z, 13);
        CHECK_EQ(mem[GROUPS - 1], 0);
        CHECK_EQ(mem[GROUPS + 3], 0);
        rl_orbis_pm4_free(p);
    }
}

TEST(pm4_write_data_fixed_destination_and_profile_controls)
{
    const rl_orbis_pm4_profile *profiles[] = { &rl_orbis_pm4_gfx7, &rl_orbis_pm4_gfx10 };
    for (unsigned i = 0; i < 2; i++) {
        rl_orbis_pm4 *p = make(profiles[i], (rl_orbis_pm4_callbacks){ 0 });
        CHECK(p != NULL);
        uint32_t w[] = { hdr(0x37, 6), (2u << 8) | (1u << 16), (uint32_t)base + GROUPS * 4, (uint32_t)(base >> 32), 2, 3, 5 };
        memset(mem, 0, sizeof mem);
        memcpy(mem, w, sizeof w);
        CHECK(rl_orbis_pm4_run(p, base, 7));
        CHECK_EQ(mem[GROUPS], 5);
        CHECK_EQ(mem[GROUPS + 1], 0);
        mem[1] |= 3u << 25;
        CHECK_EQ(rl_orbis_pm4_run(p, base, 7), i == 1);
        mem[1] = 3u << 8;
        CHECK(!rl_orbis_pm4_run(p, base, 7));
        CHECK(strstr(p->error, "WRITE_DATA to destination 3") != NULL);
        mem[1] = 1u << 8;
        mem[2]++;
        CHECK(!rl_orbis_pm4_run(p, base, 7));
        CHECK(strstr(p->error, "unaligned") != NULL);
        mem[2] = (uint32_t)base + sizeof mem - 4;
        CHECK(!rl_orbis_pm4_run(p, base, 7));
        CHECK(strstr(p->error, "not mapped") != NULL);
        CHECK_EQ(mem[WORDS - 1], 0);
        mem[0] = hdr(0x37, 3);
        CHECK(!rl_orbis_pm4_run(p, base, 4));
        CHECK(strstr(p->error, "no payload") != NULL);
        rl_orbis_pm4_free(p);
    }
}

static uint64_t clock_value(void *user)
{
    (void)user;
    return UINT64_C(0xabcdef0123456789);
}

static bool confirmed(void *user, const rl_orbis_pm4 *p, uint64_t addr, uint64_t value)
{
    uint64_t word;
    *(bool *)user = addr == base + FENCE * 4 && value == clock_value(user) && p->read(addr, &word, sizeof word) && word == value;
    return *(bool *)user;
}

TEST(pm4_gfx7_event_write_eop_confirms_only_after_the_timestamp)
{
    bool received = false;
    rl_orbis_pm4_callbacks cb = { .user = &received, .timestamp = clock_value, .interrupt = confirmed };
    uint32_t w[] = { hdr(0x47, 5), 0x514, (uint32_t)base + FENCE * 4, (uint32_t)(base >> 32) | (2u << 24) | (3u << 29), 0, 0 };
    memset(mem, 0, sizeof mem);
    memcpy(mem, w, sizeof w);
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, cb);
    CHECK(p != NULL);
    CHECK(!rl_orbis_pm4_run(p, base, 6));
    CHECK(strstr(p->error, "opcode 0x47 in profile gfx10.3") != NULL);
    CHECK(!received);
    rl_orbis_pm4_free(p);
    p = make(&rl_orbis_pm4_gfx7, cb);
    CHECK(p != NULL);
    CHECK(rl_orbis_pm4_run(p, base, 6));
    CHECK(received);
    received = false;
    mem[2] += 4;
    CHECK(!rl_orbis_pm4_run(p, base, 6));
    CHECK(strstr(p->error, "aligned") != NULL);
    CHECK(!received);
    mem[3] = (uint32_t)(base >> 32) | (1u << 29);
    mem[4] = 42;
    CHECK(rl_orbis_pm4_run(p, base, 6));
    CHECK_EQ(mem[FENCE + 1], 42);
    CHECK_EQ(mem[FENCE + 2], 0);
    mem[3] |= 1u << 24;
    mem[4] = 99;
    CHECK(!rl_orbis_pm4_run(p, base, 6));
    CHECK_EQ(mem[FENCE + 1], 42);
    rl_orbis_pm4_free(p);
}
