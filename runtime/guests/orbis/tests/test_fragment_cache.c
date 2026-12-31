#include "fragment_cache.h"
#include "fragment_projection.h"
#include "orbis_int.h"
#include "runner.h"
#include "surface_gfx10.h"
#include "vkdev.h"
#include "unchanged.h"
#include "tile_transfer.h"
#include "pm4_pair.h"
#include <relift/settings.h>

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define BASE UINT64_C(0x200010000)
#define PAGE RL_ORBIS_PAGE
#define META (BASE + 4 * PAGE)
#define ALIAS (BASE + 8 * PAGE)

static const rl_orbis_color color = {
    .image = { BASE, 123, 127, 512, 4, RL_ORBIS_64KB_R_X, 0, 128 },
    .dcc_base = META, .dcc_bytes = 4096, .write_mask = 15
};

static int attach(uint64_t out, uint64_t addr, unsigned pages, unsigned offset, uint32_t prot)
{
    if (!rl_orbis_write(out, &addr, sizeof addr))
        return -1;
    return rl_orbis_direct_map2_inferred(out, pages * PAGE, prot, RL_ORBIS_MAP_FIXED, (1 + offset) * PAGE, PAGE);
}

static uint64_t setup(void)
{
    rl_orbis_set_bits(34);
    if (rl_orbis_init_ps5_space(NULL, false, 0))
        return 0;
    uint64_t out = rl_orbis_kernel_alloc(PAGE);
    if (!out || rl_orbis_direct_allocate(PAGE, 9 * PAGE, 8 * PAGE, PAGE, 12, out) ||
        attach(out, BASE, 2, 2, 0x30) || attach(out, BASE + 2 * PAGE, 2, 0, 0x30) ||
        attach(out, META, 1, 4, 0x30) || attach(out, ALIAS, 1, 1, 0x30) ||
        attach(out, ALIAS + PAGE, 1, 4, 0x30))
        return 0;
    uint8_t before = 0, after = 1;
    return rl_orbis_draw_publish(BASE, &before, &after, 1, false) ? 0 : out;
}

#ifdef __linux__
static _Thread_local unsigned fail_set, failed_sets;
int __real_rl_vm_set(rl_vm *, uint64_t, uint64_t, uint32_t, uint64_t, int);
int __wrap_rl_vm_set(rl_vm *, uint64_t, uint64_t, uint32_t, uint64_t, int);

int __wrap_rl_vm_set(rl_vm *vm, uint64_t addr, uint64_t size, uint32_t perm, uint64_t tag, int content)
{
    if (fail_set && addr == ALIAS + 2 * PAGE && size == PAGE &&
        content == (failed_sets ? RL_VM_DISCARD : RL_VM_KEEP)) {
        --fail_set;
        ++failed_sets;
        return -1;
    }
    return __real_rl_vm_set(vm, addr, size, perm, tag, content);
}

TEST(orbis_direct_lease_prefix)
{
    uint64_t out = setup(), gpu = META + PAGE;
    CHECK(out);
    CHECK_EQ(rl_orbis_direct_allocate(9 * PAGE, 10 * PAGE, PAGE, PAGE, 12, out), 0);
    CHECK_EQ(attach(out, gpu, 1, 8, 0x30), 0);
    rl_orbis_versions_enable(true);
    uint64_t version = rl_orbis_before_copy(META, PAGE);
    uint64_t control = rl_orbis_before_copy(BASE, PAGE);
    rl_orbis_color watched = color;
    watched.dcc_base = gpu - watched.dcc_bytes;
    uint64_t generation = rl_orbis_fragment_arm(&watched);
    CHECK(version && control && generation);
    rl_orbis_direct_run run;
    size_t n;
    uint64_t token;
    CHECK_EQ(rl_orbis_direct_pin(gpu, PAGE, &run, 1, &n, &token), RL_DIRECT_OK);
    uint8_t before[2] = { 0 }, after[2] = { 3, 7 }, got[2];
    const char *why = rl_orbis_draw_publish(gpu - 1, before, after, 2, false);
    CHECK(why && !strcmp(why, "GPU copyback pinned allocation"));
    uint64_t owner = version;
    why = rl_orbis_version_publish(&owner, gpu - 1, before, after, 2);
    CHECK(why && !strcmp(why, "GPU copyback pinned allocation"));
    CHECK_EQ(owner, 0);
    CHECK(rl_orbis_direct_unpin(token));
    CHECK(rl_orbis_unchanged(META, PAGE, version));
    CHECK(rl_orbis_fragment_current(&watched, generation));
    CHECK(rl_orbis_agc_read(gpu - 1, got, 2));
    CHECK(!memcmp(got, before, 2));
    CHECK_EQ(rl_orbis_direct_pin(gpu, PAGE, &run, 1, &n, &token), RL_DIRECT_OK);
    owner = version;
    CHECK(!rl_orbis_version_publish(&owner, gpu - 1, before, after, 1));
    CHECK_EQ(owner, 0);
    CHECK(rl_orbis_direct_unpin(token));
    CHECK(!rl_orbis_unchanged(META, PAGE, version));
    CHECK(rl_orbis_unchanged(BASE, PAGE, control));
    CHECK(!rl_orbis_fragment_current(&watched, generation));
    CHECK(rl_orbis_agc_read(gpu - 1, got, 2));
    CHECK_EQ(got[0], after[0]);
    CHECK_EQ(got[1], before[1]);
    after[0] = 5;
    CHECK(!rl_orbis_compute_publish(gpu - 1, got, after, 2, false));
    CHECK(rl_orbis_agc_read(gpu - 1, got, 2));
    CHECK(!memcmp(got, after, 2));
    why = rl_orbis_draw_publish(gpu + PAGE, before, after, 2, false);
    CHECK(why && !strcmp(why, "compute copyback needs a writable mapping"));
    why = rl_orbis_compute_publish(UINT64_MAX, before, after, 2, false);
    CHECK(why && !strcmp(why, "vm-delta-outside-space"));
    rl_orbis_versions_enable(false);
}

TEST(orbis_direct_lease_rollback)
{
    uint64_t out = setup(), hidden = ALIAS + 2 * PAGE, gpu = hidden + PAGE;
    CHECK(out);
    CHECK_EQ(rl_orbis_direct_allocate(9 * PAGE, 10 * PAGE, PAGE, PAGE, 12, out), 0);
    CHECK_EQ(attach(out, gpu, 1, 8, 0x30), 0);
    fail_set = 1;
    CHECK_EQ(attach(out, hidden, 1, 8, 3), RL_ORBIS_ENOMEM);
    CHECK_EQ(failed_sets, 1);
    rl_orbis_direct_run run;
    size_t n;
    uint64_t token;
    CHECK_EQ(rl_orbis_direct_pin(gpu, PAGE, &run, 1, &n, &token), RL_DIRECT_OK);
    CHECK(rl_orbis_direct_unpin(token));
    failed_sets = 0;
    fail_set = 2;
    CHECK_EQ(attach(out, hidden, 1, 8, 3), RL_ORBIS_EIO);
    CHECK_EQ(failed_sets, 2);
    CHECK_EQ(rl_vm_set(rl_orbis_vm(), hidden, PAGE, RL_VM_RW, 0, RL_VM_KEEP), 0);
    *(volatile uint8_t *)(rl_orbis_vm()->base + hidden) = 73;
    uint8_t byte = 0;
    CHECK(rl_orbis_agc_read(gpu, &byte, 1));
    CHECK_EQ(byte, 73);
    CHECK_EQ(rl_orbis_direct_identity(gpu, PAGE, &run, 1, &n), RL_DIRECT_OK);
    CHECK_EQ(n, 1);
    CHECK(rl_orbis_direct_pin(gpu, PAGE, &run, 1, &n, &token) == RL_DIRECT_CPU);
    CHECK_EQ(token, 0);
    CHECK_EQ(n, 0);
    CHECK_EQ(rl_vm_set(rl_orbis_vm(), hidden, PAGE, RL_VM_NONE, 0, RL_VM_DISCARD), 0);
    CHECK_EQ(rl_orbis_direct_pin(gpu, PAGE, &run, 1, &n, &token), RL_DIRECT_CPU);
}

static void failed_rollback(bool enabled)
{
    uint64_t out = setup(), hidden = ALIAS + 2 * PAGE;
    CHECK(out);
    rl_orbis_versions_enable(true);
    CHECK(rl_orbis_before_copy(BASE, PAGE));
    fail_set = 1;
    CHECK_EQ(attach(out, hidden, 1, 2, 3), RL_ORBIS_ENOMEM);
    CHECK_EQ(failed_sets, 1);
    uint64_t old = rl_orbis_before_copy(BASE, PAGE);
    CHECK(old);
    if (!enabled)
        rl_orbis_versions_enable(false);
    failed_sets = 0;
    fail_set = 2;
    CHECK_EQ(attach(out, hidden, 1, 2, 3), RL_ORBIS_EIO);
    CHECK_EQ(failed_sets, 2);
    CHECK(!rl_orbis_unchanged(BASE, PAGE, old));
    CHECK_EQ(rl_vm_set(rl_orbis_vm(), hidden, PAGE, RL_VM_RW, 0, RL_VM_KEEP), 0);
    uint8_t byte = 0;
    *(volatile uint8_t *)(rl_orbis_vm()->base + hidden) = 73;
    CHECK(rl_orbis_agc_read(BASE, &byte, 1));
    CHECK_EQ(byte, 73);
    if (!enabled)
        rl_orbis_versions_enable(true);
    CHECK(!rl_orbis_before_copy(BASE, PAGE));
    rl_orbis_versions_enable(false);
    rl_orbis_versions_enable(true);
    CHECK(!rl_orbis_before_copy(BASE + PAGE, PAGE));
    CHECK(!rl_ps_versions_lock());
    CHECK_EQ(rl_vm_set(rl_orbis_vm(), hidden, PAGE, RL_VM_NONE, 0, RL_VM_DISCARD), 0);
    rl_orbis_direct_reset();
    CHECK(setup());
    rl_orbis_versions_enable(true);
    CHECK(!rl_orbis_before_copy(BASE, PAGE));
    rl_orbis_versions_enable(false);
}

TEST(orbis_versions_failed_rollback)
{
    failed_rollback(true);
}

TEST(orbis_versions_disabled_rollback)
{
    failed_rollback(false);
}
#endif

static uint64_t arm(void)
{
    uint64_t id = rl_orbis_fragment_arm(&color);
    uint8_t byte = 11;
    if (!id || !rl_orbis_agc_read(BASE, &byte, 1) || !rl_orbis_agc_write(ALIAS + PAGE + 4096, &byte, 1) ||
        !rl_orbis_fragment_current(&color, id))
        return 0;
    return id;
}

#ifdef RL_ORBIS_COPY_READS
static void *copy_alias_reader(void *arg)
{
    return rl_orbis_agc_read(ALIAS + PAGE - 1, arg, 1) ? arg : NULL;
}

TEST(orbis_copy_reads_alias)
{
    CHECK(setup());
    uint8_t seed = 83, got = 0;
    CHECK(rl_orbis_agc_write(META - 1, &seed, 1));
    rl_orbis_versions_enable(true);
    uint64_t version = rl_orbis_before_copy(BASE, 4 * PAGE);
    CHECK(version);
    uint64_t id = rl_orbis_fragment_arm(&color);
    CHECK(id && rl_orbis_fragment_read_quiet(&color, id));
    CHECK(rl_orbis_agc_read(ALIAS + PAGE + 4096, &got, 1));
    CHECK(rl_orbis_fragment_read_quiet(&color, id));
    pthread_t thread;
    void *result = NULL;
    CHECK_EQ(pthread_create(&thread, NULL, copy_alias_reader, &got), 0);
    bool current = rl_orbis_fragment_current(&color, id);
    CHECK_EQ(pthread_join(thread, &result), 0);
    CHECK(result == &got && current);
    CHECK_EQ(got, seed);
    CHECK(rl_orbis_unchanged(BASE, 4 * PAGE, version));
    CHECK(rl_orbis_fragment_current(&color, id));
    CHECK(!rl_orbis_fragment_read_quiet(&color, id));
    rl_orbis_versions_enable(false);
}

TEST(orbis_copy_reads_metadata)
{
    CHECK(setup());
    uint8_t seed = 91, got = 0;
    CHECK(rl_orbis_agc_write(META + 4095, &seed, 1));
    uint64_t id = rl_orbis_fragment_arm(&color);
    CHECK(id && rl_orbis_fragment_read_quiet(&color, id));
    uint64_t start;
    size_t size;
    CHECK(!rl_orbis_compute_view_lock(ALIAS + PAGE, &start, &size));
    bool ok = rl_orbis_compute_view_read_locked(ALIAS + PAGE + 4095, &got, 1);
    rl_orbis_compute_view_unlock();
    CHECK(ok && got == seed);
    CHECK(rl_orbis_fragment_current(&color, id));
    CHECK(!rl_orbis_fragment_read_quiet(&color, id));
    uint64_t next = rl_orbis_fragment_arm(&color);
    CHECK(next && next != id && rl_orbis_fragment_read_quiet(&color, next));
    CHECK(!rl_orbis_fragment_read_quiet(&color, id));
    rl_orbis_color other = color;
    other.image.pipe_bank_xor = 1;
    CHECK(!rl_orbis_fragment_read_quiet(&other, next));
}

#if defined(__x86_64__) && defined(__linux__) && !defined(__ANDROID__)
TEST(orbis_copy_reads_tile)
{
    CHECK(setup());
    uint8_t *saved = malloc(65536), *dst = malloc(65536);
    CHECK(saved && dst && rl_orbis_agc_read(BASE, saved, 65536));
    CHECK_EQ(saved[0], 1);
    uint64_t id = rl_orbis_fragment_arm(&color);
    CHECK(id && rl_orbis_fragment_read_quiet(&color, id));
    bool equal = false;
    CHECK(rl_orbis_agc_read_tile(BASE, dst, saved, &equal));
    CHECK(equal || !memcmp(dst, saved, 65536));
    free(saved);
    free(dst);
    CHECK(rl_orbis_fragment_current(&color, id));
    CHECK(!rl_orbis_fragment_read_quiet(&color, id));
}
#endif

TEST(orbis_copy_reads_label)
{
    uint64_t out = setup();
    uint32_t seed = 123, got = 0;
    CHECK(out && rl_orbis_write(out, &seed, sizeof seed));
    uint64_t id = rl_orbis_fragment_arm(&color);
    CHECK(id && rl_orbis_fragment_read_quiet(&color, id));
    CHECK(rl_orbis_queue_label(out, &got, NULL, sizeof got));
    CHECK_EQ(got, seed);
    CHECK(rl_orbis_fragment_current(&color, id));
    CHECK(!rl_orbis_fragment_read_quiet(&color, id));
    id = rl_orbis_fragment_arm(&color);
    CHECK(id && rl_orbis_fragment_read_quiet(&color, id));
    CHECK(!rl_orbis_queue_label(ALIAS, &got, NULL, sizeof got));
    CHECK(!rl_orbis_fragment_read_quiet(&color, id));
}

TEST(orbis_copy_reads_stale)
{
    CHECK(setup());
    uint8_t old = 17, next = 42, got;
    CHECK(rl_orbis_agc_write(ALIAS, &old, 1));
    uint64_t id = rl_orbis_fragment_arm(&color);
    CHECK(id && rl_orbis_fragment_read_quiet(&color, id));
    CHECK(!rl_orbis_draw_publish(BASE + 3 * PAGE, &old, &next, 1, false));
    CHECK(rl_orbis_agc_read(ALIAS, &got, 1));
    CHECK_EQ(got, next);
    CHECK(!rl_orbis_fragment_read_quiet(&color, id));
}

TEST(orbis_copy_reads_remap)
{
    uint64_t out = setup();
    CHECK(out);
    uint8_t seed = 71, got;
    CHECK(rl_orbis_agc_write(ALIAS, &seed, 1));
    uint64_t id = rl_orbis_fragment_arm(&color);
    CHECK(id && rl_orbis_fragment_read_quiet(&color, id));
    CHECK_EQ(rl_orbis_munmap(BASE + 2 * PAGE, 2 * PAGE), 0);
    CHECK(!rl_orbis_agc_read(BASE + 3 * PAGE, &got, 1));
    CHECK_EQ(attach(out, BASE + 2 * PAGE, 2, 5, 0x30), 0);
    CHECK(rl_orbis_agc_read(BASE + 3 * PAGE, &got, 1));
    CHECK_EQ(got, 0);
    CHECK(rl_orbis_agc_read(ALIAS, &got, 1));
    CHECK_EQ(got, seed);
    CHECK(!rl_orbis_fragment_read_quiet(&color, id));
}

TEST(orbis_copy_reads_cpu)
{
    uint64_t out = setup(), cpu = ALIAS + 2 * PAGE;
    CHECK(out);
    uint8_t seed = 69;
    CHECK(rl_orbis_agc_write(ALIAS, &seed, 1));
    uint64_t id = rl_orbis_fragment_arm(&color);
    CHECK(id && rl_orbis_fragment_read_quiet(&color, id));
    CHECK_EQ(attach(out, cpu, 1, 1, 3), 0);
    uint8_t seen = *(volatile uint8_t *)(rl_orbis_vm()->base + cpu);
    CHECK_EQ(seen, seed);
    CHECK_EQ(rl_orbis_munmap(cpu, PAGE), 0);
    CHECK(!rl_orbis_fragment_read_quiet(&color, id));
    CHECK_EQ(attach(out, cpu, 1, 1, 3), 0);
    CHECK(!rl_orbis_fragment_arm(&color));
}
#endif

TEST(orbis_fragcache_scope)
{
    rl_fragment_region rows[] = {
        { { BASE, 65536, 1, 0, 2, RL_VM_NONE, 0x30, true }, 65536, 65536, true, true, false },
        { { META, 4096, 3, 0, 4, RL_VM_NONE, 0x30, true }, PAGE, 0, true, true, false }
    };
    rl_fragment_vm_cache *local = calloc(1, sizeof *local);
    rl_fragment_cache *general = calloc(1, sizeof *general);
    CHECK(local && general);
    CHECK_EQ(rl_fragment_rebuild_vm(local, &color, rows, 2, 1, true), RL_FRAG_OK);
    CHECK(rl_fragment_lookup_vm(local, &color, 1));
    CHECK_EQ(rl_fragment_rebuild(general, &color, rows, 2, 1, true), RL_FRAG_OBSERVER);
    CHECK(!rl_fragment_lookup(general, &color, 1));
    rows[1].mapping.gpu_only = false;
    CHECK_EQ(rl_fragment_rebuild_vm(local, &color, rows, 2, 2, true), RL_FRAG_CPU_VISIBLE_ALIAS);
    CHECK(!rl_fragment_lookup_vm(local, &color, 1));
    free(general);
    free(local);
}

TEST(orbis_fragcache_copy)
{
    CHECK(setup());
    uint64_t id = arm();
    CHECK(id);
    uint8_t saved = 0, byte = 37, got;
    CHECK(rl_orbis_agc_read(META - 1, &saved, 1));
    CHECK(rl_orbis_agc_write(ALIAS + PAGE - 1, &byte, 1));
    CHECK(rl_orbis_agc_read(META - 1, &got, 1));
    CHECK_EQ(got, byte);
    CHECK(rl_orbis_agc_write(META - 1, &saved, 1));
    CHECK(!rl_orbis_fragment_current(&color, id));
    uint64_t next = arm();
    CHECK(next && next != id);
    CHECK(!rl_orbis_fragment_current(&color, id));
    rl_orbis_color altered = color;
    altered.image.pitch *= 2;
    CHECK(!rl_orbis_fragment_current(&altered, next));
    CHECK(!rl_orbis_fragment_arm(&altered));
    CHECK(!rl_orbis_fragment_current(&color, next));
}

TEST(orbis_fragcache_fill)
{
    CHECK(setup());
    uint64_t id = arm();
    CHECK(id);
    uint8_t fill[64], got[64];
    memset(fill, 0x72, sizeof fill);
    CHECK(rl_orbis_agc_write(ALIAS + PAGE + 4096 - sizeof fill, fill, sizeof fill));
    CHECK(rl_orbis_agc_read(META + 4096 - sizeof fill, got, sizeof got));
    CHECK(!memcmp(fill, got, sizeof got));
    CHECK(!rl_orbis_fragment_current(&color, id));
}

TEST(orbis_fragcache_compute)
{
    CHECK(setup());
    uint64_t id = arm();
    CHECK(id);
    uint8_t before = 0, after = 17, got;
    uint64_t start;
    size_t size;
    CHECK(!rl_orbis_compute_view_lock(ALIAS, &start, &size));
    bool ok = rl_orbis_compute_view_write_locked(ALIAS, &after, 1);
    rl_orbis_compute_view_unlock();
    CHECK(ok);
    CHECK(rl_orbis_agc_read(BASE + 3 * PAGE, &got, 1));
    CHECK_EQ(got, after);
    CHECK(!rl_orbis_fragment_current(&color, id));
    id = arm();
    CHECK(id);
    CHECK(!rl_orbis_compute_publish(META, &before, &after, 1, false));
    CHECK(!rl_orbis_fragment_current(&color, id));
    id = arm();
    CHECK(id);
    CHECK(!rl_orbis_draw_publish(ALIAS, &after, &before, 1, false));
    CHECK(!rl_orbis_fragment_current(&color, id));
}

static rl_orbis_pm4 *processor(void)
{
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    if (p) {
        p->read = rl_orbis_agc_read;
        p->write = rl_orbis_agc_write;
        p->ordered_memory = true;
    }
    return p;
}

TEST(orbis_fragcache_dma)
{
    uint64_t out = setup();
    CHECK(out);
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAgcDcbDmaData", 1), 0);
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    rl_orbis_versions_enable(true);
    uint64_t observed = rl_orbis_before_copy(BASE, 4 * PAGE);
    CHECK(observed);
    uint64_t id = arm();
    CHECK(id);
    uint32_t src[17] = { 43 }, dst[17];
    uint32_t dma[] = { 0xc0055000, 0xe0302000, (uint32_t)out + 128, out >> 32,
                       (uint32_t)out + 256, out >> 32, 0x40000044 };
    CHECK(rl_orbis_write(out + 128, src, sizeof src));
    CHECK(rl_orbis_write(out, dma, sizeof dma));
    CHECK(rl_orbis_pm4_run(p, out, 7));
    CHECK(rl_orbis_read(out + 256, dst, sizeof dst));
    CHECK(!memcmp(src, dst, sizeof src));
    CHECK(rl_orbis_fragment_current(&color, id));
    CHECK(rl_orbis_unchanged(BASE, 4 * PAGE, observed));
    dma[4] = (uint32_t)ALIAS;
    dma[5] = ALIAS >> 32;
    CHECK(rl_orbis_write(out, dma, sizeof dma));
    CHECK(!rl_orbis_pm4_run(p, out, 7));
    CHECK(strstr(p->error, "unwritable DMA_DATA destination"));
    CHECK(!rl_orbis_fragment_current(&color, id));
    CHECK(!rl_orbis_unchanged(BASE, 4 * PAGE, observed));
    rl_orbis_versions_enable(false);
    rl_orbis_pm4_free(p);
}

static bool dispatch_store(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_dispatch *d)
{
    (void)user;
    (void)k;
    uint32_t words[] = { d->x, d->y };
    return p->acb && p->worker && p->write(ALIAS, words, sizeof words);
}

TEST(orbis_fragcache_other_queue)
{
    uint64_t out = setup();
    CHECK(out);
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAgcDriverSubmitAcb", 1), 0);
    p->worker = p->acb = true;
    p->cb.dispatch = dispatch_store;
    rl_orbis_versions_enable(true);
    uint64_t observed = rl_orbis_before_copy(BASE, 4 * PAGE);
    CHECK(observed);
    uint64_t id = arm();
    CHECK(id);
    uint32_t cmd[] = { 0xc0031500, 19, 27, 1, 0x41 }, got[2];
    CHECK(rl_orbis_write(out, cmd, sizeof cmd));
    CHECK(rl_orbis_pm4_run(p, out, 5));
    CHECK(rl_orbis_agc_read(BASE + 3 * PAGE, got, sizeof got));
    CHECK_EQ(got[0], 19);
    CHECK_EQ(got[1], 27);
    CHECK(!rl_orbis_fragment_current(&color, id));
    CHECK(!rl_orbis_unchanged(BASE, 4 * PAGE, observed));
    observed = rl_orbis_before_copy(BASE, 4 * PAGE);
    CHECK(observed);
    id = arm();
    CHECK(id);
    uint32_t label[] = { 0xc0033700, 0x00100200, (uint32_t)ALIAS, ALIAS >> 32, 13 };
    CHECK(rl_orbis_write(out, label, sizeof label));
    CHECK(!rl_orbis_pm4_run(p, out, 5));
    CHECK(!rl_orbis_fragment_current(&color, id));
    CHECK(!rl_orbis_unchanged(BASE, 4 * PAGE, observed));
    rl_orbis_versions_enable(false);
    rl_orbis_pm4_free(p);
}

TEST(orbis_fragcache_topology)
{
    uint64_t out = setup();
    CHECK(out);
    uint64_t id = arm();
    CHECK(id);
    CHECK_EQ(attach(out, ALIAS + 2 * PAGE, 1, 7, 0x30), 0);
    CHECK(!rl_orbis_fragment_current(&color, id));
    id = arm();
    CHECK(id);
    CHECK_EQ(rl_orbis_munmap(ALIAS + 2 * PAGE, PAGE), 0);
    CHECK(!rl_orbis_fragment_current(&color, id));
    id = arm();
    CHECK(id);
    CHECK_EQ(rl_orbis_protect(out, PAGE, RL_ORBIS_PROT_READ), 0);
    CHECK(!rl_orbis_fragment_current(&color, id));
    id = arm();
    CHECK(id);
    CHECK_EQ(rl_orbis_direct_release(PAGE, 8 * PAGE), RL_ORBIS_EBUSY);
    CHECK(!rl_orbis_fragment_current(&color, id));
    id = arm();
    CHECK(id);
    rl_orbis_direct_reset();
    CHECK(!rl_orbis_fragment_current(&color, id));
    CHECK(!rl_orbis_fragment_arm(&color));
}

TEST(orbis_fragcache_cpu)
{
    uint64_t out = setup();
    CHECK(out);
    for (unsigned i = 0; i < 2; ++i) {
        uint64_t id = arm();
        CHECK(id);
        CHECK_EQ(attach(out, ALIAS + 2 * PAGE, 1, i ? 4 : 1, 3), 0);
        CHECK(!rl_orbis_fragment_current(&color, id));
        CHECK(!rl_orbis_fragment_arm(&color));
        CHECK_EQ(rl_orbis_munmap(ALIAS + 2 * PAGE, PAGE), 0);
        CHECK(!rl_orbis_fragment_current(&color, id));
    }
    CHECK(arm());
}

static void *temporary_alias(void *arg)
{
    uint64_t out = *(uint64_t *)arg;
    uint8_t byte = 61;
    uint64_t va = ALIAS + 2 * PAGE;
    if (attach(out, va, 1, 4, 3) || !rl_orbis_write(va, &byte, 1) || rl_orbis_munmap(va, PAGE))
        return arg;
    return NULL;
}

TEST(orbis_fragcache_concurrent)
{
    uint64_t out = setup();
    CHECK(out);
    uint64_t id = arm();
    CHECK(id);
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, NULL, temporary_alias, &out), 0);
    for (unsigned i = 0; i < 100; ++i)
        (void)rl_orbis_fragment_current(&color, id);
    void *result;
    CHECK_EQ(pthread_join(thread, &result), 0);
    CHECK(!result);
    uint8_t got;
    CHECK(rl_orbis_agc_read(META, &got, 1));
    CHECK_EQ(got, 61);
    CHECK(!rl_orbis_fragment_current(&color, id));
    CHECK(arm());
    CHECK(!rl_orbis_fragment_current(&color, id));
}

TEST(orbis_fragcache_guard)
{
    CHECK(setup());
    CHECK_EQ(rl_cw_init(rl_orbis_vm()), 0);
    uint64_t id = arm();
    CHECK(id);
    CHECK_EQ(rl_cw_set(ALIAS, PAGE, RL_CW_RUN), 0);
    CHECK(rl_cw_host_code_guarded(rl_orbis_vm(), ALIAS, PAGE));
    CHECK(!rl_cw_host_masked(rl_orbis_vm(), ALIAS, PAGE));
    CHECK(!rl_orbis_fragment_current(&color, id));
    CHECK_EQ(rl_cw_set(ALIAS, PAGE, RL_CW_NONE), 0);
    CHECK(!rl_orbis_fragment_current(&color, id));
    CHECK(arm());
}

TEST(orbis_fragcache_watch)
{
    CHECK(setup());
    CHECK_EQ(rl_cw_init(rl_orbis_vm()), 0);
    CHECK(arm());
    CHECK_EQ(rl_cw_set(ALIAS + PAGE, PAGE, RL_CW_RUN), 0);
    CHECK_EQ(rl_cw_watch(ALIAS + PAGE), 0);
    CHECK(rl_cw_host_masked(rl_orbis_vm(), ALIAS + PAGE, 4096));
    CHECK(!rl_orbis_fragment_arm(&color));
    CHECK_EQ(rl_cw_set(ALIAS + PAGE, PAGE, RL_CW_NONE), 0);
    CHECK(arm());
}

TEST(orbis_fragcache_loss)
{
    CHECK(setup());
    uint64_t id = arm();
    CHECK(id);
    CHECK_EQ(rl_vkdev_result(RLVK_ERROR_DEVICE_LOST), RLVK_ERROR_DEVICE_LOST);
    CHECK(!rl_orbis_fragment_current(&color, id));
    CHECK(!rl_orbis_fragment_arm(&color));
}

TEST(orbis_player_versions)
{
    CHECK(setup());
    CHECK_EQ(unsetenv("RELIFT_ORBIS_VERSIONS"), 0);
    CHECK(!rl_orbis_versions_start());
    const char *bad[] = { "", "0", "yes", "true", "01", "1 ", "11" };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) {
        CHECK_EQ(setenv("RELIFT_ORBIS_VERSIONS", bad[i], 1), 0);
        CHECK(!rl_orbis_versions_start());
        CHECK(!rl_orbis_before_copy(BASE, PAGE));
    }
    CHECK_EQ(setenv("RELIFT_ORBIS_VERSIONS", "1", 1), 0);
#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
    CHECK(rl_orbis_versions_start());
    CHECK(rl_orbis_before_copy(BASE, PAGE));
    CHECK_EQ(rl_settings_set("debug.gdb", "1234"), RL_SETTING_OK);
    CHECK(!rl_orbis_versions_start());
    CHECK(!rl_orbis_before_copy(BASE, PAGE));
    CHECK_EQ(rl_settings_set("debug.gdb", "0"), RL_SETTING_OK);
    CHECK(rl_orbis_versions_allowed());
    CHECK_EQ(rl_settings_set("renderdoc.capture", "1"), RL_SETTING_OK);
    CHECK(!rl_orbis_versions_allowed());
    CHECK_EQ(rl_settings_set("renderdoc.capture", ""), RL_SETTING_OK);
    CHECK(rl_orbis_versions_allowed());
    rl_shadow_enable(false);
    CHECK(!rl_orbis_versions_allowed());
    rl_pair_enable(false);
    CHECK(rl_pair_on() && !rl_orbis_versions_allowed());
#else
    CHECK(!rl_orbis_versions_start());
#endif
    CHECK_EQ(unsetenv("RELIFT_ORBIS_VERSIONS"), 0);
}

static void *foreign_pixel(void *arg)
{
    uint8_t bytes[] = { 71, 72, 73, 74 };
    return rl_orbis_agc_write(*(uint64_t *)arg, bytes, sizeof bytes) ? NULL : arg;
}

enum input_interference { FOREIGN, VIA_ALIAS, REMAPPED, CHANNEL, CPU_ALIAS };

static void check_input(enum input_interference kind)
{
    uint64_t out = setup(), spare = ALIAS + 2 * PAGE;
    CHECK(out);
    enum { TILE = 65536 };
    static uint8_t saved[TILE], before[TILE], after[TILE], scratch[2 * TILE], guest[TILE];
    rl_orbis_attachment image = { BASE, 128, 128, 512, 4, RL_ORBIS_64KB_R_X, 0, 128 };
    rl_orbis_gfx10_layout layout;
    CHECK(rl_orbis_gfx10_layout_init(&layout, image.mode, 4, 128, 0));
    uint64_t at = BASE + 3 * PAGE;
    unsigned pixel = 0;
    for (; pixel < TILE / 4; pixel++) {
        uint64_t off;
        CHECK(rl_orbis_gfx10_address(&layout, pixel % 128, pixel / 128, &off));
        if (off == at - BASE)
            break;
    }
    CHECK(pixel < TILE / 4);
    uint8_t value = 71;
    if (kind == REMAPPED) {
        CHECK_EQ(attach(out, spare, 1, 6, 0x30), 0);
        CHECK(rl_orbis_agc_write(spare, &value, 1));
        CHECK_EQ(rl_orbis_munmap(spare, PAGE), 0);
    }
    rl_orbis_versions_enable(true);
    uint64_t version = 0;
    rl_orbis_tile_io io = { .read = rl_orbis_agc_read, .publish = rl_orbis_draw_publish, .kind = SH_TARGET,
                            .saved = saved, .version = &version };
    CHECK(rl_orbis_transfer_tiles(&io, &image, &layout, before, NULL, scratch));
    CHECK(version && !io.skipped);
    memcpy(after, before, TILE);
    after[3] = 51;
    CHECK(rl_orbis_transfer_tiles(&io, &image, &layout, before, after, scratch));
    memcpy(before, after, TILE);
    io.reuse = true;
    CHECK(rl_orbis_transfer_tiles(&io, &image, &layout, before, NULL, scratch));
    CHECK(io.skipped && io.reuse);
    if (kind == FOREIGN) {
        pthread_t thread;
        CHECK_EQ(pthread_create(&thread, NULL, foreign_pixel, &at), 0);
        void *result;
        CHECK_EQ(pthread_join(thread, &result), 0);
        CHECK(!result);
    } else if (kind == VIA_ALIAS) {
        CHECK(rl_orbis_agc_write(ALIAS, &value, 1));
    } else if (kind == REMAPPED) {
        CHECK_EQ(rl_orbis_munmap(BASE + 2 * PAGE, 2 * PAGE), 0);
        CHECK_EQ(attach(out, BASE + 2 * PAGE, 2, 5, 0x30), 0);
    } else if (kind == CHANNEL) {
        CHECK(rl_orbis_agc_write(at, &value, 1));
        after[4 * pixel + 1] = 91;
    } else {
        CHECK_EQ(attach(out, spare, 1, 1, 3), 0);
        *(volatile uint8_t *)(rl_orbis_vm()->base + spare) = value;
    }
    after[3] = 52;
    CHECK(rl_orbis_transfer_tiles(&io, &image, &layout, before, after, scratch));
    CHECK(rl_orbis_agc_read(BASE, guest, TILE));
    CHECK_EQ(guest[3], 52);
    CHECK_EQ(guest[at - BASE], value);
    if (kind == CHANNEL)
        CHECK_EQ(guest[at - BASE + 1], 91);
    memcpy(before, after, TILE);
    CHECK(rl_orbis_transfer_tiles(&io, &image, &layout, before, NULL, scratch));
    CHECK_EQ(before[4 * pixel], value);
    CHECK(!io.skipped && !io.reuse);
    CHECK(!memcmp(saved, guest, TILE));
    CHECK((version == 0) == (kind == CPU_ALIAS));
    rl_orbis_versions_enable(false);
}

TEST(orbis_inputskip_foreign)
{
    check_input(FOREIGN);
}

TEST(orbis_inputskip_via_alias)
{
    check_input(VIA_ALIAS);
}

TEST(orbis_inputskip_remapped)
{
    check_input(REMAPPED);
}

TEST(orbis_inputskip_channel)
{
    check_input(CHANNEL);
}

TEST(orbis_inputskip_cpu_alias)
{
    check_input(CPU_ALIAS);
}

TEST(orbis_versions_publish)
{
    CHECK(setup());
    CHECK(!rl_orbis_before_copy(BASE, 4 * PAGE));
    rl_orbis_versions_enable(true);
    CHECK(!rl_orbis_before_copy(BASE, 0));
    CHECK(!rl_orbis_before_copy(UINT64_MAX - 5, 8));
    uint64_t id = rl_orbis_before_copy(BASE, 4 * PAGE);
    uint64_t other = rl_orbis_before_copy(ALIAS, PAGE);
    uint64_t separate = rl_orbis_before_copy(META, 1);
    CHECK(id && other && separate);
    CHECK(!rl_orbis_unchanged(BASE, PAGE, id));
    uint8_t before[2] = { 0 }, after[2] = { 5, 0 }, byte = 19, got[2];
    uint64_t target = BASE + 3 * PAGE;
    CHECK(rl_orbis_agc_read(target, before, 2));
    CHECK(rl_orbis_agc_write(ALIAS + 1, &byte, 1));
    CHECK(!rl_orbis_unchanged(ALIAS, PAGE, other));
    CHECK(!rl_orbis_version_publish(&id, target, before, after, 2));
    CHECK(!id);
    CHECK(rl_orbis_agc_read(target, got, 2));
    CHECK_EQ(got[0], 5);
    CHECK_EQ(got[1], 19);
    CHECK(rl_orbis_unchanged(META, 1, separate));
    id = rl_orbis_before_copy(BASE, 4 * PAGE);
    other = rl_orbis_before_copy(ALIAS, PAGE);
    uint64_t old = id;
    CHECK(id && other);
    CHECK(!rl_orbis_version_publish(&id, target, got, before, 2));
    CHECK(id && id != old && rl_orbis_unchanged(BASE, 4 * PAGE, id));
    CHECK(!rl_orbis_unchanged(BASE, 4 * PAGE, old));
    CHECK(!rl_orbis_unchanged(ALIAS, PAGE, other));
    CHECK(!rl_orbis_version_publish(&id, ALIAS, before, after, 2));
    CHECK(!id);
    rl_orbis_versions_enable(false);
    rl_orbis_versions_enable(true);
    CHECK(!rl_orbis_unchanged(META, 1, separate));
    id = rl_orbis_before_copy(META, 1);
    CHECK(id);
    for (unsigned i = 0; i < 4095; ++i)
        CHECK(rl_orbis_before_copy(BASE + i, 1));
    CHECK(rl_orbis_unchanged(META, 1, id));
    CHECK(rl_orbis_before_copy(ALIAS, 1));
    CHECK(!rl_orbis_unchanged(META, 1, id));
    rl_orbis_versions_enable(false);
}

TEST(orbis_versions_remap)
{
    uint64_t out = setup(), cpu = ALIAS + 2 * PAGE;
    CHECK(out);
    rl_orbis_versions_enable(true);
    uint64_t id = rl_orbis_before_copy(ALIAS, PAGE);
    CHECK(id);
    CHECK_EQ(rl_orbis_munmap(ALIAS, PAGE), 0);
    CHECK(!rl_orbis_before_copy(ALIAS, PAGE));
    CHECK_EQ(attach(out, ALIAS, 1, 1, 0x30), 0);
    CHECK(!rl_orbis_unchanged(ALIAS, PAGE, id));
    id = rl_orbis_before_copy(ALIAS, PAGE);
    CHECK(id);
    CHECK_EQ(rl_orbis_protect(out, PAGE, RL_ORBIS_PROT_READ), 0);
    CHECK(!rl_orbis_unchanged(ALIAS, PAGE, id));
    CHECK_EQ(rl_orbis_protect(out, PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    id = rl_orbis_before_copy(BASE, 4 * PAGE);
    CHECK(id);
    CHECK_EQ(attach(out, cpu, 1, 1, 3), 0);
    CHECK(!rl_orbis_unchanged(BASE, 4 * PAGE, id));
    CHECK(!rl_orbis_before_copy(BASE, 4 * PAGE));
    CHECK(!rl_orbis_before_copy(cpu, PAGE));
    volatile uint8_t *native = rl_orbis_vm()->base + cpu;
    *native = 71;
    uint8_t got;
    CHECK(rl_orbis_agc_read(ALIAS, &got, 1));
    CHECK_EQ(got, 71);
    CHECK_EQ(rl_orbis_munmap(cpu, PAGE), 0);
    CHECK(!rl_orbis_unchanged(BASE, 4 * PAGE, id));
    id = rl_orbis_before_copy(BASE, 4 * PAGE);
    CHECK(id);
    rl_orbis_direct_reset();
    CHECK(!rl_orbis_unchanged(BASE, 4 * PAGE, id));
    rl_orbis_versions_enable(false);
}

static uint64_t dma_out, dma_record;

static bool dma_between(uint64_t addr, const void *src, size_t n)
{
    if (addr != ALIAS + 2 * PAGE || n != 128 || rl_orbis_munmap(addr, PAGE) ||
        attach(dma_out + 512, addr, 1, 1, 0x30))
        return false;
    dma_record = rl_orbis_before_copy(ALIAS, PAGE);
    return dma_record && rl_orbis_unchanged(ALIAS, PAGE, dma_record) && rl_orbis_agc_write(addr, src, n);
}

TEST(orbis_versions_dma_gap)
{
    dma_out = setup();
    uint64_t dst = ALIAS + 2 * PAGE;
    CHECK(dma_out && !attach(dma_out + 512, dst, 1, 1, 3));
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAgcDcbDmaData", 1), 0);
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    p->write = dma_between;
    rl_orbis_versions_enable(true);
    CHECK(!rl_orbis_before_copy(ALIAS, PAGE));
    uint32_t src[32] = { 37, 51 }, got[32];
    uint32_t dma[] = { 0xc0055000, 0xe0302000, (uint32_t)dma_out + 128, dma_out >> 32,
                       (uint32_t)dst, dst >> 32, 0x40000080 };
    CHECK(rl_orbis_write(dma_out + 128, src, sizeof src));
    CHECK(rl_orbis_write(dma_out, dma, sizeof dma));
    CHECK(rl_orbis_pm4_run(p, dma_out, 7));
    CHECK(dma_record);
    CHECK(!rl_orbis_unchanged(ALIAS, PAGE, dma_record));
    CHECK(rl_orbis_agc_read(ALIAS, got, sizeof got));
    CHECK(!memcmp(src, got, sizeof src));
    rl_orbis_versions_enable(false);
    rl_orbis_pm4_free(p);
}

TEST(orbis_versions_writers)
{
    CHECK(setup());
    rl_orbis_versions_enable(true);
    uint64_t id = rl_orbis_before_copy(ALIAS, PAGE);
    uint8_t zero = 0, byte = 1, fill[64];
    memset(fill, 53, sizeof fill);
    CHECK(id);
    CHECK(rl_orbis_agc_write(BASE + 3 * PAGE, fill, sizeof fill));
    CHECK(!rl_orbis_unchanged(ALIAS, PAGE, id));
    id = rl_orbis_before_copy(ALIAS, PAGE);
    uint64_t start;
    size_t size;
    CHECK(id && !rl_orbis_compute_view_lock(ALIAS, &start, &size));
    bool ok = rl_orbis_compute_view_write_locked(ALIAS, &byte, 1);
    rl_orbis_compute_view_unlock();
    CHECK(ok && !rl_orbis_unchanged(ALIAS, PAGE, id));
    id = rl_orbis_before_copy(ALIAS, PAGE);
    CHECK(id && !rl_orbis_compute_publish(ALIAS, &byte, &zero, 1, false));
    CHECK(!rl_orbis_unchanged(ALIAS, PAGE, id));
    id = rl_orbis_before_copy(ALIAS, PAGE);
    CHECK(id && !rl_orbis_draw_publish(ALIAS, &zero, &byte, 1, false));
    CHECK(!rl_orbis_unchanged(ALIAS, PAGE, id));
    id = rl_orbis_before_copy(ALIAS, PAGE);
    uint32_t word = 33;
    CHECK(id && !rl_orbis_queue_label(ALIAS, NULL, &word, sizeof word));
    CHECK(!rl_orbis_unchanged(ALIAS, PAGE, id));
    id = rl_orbis_before_copy(ALIAS, PAGE);
    CHECK(id && rl_orbis_agc_write(ALIAS, &zero, 1));
    CHECK(rl_orbis_agc_write(ALIAS, &byte, 1));
    CHECK(!rl_orbis_unchanged(ALIAS, PAGE, id));
    rl_orbis_versions_enable(false);
}

static void *write_alias(void *arg)
{
    uint64_t at = *(uint64_t *)arg;
    for (unsigned i = 1; i <= 2000; ++i)
        if (!rl_orbis_agc_write(at, &i, sizeof i))
            return arg;
    return NULL;
}

TEST(orbis_versions_threads)
{
    CHECK(setup());
    rl_orbis_versions_enable(true);
    uint64_t id = rl_orbis_before_copy(BASE, 4 * PAGE);
    CHECK(id);
    uint64_t at[] = { ALIAS, BASE + 3 * PAGE + 4 };
    pthread_t threads[2];
    for (unsigned i = 0; i < 2; ++i)
        CHECK_EQ(pthread_create(&threads[i], NULL, write_alias, &at[i]), 0);
    uint8_t before = 0, after = 7;
    CHECK(!rl_orbis_version_publish(&id, BASE + PAGE, &before, &after, 1));
    for (unsigned i = 0; i < 2000; ++i)
        (void)rl_orbis_unchanged(BASE, 4 * PAGE, id);
    for (unsigned i = 0; i < 2; ++i) {
        void *result;
        CHECK_EQ(pthread_join(threads[i], &result), 0);
        CHECK(!result);
    }
    CHECK(!rl_orbis_unchanged(BASE, 4 * PAGE, id));
    unsigned got[2];
    CHECK(rl_orbis_agc_read(ALIAS, got, sizeof got));
    CHECK_EQ(got[0], 2000);
    CHECK_EQ(got[1], 2000);
    rl_orbis_versions_enable(false);
}

TEST(orbis_versions_turnover)
{
    CHECK(setup());
    rl_orbis_versions_enable(true);
    uint64_t *versions = malloc(4096 * sizeof *versions);
    CHECK(versions);
    for (unsigned i = 0; i < 8192; ++i) {
        unsigned slot = i % 4096;
        uint64_t addr = BASE + (slot % 4) * PAGE;
        uint64_t old = i < 4096 ? 0 : versions[slot];
        versions[slot] = rl_orbis_before_copy(addr, PAGE);
        CHECK(versions[slot] && !rl_orbis_unchanged(addr, PAGE, old));
    }
    uint8_t byte = 7;
    CHECK(rl_orbis_agc_write(ALIAS + PAGE - 1, &byte, 1));
    for (unsigned i = 0; i < 4096; ++i) {
        uint64_t addr = BASE + (i % 4) * PAGE;
        CHECK_EQ(rl_orbis_unchanged(addr, PAGE, versions[i]), i % 4 != 3);
    }
    free(versions);
    rl_orbis_versions_enable(false);
}

TEST(orbis_versions_compare)
{
    CHECK(setup());
    rl_orbis_versions_enable(true);
    uint8_t *copy = malloc(4 * PAGE), *actual = malloc(4 * PAGE);
    CHECK(copy && actual);
    uint32_t state = 534725;
    unsigned hits = 0, changes = 0;
    for (unsigned i = 0; i < 2048; ++i) {
        state = state * 1664525u + 1013904223u;
        size_t first = (state >> 16) % (3 * PAGE);
        size_t size = 4 * PAGE - first;
        uint64_t id = rl_orbis_before_copy(BASE + first, size);
        CHECK(id && rl_orbis_agc_read(BASE + first, copy, size / 2));
        uint64_t dest = (state & 1 ? ALIAS : META) + (state >> 2) % PAGE;
        uint8_t value = (uint8_t)(state >> 24);
        CHECK(rl_orbis_agc_write(dest, &value, 1));
        CHECK(rl_orbis_agc_read(BASE + first + size / 2, copy + size / 2, size - size / 2));
        if (state & 2)
            CHECK(rl_orbis_agc_write(BASE + (state >> 8) % (4 * PAGE), &value, 1));
        CHECK(rl_orbis_agc_read(BASE + first, actual, size));
        bool current = rl_orbis_unchanged(BASE + first, size, id);
        bool changed = memcmp(copy, actual, size) != 0;
        CHECK(!current || !changed);
        if (state & 1)
            CHECK(!current);
        hits += current;
        changes += changed;
    }
    CHECK(hits && changes);
    free(actual);
    free(copy);
    rl_orbis_versions_enable(false);
}
