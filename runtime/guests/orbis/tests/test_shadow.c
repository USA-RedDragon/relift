#include "orbis_int.h"
#include "runner.h"
#include "pm4_shadow.h"
#include "surface_gfx10.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

static const uint64_t base = UINT64_C(0x200010000), page = RL_ORBIS_PAGE;

static int attach(uint64_t out, unsigned va, unsigned pages, unsigned offset, uint32_t prot)
{
    uint64_t addr = base + va * page;
    if (!rl_orbis_write(out, &addr, sizeof addr))
        return -1;
    return rl_orbis_direct_map2_inferred(out, pages * page, prot, RL_ORBIS_MAP_FIXED, (1 + offset) * page, page);
}

static uint64_t setup_span(void)
{
    rl_orbis_set_bits(34);
    if (rl_orbis_init_ps5_space(NULL, false, 0))
        return 0;
    uint64_t out = rl_orbis_kernel_alloc(page);
    if (!out || rl_orbis_direct_allocate(page, 9 * page, 8 * page, page, 12, out) || attach(out, 0, 4, 0, 0x30))
        return 0;
    return out;
}

static rl_orbis_pm4_draw target(void)
{
    rl_orbis_pm4_draw d = { 0 };
    d.color[0].image = (rl_orbis_attachment){ base, 128, 128, 512, 4, RL_ORBIS_64KB_R_X, 0, 128 };
    d.color[0].write_mask = 15;
    return d;
}

static rl_orbis_pm4 *processor(void)
{
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    if (p) {
        p->read = rl_orbis_agc_read;
        p->write = rl_orbis_agc_write;
        p->publish = rl_orbis_compute_publish;
        p->ordered_memory = true;
        rl_shadow_enable(false);
    }
    return p;
}

TEST(orbis_shadow_redirect)
{
    uint64_t out = setup_span();
    CHECK(out);
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    rl_orbis_pm4_draw d = target();
    uint32_t ib[] = { 0xc0023f00, (uint32_t)base, base >> 32, 2 };
    uint32_t event[] = { 0xc0004600, 0x407 };
    CHECK(rl_orbis_write(out, ib, sizeof ib));
    CHECK(rl_orbis_agc_write(base, event, sizeof event));
    for (unsigned chain = 0; chain < 2; ++chain) {
        ib[3] = 2 | chain << 20;
        CHECK(rl_orbis_write(out, ib, sizeof ib));
        rl_shadow_produce(p, &d, 1);
        CHECK(rl_orbis_pm4_run(p, out, 4));
        CHECK_EQ(rl_shadow_get().last, SH_COMMAND);
    }
    uint32_t table[] = { 1, 0xabc };
    uint32_t load[] = { 0xc0036300, (uint32_t)base, base >> 32, 0x80000000, 1 };
    const uint32_t headers[] = { 0xc0036300, 0xc0036400, 0xc0039f00 };
    const uint32_t regs[] = { 0x2c01, 0xc001, 0xa001 };
    CHECK(rl_orbis_agc_write(base, table, sizeof table));
    for (unsigned i = 0; i < 3; ++i) {
        load[0] = headers[i];
        CHECK(rl_orbis_write(out, load, sizeof load));
        rl_shadow_produce(p, &d, 1);
        CHECK(rl_orbis_pm4_run(p, out, 5));
        CHECK_EQ(rl_orbis_pm4_reg(p, regs[i]), 0xabc);
        CHECK_EQ(rl_shadow_get().last, SH_REGISTER);
    }
    CHECK_EQ(rl_shadow_get().singles, 5);
    rl_orbis_pm4_free(p);
}

static void observe(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    (void)p;
    (void)k;
}

TEST(orbis_shadow_boundaries)
{
    uint64_t out = setup_span();
    CHECK(out);
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    rl_orbis_pm4_draw d = target();
    const uint32_t cmds[][8] = {
        { 0xc0004600, 0x407 }, { 0xc0064900, 0x500 }, { 0xc0065800 }, { 0xc0004200 },
        { 0xc0033700, 0x00100200, (uint32_t)out + 256, out >> 32, 37 }, { 0x80000000 }, { 0xc0004600, 0x407 }
    };
    const unsigned sizes[] = { 2, 8, 8, 2, 5, 1, 2 };
    const rl_shadow_kind reasons[] = { SH_EVENT, SH_RELEASE, SH_ACQUIRE, SH_SYNC, SH_ACB, SH_END, SH_HOOK };
    for (unsigned i = 0; i < sizeof sizes / sizeof *sizes; i++) {
        CHECK(rl_orbis_write(out, cmds[i], sizeof cmds[i]));
        rl_shadow_produce(p, &d, 1);
        p->worker = p->acb = i == 4;
        p->observe = i == 6 ? observe : NULL;
        CHECK(rl_orbis_pm4_run(p, out, sizes[i]));
        CHECK_EQ(rl_shadow_get().last, reasons[i]);
        p->worker = p->acb = false;
    }
    uint32_t word;
    CHECK(rl_orbis_read(out + 256, &word, sizeof word));
    CHECK_EQ(word, 37);
    CHECK(rl_shadow_get().writes[SH_LABEL]);
    p->observe = NULL;
    uint32_t bad = 0;
    CHECK(rl_orbis_write(out, &bad, 4));
    rl_shadow_produce(p, &d, 1);
    CHECK(!rl_orbis_pm4_run(p, out, 1));
    CHECK_EQ(rl_shadow_get().last, SH_FAILURE);
    rl_orbis_pm4_free(p);
}

TEST(orbis_shadow_chain)
{
    uint64_t out = setup_span();
    CHECK(out);
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    rl_orbis_pm4_draw d = target();
    rl_shadow_produce(p, &d, 1);
    rl_shadow_access(SH_SHADER, base - 1, 1, false);
    rl_shadow_access(SH_INDEX, base + 65536, 4, false);
    rl_shadow_load(p, &d, 1);
    CHECK_EQ(rl_shadow_get().chains, 1);
    rl_shadow_produce(p, &d, 1);
    d.color[0].srgb = true;
    rl_shadow_load(p, &d, 1);
    CHECK_EQ(rl_shadow_get().last, SH_VIEW);
    rl_shadow_produce(p, &d, 1);
    CHECK_EQ(attach(out, 8, 1, 3, 3), 0);
    CHECK_EQ(rl_shadow_get().last, SH_ATTACH);
    rl_shadow_produce(p, &d, 1);
    CHECK_EQ(rl_shadow_get().last, SH_CPU);
    CHECK_EQ(rl_orbis_munmap(base + 8 * page, page), 0);
    rl_shadow_produce(p, &d, 1);
    CHECK_EQ(rl_orbis_munmap(base, 4 * page), 0);
    CHECK_EQ(rl_shadow_get().last, SH_MAP);
    CHECK_EQ(rl_shadow_get().singles, 4);
    CHECK_EQ(rl_shadow_get().producers, 5);
    rl_orbis_pm4_free(p);
}

#ifndef _WIN32
TEST(orbis_shadow_wait_dma)
{
    uint64_t out = setup_span();
    CHECK(out);
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    rl_orbis_pm4_draw d = target();
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAgcDcbWaitRegMem,sceAgcDcbDmaData", 1), 0);
    const uint32_t label = (uint32_t)out + 128;
    uint32_t wait[] = { 0xc0027904, 0x342, 0xc8010000, label, 0xc0053c00, 0x13, label, 0, 7, UINT32_MAX,
                        16, 0xc0017904, 0x342, 0xc8000000 };
    uint32_t source[17] = { 7, 11, 13, 17 }, result[17];
    CHECK(out + 256 <= UINT32_MAX);
    CHECK(rl_orbis_write(out, wait, sizeof wait));
    CHECK(rl_orbis_write(label, source, sizeof source));
    rl_shadow_produce(p, &d, 1);
    CHECK(rl_orbis_pm4_run(p, out, sizeof wait / 4));
    CHECK_EQ(rl_shadow_get().last, SH_WAIT);
    CHECK_EQ(rl_shadow_get().reads[SH_LABEL], 1);
    uint32_t dma[] = { 0xc0055000, 0xe0302000, label, 0, label + 128, 0, 0x40000044 };
    CHECK(rl_orbis_write(out, dma, sizeof dma));
    rl_shadow_produce(p, &d, 1);
    CHECK(rl_orbis_pm4_run(p, out, sizeof dma / 4));
    CHECK_EQ(rl_shadow_get().last, SH_DMA);
    CHECK_EQ(rl_shadow_get().reads[SH_DMA], 1);
    CHECK_EQ(rl_shadow_get().writes[SH_DMA], 1);
    CHECK(rl_orbis_read(label + 128, result, sizeof result));
    CHECK(!memcmp(result, source, sizeof result));
    rl_orbis_pm4_free(p);
}
#endif

static bool dispatch(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_dispatch *d)
{
    (void)user;
    (void)p;
    (void)k;
    return d->x == 3 && d->y == 5 && d->z == 7;
}

TEST(orbis_shadow_indirect)
{
    uint64_t out = setup_span();
    CHECK(out);
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    p->cb.dispatch = dispatch;
    rl_orbis_pm4_draw d = target();
    uint32_t cmd[] = { 0xc0021600, (uint32_t)base, base >> 32, 0x41 };
    uint32_t groups[] = { 3, 5, 7 };
    CHECK(rl_orbis_agc_write(base, groups, sizeof groups));
    CHECK(rl_orbis_write(out, cmd, sizeof cmd));
    rl_shadow_produce(p, &d, 1);
    CHECK(rl_orbis_pm4_run(p, out, 4));
    CHECK_EQ(rl_shadow_get().last, SH_INDIRECT);
    CHECK_EQ(rl_shadow_get().events[SH_COMPUTE], 1);
    cmd[1] = (uint32_t)out + 128;
    cmd[2] = out >> 32;
    CHECK(rl_orbis_write(out, cmd, sizeof cmd));
    CHECK(rl_orbis_write(out + 128, groups, sizeof groups));
    rl_shadow_produce(p, &d, 1);
    CHECK(rl_orbis_pm4_run(p, out, 4));
    CHECK_EQ(rl_shadow_get().last, SH_COMPUTE);
    rl_orbis_pm4_free(p);
}

static void *compete(void *arg)
{
    uint64_t out = *(uint64_t *)arg;
    return attach(out, 8, 1, 3, 3) ? arg : NULL;
}

TEST(orbis_shadow_competing_map)
{
    uint64_t out = setup_span();
    CHECK(out);
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    rl_orbis_pm4_draw d = target();
    rl_shadow_produce(p, &d, 1);
    pthread_t other;
    CHECK_EQ(pthread_create(&other, NULL, compete, &out), 0);
    for (unsigned i = 0; i < 100; ++i)
        rl_shadow_access(SH_VERTEX, base - 128, 128, false);
    void *result;
    CHECK_EQ(pthread_join(other, &result), 0);
    CHECK(!result);
    CHECK_EQ(rl_shadow_get().last, SH_ATTACH);
    CHECK_EQ(rl_shadow_get().reads[SH_VERTEX], 100);
    rl_orbis_pm4_free(p);
}

TEST(orbis_shadow_lease_refusals)
{
    CHECK(setup_span());
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    rl_orbis_pm4_draw d = target();
    uint64_t token;
    rl_orbis_direct_run run;
    size_t n;
    CHECK_EQ(rl_orbis_direct_pin(base, 65536, &run, 1, &n, &token), RL_DIRECT_OK);
    rl_shadow_produce(p, &d, 1);
    CHECK_EQ(rl_shadow_get().last, SH_BUSY);
    CHECK(rl_orbis_direct_unpin(token));
    d.color[0].dcc_bytes = 4096;
    rl_shadow_produce(p, &d, 1);
    CHECK_EQ(rl_shadow_get().last, SH_METADATA);
    d.color[0].dcc_bytes = 0;
    rl_shadow_produce(p, &d, 1);
    CHECK_EQ(rl_orbis_direct_release(page, 8 * page), RL_ORBIS_EBUSY);
    CHECK_EQ(rl_shadow_get().last, SH_FREE);
    rl_shadow_produce(p, &d, 1);
    rl_orbis_direct_reset();
    CHECK_EQ(rl_shadow_get().last, SH_RESET);
    rl_shadow_produce(p, &d, 1);
    CHECK_EQ(rl_shadow_get().last, SH_NOT_DIRECT);
    rl_orbis_pm4_free(p);
}

TEST(orbis_shadow_classes)
{
    CHECK(setup_span());
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    rl_orbis_pm4_draw d = target();
    const rl_shadow_kind classes[] = { SH_SHADER, SH_DESCRIPTOR, SH_CONSTANT, SH_VERTEX, SH_INDEX, SH_TEXTURE,
        SH_TARGET, SH_DEPTH, SH_STENCIL, SH_METADATA, SH_STORE, SH_VIDEO, SH_COMPUTE };
    for (unsigned i = 0; i < sizeof classes / sizeof *classes; ++i) {
        rl_shadow_kind kind = classes[i];
        uint8_t bytes[2] = { 0x7e, 0x4a };
        rl_shadow_produce(p, &d, 1);
        CHECK(rl_shadow_write(p, kind, base + 65534, bytes, 2));
        CHECK_EQ(rl_shadow_get().last, kind);
        rl_shadow_produce(p, &d, 1);
        CHECK(rl_shadow_read(p, kind, base + 65535, bytes, 1));
        CHECK_EQ(bytes[0], 0x4a);
        rl_shadow_stop(SH_END);
        CHECK_EQ(rl_shadow_get().first[kind], 2);
    }
    uint32_t word;
    rl_shadow_produce(p, &d, 1);
    CHECK(rl_orbis_agc_read(base, &word, sizeof word));
    CHECK_EQ(rl_shadow_get().last, SH_UNKNOWN);
    rl_shadow_produce(p, &d, 1);
    rl_shadow_access(SH_TEXTURE, UINT64_MAX, 2, false);
    CHECK_EQ(rl_shadow_get().first[SH_UNKNOWN], 2);
    rl_orbis_pm4_free(p);
}
