/**
 * @file test_nvn_module.c
 * @brief Shader modules made from a build's tables (nvn_module.c): what a module learns from its translation's
 * interface records.
 */
#include "nvn/nvn_module.h"
#include "nvn/nvn_pipe.h"
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "tc.h"

#include <ftw.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

TEST(nvn_module_memo_covers_only_distinct_stage_slots)
{
    for (int stage = 0; stage < (int)NVN_STAGES; stage++)
        CHECK(nvn_module_memo_stage(stage));
    CHECK(!nvn_module_memo_stage(-1));
    CHECK(!nvn_module_memo_stage(NVN_STAGES));
    CHECK(!nvn_module_memo_stage(INT_MAX));
}

static void put_le(uint8_t *p, uint64_t v, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static int rm_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
    (void)st;
    (void)flag;
    (void)ftw;
    return remove(path);
}

static bool make_scratch(char dir[PATH_MAX])
{
    const char *base = getenv("TMPDIR");
    snprintf(dir, PATH_MAX, "%s/relift-rlspi-XXXXXX", base && *base ? base : "/tmp");
    return mkdtemp(dir) != NULL;
}

/** An empty compute program (SPIR-V 1.0, one invocation a group). */
static const uint32_t empty_compute[] = {
    0x07230203u, 0x00010000u, 0u, 5u, 0u, 0x00020011u, 1u, 0x0003000eu, 0u, 1u,
    0x0005000fu, 5u, 1u, 0x6e69616du, 0u, 0x00060010u, 1u, 17u, 1u, 1u, 1u,
    0x00020013u, 2u, 0x00030021u, 3u, 2u, 0x00050036u, 2u, 1u, 0u, 3u, 0x000200f8u, 4u, 0x000100fdu, 0x00010038u,
};

/**
 * Writes dir/table.rlspv holding empty_compute under the keys 0xa0.. and 0xb0.., and dir/table.rlspi giving the first
 * a register handle record and the second a bound handle record (c[3] byte 0x10).
 */
static bool write_tables_with_records(const char *dir, const nvn_iface_rec recs[2]);

static bool write_handle_tables(const char *dir)
{
    const nvn_iface_rec recs[2] = { { NVN_IFACE_REGISTER_HANDLES, 0, 0, 0 }, { NVN_IFACE_TEXTURE, 3, 0x10, 0 } };
    return write_tables_with_records(dir, recs);
}

static bool write_tables_with_records(const char *dir, const nvn_iface_rec recs[2])
{
    enum { WORDS = sizeof empty_compute / 4, FRAME = 4 + 2 + 3 + sizeof empty_compute };
    uint8_t frame[FRAME] = { 0x28, 0xb5, 0x2f, 0xfd, 0x20, sizeof empty_compute };
    put_le(frame + 6, (sizeof empty_compute << 3) | 1, 3);
    memcpy(frame + 9, empty_compute, sizeof empty_compute);
    uint8_t spv[12 + 2 * 48 + 2 * FRAME], spi[12 + 2 * 40 + 2 * 16];
    memset(spv, 0, sizeof spv);
    memset(spi, 0, sizeof spi);
    memcpy(spv, "RLSPV002", 8);
    put_le(spv + 8, 2, 4);
    memcpy(spi, "RLSPI006", 8);
    put_le(spi + 8, 2, 4);
    for (int e = 0; e < 2; e++) {
        uint8_t *v = spv + 12 + 48 * e, *s = spi + 12 + 40 * e, *rec = spi + 12 + 80 + 16 * e;
        for (int i = 0; i < 32; i++)
            v[i] = s[i] = (uint8_t)(0xa0 + 0x10 * e + i);
        put_le(v + 32, 12 + 2 * 48 + (uint64_t)e * FRAME, 8);
        put_le(v + 40, FRAME, 4);
        put_le(v + 44, WORDS, 4);
        memcpy(spv + 12 + 2 * 48 + e * FRAME, frame, FRAME);
        put_le(s + 32, (uint64_t)e, 4);
        put_le(s + 36, 1, 4);
        put_le(rec, recs[e].kind, 4);
        put_le(rec + 4, recs[e].bank, 4);
        put_le(rec + 8, recs[e].offset, 4);
        put_le(rec + 12, recs[e].spec, 4);
    }
    bool ok = true;
    const struct { const char *name; const uint8_t *bytes; size_t n; } files[2] = {
        { "table.rlspv", spv, sizeof spv }, { "table.rlspi", spi, sizeof spi } };
    for (int i = 0; i < 2; i++) {
        char path[PATH_MAX + 16];
        snprintf(path, sizeof path, "%s/%s", dir, files[i].name);
        FILE *f = fopen(path, "wb");
        if (!f)
            return false;
        ok = fwrite(files[i].bytes, 1, files[i].n, f) == files[i].n && ok;
        ok = fclose(f) == 0 && ok;
    }
    return ok;
}

/**
 * @brief A word-mask record and a geometry-compute record on two programs are each read as their own kind: they once
 * shared the number 21, so the mask program read as a geometry program (and its mask was never seen).
 */
TEST(nvn_word_mask_and_gs_compute_records_are_read_as_their_own_kinds)
{
    char dir[PATH_MAX];
    CHECK(make_scratch(dir));
    const nvn_iface_rec recs[2] = { { NVN_IFACE_WORD_MASK, 0, 0, 0 }, { NVN_IFACE_GS_COMPUTE, 8, 3, 7u | 2u << 8 } };
    CHECK(write_tables_with_records(dir, recs));
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    if (!nvn_vk_ready()) {
        CHECK(!getenv("RELIFT_VK_REQUIRE"));
        printf("  skipped: no host Vulkan device\n");
        nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
        return;
    }
    char key[65], why[256] = "";
    for (int i = 0; i < 32; i++)
        snprintf(key + 2 * i, 3, "%02x", 0xa0 + i);
    nvn_module *mask = nvn_module_get(key, (int)NVN_STAGE_COMPUTE, why, sizeof why);
    for (int i = 0; i < 32; i++)
        snprintf(key + 2 * i, 3, "%02x", 0xb0 + i);
    nvn_module *gs = nvn_module_get(key, (int)NVN_STAGE_COMPUTE, why, sizeof why);
    CHECK(mask != NULL && gs != NULL);
    if (mask && gs) {
        CHECK(mask->word_mask);
        CHECK_EQ(mask->gs_row_words, 0u);
        CHECK(!gs->word_mask);
        CHECK_EQ(gs->gs_row_words, 8u);
        CHECK_EQ(gs->gs_max_vertices, 3u);
        CHECK_EQ(gs->gs_topology, 7u);
        CHECK_EQ(gs->gs_invocations, 2u);
    }
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_programs_that_read_handles_from_registers_say_so)
{
    char dir[PATH_MAX];
    CHECK(make_scratch(dir));
    CHECK(write_handle_tables(dir));
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    if (!nvn_vk_ready()) {
        CHECK(!getenv("RELIFT_VK_REQUIRE"));
        printf("  skipped: no host Vulkan device\n");
        nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
        return;
    }
    char key[65], why[256] = "";
    for (int i = 0; i < 32; i++)
        snprintf(key + 2 * i, 3, "%02x", 0xa0 + i);
    nvn_module *reg = nvn_module_get(key, (int)NVN_STAGE_COMPUTE, why, sizeof why);
    if (!reg)
        printf("  %s\n", why);
    CHECK(reg != NULL);
    for (int i = 0; i < 32; i++)
        snprintf(key + 2 * i, 3, "%02x", 0xb0 + i);
    nvn_module *bound = nvn_module_get(key, (int)NVN_STAGE_COMPUTE, why, sizeof why);
    CHECK(bound != NULL);
    if (!reg || !bound) {
        printf("  %s\n", why);
        nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
        return;
    }
    CHECK(reg->register_handles);
    CHECK(!bound->register_handles);
    CHECK_EQ(bound->nrecs, 1u);
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_module_handles_are_destroyed_after_their_pipelines_and_remade_on_demand)
{
    char dir[PATH_MAX];
    CHECK(make_scratch(dir));
    CHECK(write_handle_tables(dir));
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    if (!nvn_vk_ready()) {
        CHECK(!getenv("RELIFT_VK_REQUIRE"));
        printf("  skipped: no host Vulkan device\n");
        nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
        return;
    }
    CHECK(nvn_draw_layouts());
    char key[65], why[256] = "";
    nvn_module *m[2] = { NULL, NULL };
    for (int e = 0; e < 2; e++) {
        for (int i = 0; i < 32; i++)
            snprintf(key + 2 * i, 3, "%02x", 0xa0 + 0x10 * e + i);
        m[e] = nvn_module_get(key, (int)NVN_STAGE_COMPUTE, why, sizeof why);
        CHECK(m[e] != NULL);
    }
    if (!m[0] || !m[1]) {
        nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
        return;
    }
    CHECK(m[0]->id && m[1]->id && m[0]->id != m[1]->id);
    /* a module nobody used holds a handle until the idle sweep */
    nvn_module_release_idle();
    CHECK_EQ(nvn_module_live_handles(), 0u);
    /* holders share one handle; the last release destroys it, the id stays */
    VkShaderModule h = nvn_module_acquire(m[0]->id);
    CHECK(h != NULL);
    CHECK(nvn_module_acquire(m[0]->id) == h);
    CHECK_EQ(nvn_module_live_handles(), 1u);
    nvn_module_release(m[0]->id);
    CHECK_EQ(nvn_module_live_handles(), 1u);
    nvn_module_release(m[0]->id);
    CHECK_EQ(nvn_module_live_handles(), 0u);
    /* a module the table still names is made again from its SPIR-V when a pipeline needs it */
    uint64_t made = nvn_module_handles_made();
    VkSpecializationMapEntry map[1] = { { 0, 0, 4 } };
    uint32_t vals[1] = { 1 };
    VkPipeline p = nvn_pipe_compute(m[0]->id, 1, map, vals);
    CHECK(p != NULL);
    CHECK_EQ(nvn_module_handles_made(), made + 1);
    CHECK_EQ(nvn_module_live_handles(), 0u);
    /* the pipeline exists: asking again makes no module */
    CHECK(nvn_pipe_compute(m[0]->id, 1, map, vals) == p);
    CHECK_EQ(nvn_module_handles_made(), made + 1);
    CHECK_EQ(nvn_module_live_handles(), 0u);
    /* a second program leaves none live either */
    CHECK(nvn_pipe_compute(m[1]->id, 1, map, vals) != NULL);
    CHECK_EQ(nvn_module_live_handles(), 0u);
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

/** @brief The 8 bytes at offset at of path, little-endian; 0 when the file is shorter. */
static uint64_t file_u64(const char *path, long at)
{
    uint8_t b[8] = { 0 };
    FILE *f = fopen(path, "rb");
    if (f) {
        if (fseek(f, at, SEEK_SET) != 0 || fread(b, 1, 8, f) != 8)
            memset(b, 0, 8);
        fclose(f);
    }
    uint64_t v = 0;
    for (int i = 0; i < 8; i++)
        v |= (uint64_t)b[i] << (8 * i);
    return v;
}

#if defined(__linux__) && !defined(__ANDROID__)
/** @brief Read and pread calls made by this thread, including the previous counter read. */
static long long shader_syscr(void)
{
    FILE *f = fopen("/proc/thread-self/io", "r");
    if (!f)
        return -1;
    char line[128];
    long long count = -1;
    while (fgets(line, sizeof line, f) && sscanf(line, "syscr: %lld", &count) != 1) {
    }
    fclose(f);
    return count;
}

#endif

/* Count only relift's group loads. A driver may read its own disk cache on the calling thread. */
static pthread_t group_caller;
static unsigned group_reads, caller_reads;

static void track_group_read(int event, uint32_t group, VkPipelineCache cache)
{
    (void)cache;
    if (event == NVN_PIPE_GROUP_READ && group == 0xa0) {
        group_reads++;
        if (pthread_equal(group_caller, pthread_self()))
            caller_reads++;
    }
}

/**
 * A table program's pipelines go to its group's cache file (programs/<first key byte>.bin): during the warm-up the
 * group stays open and is written at its end; after it, a group a make reopened is written at a save (or after 5 s
 * idle) and stays a valid group file.
 */
TEST(nvn_pipe_a_program_keeps_its_pipelines_in_its_group_cache_file)
{
    char dir[PATH_MAX];
    CHECK(make_scratch(dir));
    CHECK(write_handle_tables(dir));
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    if (!nvn_vk_ready()) {
        CHECK(!getenv("RELIFT_VK_REQUIRE"));
        printf("  skipped: no host Vulkan device\n");
        nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
        return;
    }
    char caches[PATH_MAX + 8];
    snprintf(caches, sizeof caches, "%s/pc", dir);
    setenv("RELIFT_PIPELINE_CACHE", caches, 1);
    static const uint8_t zero_uuid[16];
    nvn_pipe_cache_uuid_for_test(zero_uuid);
    nvn_pipe_set_warmed(false);
    nvn_pipe_init();
    CHECK(nvn_draw_layouts());
    char key[65], why[256] = "";
    for (int i = 0; i < 32; i++)
        snprintf(key + 2 * i, 3, "%02x", 0xa0 + i);
    nvn_module *m = nvn_module_get(key, (int)NVN_STAGE_COMPUTE, why, sizeof why);
    CHECK(m != NULL);
    char path[PATH_MAX + 200];
    snprintf(path, sizeof path, "%s/00000000000000000000000000000000/programs/a0.bin", caches);
    VkSpecializationMapEntry map[1] = { { 0, 0, 4 } };
    uint32_t vals[1] = { 0x51 };
    CHECK(m && nvn_pipe_compute(m->id, 1, map, vals) != NULL);
    CHECK(access(path, R_OK) != 0);
    nvn_pipe_warmed();
    CHECK(access(path, R_OK) == 0);
    uint64_t magic = file_u64(path, 0), size = file_u64(path, 8 + 48 + 64);
    CHECK(!memcmp(&magic, "RLPLP002", 8));
    CHECK(size > 0);
    /* Reopen first with a saved blob, then after re-initialization with only the file. Neither open should
     * issue reads on the calling thread. The driver may return the same data after another pipeline. */
    for (uint32_t pass = 0; pass < 2; pass++) {
        if (pass)
            nvn_pipe_init();
        vals[0] = 0x52 + pass;
        group_caller = pthread_self();
        group_reads = caller_reads = 0;
        nvn_pipe_group_hook_for_test(track_group_read);
        CHECK(m && nvn_pipe_compute(m->id, 1, map, vals) != NULL);
        nvn_pipe_group_hook_for_test(NULL);
        CHECK_EQ(caller_reads, 0u);
        if (pass)
            CHECK_EQ(group_reads, 1u); /* the cold reopen actually exercised the loader */
    }
    nvn_pipe_save();
    magic = file_u64(path, 0);
    CHECK(!memcmp(&magic, "RLPLP002", 8));
    CHECK(file_u64(path, 8 + 48 + 64) >= size);
    nvn_pipe_set_warmed(false);
    unsetenv("RELIFT_PIPELINE_CACHE");
    nvn_pipe_cache_uuid_for_test(NULL);
    nftw(dir, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
}

/** @brief What the group hook saw: the destroyed caches, and an event on a cache already destroyed. */
static struct {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    bool park, parked, go, after_destroy;
    VkPipelineCache destroyed[64];
    uint32_t ndestroyed, writes;
} gh = { .lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER };

/** @brief The group hook: the first write parks until the test says go; every event checks for a destroyed cache. */
static void group_hook(int event, uint32_t group, VkPipelineCache c)
{
    (void)group;
    pthread_mutex_lock(&gh.lock);
    if (event == NVN_PIPE_GROUP_WRITE && gh.park) {
        gh.park = false;
        gh.parked = true;
        pthread_cond_broadcast(&gh.cond);
        while (!gh.go)
            pthread_cond_wait(&gh.cond, &gh.lock);
    }
    for (uint32_t i = 0; i < gh.ndestroyed; i++)
        gh.after_destroy |= gh.destroyed[i] == c;
    if (event == NVN_PIPE_GROUP_WRITE)
        gh.writes++;
    if (event == NVN_PIPE_GROUP_DESTROY && gh.ndestroyed < 64)
        gh.destroyed[gh.ndestroyed++] = c;
    pthread_mutex_unlock(&gh.lock);
}

static void *warmed_thread(void *arg)
{
    (void)arg;
    nvn_pipe_warmed();
    return NULL;
}

/**
 * @brief Two closers of one program group, the saver's and the warm-up end's, never write or destroy one cache twice:
 * the first closer takes the group's cache and writes it; a make takes the cache back meanwhile; the second closer
 * then closes the group. Before the fix the second took the same cache while the first still wrote it, and one of them
 * wrote the cache after the other destroyed it (the relift-render thread's SIGSEGV in group_close after group_write).
 */
TEST(nvn_pipe_two_closers_of_a_group_never_write_or_destroy_its_cache_twice)
{
    char dir[PATH_MAX];
    CHECK(make_scratch(dir));
    CHECK(write_handle_tables(dir));
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    if (!nvn_vk_ready()) {
        CHECK(!getenv("RELIFT_VK_REQUIRE"));
        printf("  skipped: no host Vulkan device\n");
        nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
        return;
    }
    char caches[PATH_MAX + 8];
    snprintf(caches, sizeof caches, "%s/pc", dir);
    setenv("RELIFT_PIPELINE_CACHE", caches, 1);
    static const uint8_t zero_uuid[16];
    nvn_pipe_cache_uuid_for_test(zero_uuid);
    nvn_pipe_set_warmed(false);
    nvn_pipe_init();
    CHECK(nvn_draw_layouts());
    char key[65], why[256] = "";
    for (int i = 0; i < 32; i++)
        snprintf(key + 2 * i, 3, "%02x", 0xa0 + i);
    nvn_module *m = nvn_module_get(key, (int)NVN_STAGE_COMPUTE, why, sizeof why);
    CHECK(m != NULL);
    VkSpecializationMapEntry map[1] = { { 0, 0, 4 } };
    uint32_t vals[1] = { 0x61 };
    CHECK(m && nvn_pipe_compute(m->id, 1, map, vals) != NULL);
    memset(&gh.destroyed, 0, sizeof gh.destroyed);
    gh.ndestroyed = gh.writes = 0;
    gh.parked = gh.go = gh.after_destroy = false;
    gh.park = true;
    nvn_pipe_group_hook_for_test(group_hook);
    pthread_t first, second;
    CHECK_EQ(pthread_create(&first, NULL, warmed_thread, NULL), 0);
    pthread_mutex_lock(&gh.lock);
    while (!gh.parked)
        pthread_cond_wait(&gh.cond, &gh.lock);
    pthread_mutex_unlock(&gh.lock);
    /* The first closer writes the group's cache; a make takes it back, and a second closer comes. */
    vals[0] = 0x62;
    CHECK(m && nvn_pipe_compute(m->id, 1, map, vals) != NULL);
    CHECK_EQ(pthread_create(&second, NULL, warmed_thread, NULL), 0);
    struct timespec ts = { 0, 300 * 1000 * 1000 };
    nanosleep(&ts, NULL);
    pthread_mutex_lock(&gh.lock);
    gh.go = true;
    pthread_cond_broadcast(&gh.cond);
    pthread_mutex_unlock(&gh.lock);
    pthread_join(first, NULL);
    pthread_join(second, NULL);
    nvn_pipe_group_hook_for_test(NULL);
    CHECK(!gh.after_destroy);
    CHECK(gh.ndestroyed <= 1u);
    CHECK(gh.writes >= 2);
    nvn_pipe_set_warmed(false);
    unsetenv("RELIFT_PIPELINE_CACHE");
    nvn_pipe_cache_uuid_for_test(NULL);
    nftw(dir, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
}

/** A vertex program that reads a vec4 from a storage buffer at set 1 binding 64 (the translation's slot array). */
static const uint32_t slot_vertex[] = {
    0x07230203u, 0x00010300u, 0x00070000u, 0x00000012u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0003000eu,
    0x00000000u, 0x00000001u, 0x0006000fu, 0x00000000u, 0x00000001u, 0x6e69616du, 0x00000000u, 0x00000002u,
    0x00040047u, 0x00000002u, 0x0000000bu, 0x00000000u, 0x00040047u, 0x00000003u, 0x00000006u, 0x00000010u,
    0x00030047u, 0x00000004u, 0x00000002u, 0x00050048u, 0x00000004u, 0x00000000u, 0x00000023u, 0x00000000u,
    0x00040047u, 0x00000005u, 0x00000022u, 0x00000001u, 0x00040047u, 0x00000005u, 0x00000021u, 0x00000040u,
    0x00020013u, 0x00000006u, 0x00030021u, 0x00000007u, 0x00000006u, 0x00030016u, 0x00000008u, 0x00000020u,
    0x00040017u, 0x00000009u, 0x00000008u, 0x00000004u, 0x00040015u, 0x0000000au, 0x00000020u, 0x00000000u,
    0x0003001du, 0x00000003u, 0x00000009u, 0x0003001eu, 0x00000004u, 0x00000003u, 0x00040020u, 0x0000000bu,
    0x0000000cu, 0x00000004u, 0x0004003bu, 0x0000000bu, 0x00000005u, 0x0000000cu, 0x00040020u, 0x0000000cu,
    0x0000000cu, 0x00000009u, 0x00040020u, 0x0000000du, 0x00000003u, 0x00000009u, 0x0004003bu, 0x0000000du,
    0x00000002u, 0x00000003u, 0x0004002bu, 0x0000000au, 0x0000000eu, 0x00000000u, 0x00050036u, 0x00000006u,
    0x00000001u, 0x00000000u, 0x00000007u, 0x000200f8u, 0x0000000fu, 0x00060041u, 0x0000000cu, 0x00000010u,
    0x00000005u, 0x0000000eu, 0x0000000eu, 0x0004003du, 0x00000009u, 0x00000011u, 0x00000010u, 0x0003003eu,
    0x00000002u, 0x00000011u, 0x000100fdu, 0x00010038u,
};

/**
 * A fragment program with a flat input at location 0, a smooth one at 1, and gl_PrimitiveID (glslc -O):
 * `o = f + s + vec4(float(gl_PrimitiveID));`
 */
static const uint32_t flat_primid_fragment[] = {
    0x07230203u, 0x00010600u, 0x000d000bu, 0x00000017u, 0x00000000u, 0x00020011u, 0x00000001u, 0x00020011u,
    0x00000002u, 0x0006000bu, 0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu,
    0x00000000u, 0x00000001u, 0x0009000fu, 0x00000004u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00000009u,
    0x0000000bu, 0x0000000du, 0x00000012u, 0x00030010u, 0x00000004u, 0x00000007u, 0x00040047u, 0x00000009u,
    0x0000001eu, 0x00000000u, 0x00030047u, 0x0000000bu, 0x0000000eu, 0x00040047u, 0x0000000bu, 0x0000001eu,
    0x00000000u, 0x00040047u, 0x0000000du, 0x0000001eu, 0x00000001u, 0x00040047u, 0x00000012u, 0x0000000bu,
    0x00000007u, 0x00030047u, 0x00000012u, 0x0000000eu, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u,
    0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000004u,
    0x00040020u, 0x00000008u, 0x00000003u, 0x00000007u, 0x0004003bu, 0x00000008u, 0x00000009u, 0x00000003u,
    0x00040020u, 0x0000000au, 0x00000001u, 0x00000007u, 0x0004003bu, 0x0000000au, 0x0000000bu, 0x00000001u,
    0x0004003bu, 0x0000000au, 0x0000000du, 0x00000001u, 0x00040015u, 0x00000010u, 0x00000020u, 0x00000001u,
    0x00040020u, 0x00000011u, 0x00000001u, 0x00000010u, 0x0004003bu, 0x00000011u, 0x00000012u, 0x00000001u,
    0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003du,
    0x00000007u, 0x0000000cu, 0x0000000bu, 0x0004003du, 0x00000007u, 0x0000000eu, 0x0000000du, 0x00050081u,
    0x00000007u, 0x0000000fu, 0x0000000cu, 0x0000000eu, 0x0004003du, 0x00000010u, 0x00000013u, 0x00000012u,
    0x0004006fu, 0x00000006u, 0x00000014u, 0x00000013u, 0x00070050u, 0x00000007u, 0x00000015u, 0x00000014u,
    0x00000014u, 0x00000014u, 0x00000014u, 0x00050081u, 0x00000007u, 0x00000016u, 0x0000000fu, 0x00000015u,
    0x0003003eu, 0x00000009u, 0x00000016u, 0x000100fdu, 0x00010038u,
};

/** A fragment program with only a smooth input at location 1 (glslc -O): `o = s;` */
static const uint32_t smooth_fragment[] = {
    0x07230203u, 0x00010600u, 0x000d000bu, 0x0000000du, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0007000fu, 0x00000004u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00000009u, 0x0000000bu, 0x00030010u,
    0x00000004u, 0x00000007u, 0x00040047u, 0x00000009u, 0x0000001eu, 0x00000000u, 0x00040047u, 0x0000000bu,
    0x0000001eu, 0x00000001u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u,
    0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000004u, 0x00040020u, 0x00000008u,
    0x00000003u, 0x00000007u, 0x0004003bu, 0x00000008u, 0x00000009u, 0x00000003u, 0x00040020u, 0x0000000au,
    0x00000001u, 0x00000007u, 0x0004003bu, 0x0000000au, 0x0000000bu, 0x00000001u, 0x00050036u, 0x00000002u,
    0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003du, 0x00000007u, 0x0000000cu,
    0x0000000bu, 0x0003003eu, 0x00000009u, 0x0000000cu, 0x000100fdu, 0x00010038u,
};

/** A geometry program that writes Layer 1 and emits one point (written with spirv-as). */
static const uint32_t layer_geometry[] = {
    0x07230203u, 0x00010000u, 0x00070000u, 0x00000009u, 0x00000000u, 0x00020011u, 0x00000002u, 0x0003000eu,
    0x00000000u, 0x00000001u, 0x0006000fu, 0x00000003u, 0x00000001u, 0x6e69616du, 0x00000000u, 0x00000002u,
    0x00030010u, 0x00000001u, 0x00000016u, 0x00040010u, 0x00000001u, 0x00000000u, 0x00000001u, 0x00030010u,
    0x00000001u, 0x0000001bu, 0x00040010u, 0x00000001u, 0x0000001au, 0x00000001u, 0x00040047u, 0x00000002u,
    0x0000000bu, 0x00000009u, 0x00020013u, 0x00000003u, 0x00030021u, 0x00000004u, 0x00000003u, 0x00040015u,
    0x00000005u, 0x00000020u, 0x00000001u, 0x00040020u, 0x00000006u, 0x00000003u, 0x00000005u, 0x0004003bu,
    0x00000006u, 0x00000002u, 0x00000003u, 0x0004002bu, 0x00000005u, 0x00000007u, 0x00000001u, 0x00050036u,
    0x00000003u, 0x00000001u, 0x00000000u, 0x00000004u, 0x000200f8u, 0x00000008u, 0x0003003eu, 0x00000002u,
    0x00000007u, 0x000100dau, 0x000100fdu, 0x00010038u,
};

/**
 * Writes dir/table.rlspv holding the program words (bytes long, 256 to 65791) under the key key0, key0 + 1, ...,
 * with an empty dir/table.rlspi entry.
 */
static bool write_one_table(const char *dir, const uint32_t *words, size_t bytes, uint8_t key0)
{
    size_t frame_n = 4 + 3 + 3 + bytes;
    uint8_t *frame = calloc(1, frame_n), *spv = calloc(1, 12 + 48 + frame_n);
    uint8_t spi[12 + 40];
    if (!frame || !spv) {
        free(frame);
        free(spv);
        return false;
    }
    memcpy(frame, (const uint8_t[]){ 0x28, 0xb5, 0x2f, 0xfd, 0x60 }, 5);
    put_le(frame + 5, bytes - 256, 2);
    put_le(frame + 7, (bytes << 3) | 1, 3);
    memcpy(frame + 10, words, bytes);
    memset(spi, 0, sizeof spi);
    memcpy(spv, "RLSPV002", 8);
    put_le(spv + 8, 1, 4);
    memcpy(spi, "RLSPI006", 8);
    put_le(spi + 8, 1, 4);
    for (int i = 0; i < 32; i++)
        spv[12 + i] = spi[12 + i] = (uint8_t)(key0 + i);
    put_le(spv + 12 + 32, 12 + 48, 8);
    put_le(spv + 12 + 40, frame_n, 4);
    put_le(spv + 12 + 44, bytes / 4, 4);
    memcpy(spv + 12 + 48, frame, frame_n);
    free(frame);
    bool ok = true;
    const struct { const char *name; const uint8_t *bytes; size_t n; } files[2] = {
        { "table.rlspv", spv, 12 + 48 + frame_n }, { "table.rlspi", spi, sizeof spi } };
    for (int i = 0; i < 2; i++) {
        char path[PATH_MAX + 16];
        snprintf(path, sizeof path, "%s/%s", dir, files[i].name);
        FILE *f = fopen(path, "wb");
        if (!f) {
            ok = false;
            continue;
        }
        ok = fwrite(files[i].bytes, 1, files[i].n, f) == files[i].n && ok;
        ok = fclose(f) == 0 && ok;
    }
    free(spv);
    return ok;
}

#if defined(__linux__) && !defined(__ANDROID__)
TEST(nvn_first_shader_use_does_not_read_the_open_table_from_disk)
{
    char dir[PATH_MAX], key[65];
    CHECK(make_scratch(dir));
    uint32_t words[16384] = { 0x07230203, 0x00010000, 0, 1 };
    CHECK(write_one_table(dir, words, sizeof words, 0xd0));
    setenv("RELIFT_NVN_TABLES", dir, 1);
    CHECK_EQ(nvn_shader_count(), 1u);
    CHECK(nvn_shader_key_at(0, key));
    size_t n = 0;
    long long a = shader_syscr(), b = shader_syscr();
    uint32_t *out = nvn_shader_spirv(key, &n);
    long long c = shader_syscr();
    CHECK(a >= 0 && b > a);
    CHECK_EQ(c - b, b - a);
    CHECK(out && n == sizeof words / 4 && !memcmp(out, words, sizeof words));
    free(out);
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}
#endif

/** Whether words (n of them) put a variable at set 1 binding b. */
static bool binds_at(const uint32_t *w, size_t n, uint32_t b)
{
    for (size_t i = 5; i + 3 < n && (w[i] >> 16); i += w[i] >> 16)
        if ((w[i] & 0xffff) == 71 && w[i + 2] == 33 && w[i + 3] == b)
            return true;
    return false;
}

TEST(nvn_storage_slot_arrays_of_every_stage_are_their_own)
{
    for (uint32_t s = 0; s < NVN_STAGES; s++) {
        CHECK(nvn_slot_binding(s) >= DRIVER_BINDINGS * NVN_STAGES);
        CHECK(nvn_slot_binding(s) < NVN_COMPUTE_BASE_TABLE_BINDING);
        for (uint32_t t = 0; t < s; t++)
            CHECK(nvn_slot_binding(s) != nvn_slot_binding(t));
    }
    CHECK(binds_at(slot_vertex, sizeof slot_vertex / 4, NVN_SLOT_BINDING_BASE));
    char dir[PATH_MAX];
    CHECK(make_scratch(dir));
    CHECK(write_one_table(dir, slot_vertex, sizeof slot_vertex, 0xd0));
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    if (!nvn_vk_ready()) {
        CHECK(!getenv("RELIFT_VK_REQUIRE"));
        printf("  skipped: no host Vulkan device\n");
        nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
        return;
    }
    char key[65], why[256] = "";
    for (int i = 0; i < 32; i++)
        snprintf(key + 2 * i, 3, "%02x", 0xd0 + i);
    nvn_module *m = nvn_module_get(key, 1, why, sizeof why);
    if (!m)
        printf("  %s\n", why);
    CHECK(m != NULL);
    if (m) {
        CHECK(m->slot_array);
        CHECK_EQ(m->storage_slots, 0u);
        CHECK_EQ(m->driver, 0u);
        CHECK(!m->other_sets);
    }
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_a_compute_base_binding_becomes_a_slot_of_the_compute_layout)
{
    uint32_t words[sizeof slot_vertex / 4];
    memcpy(words, slot_vertex, sizeof words);
    bool moved = false;
    for (size_t i = 5; i + 3 < sizeof words / 4; i += words[i] >> 16)
        if ((words[i] & 0xffff) == 71 && words[i + 2] == 33 && words[i + 3] == NVN_SLOT_BINDING_BASE) {
            words[i + 3] = NVN_COMPUTE_BASE_BINDING + 0x1b8 / 8;
            moved = true;
        }
    CHECK(moved);
    char dir[PATH_MAX];
    CHECK(make_scratch(dir));
    CHECK(write_one_table(dir, words, sizeof words, 0xe0));
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    if (!nvn_vk_ready()) {
        CHECK(!getenv("RELIFT_VK_REQUIRE"));
        printf("  skipped: no host Vulkan device\n");
        nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
        return;
    }
    char key[65], why[256] = "";
    for (int i = 0; i < 32; i++)
        snprintf(key + 2 * i, 3, "%02x", 0xe0 + i);
    nvn_module *m = nvn_module_get(key, (int)NVN_STAGE_COMPUTE, why, sizeof why);
    if (!m)
        printf("  %s\n", why);
    CHECK(m != NULL);
    if (m) {
        CHECK_EQ(m->ncbase, 1u);
        CHECK_EQ(m->cbase[0], 0x1b8u);
        CHECK_EQ(m->storage_slots, 0u);
        CHECK(!m->other_sets);
        CHECK_EQ(m->driver, 0u);
    }
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_pool_pieces_reach_each_address_at_its_byte)
{
    /* spans: one unaligned in its buffer, one past the range, one small; the buffers' bytes are guest bytes */
    nvn_span sp[3] = {
        { 0xe1b47b0000ull, 0x29000, 0x1000040, (void *)1, 0x1000000 },
        { 0xe100000000ull, 300ull << 20, 0x4000000, (void *)2, 0x4000000 },
        { 0xe0a9010540ull, 0x40, 0x200540, (void *)3, 0x200000 },
    };
    nvn_pool_piece pc[16];
    uint32_t dropped, n = nvn_pool_pieces(sp, 3, 128u << 20, 64, pc, 16, &dropped);
    CHECK_EQ(dropped, 0u);
    CHECK_EQ(n, 5u);
    for (uint32_t k = 1; k < n; k++)
        CHECK(pc[k - 1].gpu < pc[k].gpu);
    for (uint32_t k = 0; k < n; k++) {
        CHECK(pc[k].size <= 128u << 20);
        CHECK_EQ(pc[k].off % 64, 0u);
    }
    /* every byte of every span: the last piece starting at or below it holds it, at the span's own byte */
    for (uint32_t i = 0; i < 3; i++)
        for (uint64_t at = 0; at < sp[i].size; at += sp[i].size / 97 + 1) {
            uint64_t a = sp[i].gpu + at;
            int32_t found = -1;
            for (uint32_t k = 0; k < n; k++)
                if (pc[k].gpu <= a)
                    found = (int32_t)k;
            CHECK(found >= 0);
            if (found < 0)
                continue;
            const nvn_pool_piece *p = &pc[found];
            CHECK(a - p->gpu < p->size);
            CHECK(p->buf == sp[i].buf);
            CHECK_EQ(p->off + (a - p->gpu), sp[i].memory - sp[i].base + at);
        }
    uint32_t few = nvn_pool_pieces(sp, 3, 128u << 20, 64, pc, 2, &dropped);
    CHECK_EQ(few, 2u);
    CHECK(dropped > 0);
}

/** @brief Memory properties: heap 0 device-local of vram bytes, heap 1 system memory; types as an RTX 3090 lists them,
 * with the host-mappable device-local type 5 on heap 0 when bar. */
static VkPhysicalDeviceMemoryProperties discrete(uint64_t vram, bool bar)
{
    VkPhysicalDeviceMemoryProperties mp = { 0 };
    mp.memoryHeapCount = 2;
    mp.memoryHeaps[0] = (VkMemoryHeap){ vram, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT };
    mp.memoryHeaps[1] = (VkMemoryHeap){ 64ull << 30, 0 };
    const VkMemoryPropertyFlags vis = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    mp.memoryTypeCount = bar ? 6 : 5;
    mp.memoryTypes[0] = (VkMemoryType){ 0, 1 };
    mp.memoryTypes[1] = (VkMemoryType){ VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0 };
    mp.memoryTypes[2] = (VkMemoryType){ VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0 };
    mp.memoryTypes[3] = (VkMemoryType){ vis, 1 };
    mp.memoryTypes[4] = (VkMemoryType){ vis | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 1 };
    mp.memoryTypes[5] = (VkMemoryType){ vis | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0 };
    return mp;
}

TEST(nvn_the_upload_arena_and_pool_table_live_in_vram_behind_a_resizable_bar)
{
    /* A discrete GPU with a full resizable BAR: the 64 MiB arena and the pool table go to its host-mappable VRAM, so
     * translated programs read banks and the pool table without a bus round trip per cold line. */
    VkPhysicalDeviceMemoryProperties mp = discrete(24ull << 30, true);
    CHECK_EQ(nvn_vk_gpu_staging_type(&mp, 0x3f, 64ull << 20), 5);
    /* a type the buffer cannot use */
    CHECK_EQ(nvn_vk_gpu_staging_type(&mp, 0x1f, 64ull << 20), -1);
    /* no host-mappable VRAM, or only a 256 MiB BAR (not exhausted): host memory */
    mp = discrete(24ull << 30, false);
    CHECK_EQ(nvn_vk_gpu_staging_type(&mp, 0x3f, 64ull << 20), -1);
    mp = discrete(24ull << 30, true);
    mp.memoryHeapCount = 3;
    mp.memoryHeaps[2] = (VkMemoryHeap){ 256ull << 20, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT };
    mp.memoryTypes[5].heapIndex = 2;
    CHECK_EQ(nvn_vk_gpu_staging_type(&mp, 0x3f, 64ull << 20), -1);
    /* a buffer over 1/16 of the BAR heap */
    mp = discrete(4ull << 30, true);
    CHECK_EQ(nvn_vk_gpu_staging_type(&mp, 0x3f, 512ull << 20), -1);
    CHECK_EQ(nvn_vk_gpu_staging_type(&mp, 0x3f, 64ull << 20), 5);
    /* unified memory (one device-local heap, every type on it): nothing to gain, host type kept */
    VkPhysicalDeviceMemoryProperties um = { 0 };
    um.memoryHeapCount = 1;
    um.memoryHeaps[0] = (VkMemoryHeap){ 16ull << 30, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT };
    um.memoryTypeCount = 1;
    um.memoryTypes[0] = (VkMemoryType){ VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                        0 };
    CHECK_EQ(nvn_vk_gpu_staging_type(&um, 1, 64ull << 20), -1);
}

#define index_lookup nvn_pool_index_lookup

TEST(nvn_pool_index_counts_boundary_starts_before_splitting_a_unit)
{
    const uint64_t gb = 1ull << NVN_POOL_TOP_SHIFT, region = 1ull << NVN_POOL_REGION_SHIFT;
    const uint64_t high = gb << NVN_POOL_TOP_BITS;
    const uint64_t address[] = { 0, 0, gb - 1, gb, gb + 1, gb + region - 1, gb + region, high - 1, high, high + 1 };
    enum { N = sizeof address / sizeof *address, TOP = 1u << NVN_POOL_TOP_BITS,
           MID = 1u << (NVN_POOL_TOP_SHIFT - NVN_POOL_REGION_SHIFT),
           LOW = 1u << (NVN_POOL_REGION_SHIFT - NVN_POOL_CHUNK_SHIFT),
           FIRST = NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * N };
    nvn_pool_piece pc[N];
    uint32_t w[FIRST + TOP + MID + LOW];
    for (unsigned i = 0; i < N; i++)
        pc[i] = (nvn_pool_piece){ address[i], 1, 0, NULL, i };
    /* The first unit has only one interior start. Spend the sole child table on the second. */
    for (unsigned room = TOP; room <= TOP + MID + LOW; room += room == TOP ? MID : LOW) {
        CHECK_EQ(nvn_pool_table_words(w, pc, N, N, room), room);
        CHECK_EQ(w[FIRST], 2u);
        CHECK_EQ(w[3], N - 2u);
        if (room > TOP)
            CHECK_EQ(w[FIRST + 1], (1u << 31) | (FIRST + TOP));
        for (unsigned i = 0; i < N; i++) {
            uint32_t want = i + 1;
            while (want < N && address[want] == address[i])
                want++;
            CHECK_EQ(index_lookup(w, address[i], NULL), want);
        }
    }
}

TEST(nvn_the_pool_index_finds_the_piece_a_binary_search_finds_in_a_few_steps)
{
    /* Ocarina's layout: imported pools of 8 KiB to 88 MiB from 0x8000000 to 0x10a7..., several starting in one 64 KiB,
     * and pools moved to device memory at 0xe1... (above 512 GiB), many small ones next to each other */
    enum { N = 2048 };
    static uint64_t starts[N];
    uint32_t n = 0;
    starts[n++] = 0x8000000ull;
    for (uint64_t a = 0x1042f80000ull; n < 1200; a += 0x2000 + (n % 7) * 0x40000)
        starts[n++] = a;
    starts[n++] = 0x10a762dd00ull;
    for (uint64_t a = 0xe0a9010540ull; n < 1700; a += 0x2000)
        starts[n++] = a; /* 8 KiB pools back to back: 8 start in each 64 KiB */
    for (uint64_t a = 0xe16e760000ull; n < N; a += 0x10000 * (1 + n % 3))
        starts[n++] = a;
    nvn_pool_piece *pc = calloc(N, sizeof *pc);
    CHECK(pc != NULL);
    if (!pc)
        return;
    for (uint32_t k = 0; k < n; k++)
        pc[k] = (nvn_pool_piece){ starts[k], 0x2000, 0, NULL, k };
    uint32_t first = NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * N;
    uint32_t *w = calloc(first + NVN_POOL_INDEX_WORDS, 4);
    CHECK(w != NULL);
    if (!w) {
        free(pc);
        return;
    }
    w[0] = n;
    for (uint32_t k = 0; k < n; k++) {
        w[NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * k] = (uint32_t)starts[k];
        w[NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * k + 1] = (uint32_t)(starts[k] >> 32);
    }
    uint32_t used = nvn_pool_index(w, pc, n, first, NVN_POOL_INDEX_WORDS);
    CHECK(used > 0 && used <= NVN_POOL_INDEX_WORDS);
    /* the count-on step reads at most the pieces starting in the address's 64 KiB, plus the one that ends it: 9 here */
    uint32_t worst = 0;
    for (uint32_t k = 0; k < n; k++) {
        const uint64_t probe[] = { starts[k], starts[k] - 1, starts[k] + 0x1000, starts[k] + 0x1fff };
        for (uint32_t i = 0; i < 4; i++) {
            uint32_t want = 0, counted;
            while (want < n && starts[want] <= probe[i])
                want++;
            CHECK_EQ(index_lookup(w, probe[i], &counted), want);
            worst = counted > worst ? counted : worst;
        }
    }
    const uint64_t outside[] = { 0, 0x2000000000ull, 0x7fffffffff000ull, 0xffffffffffffffffull };
    for (uint32_t i = 0; i < 4; i++) {
        uint32_t want = 0, counted;
        while (want < n && starts[want] <= outside[i])
            want++;
        CHECK_EQ(index_lookup(w, outside[i], &counted), want);
        worst = counted > worst ? counted : worst;
    }
    CHECK(worst <= 9);
    free(w);
    free(pc);
}

/**
 * @brief The slot search a graphics program made for an address no route takes, before the pool index replaced it
 * (gpus/nv translate/mem/slots.rs, slot_search until 2026-12-08): the last of the 16 slots (base, size) whose base is
 * at or below a with a less than size past it, or -1.
 */
static int32_t slot_search_twin(const uint64_t base[16], const uint64_t size[16], uint64_t a)
{
    int32_t r = -1;
    for (int32_t k = 0; k < 16; k++)
        if (a >= base[k] && a - base[k] < size[k])
            r = k;
    return r;
}

/**
 * @brief Where an access reaches through the pool table w over pieces pc: the piece's buffer and byte, or false for an
 * address in no piece (the buffer device address).
 */
static bool pool_reach(const uint32_t *w, const nvn_pool_piece *pc, uint64_t a, void **buf, uint64_t *off,
                       uint32_t *counted)
{
    uint32_t idx = nvn_pool_index_lookup(w, a, counted);
    if (!idx || a - pc[idx - 1].gpu >= pc[idx - 1].size)
        return false;
    *buf = pc[idx - 1].buf;
    *off = pc[idx - 1].off + (a - pc[idx - 1].gpu);
    return true;
}

/**
 * @brief Checks every slot boundary of the 16 slots (base, size, each a range of one span of sp) and the addresses
 * just outside them and outside every span: the pool index reaches the byte the slot search's descriptor reached
 * (the span's buffer at the slot's byte), and a slot miss gets the pool answer, as it did before. Returns the most
 * pieces a lookup counted.
 */
static uint32_t check_slots_against_index(const uint32_t *w, const nvn_pool_piece *pc, const nvn_span *sp,
                                          uint32_t nsp, const uint64_t base[16], const uint64_t size[16],
                                          const uint64_t *extra, uint32_t nextra, uint32_t *bad)
{
    uint32_t worst = 0;
    for (uint32_t k = 0; k < 16 + nextra; k++) {
        uint64_t probe[6];
        uint32_t np = 0;
        if (k < 16) {
            if (!size[k])
                continue;
            probe[np++] = base[k];
            probe[np++] = base[k] + size[k] - 1;
            probe[np++] = base[k] + size[k] / 2;
            probe[np++] = base[k] - 1;
            probe[np++] = base[k] + size[k];
        } else {
            probe[np++] = extra[k - 16];
        }
        for (uint32_t i = 0; i < np; i++) {
            uint64_t a = probe[i];
            void *pb = NULL, *sb = NULL;
            uint64_t po = 0, so = 0;
            uint32_t counted;
            bool pool = pool_reach(w, pc, a, &pb, &po, &counted);
            worst = counted > worst ? counted : worst;
            int32_t s = slot_search_twin(base, size, a);
            if (s >= 0) {
                /* the slot's descriptor: its span's buffer from the slot's first byte (nvn_draw_pool_span) */
                const nvn_span *owner = NULL;
                for (uint32_t j = 0; j < nsp; j++)
                    if (base[s] >= sp[j].gpu && base[s] - sp[j].gpu + size[s] <= sp[j].size)
                        owner = &sp[j];
                if (!owner) {
                    (*bad)++;
                    continue;
                }
                sb = owner->buf;
                so = owner->memory - owner->base + (base[s] - owner->gpu) + (a - base[s]);
                if (!pool || pb != sb || po != so)
                    (*bad)++;
            } else {
                /* a slot miss searched the pools: the same lookup */
                uint32_t idx = 0;
                while (idx < w[0] && pc[idx].gpu <= a)
                    idx++;
                bool want = idx && a - pc[idx - 1].gpu < pc[idx - 1].size;
                if (pool != want || (want && (pb != pc[idx - 1].buf || po != pc[idx - 1].off + (a - pc[idx - 1].gpu))))
                    (*bad)++;
            }
        }
    }
    return worst;
}

/**
 * Accesses no route takes go through the pool index instead of a scan of the stage's 16 storage slots: on Ocarina's
 * pool layout, with slots at the starts, ends and middles of pools, two slots overlapping (the scan took the later
 * one) and slots sharing a pool, the index reaches the byte each slot's descriptor reached at every slot boundary, the
 * pool answer just outside them, no pool outside every pool, and counts at most 9 pieces a lookup; without the index's
 * lower levels the count exceeds that.
 */
TEST(nvn_the_pool_index_reaches_the_byte_the_storage_slot_search_reached)
{
    enum { N = 1600 };
    static nvn_span sp[N];
    uint32_t n = 0;
    /* imported pools of Ocarina: one at 0x8000000, many from 0x1042f80000, 8 KiB pools back to back above 512 GiB */
    sp[n] = (nvn_span){ 0x8000000ull, 0x5800000, 0x8000000ull, (void *)(uintptr_t)(n + 1), 0x8000000ull };
    n++;
    for (uint64_t a = 0x1042f80000ull; n < 900; a += 0x2000 + (n % 7) * 0x40000, n++)
        sp[n] = (nvn_span){ a, 0x2000 + (n % 7) * 0x40000 - 0x40 * (n % 3), 0x400000000ull + a, (void *)(uintptr_t)(n + 1),
                            0x400000000ull + a - 0x40 * (n % 5) };
    for (uint64_t a = 0xe0a9010540ull; n < 1300; a += 0x2000, n++)
        sp[n] = (nvn_span){ a, 0x2000, 0x900000000ull + a, (void *)(uintptr_t)(n + 1), 0x900000000ull + a - 0x540 };
    for (uint64_t a = 0xe16e760000ull; n < N; a += 0x10000 * (1 + n % 3), n++)
        sp[n] = (nvn_span){ a, 0x10000, 0xa00000000ull + a, (void *)(uintptr_t)(n + 1), 0xa00000000ull + a };
    nvn_pool_piece *pc = calloc(2 * N, sizeof *pc);
    uint32_t first = NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * 2 * N;
    uint32_t *w = calloc(first + NVN_POOL_INDEX_WORDS, 4);
    CHECK(pc && w);
    if (!pc || !w) {
        free(pc);
        free(w);
        return;
    }
    uint32_t dropped, np = nvn_pool_pieces(sp, n, 128u << 20, 64, pc, 2 * N, &dropped);
    CHECK_EQ(dropped, 0u);
    CHECK(nvn_pool_table_words(w, pc, np, 2 * N, NVN_POOL_INDEX_WORDS) > 0);
    const uint64_t outside[] = { 0, 0x7fffff, 0x2000000000ull, 0xe0a9010540ull - 1, 0x7fffffffff000ull,
                                 0xffffffffffffffffull };
    uint32_t bad = 0, worst = 0;
    /* slot sets: each slot a range of one pool, as nvn_draw_pool_span requires of a slot a program reaches */
    for (uint32_t set = 0; set < 64; set++) {
        uint64_t base[16] = { 0 }, size[16] = { 0 };
        for (uint32_t k = 0; k < 16; k++) {
            const nvn_span *s = &sp[(set * 37 + k * 101) % n];
            uint64_t cut = (k % 4 == 0) ? 0 : (k % 4 == 1) ? s->size / 2 : 0x40;
            base[k] = s->gpu + (k % 4 == 3 ? 0 : cut & ~0xfull);
            size[k] = k % 4 == 2 ? s->size - (base[k] - s->gpu) : (s->size - (base[k] - s->gpu)) / 2 + 1;
        }
        /* overlapping slots (the scan's last-k rule) and an empty slot */
        base[14] = base[13] + 0x10;
        size[14] = size[13] > 0x20 ? size[13] - 0x10 : size[13];
        if (base[14] + size[14] > base[13] + size[13])
            size[14] = base[13] + size[13] - base[14];
        size[15] = set % 2 ? 0 : size[15];
        uint32_t c = check_slots_against_index(w, pc, sp, n, base, size, outside, 6, &bad);
        worst = c > worst ? c : worst;
    }
    CHECK_EQ(bad, 0u);
    CHECK(worst <= 9);
    /* the bound needs the index's lower levels: with only the 1 GiB level a lookup counts on through hundreds */
    uint32_t *w1 = calloc(first + (1u << NVN_POOL_TOP_BITS), 4);
    CHECK(w1 != NULL);
    if (w1) {
        nvn_pool_table_words(w1, pc, np, 2 * N, 1u << NVN_POOL_TOP_BITS);
        uint32_t c1, most = 0;
        for (uint32_t k = 0; k < np; k += 7) {
            nvn_pool_index_lookup(w1, pc[k].gpu + 1, &c1);
            most = c1 > most ? c1 : most;
        }
        CHECK(most > 9);
        free(w1);
    }
    free(w);
    free(pc);
}

/** @brief The search's answer for a among the np pieces pc (sorted): the piece (+1) the search finds, 0 for none. */
static uint32_t pt_search(const nvn_pool_piece *pc, uint32_t np, uint64_t a)
{
    uint32_t lo = 0, hi = np;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (pc[mid].gpu <= a)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo && a - pc[lo - 1].gpu < pc[lo - 1].size ? lo : 0;
}

/** @brief Whether the page table w answers at a exactly as the search of the np pieces pc does; counts hits. */
static bool pt_exact(const uint32_t *w, const nvn_pool_piece *pc, uint32_t np, uint64_t a, uint32_t *hits)
{
    uint32_t piece = 0, off = 0, want = pt_search(pc, np, a);
    nvn_page_answer r = nvn_pool_page_lookup(w, a, &piece, &off);
    if (r == NVN_PAGE_HIT) {
        (*hits)++;
        return want && piece == pc[want - 1].slot && off == (uint32_t)(a - pc[want - 1].gpu);
    }
    return !want;
}

/** @brief Probes the np pieces pc in w: every 4 KiB of each (at most 4096 steps a piece) and bytes around its edges. */
static uint32_t pt_probe(const uint32_t *w, const nvn_pool_piece *pc, uint32_t np, uint32_t *hits)
{
    uint32_t bad = 0;
    for (uint32_t k = 0; k < np; k++) {
        uint64_t s0 = pc[k].gpu, z = pc[k].gpu + pc[k].size;
        static const int64_t around[] = { -4097, -4096, -65, -64, -17, -16, -2, -1, 0, 1, 15, 16, 63, 64, 4095, 4096 };
        for (uint32_t i = 0; i < sizeof around / sizeof *around; i++) {
            bad += !pt_exact(w, pc, np, s0 + (uint64_t)around[i], hits);
            bad += !pt_exact(w, pc, np, z + (uint64_t)around[i], hits);
        }
        uint64_t step = pc[k].size / 4096 > 0x1000 ? pc[k].size / 4096 : 0x1000;
        for (uint64_t a = s0; a < z; a += step)
            bad += !pt_exact(w, pc, np, a + (a / step) % 61, hits);
    }
    /* outside every unit, unmapped units, past the 43 bits, the top of the address space */
    const uint64_t outside[] = { 0, 0x7fffff, 0x2000000000ull, 0x7ffffffffffull, 0x80000000000ull, 0x7fffffffff000ull,
                                 0xffffffffffffffffull };
    for (uint32_t i = 0; i < sizeof outside / sizeof *outside; i++)
        bad += !pt_exact(w, pc, np, outside[i], hits);
    return bad;
}

/**
 * The page table is complete and answers exactly as the pool search does: on Ocarina's pool layout (pools at 128 MiB,
 * from 0x1042f80000 and 8 KiB pools back to back above 512 GiB, pieces cut at 128 MiB inside one pool, starts 64 bytes
 * apart) plus pools starting 1, 2 and 16 bytes apart and two at the same address, every probed address (every 4 KiB of
 * every piece, the bytes around each piece's first and last byte, every byte of the close starts, unmapped units and
 * addresses past the 43 bits) gets the piece and byte the search gets, or no piece where the search finds none; no
 * address is left to a search, and the table fits its room.
 */
TEST(nvn_the_page_table_answers_exactly_as_the_pool_search_does)
{
    enum { N = 1610, CAP = 2 * N };
    static nvn_span sp[N];
    uint32_t n = 0;
    sp[n] = (nvn_span){ 0x8000000ull, 0x15800000, 0x8000000ull, (void *)(uintptr_t)(n + 1), 0x8000000ull };
    n++;
    for (uint64_t a = 0x1042f80000ull; n < 900; a += 0x2000 + (n % 7) * 0x40000, n++)
        sp[n] = (nvn_span){ a, 0x2000 + (n % 7) * 0x40000 - 0x40 * (n % 3), 0x400000000ull + a, (void *)(uintptr_t)(n + 1),
                            0x400000000ull + a - 0x40 * (n % 5) };
    for (uint64_t a = 0xe0a9010540ull; n < 1300; a += 0x2000, n++)
        sp[n] = (nvn_span){ a, 0x2000, 0x900000000ull + a, (void *)(uintptr_t)(n + 1), 0x900000000ull + a - 0x540 };
    for (uint64_t a = 0xe16e760000ull; n < N - 10; a += 0x10000 * (1 + n % 3), n++)
        sp[n] = (nvn_span){ a, 0x10000 * (1 + n % 2), 0xa00000000ull + a, (void *)(uintptr_t)(n + 1),
                            0xa00000000ull + a };
    /* close starts: 1, 2 and 16 bytes apart, two at one address, a zero-size piece, one inside another */
    static const uint64_t close[10][2] = { { 0x3000000000ull, 0x40 }, { 0x3000000001ull, 0x3 },
                                           { 0x3000000003ull, 0x100 }, { 0x3000000013ull, 0x1 },
                                           { 0x3000000013ull, 0x20 }, { 0x3000000040ull, 0 },
                                           { 0x3000000050ull, 0x2000 }, { 0x3000000060ull, 0x10 },
                                           { 0x30000fff00ull, 0x300 }, { 0x3000100000ull, 0x100000 } };
    for (uint32_t i = 0; i < 10; i++, n++)
        sp[n] = (nvn_span){ close[i][0], close[i][1], 0xc00000000ull + close[i][0], (void *)(uintptr_t)(n + 1),
                            0xc00000000ull + close[i][0] };
    nvn_pool_piece *pc = calloc(CAP, sizeof *pc);
    uint32_t first = NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * CAP;
    uint32_t *w = calloc(first + NVN_POOL_INDEX_WORDS + NVN_POOL_PAGE_WORDS, 4);
    nvn_pool_pt *st = calloc(1, sizeof *st);
    CHECK(pc && w && st);
    if (!pc || !w || !st) {
        free(pc);
        free(w);
        free(st);
        return;
    }
    /* align 1: a piece starts where its span does */
    uint32_t dropped, np = nvn_pool_pieces(sp, n, 128u << 20, 1, pc, CAP, &dropped);
    CHECK_EQ(dropped, 0u);
    CHECK(nvn_pool_table_words(w, pc, np, CAP, NVN_POOL_INDEX_WORDS) > 0);
    CHECK_EQ(w[2], first);
    uint64_t written = 0;
    CHECK(nvn_pool_pages_update(st, w, pc, np, first + NVN_POOL_INDEX_WORDS, NVN_POOL_PAGE_BLOCKS, &written) > 0);
    CHECK_EQ(st->missing, 0ull);
    uint32_t hits = 0, bad = pt_probe(w, pc, np, &hits);
    for (uint64_t a = 0x2ffffffff0ull; a < 0x3000000080ull; a++)
        bad += !pt_exact(w, pc, np, a, &hits);
    CHECK_EQ(bad, 0u);
    CHECK(hits > 4000);
    nvn_pool_pt_free(st);
    free(st);
    free(w);
    free(pc);
}

/* Sparse units outnumber the dense blocks. High and low pieces deliberately share their low address bits. */
TEST(nvn_the_page_table_keeps_every_sparse_and_high_piece)
{
    enum { N = 1300 };
    const uint32_t dir = NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * N + NVN_POOL_INDEX_WORDS;
    nvn_pool_piece *pc = calloc(N, sizeof *pc);
    nvn_pool_pt *st = calloc(1, sizeof *st);
    uint32_t *w = calloc(dir + NVN_POOL_PAGE_WORDS, sizeof *w);
    CHECK(pc && st && w);
    for (uint32_t i = 0; i < N; ++i) {
        uint64_t base = i < N / 2 ? 0 : 0xffff800000000000ull;
        pc[i].gpu = base + ((uint64_t)(i % (N / 2)) << 30) + 0xffff0;
        pc[i].size = 0x4010;
        pc[i].slot = N - i - 1;
    }
    for (uint32_t pass = 0; pass < 2; ++pass) {
        pc[N - 1].gpu += 0x400;
        nvn_pool_table_words(w, pc, N, N, NVN_POOL_INDEX_WORDS);
        nvn_pool_pages_update(st, w, pc, N, dir, NVN_POOL_PAGE_BLOCKS, NULL);
        uint32_t hits = 0;
        CHECK_EQ(nvn_pool_index_lookup(w, pc[N - 1].gpu, NULL), N);
        CHECK(pt_exact(w, pc, N, pc[N - 1].gpu, &hits));
        CHECK(pt_exact(w, pc, N, pc[N / 2 - 1].gpu, &hits));
        CHECK_EQ(pt_probe(w, pc, N, &hits), 0u);
    }
    nvn_pool_pt_free(st);
    free(st);
    free(w);
    free(pc);
}

enum { PT_FRAGMENT_BLOCKS = 3, PT_FRAGMENT_CLUSTERS = 256,
       PT_FRAGMENT_PIECES = 2 * PT_FRAGMENT_BLOCKS * 3 * PT_FRAGMENT_CLUSTERS };

/** @brief Populate sorted, fragmented spans with page crossings, gaps and three runs sharing a page. */
static void pt_fragmented_pieces(nvn_pool_piece pc[PT_FRAGMENT_PIECES])
{
    const uint64_t page = 1ull << NVN_POOL_PAGE_SHIFT;
    uint32_t k = 0;
    /* The same low address in two high words is not the same cache run. */
    for (uint32_t hi = 0; hi < 2; hi++) {
        for (uint32_t block = 0; block < PT_FRAGMENT_BLOCKS; block++) {
            uint64_t base = ((uint64_t)hi << 32) + ((uint64_t)block << NVN_POOL_TOP_SHIFT);
            for (uint32_t i = 0; i < PT_FRAGMENT_CLUSTERS; i++) {
                uint64_t edge = base + (4 * i + 3) * page;
                uint32_t skew = 32 * (i % 8);
                pc[k] = (nvn_pool_piece){ edge - 0x700, 0x3800 + skew, 0, NULL, k };
                k++;
                pc[k] = (nvn_pool_piece){ edge + 0x3700 + skew, 0xc00, 0, NULL, k };
                k++;
                pc[k] = (nvn_pool_piece){ edge + 0x4300 + skew, page + 0x200, 0, NULL, k };
                k++;
            }
        }
    }
}

TEST(nvn_the_page_table_answers_as_the_search_on_fragmented_pieces)
{
    const uint32_t np = PT_FRAGMENT_PIECES;
    nvn_pool_piece *pc = calloc(np, sizeof *pc);
    uint32_t first = NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * np;
    uint32_t *w = calloc(first + NVN_POOL_INDEX_WORDS + NVN_POOL_PAGE_WORDS, 4);
    nvn_pool_pt *st = calloc(1, sizeof *st);
    CHECK(pc && w && st);
    if (!pc || !w || !st) {
        free(pc);
        free(w);
        free(st);
        return;
    }
    pt_fragmented_pieces(pc);
    nvn_pool_table_words(w, pc, np, np, NVN_POOL_INDEX_WORDS);
    uint64_t written = 0;
    CHECK(nvn_pool_pages_update(st, w, pc, np, first + NVN_POOL_INDEX_WORDS, NVN_POOL_PAGE_BLOCKS, &written) > 0);
    CHECK_EQ(st->missing, 0ull);
    uint32_t hits = 0;
    CHECK_EQ(pt_probe(w, pc, np, &hits), 0u);
    CHECK(hits > np);
    nvn_pool_pt_free(st);
    free(st);
    free(w);
    free(pc);
}

/** @brief The translator's one-entry page cache (pool_page_cached): the last hit's run and its piece. */
typedef struct {
    uint32_t hi, lo, len, slot, delta;
} pt_cache;

/**
 * @brief The translator's pool_page_cached, word for word, on table w: an address in the cached run takes its answer
 * from the cache, any other walks (as nvn_pool_page_lookup) and, on a hit, keeps the run of the last entry's half that
 * holds it (from the half's first byte, its length up to where its hits end). Counts the cache's answers in *cached.
 */
static nvn_page_answer pt_lookup_cached(pt_cache *c, const uint32_t *w, uint64_t a, uint32_t *piece, uint32_t *off,
                                        uint32_t *cached)
{
    uint32_t lo = (uint32_t)a, hi = (uint32_t)(a >> 32);
    if (hi == c->hi && lo - c->lo < c->len) {
        (*cached)++;
        *piece = c->slot;
        *off = lo + c->delta;
        return NVN_PAGE_HIT;
    }
    uint32_t dir = w[2] + NVN_POOL_INDEX_WORDS;
    bool intop = hi < (1u << (NVN_POOL_TOP_BITS + NVN_POOL_TOP_SHIFT - 32));
    uint32_t unit = intop ? (hi << (32 - NVN_POOL_TOP_SHIFT)) | (lo >> NVN_POOL_TOP_SHIFT) : 0;
    uint32_t d = w[dir + unit];
    uint32_t at = intop && d != NVN_POOL_PAGE_DIR_MISS
                      ? d + NVN_POOL_ENTRY_WORDS * ((lo >> NVN_POOL_PAGE_SHIFT) & ((1u << (NVN_POOL_TOP_SHIFT -
                                                                                              NVN_POOL_PAGE_SHIFT)) -
                                                                                     1u))
                      : dir + (1u << NVN_POOL_TOP_BITS);
    uint32_t sh = NVN_POOL_PAGE_SHIFT, seg = 0, len = 0;
    bool hit = false;
    for (;;) {
        const uint32_t *e = w + at;
        uint32_t in = lo & ((1u << sh) - 1u), k = in >= e[6] ? 3 : 0, begin = k ? e[6] : 0;
        *piece = e[k];
        *off = e[k + 1] + in;
        hit = in < e[k + 2];
        seg = lo - in + begin;
        len = e[k + 2] - begin;
        if (!e[7] || sh < NVN_POOL_FAN_BITS)
            break;
        sh -= NVN_POOL_FAN_BITS;
        at = e[7] + NVN_POOL_ENTRY_WORDS * ((lo >> sh) & ((1u << NVN_POOL_FAN_BITS) - 1u));
    }
    if (hit)
        *c = (pt_cache){ hi, seg, len, *piece, *off - lo };
    return hit ? NVN_PAGE_HIT : NVN_PAGE_MISS;
}

/** @brief Whether the cached lookup answers at a as the search of the np pieces pc does. */
static bool pt_cached_exact(pt_cache *c, const uint32_t *w, const nvn_pool_piece *pc, uint32_t np, uint64_t a,
                            uint32_t *cached)
{
    uint32_t piece = 0, off = 0, want = pt_search(pc, np, a);
    if (pt_lookup_cached(c, w, a, &piece, &off, cached) == NVN_PAGE_HIT)
        return want && piece == pc[want - 1].slot && off == (uint32_t)(a - pc[want - 1].gpu);
    return !want;
}

/**
 * The translator's page cache answers as the search does on fragmented pieces: accesses off one base (16-byte
 * elements from each piece's start, from 64 bytes below it to past its end and across 64 KiB entry edges, as a mesh
 * program's matrix reads) take most answers from the cache, and every access past the cached run (a piece's end, an
 * entry's split or edge, a neighbour piece) walks and gets the search's answer.
 */
TEST(nvn_the_page_cache_answers_as_the_search_on_fragmented_pieces)
{
    const uint32_t np = PT_FRAGMENT_PIECES;
    nvn_pool_piece *pc = calloc(np, sizeof *pc);
    uint32_t first = NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * np;
    uint32_t *w = calloc(first + NVN_POOL_INDEX_WORDS + NVN_POOL_PAGE_WORDS, 4);
    nvn_pool_pt *st = calloc(1, sizeof *st);
    CHECK(pc && w && st);
    if (!pc || !w || !st) {
        free(pc);
        free(w);
        free(st);
        return;
    }
    pt_fragmented_pieces(pc);
    nvn_pool_table_words(w, pc, np, np, NVN_POOL_INDEX_WORDS);
    uint64_t written = 0;
    CHECK(nvn_pool_pages_update(st, w, pc, np, first + NVN_POOL_INDEX_WORDS, NVN_POOL_PAGE_BLOCKS, &written) > 0);
    pt_cache c = { 0 };
    uint32_t bad = 0, cached = 0, steps = 0;
    CHECK(pt_cached_exact(&c, w, pc, np, pc[0].gpu, &cached));
    CHECK(pt_cached_exact(&c, w, pc, np, pc[np / 2].gpu, &cached));
    CHECK_EQ(cached, 0u);
    for (uint32_t k = 0; k < np; k++) {
        uint64_t s0 = pc[k].gpu, z = s0 + pc[k].size;
        /* every 16 bytes near the start and end, and across each 64 KiB edge inside (bounded per piece) */
        for (uint64_t a = s0 - 64; a < s0 + 0x1000 && a < z + 64; a += 16, steps++)
            bad += !pt_cached_exact(&c, w, pc, np, a, &cached);
        for (uint64_t a = z > 0x1000 ? z - 0x1000 : s0; a < z + 64; a += 16, steps++)
            bad += !pt_cached_exact(&c, w, pc, np, a, &cached);
        uint64_t e = (s0 | 0xffffull) + 1;
        for (uint32_t n = 0; e < z && n < 8; e += 0x10000, n++)
            for (uint64_t a = e - 48; a < e + 48; a += 16, steps++)
                bad += !pt_cached_exact(&c, w, pc, np, a, &cached);
        /* odd offsets off the base, back and forth (wider and narrower than the run) */
        for (uint32_t i = 0; i < 64; i++, steps++)
            bad += !pt_cached_exact(&c, w, pc, np, s0 + (uint64_t)(i * 0x2c3 % 0x3000) - 0x80, &cached);
    }
    CHECK_EQ(bad, 0u);
    CHECK(cached > steps / 2);
    CHECK(cached < steps);
    nvn_pool_pt_free(st);
    free(st);
    free(w);
    free(pc);
}

/**
 * @brief The pieces of the n spans sp into pc, sorted, with the descriptor slots st keeps (when st), and the table
 * words of them into w (cap pieces).
 */
static uint32_t pt_pieces(nvn_pool_pt *st, const nvn_span *sp, uint32_t n, nvn_pool_piece *pc, uint32_t cap,
                          uint32_t *w)
{
    uint32_t dropped, np = nvn_pool_pieces(sp, n, 128u << 20, 64, pc, cap, &dropped);
    if (st)
        nvn_pool_pt_slots(st, pc, np, cap);
    nvn_pool_table_words(w, pc, np, cap, NVN_POOL_INDEX_WORDS);
    return np;
}

/** @brief Whether tables a and b answer alike at a, and as the search of the np pieces pc does; counts hits. */
static bool pt_same(const uint32_t *a, const uint32_t *b, const nvn_pool_piece *pc, uint32_t np, uint64_t at,
                    uint32_t *hits)
{
    uint32_t pa = 0, oa = 0, pb = 0, ob = 0, want = 0;
    nvn_page_answer ra = nvn_pool_page_lookup(a, at, &pa, &oa), rb = nvn_pool_page_lookup(b, at, &pb, &ob);
    while (want < np && pc[want].gpu <= at)
        want++;
    bool found = want && at - pc[want - 1].gpu < pc[want - 1].size;
    if (ra == NVN_PAGE_HIT && (!found || pa != pc[want - 1].slot || oa != (uint32_t)(at - pc[want - 1].gpu)))
        return false;
    if (ra == NVN_PAGE_MISS && found)
        return false;
    *hits += ra == NVN_PAGE_HIT;
    return ra == rb && (ra != NVN_PAGE_HIT || (pa == pb && oa == ob));
}

/**
 * A page table brought up to date after pools are mapped and unmapped (8 KiB pools mapped above the others and one
 * unmapped, then a pool mapped low, which moves every piece above to the next index, one unmapped, one mapped over
 * another, one grown) answers at every 4 KiB
 * (and its middle) of the pools and around every piece as a table written whole for the new pools does, and as the
 * search does; it writes under a sixteenth of a whole table's words when only pools above the others change; a change to the units some
 * piece overlaps rewrites the whole table.
 */
TEST(nvn_a_page_table_updated_after_map_and_unmap_answers_as_one_written_whole)
{
    enum { N = 700, CAP = 2 * N + 64 };
    static nvn_span sp[N + 64];
    uint32_t n = 0;
    sp[n] = (nvn_span){ 0x8000000ull, 0x15800000, 0x8000000ull, (void *)(uintptr_t)(n + 1), 0x8000000ull };
    n++;
    for (uint64_t a = 0x1042f80000ull; n < 400; a += 0x2000 + (n % 7) * 0x40000, n++)
        sp[n] = (nvn_span){ a, 0x2000 + (n % 7) * 0x40000 - 0x40 * (n % 3), 0x400000000ull + a,
                            (void *)(uintptr_t)(n + 1), 0x400000000ull + a - 0x40 * (n % 5) };
    for (uint64_t a = 0xe0a9010540ull; n < N; a += 0x2000, n++)
        sp[n] = (nvn_span){ a, 0x2000, 0x900000000ull + a, (void *)(uintptr_t)(n + 1), 0x900000000ull + a - 0x540 };
    nvn_pool_piece *pc = calloc(CAP, sizeof *pc);
    uint32_t first = NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * CAP;
    size_t words = (size_t)first + NVN_POOL_INDEX_WORDS + NVN_POOL_PAGE_WORDS;
    uint32_t *w = calloc(words, 4), *full = calloc(words, 4);
    nvn_pool_pt *st = calloc(1, sizeof *st);
    CHECK(pc && w && full && st);
    if (!pc || !w || !full || !st) {
        free(pc);
        free(w);
        free(full);
        free(st);
        return;
    }
    uint64_t written = 0, whole = 0;
    uint32_t np = pt_pieces(st, sp, n, pc, CAP, w);
    CHECK(nvn_pool_pages_update(st, w, pc, np, first + NVN_POOL_INDEX_WORDS, NVN_POOL_PAGE_BLOCKS, &whole) > 0);
    for (uint32_t step = 0; step < 5; step++) {
        if (step == 0) /* 8 KiB pools mapped above every piece, in a unit the pools overlap: no piece moves */
            for (uint32_t i = 0; i < 6; i++)
                sp[n++] = (nvn_span){ 0x1060000540ull + 0x2000ull * i, 0x2000, 0x700000000ull + i * 0x2000,
                                      (void *)(uintptr_t)(900 + i), 0x700000000ull + i * 0x2000 - 0x540 };
        if (step == 1) { /* one of them unmapped */
            n--;
            sp[n - 3] = sp[n];
        }
        if (step == 2) { /* a pool mapped low (every piece above moves up), one unmapped, one over another, one grown */
            sp[n++] = (nvn_span){ 0x1042f00000ull, 0x2000, 0x700000000ull, (void *)(uintptr_t)940, 0x700000000ull };
            n--;
            sp[5] = sp[n];
            sp[n++] = (nvn_span){ sp[20].gpu + 0x1000, 0x3000, 0x800000000ull, (void *)(uintptr_t)950, 0x800000000ull };
            sp[30].size += 0x10000;
        }
        if (step == 3) /* nothing changed */
            ;
        if (step == 4) /* a pool in a unit no piece overlapped */
            sp[n++] = (nvn_span){ 0x3000000000ull, 0x20000, 0xb00000000ull, (void *)(uintptr_t)960, 0xb00000000ull };
        np = pt_pieces(st, sp, n, pc, CAP, w);
        memcpy(full, w, (size_t)first * 4 + NVN_POOL_INDEX_WORDS * 4);
        nvn_pool_pages_update(st, w, pc, np, first + NVN_POOL_INDEX_WORDS, NVN_POOL_PAGE_BLOCKS, &written);
        nvn_pool_pages(full, pc, np, first + NVN_POOL_INDEX_WORDS, NVN_POOL_PAGE_BLOCKS);
        uint32_t bad = 0, hits = 0;
        for (uint64_t a = 0x1042e00000ull; a < 0x1042e00000ull + (96ull << 20); a += 0x800)
            bad += !pt_same(w, full, pc, np, a, &hits);
        for (uint64_t a = 0x105ff00000ull; a < 0x1060100000ull; a += 0x200)
            bad += !pt_same(w, full, pc, np, a, &hits);
        for (uint64_t a = 0xe0a9000000ull; a < 0xe0a9000000ull + (3ull << 20); a += 0x800)
            bad += !pt_same(w, full, pc, np, a, &hits);
        for (uint32_t k = 0; k < np; k++) {
            uint64_t pr[6] = { pc[k].gpu, pc[k].gpu - 1, pc[k].gpu + pc[k].size - 1, pc[k].gpu + pc[k].size,
                               pc[k].gpu + pc[k].size / 2, pc[k].gpu + 0xffff };
            for (uint32_t i = 0; i < 6; i++)
                bad += !pt_same(w, full, pc, np, pr[i], &hits);
        }
        bad += pt_probe(w, pc, np, &hits);
        CHECK_EQ(st->missing, 0ull);
        /* every piece's slot is its own */
        for (uint32_t k = 0; k < np; k++)
            for (uint32_t j = k + 1; j < np && j < k + 64; j++)
                bad += pc[k].slot == pc[j].slot;
        CHECK_EQ(bad, 0u);
        CHECK(hits > 10000);
        if (step != 3 && step != 4) /* only the pages of the pieces that came or went */
            CHECK(written < whole / 16);
        if (step == 3)
            CHECK_EQ(written, 0u);
        if (step == 4)
            CHECK(written >= whole);
    }
    nvn_pool_pt_free(st);
    free(st);
    free(w);
    free(full);
    free(pc);
}

TEST(nvn_a_program_that_searches_the_pools_binds_the_pool_table)
{
    uint32_t words[sizeof slot_vertex / 4];
    memcpy(words, slot_vertex, sizeof words);
    bool moved = false;
    for (size_t i = 5; i + 3 < sizeof words / 4; i += words[i] >> 16)
        if ((words[i] & 0xffff) == 71 && words[i + 2] == 33 && words[i + 3] == NVN_SLOT_BINDING_BASE) {
            words[i + 3] = NVN_POOL_ARRAY_BINDING;
            moved = true;
        } else if ((words[i] & 0xffff) == 71 && words[i + 2] == 34 && words[i + 3] == 1) {
            words[i + 3] = NVN_POOL_SET;
        }
    CHECK(moved);
    char dir[PATH_MAX];
    CHECK(make_scratch(dir));
    CHECK(write_one_table(dir, words, sizeof words, 0xa0));
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    if (!nvn_vk_ready()) {
        CHECK(!getenv("RELIFT_VK_REQUIRE"));
        printf("  skipped: no host Vulkan device\n");
        nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
        return;
    }
    char key[65], why[256] = "";
    for (int i = 0; i < 32; i++)
        snprintf(key + 2 * i, 3, "%02x", 0xa0 + i);
    nvn_module *m = nvn_module_get(key, (int)NVN_STAGE_VERTEX, why, sizeof why);
    if (!m)
        printf("  %s\n", why);
    CHECK(m != NULL);
    if (m) {
        CHECK(m->pools);
        CHECK(!m->other_sets);
        CHECK_EQ(m->driver, 0u);
    }
    CHECK(nvn_draw_layouts());
    CHECK(nvn_pools_set(0) != NULL);
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_a_geometry_program_that_writes_layer_draws_layered_and_feeds_the_fragment_program)
{
    char dir[PATH_MAX];
    CHECK(make_scratch(dir));
    CHECK(write_one_table(dir, layer_geometry, sizeof layer_geometry, 0xd0));
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    if (!nvn_vk_ready()) {
        CHECK(!getenv("RELIFT_VK_REQUIRE"));
        printf("  skipped: no host Vulkan device\n");
        nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
        return;
    }
    char key[65], why[256] = "";
    for (int i = 0; i < 32; i++)
        snprintf(key + 2 * i, 3, "%02x", 0xd0 + i);
    nvn_module *gs = nvn_module_get(key, 2, why, sizeof why);
    if (!gs)
        printf("  %s\n", why);
    CHECK(gs != NULL);
    if (gs) {
        CHECK(gs->writes_layer);
        CHECK(!gs->writes_viewport);
        nvn_module vs = { .stage = 0 }, te = { .stage = 4 };
        nvn_module *mods[5] = { &vs, NULL, NULL, NULL, NULL };
        CHECK(nvn_module_last_stage(mods) == &vs);
        mods[4] = &te;
        CHECK(nvn_module_last_stage(mods) == &te);
        mods[2] = gs;
        CHECK(nvn_module_last_stage(mods) == gs);
    }
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

/** @brief Loads fragment program words as the one program of a table and checks what it reads. */
static void check_fragment_reads(const uint32_t *w, size_t n, bool flat, bool primid)
{
    char dir[PATH_MAX];
    CHECK(make_scratch(dir));
    CHECK(write_one_table(dir, w, n, 0x40));
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    if (!nvn_vk_ready()) {
        CHECK(!getenv("RELIFT_VK_REQUIRE"));
        printf("  skipped: no host Vulkan device\n");
        nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
        return;
    }
    char key[65], why[256] = "";
    for (int i = 0; i < 32; i++)
        snprintf(key + 2 * i, 3, "%02x", 0x40 + i);
    nvn_module *m = nvn_module_get(key, 1, why, sizeof why);
    if (!m)
        printf("  %s\n", why);
    CHECK(m != NULL);
    if (m) {
        CHECK_EQ(m->flat_inputs, flat);
        CHECK_EQ(m->reads_primitive_id, primid);
    }
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_a_fragment_programs_flat_inputs_and_primitive_id_read_are_known)
{
    check_fragment_reads(flat_primid_fragment, sizeof flat_primid_fragment, true, true);
}

TEST(nvn_a_fragment_program_with_only_smooth_inputs_has_no_flat_inputs)
{
    check_fragment_reads(smooth_fragment, sizeof smooth_fragment, false, false);
}

TEST(nvn_a_geometry_program_runs_after_every_primitive_it_takes)
{
    static const uint32_t ok[] = { 0, 1, 3, NVN_DRAW_TRIANGLES, NVN_DRAW_TRIANGLE_STRIP, NVN_DRAW_TRIANGLE_FAN,
                                   10, 11, 12, 13 };
    for (uint32_t i = 0; i < sizeof ok / sizeof ok[0]; i++)
        CHECK(nvn_draw_geometry_input_ok(ok[i]));
    for (uint32_t mode = 0; mode <= 15; mode++)
        if (mode == 2 || (mode >= 7 && mode <= 9) || mode >= NVN_DRAW_PATCHES)
            CHECK(!nvn_draw_geometry_input_ok(mode));
}

TEST(nvn_a_geometry_programs_input_primitive_variant_has_the_tables_key)
{
    char key[65];
    nvn_shader_gs_key("points", "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", key);
    CHECK(!strcmp(key, "008aa8d233739418c9b9a2d7dd7fa6eee7767768a25f3efac5451412843eae26"));
}

TEST(nvn_a_cuda_launch_gets_the_declared_static_shared_memory_plus_the_dynamic)
{
    nvn_module m;
    memset(&m, 0, sizeof m);
    uint32_t words = 0;
    CHECK(!nvn_cuda_shared_words(&m, 0, 49152, &words));
    m.shared_declared = 0x6000;
    m.has_shared_declared = true;
    CHECK(nvn_cuda_shared_words(&m, 0, 49152, &words));
    CHECK_EQ(words, 0x1800u);
    CHECK(nvn_cuda_shared_words(&m, 6, 49152, &words));
    CHECK_EQ(words, 0x1802u);
    CHECK(!nvn_cuda_shared_words(&m, 0x6001, 49152, &words));
    m.shared_declared = 0;
    CHECK(nvn_cuda_shared_words(&m, 0, 49152, &words));
    CHECK_EQ(words, 1u);
    CHECK(!nvn_cuda_shared_words(&m, UINT32_MAX, 49152, &words));
}

TEST(nvn_base_range_gives_a_ranged_bases_bytes_or_none)
{
    nvn_iface_rec recs[2] = { { NVN_IFACE_BASE_RANGE, 0x120, (uint32_t)-3, 7 }, { NVN_IFACE_BOUND_STORE, 0, 0, 0 } };
    nvn_module m;
    memset(&m, 0, sizeof m);
    m.recs = recs;
    m.nrecs = 2;
    uint8_t c0[0x130] = { 0 };
    uint64_t b = 0x1000040, start = 0, bytes = 0;
    memcpy(c0 + 0x120, &b, 8);
    CHECK(nvn_base_range(&m, c0, sizeof c0, 0x120, &start, &bytes));
    CHECK_EQ(start, 0x1000040ull - 3);
    CHECK_EQ(bytes, 11ull);
    /* A base with no record, a base past c[0], or a program that also reaches memory by address: no range. */
    CHECK(!nvn_base_range(&m, c0, sizeof c0, 0x110, &start, &bytes));
    CHECK(!nvn_base_range(&m, c0, 0x124, 0x120, &start, &bytes));
    recs[1].kind = NVN_IFACE_GLOBAL_MEMORY;
    CHECK(!nvn_base_range(&m, c0, sizeof c0, 0x120, &start, &bytes));
    recs[1].kind = NVN_IFACE_BOUND_STORE;
    /* A range that wraps below address 0. */
    b = 1;
    memcpy(c0 + 0x120, &b, 8);
    CHECK(!nvn_base_range(&m, c0, sizeof c0, 0x120, &start, &bytes));
}

TEST(nvn_store_ranges_add_a_c1_word_to_a_c0_base_or_fail_whole)
{
    nvn_iface_rec recs[3] = { { NVN_IFACE_GLOBAL_STORE, 0, NVN_UNMARKED_ADDRESS, 1 },
                              { NVN_IFACE_STORE_RANGE, 0x40u | 1u << 16, 0, (uint16_t)-0x47 | 0x47u << 16 },
                              { NVN_IFACE_STORE_RANGE, 0x48u, 0x50, 0x10u << 16 } };
    nvn_module m;
    memset(&m, 0, sizeof m);
    m.global_store = m.store_ranged = true;
    m.recs = recs;
    m.nrecs = 3;
    uint8_t c0[0x60] = { 0 }, c1[8] = { 0 };
    uint64_t b0 = 0x1000000, b1 = 0x2000000, add = 0x100, inner = 0x30, lo[2], hi[2];
    memcpy(c0 + 0x40, &b0, 8);
    memcpy(c0 + 0x48, &b1, 8);
    memcpy(c0 + 0x50, &inner, 8);
    memcpy(c1, &add, 8);
    CHECK_EQ(nvn_store_ranges(&m, c0, sizeof c0, c1, sizeof c1, NULL, lo, hi, 2), 2u);
    CHECK_EQ(lo[0], 0x1000100ull - 0x44);
    CHECK_EQ(hi[0], 0x1000100ull + 0x48);
    CHECK_EQ(lo[1], 0x2000030ull);
    CHECK_EQ(hi[1], 0x2000041ull);
    /* A lowest store at the buffer's first byte (the game's c0 base 0x...0000 plus c[1] 0xc, record lo -15): the
     * range starts at the buffer, not 3 bytes before it in memory that is not mapped. The record's 3 bytes of margin
     * are for the word that holds a sub-word store; that word starts at the store's address aligned down to 4, so
     * the range starts there: every store is at or above the lowest store's address, so every word one touches
     * starts at or above that address aligned down, and no store reaches a byte below it. */
    recs[1].spec = (uint16_t)-15 | 47u << 16;
    add = 0xc;
    memcpy(c1, &add, 8);
    CHECK_EQ(nvn_store_ranges(&m, c0, sizeof c0, c1, sizeof c1, NULL, lo, hi, 2), 2u);
    CHECK_EQ(lo[0], 0x1000000ull);
    CHECK_EQ(hi[0], 0x1000000ull + 0xc + 48);
    /* No room, no c[1], a word past c[1]'s end, another bank, or records that do not hold every store. */
    CHECK_EQ(nvn_store_ranges(&m, c0, sizeof c0, c1, sizeof c1, NULL, lo, hi, 1), UINT32_MAX);
    CHECK_EQ(nvn_store_ranges(&m, c0, sizeof c0, NULL, 0, NULL, lo, hi, 2), UINT32_MAX);
    recs[1].offset = 4;
    CHECK_EQ(nvn_store_ranges(&m, c0, sizeof c0, c1, sizeof c1, NULL, lo, hi, 2), UINT32_MAX);
    recs[1].offset = 0;
    recs[1].bank = 0x40u | 3u << 16;
    CHECK_EQ(nvn_store_ranges(&m, c0, sizeof c0, c1, sizeof c1, NULL, lo, hi, 2), UINT32_MAX);
    recs[1].bank = 0x40u | 1u << 16;
    m.store_ranged = false;
    CHECK_EQ(nvn_store_ranges(&m, c0, sizeof c0, c1, sizeof c1, NULL, lo, hi, 2), UINT32_MAX);
}

/*
 * The records relift's table writer gives a program with Pokemon Scarlet's shape (a doubleword at c[0][0x310] +
 * (ctaid.x * 32 + tid.x) * 16 and a word at + 0xc) and one with y and z ids (a word at c[0][0x320] + (ctaid.y * 8 +
 * tid.y + tid.z * 128 + ctaid.z * 1024) * 4 + 0x10). gpus/table's test reads the lines between the markers and checks
 * its writer gives exactly these records, so the two sides agree on the layout.
 */
static const nvn_iface_rec affine_recs[] = {
    /* affine records: begin */
    { NVN_IFACE_GLOBAL_STORE, 0x0u, 0x1u, 0x1u },
    { NVN_IFACE_STORE_AFFINE, 0x310u, 0x0u, 0xcu },
    { NVN_IFACE_STORE_AFFINE, 0x10310u, 0x0u, 0xfu },
    { NVN_IFACE_STORE_AFFINE, 0x20310u, 0x200u, 0x0u },
    { NVN_IFACE_STORE_AFFINE, 0x30310u, 0x0u, 0x10u },
    { NVN_IFACE_STORE_AFFINE, 0x40310u, 0x0u, 0x0u },
    { NVN_IFACE_STORE_AFFINE, 0x320u, 0x0u, 0x0u },
    { NVN_IFACE_STORE_AFFINE, 0x10320u, 0x10u, 0x13u },
    { NVN_IFACE_STORE_AFFINE, 0x20320u, 0x0u, 0x20u },
    { NVN_IFACE_STORE_AFFINE, 0x30320u, 0x1000u, 0x0u },
    { NVN_IFACE_STORE_AFFINE, 0x40320u, 0x4u, 0x200u },
    /* affine records: end */
};

TEST(nvn_store_ranges_of_affine_stores_span_every_id_below_its_count)
{
    nvn_iface_rec recs[sizeof affine_recs / sizeof affine_recs[0]];
    memcpy(recs, affine_recs, sizeof recs);
    nvn_module m;
    memset(&m, 0, sizeof m);
    m.global_store = m.store_ranged = true;
    m.recs = recs;
    m.nrecs = sizeof recs / sizeof recs[0];
    uint8_t c0[0x400] = { 0 };
    uint64_t b0 = 0x81230000, b1 = 0x95550000, lo[2], hi[2];
    memcpy(c0 + 0x310, &b0, 8);
    memcpy(c0 + 0x320, &b1, 8);
    /* Scarlet's dispatch: 10 x 1 x 1 workgroups of 32 x 1 x 1: 320 elements of 16 bytes, exactly. The y and z entry:
     * 1 x 3 x 2 workgroups of 1 x 4 x 5: ctaid.y <= 2, ctaid.z <= 1, tid.y <= 3, tid.z <= 4. */
    uint32_t dims[6] = { 10, 1, 1, 32, 1, 1 };
    uint32_t dims_yz[6] = { 1, 3, 2, 1, 4, 5 };
    CHECK_EQ(nvn_store_ranges(&m, c0, sizeof c0, NULL, 0, dims, lo, hi, 2), 2u);
    CHECK_EQ(lo[0], b0);
    CHECK_EQ(hi[0], b0 + 320 * 16);
    CHECK_EQ(lo[1], b1 + 0x10); /* no y or z id but 0: the one word */
    CHECK_EQ(hi[1], b1 + 0x14);
    CHECK_EQ(nvn_store_ranges(&m, c0, sizeof c0, NULL, 0, dims_yz, lo, hi, 2), 2u);
    CHECK_EQ(lo[0], b0); /* ctaid.x and tid.x 0: the one element */
    CHECK_EQ(hi[0], b0 + 16);
    CHECK_EQ(lo[1], b1 + 0x10);
    CHECK_EQ(hi[1], b1 + 0x10 + 4 * (2 * 8 + 3 + 4 * 128 + 1 * 1024) + 4);
    /* An indirect dispatch (no dims) or no room: written anywhere. */
    CHECK_EQ(nvn_store_ranges(&m, c0, sizeof c0, NULL, 0, NULL, lo, hi, 2), UINT32_MAX);
    CHECK_EQ(nvn_store_ranges(&m, c0, sizeof c0, NULL, 0, dims, lo, hi, 1), UINT32_MAX);
    /* A zero count: no invocation, no write. */
    dims[1] = 0;
    CHECK_EQ(nvn_store_ranges(&m, c0, sizeof c0, NULL, 0, dims, lo, hi, 2), 0u);
    dims[1] = 1;
    /* The 32-bit offset of the last invocation is 0xfffffff0 + 0xc at 2^23 workgroups, and wraps at one more. */
    dims[0] = 0x800000;
    CHECK_EQ(nvn_store_ranges(&m, c0, sizeof c0, NULL, 0, dims, lo, hi, 2), 2u);
    CHECK_EQ(hi[0], b0 + 0x100000000ull);
    dims[0] = 0x800001;
    CHECK_EQ(nvn_store_ranges(&m, c0, sizeof c0, NULL, 0, dims, lo, hi, 2), UINT32_MAX);
    dims[0] = 10;
    /* An entry missing a part, or a base past c[0]'s end. */
    m.nrecs--;
    CHECK_EQ(nvn_store_ranges(&m, c0, sizeof c0, NULL, 0, dims, lo, hi, 2), UINT32_MAX);
    m.nrecs++;
    CHECK_EQ(nvn_store_ranges(&m, c0, 0x318, NULL, 0, dims, lo, hi, 2), UINT32_MAX);
}

/* SR_Y_DIRECTION (Y_DIRECTION_SPEC): -1.0 for the lower-left window origin, where the draw negates Y, and 1.0 for the
 * upper-left one; a program that reads it gets the constant once, a program that does not, none. */
TEST(nvn_module_y_direction_follows_the_window_origin)
{
    CHECK_EQ(nvn_y_direction_bits(NVN_ORIGIN_LOWER_LEFT), 0xbf800000u);
    CHECK_EQ(nvn_y_direction_bits(NVN_ORIGIN_UPPER_LEFT), 0x3f800000u);
    nvn_module m;
    memset(&m, 0, sizeof m);
    VkSpecializationMapEntry map[NVN_MAX_SPECS];
    uint32_t vals[NVN_MAX_SPECS], n = 0;
    nvn_module_origin_spec(&m, &n, map, vals);
    CHECK_EQ(n, 0u);
    m.y_direction = true;
    nvn_module_origin_spec(&m, &n, map, vals);
    nvn_module_origin_spec(&m, &n, map, vals);
    CHECK_EQ(n, 1u);
    CHECK_EQ(map[0].constantID, Y_DIRECTION_SPEC);
    CHECK_EQ(map[0].offset, 0u);
    CHECK_EQ(vals[0], nvn_y_direction_bits(nvn_device_origin_mode()));
}

/*
 * The load records relift's table writer gives Pokemon Scarlet's e446ca06 shapes: words of compute uniform buffer
 * slots 5 and 7 (c[0][0x260] and c[0][0x280] in the Switch 1 table) plus constants, and a doubleword at the storage
 * slot c[0][0x310] + (ctaid.x * 32 + tid.x) * 16. gpus/table's test reads the lines between the markers and checks its
 * writer gives exactly these records.
 */
static const nvn_iface_rec load_recs[] = {
    /* load records: begin */
    { NVN_IFACE_GLOBAL_MEMORY, 0x1u, 0x0u, 0x0u },
    { NVN_IFACE_LOAD_RANGE, 0x260u, 0xfffffff8u, 0x12fu },
    { NVN_IFACE_LOAD_RANGE, 0x280u, 0x20u, 0x6fu },
    { NVN_IFACE_LOAD_AFFINE, 0x310u, 0x0u, 0x0u },
    { NVN_IFACE_LOAD_AFFINE, 0x10310u, 0x0u, 0xfu },
    { NVN_IFACE_LOAD_AFFINE, 0x20310u, 0x200u, 0x0u },
    { NVN_IFACE_LOAD_AFFINE, 0x30310u, 0x0u, 0x10u },
    { NVN_IFACE_LOAD_AFFINE, 0x40310u, 0x0u, 0x0u },
    /* load records: end */
};

TEST(nvn_load_ranges_read_the_bases_from_c0_plus_their_constants)
{
    nvn_iface_rec recs[sizeof load_recs / sizeof load_recs[0]];
    memcpy(recs, load_recs, sizeof recs);
    nvn_module m;
    memset(&m, 0, sizeof m);
    m.recs = recs;
    m.nrecs = sizeof recs / sizeof recs[0];
    uint8_t c0[0x400] = { 0 };
    uint64_t u5 = 0x70001000, u7 = 0x70002000, s0 = 0x81230000, lo[3], hi[3];
    memcpy(c0 + 0x260, &u5, 8);
    memcpy(c0 + 0x280, &u7, 8);
    memcpy(c0 + 0x310, &s0, 8);
    uint32_t dims[6] = { 10, 1, 1, 32, 1, 1 };
    CHECK(nvn_loads_ranged(&m));
    CHECK_EQ(nvn_load_ranges(&m, c0, sizeof c0, dims, lo, hi, 3), 3u);
    CHECK_EQ(lo[0], u5 - 8);
    CHECK_EQ(hi[0], u5 + 0x130);
    CHECK_EQ(lo[1], u7 + 0x20);
    CHECK_EQ(hi[1], u7 + 0x70);
    CHECK_EQ(lo[2], s0);
    CHECK_EQ(hi[2], s0 + 320 * 16);
    /* an indirect dispatch: the affine entry has no range */
    CHECK_EQ(nvn_load_ranges(&m, c0, sizeof c0, NULL, lo, hi, 3), UINT32_MAX);
    /* a program with a load no record bounds reads anywhere */
    recs[0].bank = 0;
    CHECK(!nvn_loads_ranged(&m));
    CHECK_EQ(nvn_load_ranges(&m, c0, sizeof c0, dims, lo, hi, 3), UINT32_MAX);
}
