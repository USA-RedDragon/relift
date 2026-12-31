/** @file test_fast_unit_reads.c
 * @brief Authored fixed issues, independent grants and counted payloads. */
#include "fast_unit_reads.h"
#include "runner.h"

static rl_ps_draw_witness span(uint64_t addr, size_t bytes, uint64_t offset)
{
    return (rl_ps_draw_witness){ .range = { addr, bytes, false }, .lifetime = 8, .view = 9,
                                 .offset = offset, .token = offset + 1 };
}

static rl_unit_read_plan plan(void)
{
    return (rl_unit_read_plan){
        .program = 1, .event = 2, .complete = true, .capacity = 4096, .users = 6, .written = 63,
        .user = { 0x2000, 1, 0x1000, 1, 16, 0x30001000 }, .count = 2,
        .site = { { .id = 1, .kind = RL_UNIT_PAIR, .fixed = true, .bytes = 8, .offset = 4, .view = 9 },
                  { .id = 2, .kind = RL_UNIT_BUFFER, .fixed = true, .word = 2, .bytes = 4, .view = 9 } }
    };
}

static rl_unit_read_proof proof(void)
{
    rl_unit_read_proof p = {
        .program = 1, .event = 2, .count = 2,
        .grant = { { .id = 1, .root = { 0x2000, 1 }, .fetch = true, .allowed = true },
                   { .id = 2, .root = { 0x1000, 1, 16, 0x30001000 }, .fetch = true, .allowed = true } }
    };
    p.target = span(0x100003000ULL, 16, 64);
    p.target.range.target = true;
    p.grant[0].span = span(0x100002004ULL, 8, 32);
    p.grant[1].span = span(0x100001000ULL, 4, 0);
    return p;
}

static void payload(void *ctx, const rl_ps_draw_witness *w, void *dst)
{
    unsigned *reads = ctx;
    ++*reads;
    uint32_t data[16] = { (uint32_t)w->range.addr, (uint32_t)w->token };
    memcpy(dst, data, w->range.bytes);
}

TEST(fast_unit_reads_snapshot)
{
    rl_unit_read_plan p = plan();
    rl_unit_read_proof w = proof();
    rl_unit_read_set out;
    unsigned reads = 0;
    p.count = w.count = 0;
    CHECK(!rl_fast_unit_reads(p, w, NULL, NULL, &out));
    CHECK(!out.count && !out.bytes && !reads);
    p.count = w.count = 1;
    CHECK(!p.site[0].exec);
    CHECK(!rl_fast_unit_reads(p, w, payload, &reads, &out));
    bool empty_exec_scalar = reads == 1 && out.count == 1 && out.bytes == 8 && out.data[1] == 33;
    CHECK(empty_exec_scalar);
    p.count = w.count = 2;
    CHECK(!rl_fast_unit_reads(p, w, payload, &reads, &out));
    CHECK(reads == 3 && out.count == 2 && out.bytes == 12);
    uint32_t rows[] = { 0x1000, 1, 4, 7, 0, 0x2004, 1, 8, 7, 4 };
    uint32_t data[] = { 0x1000, 0x2004, 33 };
    CHECK(!memcmp(out.rows, rows, sizeof rows) && !memcmp(out.data, data, sizeof data));
    CHECK(out.version[0] == 1 && out.version[1] == 33);
    CHECK(out.site[0] == 2 && out.site[1] == 1);
    w.grant[0].span.token = 0;
    CHECK(!memcmp(out.data, data, sizeof data) && out.version[1] == 33);
}

static bool refused(rl_unit_read_plan p, rl_unit_read_proof w, const char *expected)
{
    rl_unit_read_set out;
    memset(&out, 0x55, sizeof out);
    unsigned reads = 0;
    const char *why = rl_fast_unit_reads(p, w, payload, &reads, &out);
    static const unsigned char clear[sizeof out] = { 0 };
    if (!why || strcmp(why, expected) || reads || memcmp(&out, clear, sizeof out)) {
        fprintf(stderr, "unit reads: expected=%s actual=%s reads=%u\n", expected, why ? why : "accepted", reads);
        return false;
    }
    return true;
}

TEST(fast_unit_reads_authority)
{
    rl_unit_read_plan p = plan();
    rl_unit_read_proof w = proof();
    w.grant[1].allowed = false;
    bool denied_before_payload = refused(p, w, "unit read denied");
    CHECK(denied_before_payload);
    w = proof();
    w.grant[1].span.view++;
    bool exact_view = refused(p, w, "unit read view");
    CHECK(exact_view);
    w = proof();
    w.grant[1].root[3]++;
    CHECK(refused(p, w, "unit read root"));
    w = proof();
    w.grant[1].span.token = 0;
    CHECK(refused(p, w, "unit read version"));
    w = proof();
    w.grant[1].span.range.bytes = 8;
    CHECK(refused(p, w, "unit read extent"));
    w = proof();
    w.grant[1].id = 1;
    CHECK(refused(p, w, "unit read site"));
    w = proof();
    w.count--;
    CHECK(refused(p, w, "unit read witness"));
    w = proof();
    w.event++;
    CHECK(refused(p, w, "unit read scope"));
    w = proof();
    p.user[0] = p.user[2];
    CHECK(refused(p, w, "unit read root"));
    p = plan();
    p.written &= ~2u;
    CHECK(refused(p, w, "unit read unwritten"));
    p = plan();
    p.complete = false;
    CHECK(refused(p, w, "unit read incomplete"));
    p = plan();
    p.count = w.count = RL_PIX1_ROWS + 1;
    CHECK(refused(p, w, "unit read count"));
}

TEST(fast_unit_reads_bounds)
{
    rl_unit_read_plan p = plan();
    rl_unit_read_proof w = proof();
    p.site[1] = p.site[0];
    w.grant[1] = w.grant[0];
    p.site[1].id = w.grant[1].id = 2;
    CHECK(refused(p, w, "unit read overlap"));
    p = plan();
    w = proof();
    w.grant[1].span.offset = 36;
    CHECK(refused(p, w, "unit read overlap"));
    w = proof();
    w.grant[1].span.offset = 64;
    CHECK(refused(p, w, "unit read target"));
    w = proof();
    p.user[2] = w.grant[1].root[0] = 0x2008;
    w.grant[1].span.range.addr = 0x100002008ULL;
    CHECK(refused(p, w, "unit read overlap"));
    p = plan();
    w = proof();
    p.user[0] = w.grant[0].root[0] = 0xfffffff8;
    p.user[1] = w.grant[0].root[1] = 0xffff;
    CHECK(refused(p, w, "unit read wrap"));
    p = plan();
    w = proof();
    p.site[1].offset = 16;
    CHECK(refused(p, w, "unit read bounds"));
    p = plan();
    p.site[1].offset = 2;
    CHECK(refused(p, w, "unit read alignment"));
    p = plan();
    p.user[5] = w.grant[1].root[3] = 0;
    CHECK(refused(p, w, "unit read descriptor"));
}

TEST(fast_unit_reads_packer)
{
    rl_unit_read_plan p = plan();
    rl_unit_read_proof w = proof();
    rl_unit_read_set out;
    unsigned reads = 0;
    p.capacity = 12;
    CHECK(!rl_fast_unit_reads(p, w, payload, &reads, &out));
    CHECK(reads == 2 && out.bytes == p.capacity);
    p.capacity--;
    bool packer_before_payload = refused(p, w, "PIX1 short buffer");
    CHECK(packer_before_payload);
}

TEST(fast_unit_reads_user_end)
{
    rl_unit_read_plan p = plan();
    rl_unit_read_proof w = proof();
    p.users = 32;
    p.written = UINT32_C(0xf0000000);
    p.count = w.count = 1;
    p.site[0].word = 30;
    memcpy(p.user + 30, w.grant[0].root, 8);
    rl_unit_read_set out;
    unsigned reads = 0;
    CHECK(!rl_fast_unit_reads(p, w, payload, &reads, &out));
    CHECK(reads == 1 && out.bytes == 8 && out.data[0] == 0x2004);
    p.site[0].word++;
    CHECK(refused(p, w, "unit read word"));
    p.site[0] = p.site[1];
    w.grant[0] = w.grant[1];
    p.site[0].id = w.grant[0].id = 1;
    p.site[0].word = 28;
    memcpy(p.user + 28, w.grant[0].root, 16);
    CHECK(!rl_fast_unit_reads(p, w, payload, &reads, &out));
    CHECK(reads == 2 && out.bytes == 4 && out.data[0] == 0x1000);
    p.site[0].word++;
    CHECK(refused(p, w, "unit read word"));
    p.site[0].word = 28;
    p.written &= ~(UINT32_C(1) << 31);
    CHECK(refused(p, w, "unit read unwritten"));
}

TEST(fast_unit_reads_capacity)
{
    rl_unit_read_plan p = plan();
    rl_unit_read_proof w = proof();
    p.count = w.count = RL_PIX1_ROWS;
    p.user[0] = 0xfffff000;
    p.user[1] = 0xffff;
    for (unsigned i = 0; i < p.count; ++i) {
        uint32_t offset = 64 * i;
        p.site[i] = (rl_unit_read_site){ .id = i + 1, .kind = RL_UNIT_PAIR, .fixed = true,
                                         .bytes = 64, .offset = offset, .view = 9 };
        w.grant[i] = (rl_unit_read_grant){ .id = i + 1, .root = { p.user[0], p.user[1] },
                                           .fetch = true, .allowed = true,
                                           .span = span(0xfffffffff000ULL + offset, 64, 128 + offset) };
    }
    rl_unit_read_set out;
    unsigned reads = 0;
    CHECK(!rl_fast_unit_reads(p, w, payload, &reads, &out));
    CHECK(reads == 64 && out.count == 64 && out.bytes == sizeof out.data);
    CHECK(out.rows[63][4] == 4032 && out.data[1008] == 0xffffffc0);
    w.grant[63].allowed = false;
    CHECK(refused(p, w, "unit read denied"));
}

TEST(fast_unit_reads_nonfetch)
{
    rl_unit_read_plan p = plan();
    rl_unit_read_proof w = proof();
    p.site[1].kind = RL_UNIT_DWORD;
    p.site[1].exec = 1;
    p.site[1].fixed = false;
    CHECK(refused(p, w, "unit read dependency"));
    p.site[1].fixed = true;
    rl_unit_read_set out;
    unsigned reads = 0;
    CHECK(!rl_fast_unit_reads(p, w, payload, &reads, &out));
    CHECK(reads == 2 && out.count == 2);
    p.site[1].offset = 16;
    CHECK(refused(p, w, "unit read fetch"));
    w.grant[1].fetch = false;
    CHECK(refused(p, w, "unit read nonfetch span"));
    w.grant[1].span = (rl_ps_draw_witness){ .view = 9 };
    CHECK(!rl_fast_unit_reads(p, w, payload, &reads, &out));
    CHECK(reads == 3 && out.count == 1 && out.site[0] == 1);
    p.site[1].offset = 0;
    CHECK(refused(p, w, "unit read fetch"));
}
