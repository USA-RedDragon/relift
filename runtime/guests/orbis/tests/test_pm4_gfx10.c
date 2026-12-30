/**
 * @file test_pm4_gfx10.c
 * @brief The PS5 (gfx10.3) profile's synchronisation packets on synthetic
 * streams: RELEASE_MEM writing a 32-bit value, a 64-bit value and the
 * clock, with and without an interrupt, the failures for a misaligned or
 * unmapped address, an unknown data select and a missing clock or
 * interrupt callback; ACQUIRE_MEM of the gfx10 length; and the gfx7 profile
 * refusing both, so the PS4 never takes the gfx9 forms. Guest memory is a
 * host buffer behind the front end's read and write hooks.
 */
#include "pm4.h"
#include "runner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { BASE = 0x20000, WORDS = 0x400, FENCE = BASE + 0x800 };

static uint32_t g_mem[WORDS];

static bool in_mem(uint64_t addr, size_t n)
{
    return addr >= BASE && addr - BASE <= sizeof g_mem && n <= sizeof g_mem - (addr - BASE);
}

static bool read_mem(uint64_t addr, void *dst, size_t n)
{
    if (!in_mem(addr, n))
        return false;
    memcpy(dst, (const uint8_t *)g_mem + (addr - BASE), n);
    return true;
}

static bool write_mem(uint64_t addr, const void *src, size_t n)
{
    if (!in_mem(addr, n))
        return false;
    memcpy((uint8_t *)g_mem + (addr - BASE), src, n);
    return true;
}

static uint32_t hdr(uint32_t opcode, uint32_t body)
{
    return (3u << 30) | ((body - 1) << 16) | (opcode << 8);
}

typedef struct sink {
    unsigned interrupts;
    uint64_t addr, value;
} sink;

static uint64_t clock_of(void *user)
{
    (void)user;
    return 0x0123456789ABCDEFull;
}

static bool on_interrupt(void *user, const rl_orbis_pm4 *p, uint64_t addr, uint64_t value)
{
    (void)p;
    sink *s = user;
    s->interrupts++;
    s->addr = addr;
    s->value = value;
    return true;
}

static rl_orbis_pm4 *make(const rl_orbis_pm4_profile *prof, sink *s, bool with_clock, bool with_interrupt)
{
    rl_orbis_pm4_callbacks cb = { .user = s };
    if (with_clock)
        cb.timestamp = clock_of;
    if (with_interrupt)
        cb.interrupt = on_interrupt;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(prof, cb);
    if (p) {
        p->read = read_mem;
        p->write = write_mem;
    }
    return p;
}

static void release(uint32_t *w, unsigned data_sel, unsigned int_sel, uint64_t addr, uint64_t value)
{
    w[0] = hdr(0x49, 7);
    w[1] = 0x14 | (5u << 8);
    w[2] = (data_sel << 29) | (int_sel << 24);
    w[3] = (uint32_t)addr;
    w[4] = (uint32_t)(addr >> 32);
    w[5] = (uint32_t)value;
    w[6] = (uint32_t)(value >> 32);
    w[7] = 0;
}

static bool fence64(uint64_t *out) { return read_mem(FENCE, out, 8); }

#ifndef _WIN32
TEST(pm4_gfx10_conditional_span_and_predicate)
{
    sink s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s, false, false);
    CHECK(p);
    p->ordered_memory = true;
    enum { AT = (FENCE - BASE) / 4 };
    const uint32_t conditional[] = {
        0xc0032200, FENCE, 0, 0, 5,
        0xc0033700, 0x100200, FENCE + 8, 0, 0xabc,
        0xc0064900, 0x514, 0x20000000, FENCE + 16, 0, 0xdef, 0, 0,
    };
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAgcAcbCondExec,sceAgcDcbCondExec,sceAgcDriverSubmitAcb,sceAgcDcbSetPredication", 1), 0);
    for (unsigned queue = 0; queue < 2; ++queue) {
        p->acb = queue != 0;
        memcpy(g_mem, conditional, sizeof conditional);
        for (unsigned pass = 0; pass < 2; ++pass) {
            g_mem[AT] = pass << 31;
            g_mem[AT + 1] = UINT32_MAX;
            g_mem[AT + 2] = g_mem[AT + 4] = 0x777;
            CHECK(rl_orbis_pm4_run(p, BASE, 18));
            CHECK_EQ(g_mem[AT + 2], pass ? 0xabc : 0x777);
            CHECK_EQ(g_mem[AT + 4], 0xdef);
        }
        const struct { unsigned index, value; } bad[] = {
            { 0, 0xc0032201 }, { 1, FENCE + 1 }, { 2, 65536 }, { 3, 1 }, { 4, 14 }, { 4, 0x4000 },
        };
        for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
            memcpy(g_mem, conditional, sizeof conditional);
            g_mem[bad[i].index] = bad[i].value;
            g_mem[AT + 2] = g_mem[AT + 4] = 0x777;
            CHECK(!rl_orbis_pm4_run(p, BASE, 18));
            CHECK_EQ(g_mem[AT + 2], 0x777);
            CHECK_EQ(g_mem[AT + 4], 0x777);
        }
    }
    p->acb = false;
    const uint32_t predicated[] = {
        0xc0022000, 0, FENCE, 0,
        0xc0033701, 0x100200, FENCE + 8, 0, 0xabc,
        0xc0022000, 0, 0, 0,
        0xc0033700, 0x100200, FENCE + 16, 0, 0xdef,
    };
    for (unsigned wide = 0; wide < 2; ++wide) {
        for (unsigned positive = 0; positive < 2; ++positive) {
            memcpy(g_mem, predicated, sizeof predicated);
            g_mem[1] = ((wide ? 3 : 4) << 16) | (positive << 8);
            g_mem[AT] = 0;
            g_mem[AT + 1] = 0x80;
            g_mem[AT + 2] = g_mem[AT + 4] = 0x777;
            CHECK(rl_orbis_pm4_run(p, BASE, 18));
            CHECK_EQ(g_mem[AT + 2], wide == positive ? 0xabc : 0x777);
            CHECK_EQ(g_mem[AT + 4], 0xdef);
        }
    }
    g_mem[1] = 1u << 16;
    g_mem[AT + 4] = 0;
    CHECK(!rl_orbis_pm4_run(p, BASE, 18));
    CHECK_EQ(g_mem[AT + 4], 0);
    g_mem[1] = 3u << 16;
    g_mem[2] += 4;
    CHECK(!rl_orbis_pm4_run(p, BASE, 18));
    CHECK_EQ(g_mem[AT + 4], 0);
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
    rl_orbis_pm4_free(p);
}

static unsigned wait_samples;
static uint64_t wait_before, wait_after;

static bool sample_pending(uint64_t addr, void *dst, size_t n)
{
    if (addr != FENCE)
        return read_mem(addr, dst, n);
    if (g_mem[(FENCE + 16 - BASE) / 4] != 0xabad1dea)
        return false;
    uint64_t sample = ++wait_samples < 3 ? wait_before : wait_after;
    memcpy(dst, &sample, n);
    return true;
}

TEST(pm4_gfx10_pending_wait_orders_completion)
{
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAgcDcbWaitRegMem,sceAgcAcbWaitRegMem,sceAgcDriverSubmitAcb", 1), 0);
    sink s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s, false, false);
    CHECK(p);
    p->ordered_memory = true;
    p->read = sample_pending;
    const unsigned before[] = { 2, 2, 3, 1, 2, 1, 2 };
    const unsigned after[] = { 2, 1, 2, 2, 1, 2, 3 };
    for (unsigned queue = 0; queue < 3; ++queue) {
        p->acb = queue == 1;
        p->mec_begin = queue == 2 ? BASE : 0;
        p->mec_end = queue == 2 ? BASE + sizeof g_mem : 0;
        unsigned tag = queue ? 0 : 4;
        for (unsigned wide = 0; wide <= 1; ++wide) {
            for (unsigned cmp = 0; cmp <= 6; ++cmp) {
                uint32_t packet[] = {
                    0xc0027900 | tag, 0x342, wide ? 0xc8020000 : 0xc8010000, FENCE,
                    wide ? 0xc0079300 : 0xc0053c00, 0x10 | cmp, FENCE, 0,
                    wide ? 0 : 2, wide ? 2 : 3, wide ? 0 : 16, 3, 16,
                };
                unsigned n = wide ? 13 : 11;
                memcpy(g_mem, packet, n * 4);
                g_mem[n++] = 0xc0017900 | tag;
                g_mem[n++] = 0x342;
                g_mem[n++] = 0xc8000000;
                release(g_mem + n, 1, 0, FENCE + 16, 0xface);
                wait_samples = 0;
                wait_before = ((uint64_t)before[cmp] << (wide ? 32 : 0)) | 0x80;
                wait_after = ((uint64_t)after[cmp] << (wide ? 32 : 0)) | 0x80;
                g_mem[(FENCE + 16 - BASE) / 4] = 0xabad1dea;
                CHECK(rl_orbis_pm4_run(p, BASE, n + 8));
                CHECK_EQ(wait_samples, cmp ? 3 : 1);
                CHECK_EQ(g_mem[(FENCE + 16 - BASE) / 4], 0xface);
            }
        }
    }
    rl_orbis_pm4_free(p);
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

TEST(pm4_gfx10_tagged_wait_needs_exact_control_and_an_ordered_satisfied_label)
{
    enum { MARKER = FENCE + 16 };
    const uint32_t stream[] = {
        0xc0043700, 0x00100200, FENCE, 0, 0x88880037, 0xbaadc0df,
        0xc0027904, 0x342, 0xc8020000, FENCE,
        0xc0079300, 0x02000013, FENCE, 0, 0x37, 0xbaadc0d0, 0xffff, 0xfffffff0, 16,
        0xc0017904, 0x342, 0xc8000000,
        0xc0033700, 0x00100200, MARKER, 0, 0x42,
    };
    const unsigned total = sizeof stream / sizeof *stream;
    memcpy(g_mem, stream, sizeof stream);
    sink s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s, false, false);
    CHECK(p);
    p->ordered_memory = true;
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAgcDcbWaitRegMemExtra", 1), 0);
    CHECK(!rl_orbis_pm4_run(p, BASE, total));
    CHECK(strstr(p->error, "WAIT_REG_MEM tagged wait requires"));
    CHECK_EQ(g_mem[(MARKER - BASE) / 4], 0);
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAgcDcbWaitRegMem", 1), 0);
    p->ordered_memory = false;
    CHECK(!rl_orbis_pm4_run(p, BASE, total));
    CHECK(strstr(p->error, "ordered memory"));
    p->ordered_memory = true;
    CHECK(rl_orbis_pm4_run(p, BASE, total));
    CHECK_EQ(g_mem[(MARKER - BASE) / 4], 0x42);
    g_mem[(MARKER - BASE) / 4] = 0;
    g_mem[5] ^= 0x10;
    CHECK(!rl_orbis_pm4_run(p, BASE, total));
    CHECK(strstr(p->error, "WAIT_REG_MEM unsatisfied tagged comparison: timeout"));
    CHECK_EQ(g_mem[(MARKER - BASE) / 4], 0);
    g_mem[5] = stream[5];
    g_mem[21] ^= 1;
    CHECK(!rl_orbis_pm4_run(p, BASE, total));
    CHECK(strstr(p->error, "WAIT_REG_MEM invalid"));
    g_mem[21] = stream[21];
    CHECK(!rl_orbis_pm4_run(p, BASE, 21));
    CHECK(strstr(p->error, "WAIT_REG_MEM invalid"));
    CHECK_EQ(g_mem[(MARKER - BASE) / 4], 0);
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_live_indirect_buffer_rejects_malformed_targets)
{
    const uint32_t good[] = { 0xc0023f00, FENCE, 0, 1, 0x80000000 };
    memcpy(g_mem, good, sizeof good);
    g_mem[(FENCE - BASE) / 4] = 0x80000000;
    sink s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s, false, false);
    CHECK(p);
    CHECK(rl_orbis_pm4_run(p, BASE, 4));
    const struct { unsigned word; uint32_t value; } bad[] = {
        { 0, 0xc0033f00 }, { 1, FENCE | 1 }, { 2, 0x10000 }, { 1, 0 }, { 3, 0 },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        memcpy(g_mem, good, sizeof good);
        g_mem[bad[i].word] = bad[i].value;
        CHECK(!rl_orbis_pm4_run(p, BASE, 5));
        CHECK(strstr(p->error, "INDIRECT_BUFFER"));
    }
    rl_orbis_pm4_free(p);
}
#endif

TEST(pm4_gfx10_event_write_synchronous_flushes)
{
    memset(g_mem, 0, sizeof g_mem);
    sink s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s, true, true);
    CHECK(p != NULL);
    const uint32_t flushes[] = { 0x407, 0x40F, 0x410, 0x24 };
    for (unsigned i = 0; i < 4; i++) {
        g_mem[2 * i] = hdr(0x46, 1);
        g_mem[2 * i + 1] = flushes[i];
    }
    release(g_mem + 8, 2, 0, FENCE, 0x5566778899AABBCCull);
    CHECK(rl_orbis_pm4_run(p, BASE, 16));
    uint64_t v = 0;
    CHECK(fence64(&v));
    CHECK_EQ(v, 0x5566778899AABBCCull);
    CHECK_EQ(s.interrupts, 0);
    const uint32_t stops[] = { 0, 0x3D, 0x3E, 7, 15, 16, 0x424, 0x80000407, 0x407 | 64, 0x42E, 0x138 };
    for (unsigned i = 0; i < sizeof stops / sizeof stops[0]; i++) {
        g_mem[1] = stops[i];
        CHECK(!rl_orbis_pm4_run(p, BASE, 2));
        char why[64];
        snprintf(why, sizeof why, "EVENT_WRITE type=%u index=%u", stops[i] & 63, (stops[i] >> 8) & 15);
        CHECK(strstr(p->error, why) != NULL);
    }
    g_mem[1] = flushes[0];
    for (unsigned bit = 0; bit < 8; bit++) {
        g_mem[0] = hdr(0x46, 1) | (1u << bit);
        CHECK(!rl_orbis_pm4_run(p, BASE, 2));
        CHECK(strstr(p->error, "EVENT_WRITE") != NULL);
    }
    g_mem[0] = hdr(0x46, 3);
    CHECK(!rl_orbis_pm4_run(p, BASE, 4));
    CHECK(strstr(p->error, "EVENT_WRITE") != NULL);
    rl_orbis_pm4_free(p);
    p = make(&rl_orbis_pm4_gfx7, &s, true, true);
    CHECK(p != NULL);
    g_mem[0] = hdr(0x46, 1);
    CHECK(!rl_orbis_pm4_run(p, BASE, 2));
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_event_write_metadata_flushes)
{
    sink s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s, true, true);
    CHECK(p != NULL);
    const uint32_t events[] = { 0x2C, 0x2E };
    for (unsigned i = 0; i < sizeof events / sizeof events[0]; i++) {
        memset(g_mem, 0, sizeof g_mem);
        g_mem[0] = hdr(0x46, 1);
        g_mem[1] = events[i] | 0x100;
        release(g_mem + 2, 2, 0, FENCE, 0x123456789ABCDEF0ull);
        CHECK(!rl_orbis_pm4_run(p, BASE, 10));
        CHECK(strstr(p->error, "EVENT_WRITE") != NULL);
        uint64_t v = 0;
        CHECK(fence64(&v));
        CHECK_EQ(v, 0);
        g_mem[1] = events[i];
        CHECK(rl_orbis_pm4_run(p, BASE, 10));
        CHECK(fence64(&v));
        CHECK_EQ(v, 0x123456789ABCDEF0ull);
        CHECK_EQ(s.interrupts, 0);
    }
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_event_write_break_batch)
{
    memset(g_mem, 0, sizeof g_mem);
    sink s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s, true, true);
    CHECK(p != NULL);
    g_mem[0] = hdr(RL_PM4_SET_CONTEXT_REG, 3);
    g_mem[1] = 0x8E;
    g_mem[2] = 15;
    g_mem[3] = 7;
    g_mem[4] = hdr(0x46, 1);
    g_mem[5] = 0x10E;
    g_mem[6] = hdr(RL_PM4_SET_CONTEXT_REG, 2);
    g_mem[7] = 0x8E;
    g_mem[8] = 3;
    CHECK(!rl_orbis_pm4_run(p, BASE, 9));
    CHECK(strstr(p->error, "EVENT_WRITE type=14 index=1") != NULL);
    CHECK_EQ(rl_orbis_pm4_reg(p, 0xA08E), 15);
    CHECK_EQ(rl_orbis_pm4_reg(p, 0xA08F), 7);
    g_mem[5] = 0xE;
    CHECK(rl_orbis_pm4_run(p, BASE, 9));
    CHECK_EQ(rl_orbis_pm4_reg(p, 0xA08E), 3);
    CHECK_EQ(rl_orbis_pm4_reg(p, 0xA08F), 7);
    CHECK_EQ(s.interrupts, 0);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_release_mem_writes_values_and_the_clock)
{
    memset(g_mem, 0, sizeof g_mem);
    uint32_t w[16];
    release(w, 1, 0, FENCE, 0xAABBCCDD11223344ull);
    release(w + 8, 2, 0, FENCE + 8, 0x5566778899AABBCCull);
    memcpy(g_mem, w, sizeof w);
    sink s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s, true, true);
    CHECK(p != NULL);
    CHECK(rl_orbis_pm4_run(p, BASE, 16));
    uint64_t v = 0;
    CHECK(fence64(&v));
    CHECK_EQ(v, 0x11223344ull);
    CHECK(read_mem(FENCE + 8, &v, 8));
    CHECK_EQ(v, 0x5566778899AABBCCull);
    CHECK_EQ(s.interrupts, 0);
    release(w, 3, 2, FENCE, 0);
    memcpy(g_mem, w, 32);
    CHECK(rl_orbis_pm4_run(p, BASE, 8));
    CHECK(fence64(&v));
    CHECK_EQ(v, 0x0123456789ABCDEFull);
    CHECK_EQ(s.interrupts, 1);
    CHECK_EQ(s.addr, FENCE);
    CHECK_EQ(s.value, 0x0123456789ABCDEFull);
    release(w, 0, 1, FENCE, 7);
    memcpy(g_mem, w, 32);
    CHECK(rl_orbis_pm4_run(p, BASE, 8));
    CHECK_EQ(s.interrupts, 2);
    CHECK(fence64(&v));
    CHECK_EQ(v, 0x0123456789ABCDEFull);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_release_controls_before_publication)
{
    sink s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s, true, true);
    CHECK(p);
    memset(g_mem, 0, sizeof g_mem);
    const struct { unsigned word, value; const char *why; } bad[] = {
        { 1, 0x515, "event" }, { 1, 0x614, "index" }, { 0, 0xc0064901, "header" },
        { 1, 0xc00514, "GCR" }, { 1, 0x80514, "GCR" }, { 1, 0x1062f, "GCR" },
        { 1, 0x80000514, "event" }, { 2, 0x20000001, "control" }, { 2, 0x21000000, "interrupt" },
        { 2, 0x24000000, "interrupt" }, { 2, 0x02000000, "interrupt" }, { 7, 1, "context" },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        release(g_mem, 1, 2, FENCE, 42);
        g_mem[bad[i].word] = bad[i].value;
        CHECK(!rl_orbis_pm4_run(p, BASE, 8));
        CHECK(strstr(p->error, "RELEASE_MEM") && strstr(p->error, bad[i].why));
        CHECK_EQ(g_mem[(FENCE - BASE) / 4], 0);
        CHECK_EQ(s.interrupts, 0);
    }
    const unsigned events[] = { 0x06200504, 0x514, 0x528, 0x52b, 0x52d, 0x62f, 0x630 };
    for (unsigned i = 0; i < sizeof events / sizeof *events; i++) {
        release(g_mem, 1, 3, FENCE, i + 1);
        g_mem[1] = events[i];
        CHECK(rl_orbis_pm4_run(p, BASE, 8));
        CHECK_EQ(g_mem[(FENCE - BASE) / 4], i + 1);
        CHECK_EQ(s.interrupts, 0);
    }
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_release_mem_failures_name_the_packet)
{
    uint32_t w[8];
    sink s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s, false, false);
    CHECK(p != NULL);
    release(w, 2, 0, FENCE + 4, 1);
    memcpy(g_mem, w, sizeof w);
    CHECK(!rl_orbis_pm4_run(p, BASE, 8));
    CHECK(strstr(p->error, "not 8-byte aligned") != NULL);
    CHECK(strstr(p->error, "at 0x20000") != NULL);
    release(w, 1, 0, 0x90000, 1);
    memcpy(g_mem, w, sizeof w);
    CHECK(!rl_orbis_pm4_run(p, BASE, 8));
    CHECK(strstr(p->error, "not mapped") != NULL);
    release(w, 5, 0, FENCE, 1);
    memcpy(g_mem, w, sizeof w);
    CHECK(!rl_orbis_pm4_run(p, BASE, 8));
    CHECK(strstr(p->error, "data select 5") != NULL);
    release(w, 3, 0, FENCE, 0);
    memcpy(g_mem, w, sizeof w);
    CHECK(!rl_orbis_pm4_run(p, BASE, 8));
    CHECK(strstr(p->error, "no clock") != NULL);
    release(w, 1, 2, FENCE, 0);
    memcpy(g_mem, w, sizeof w);
    CHECK(!rl_orbis_pm4_run(p, BASE, 8));
    CHECK(strstr(p->error, "no interrupt callback") != NULL);
    w[0] = hdr(0x49, 6);
    memcpy(g_mem, w, sizeof w);
    CHECK(!rl_orbis_pm4_run(p, BASE, 7));
    CHECK(strstr(p->error, "RELEASE_MEM with 6 dwords, want 7") != NULL);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_acquire_controls)
{
    sink s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s, false, false);
    CHECK(p);
    const uint32_t good[][8] = {
        { 0xc0065800, 0, 0, 0, 0, 0, 0, 0x1000 },
        { 0xc0065800, 0x80000000, 0, 0, 0, 0, 25, 0x203a0 },
        { 0xc0065800, 0x84000000, 0xfffffffe, 255, 1, 0, 25, 0 },
        { 0xc0065800, 0x82000000, 1, 0, 0xffffffff, 255, 25, 0 },
        { 0xc0065800, 0, 2, 0, 8, 0, 25, 0x2d388 },
    };
    for (unsigned i = 0; i < sizeof good / sizeof *good; i++) {
        memcpy(g_mem, good[i], sizeof good[i]);
        CHECK(rl_orbis_pm4_run(p, BASE, 8));
    }
    const struct { unsigned word, value; const char *why; } bad[] = {
        { 1, 1, "COHER_CNTL" }, { 0, 0xc0065802, "header" }, { 2, 0, "range" }, { 3, 256, "range" },
        { 5, 256, "range" }, { 6, 65536, "poll" }, { 7, 0x30000, "GCR" }, { 7, 4, "GCR" },
        { 7, 0x2000, "GCR" }, { 7, 0x40000, "GCR" }, { 7, 0x80000, "GCR" },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        memcpy(g_mem, good[4], sizeof good[4]);
        g_mem[bad[i].word] = bad[i].value;
        CHECK(!rl_orbis_pm4_run(p, BASE, 8));
        CHECK(strstr(p->error, "ACQUIRE_MEM") && strstr(p->error, bad[i].why));
    }
    memcpy(g_mem, good[3], sizeof good[3]);
    g_mem[2]++;
    CHECK(!rl_orbis_pm4_run(p, BASE, 8));
    CHECK(strstr(p->error, "range"));
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_acquire_mem_takes_the_gfx10_length)
{
    uint32_t w[] = { hdr(0x58, 7), 0, 0xFFFFFFFFu, 0xFF, 0, 0, 10, 0x0001C000 };
    memcpy(g_mem, w, sizeof w);
    sink s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s, false, false);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof w / 4));
    g_mem[0] = hdr(0x58, 6);
    CHECK(!rl_orbis_pm4_run(p, BASE, 7));
    CHECK(strstr(p->error, "ACQUIRE_MEM with 6 dwords, want 7") != NULL);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx7_refuses_the_gfx9_synchronisation_packets)
{
    uint32_t w[8];
    release(w, 1, 0, FENCE, 1);
    memcpy(g_mem, w, sizeof w);
    sink s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx7, &s, true, true);
    CHECK(!rl_orbis_pm4_run(p, BASE, 8));
    CHECK(strstr(p->error, "opcode 0x49 in profile gfx7") != NULL);
    uint32_t a[] = { hdr(0x58, 7), 0, 0, 0, 0, 0, 0, 0 };
    memcpy(g_mem, a, sizeof a);
    CHECK(!rl_orbis_pm4_run(p, BASE, 8));
    CHECK(strstr(p->error, "opcode 0x58 in profile gfx7") != NULL);
    rl_orbis_pm4_free(p);
}
