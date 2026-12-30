#include "orbis_int.h"
#include "runner.h"
#include "pm4_shadow.h"
#include "pm4_pair.h"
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

static rl_orbis_pm4_draw pair_target(void)
{
    rl_orbis_pm4_draw d = target();
    d.color->dcc_base = base + 4 * page;
    d.color->dcc_bytes = 4096;
    d.raster.right = d.raster.bottom = 128;
    rl_pair_enable(false);
    return d;
}

static void pair_draw(rl_orbis_pm4 *p, rl_orbis_pm4_draw *d, const uint8_t *before, const uint8_t *after)
{
    rl_pair_job *job = rl_pair_load(p, d, 1, before);
    CHECK(job);
    rl_pair_finish(job, p, d, 1, after);
    free(job);
}

TEST(orbis_pairs_expanded)
{
    uint64_t out = setup_span();
    CHECK(out);
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    CHECK_EQ(attach(out, 4, 1, 4, 0x30), 0);
    CHECK_EQ(attach(out, 8, 5, 0, 0x30), 0);
    rl_orbis_pm4_draw d = pair_target();
    uint8_t keys[4096];
    memset(keys, 255, sizeof keys);
    keys[4095] = 1;
    pair_draw(p, &d, keys, keys);
    const rl_shadow_kind reads[] = { SH_COMMAND, SH_REGISTER, SH_SHADER, SH_DESCRIPTOR, SH_INDIRECT,
        SH_VERTEX, SH_INDEX, SH_TEXTURE, SH_CONSTANT, SH_METADATA };
    for (unsigned i = 0; i < sizeof reads / sizeof *reads; i++)
        rl_shadow_access(reads[i], base - 16, 16, false);
    pair_draw(p, &d, keys, keys);
    rl_pair_result a = rl_pair_last();
    CHECK_EQ(a.fail, 0);
    CHECK(a.joint);
    CHECK_EQ(a.payload.runs, 2);
    CHECK_EQ(a.meta.runs, 2);
    CHECK_EQ(a.payload.duplicates, 1);
    CHECK_EQ(a.meta.duplicates, 1);
    CHECK_EQ(a.first.active, 256);
    CHECK_EQ(a.first.unused, 3840);
    CHECK_EQ(a.first.unused_other, 1);
    CHECK_EQ(a.first.changed, 0);
    CHECK(a.full && !a.blend && a.mask == 15);
    for (unsigned i = 0; i < sizeof reads / sizeof *reads; i++)
        CHECK_EQ(a.disjoint[reads[i]], 1);
    d.raster.left = 12;
    d.color->blend = true;
    d.color->write_mask = 5;
    keys[4095] = 2;
    pair_draw(p, &d, keys, keys);
    a = rl_pair_last();
    CHECK_EQ(a.fail, PAIR_GAP_KEYS);
    CHECK(!a.full && a.blend && a.mask == 5);
    uint8_t clear[4096];
    memcpy(clear, keys, sizeof keys);
    clear[0] = 16;
    clear[257] = 64;
    clear[4095] = 3;
    pair_draw(p, &d, clear, keys);
    a = rl_pair_last();
    CHECK(a.fail & PAIR_BEFORE);
    CHECK(a.fail & PAIR_CHANGED);
    CHECK_EQ(a.second.origin, 1);
    CHECK_EQ(a.second.constant, 1);
    CHECK_EQ(a.second.changed, 3);
    CHECK_EQ(a.second.after_other, 0);
    pair_draw(p, &d, keys, clear);
    a = rl_pair_last();
    CHECK(a.fail & PAIR_AFTER);
    CHECK_EQ(a.second.after_other, 2);
    pair_draw(p, &d, keys, keys);
    CHECK(rl_pair_last().fail & PAIR_AFTER);
    rl_orbis_pm4_free(p);
}

TEST(orbis_pairs_views)
{
    uint64_t out = setup_span();
    CHECK(out);
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    CHECK_EQ(attach(out, 4, 1, 4, 0x30), 0);
    CHECK_EQ(attach(out, 8, 5, 0, 0x30), 0);
    rl_orbis_pm4_draw d = pair_target();
    uint8_t keys[4096];
    memset(keys, 255, sizeof keys);
    pair_draw(p, &d, keys, keys);
    rl_orbis_pm4_draw b = d;
    b.color->image.address += 8 * page;
    b.color->image.width--;
    b.color->image.height--;
    b.color->image.pitch += 512;
    b.color->image.storage_rows += 128;
    b.color->image.mode = 0;
    b.color->image.pipe_bank_xor = 1;
    b.color->format = RL_ORBIS_R32F;
    b.color->srgb = b.color->swap_rb = true;
    b.color->extra_layers = 1;
    b.color->dcc_base += 8 * page;
    b.depth.test = true;
    pair_draw(p, &b, keys, keys);
    uint64_t required = PAIR_ADDRESS | PAIR_EXTENT | PAIR_PITCH | PAIR_ROWS | PAIR_MODE | PAIR_XOR |
                        PAIR_FORMAT | PAIR_SRGB | PAIR_ORDER | PAIR_LAYER | PAIR_METADATA | PAIR_DEPTH;
    CHECK_EQ(rl_pair_last().fail & required, required);
    pair_draw(p, &d, keys, keys);
    CHECK_EQ(attach(out, 16, 1, 2, 0x10), 0);
    CHECK_EQ(attach(out, 17, 1, 4, 3), 0);
    pair_draw(p, &d, keys, keys);
    rl_pair_result a = rl_pair_last();
    CHECK_EQ(a.block[SH_ATTACH], 2);
    CHECK(a.fail & PAIR_PARTIAL);
    CHECK(a.fail & PAIR_CPU);
    CHECK(a.fail & PAIR_RIGHTS);
    CHECK(a.fail & PAIR_TOPOLOGY);
    CHECK(!a.joint);
    pair_draw(p, &d, keys, keys);
    a = rl_pair_last();
    CHECK_EQ(a.payload.partial, 1);
    CHECK_EQ(a.meta.cpu, 1);
    d.color->dcc_base = base + 8 * page;
    pair_draw(p, &d, keys, keys);
    CHECK(rl_pair_last().fail & PAIR_PLANES);
    rl_orbis_pm4_free(p);
}

static void *pair_attach(void *arg)
{
    return attach(*(uint64_t *)arg, 20, 1, 3, 3) ? arg : NULL;
}

TEST(orbis_pairs_gap)
{
    uint64_t out = setup_span();
    CHECK(out);
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    CHECK_EQ(attach(out, 4, 1, 4, 0x30), 0);
    CHECK_EQ(attach(out, 8, 5, 0, 0x30), 0);
    rl_orbis_pm4_draw d = pair_target();
    uint8_t keys[4096];
    memset(keys, 255, sizeof keys);
    pair_draw(p, &d, keys, keys);
    const rl_shadow_kind stops[] = { SH_EVENT, SH_RELEASE, SH_ACQUIRE, SH_WAIT, SH_SYNC, SH_COMPUTE, SH_DMA };
    for (unsigned i = 0; i < sizeof stops / sizeof *stops; i++)
        rl_shadow_stop(stops[i]);
    rl_shadow_access(SH_LABEL, out, 4, false);
    rl_shadow_access(SH_COMMAND, base + 8 * page - 1, 2, false);
    rl_shadow_access(SH_REGISTER, base + 12 * page + 4095, 1, false);
    rl_shadow_access(SH_VERTEX, base + 12 * page + 4096, 4, false);
    pthread_t other;
    CHECK_EQ(pthread_create(&other, NULL, pair_attach, &out), 0);
    for (unsigned i = 0; i < 100; i++)
        rl_shadow_access(SH_TEXTURE, out, 64, false);
    void *result;
    CHECK_EQ(pthread_join(other, &result), 0);
    rl_shadow_access(SH_CONSTANT, out, 4, false);
    pair_draw(p, &d, keys, keys);
    rl_pair_result a = rl_pair_last();
    for (unsigned i = 0; i < sizeof stops / sizeof *stops; i++)
        CHECK_EQ(a.block[stops[i]], 1);
    CHECK_EQ(a.block[SH_LABEL], 1);
    CHECK_EQ(a.hit[SH_COMMAND], 1);
    CHECK_EQ(a.hit[SH_REGISTER], 1);
    CHECK_EQ(a.disjoint[SH_VERTEX], 1);
    CHECK_EQ(a.block[SH_ATTACH], 1);
    CHECK_EQ(a.unknown[SH_CONSTANT], 1);
    CHECK(a.fail & PAIR_OVERLAP);
    CHECK(a.fail & PAIR_BOUNDARY);
    CHECK(a.fail & PAIR_UNKNOWN);
    rl_orbis_pm4_free(p);
}

static bool pair_watch(uint64_t addr, uint64_t size)
{
    return addr == base && size == page;
}

TEST(orbis_pairs_guards)
{
    uint64_t out = setup_span();
    CHECK(out);
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    CHECK_EQ(attach(out, 4, 1, 4, 0x30), 0);
    rl_orbis_pm4_draw d = pair_target();
    uint8_t keys[4096];
    memset(keys, 255, sizeof keys);
    pair_draw(p, &d, keys, keys);
    uint64_t token;
    rl_orbis_direct_run run;
    size_t n;
    CHECK_EQ(rl_orbis_direct_pin(base, 65536, &run, 1, &n, &token), RL_DIRECT_OK);
    pair_draw(p, &d, keys, keys);
    CHECK(rl_orbis_direct_unpin(token));
    CHECK_EQ(rl_pair_last().fail, PAIR_BUSY);
    rl_vm *vm = rl_orbis_vm();
    __atomic_store_n(&vm->host_import_hook, pair_watch, __ATOMIC_RELEASE);
    pair_draw(p, &d, keys, keys);
    __atomic_store_n(&vm->host_import_hook, NULL, __ATOMIC_RELEASE);
    CHECK(rl_pair_last().fail & PAIR_WATCH);
    CHECK_EQ(rl_pair_last().next_meta.watched, 1);
    CHECK_EQ(attach(out, 8, 1, 0, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC), 0);
    pair_draw(p, &d, keys, keys);
    CHECK(rl_pair_last().fail & PAIR_EXEC);
    CHECK_EQ(rl_pair_last().next_payload.executable, 1);
    d.color->write_mask = 0;
    d.raster.right = 0;
    d.color->image.pitch--;
    p->ordered_memory = false;
    rl_pair_job *job = rl_pair_load(p, &d, 2, keys);
    CHECK(job);
    rl_pair_finish(job, p, &d, 2, keys);
    free(job);
    uint64_t bad = PAIR_OWNER | PAIR_LAYOUT | PAIR_MASK | PAIR_SCISSOR | PAIR_COLORS;
    CHECK_EQ(rl_pair_last().fail & bad, bad);
    CHECK_EQ(rl_orbis_munmap(base + 4 * page, page), 0);
    pair_draw(p, &d, keys, keys);
    CHECK(rl_pair_last().fail & PAIR_IDENTITY);
    CHECK_EQ(rl_pair_last().next_meta.status, RL_DIRECT_NOT_DIRECT);
    rl_orbis_pm4_free(p);
}
