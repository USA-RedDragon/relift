#include "compute_image_check.h"

static const uint64_t ci_store = UINT64_C(0x200020000), ci_table = UINT64_C(0x200040000);

static uint64_t ci_setup(void)
{
    uint64_t io = ps_refill_setup();
    uint32_t gpu = RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    if (!io || rl_orbis_direct_allocate(8 * page_bytes, 13 * page_bytes, 5 * page_bytes, page_bytes, 12, io) ||
        ps_map(io, ci_store, 8 * page_bytes, 4, gpu) || ps_map(io, ci_table, 12 * page_bytes, 1, gpu))
        return 0;
    return io;
}

static void ci_pointer(uint32_t *u, uint64_t addr)
{
    u[0] = (uint32_t)addr;
    u[1] = (uint32_t)(addr >> 32);
}

static rl_ci_plan ci_plan(void)
{
    rl_ci_plan p = {
        .users = 16, .count = 2,
        .sites = { { .user = 0 }, { .user = 8, .store = true } },
        .user = { (uint32_t)(ps_gpu >> 8), 20u << 20, 0x80040008, 0x90500204, 0, 0, 0, 0,
                  (uint32_t)(ci_store >> 8) | 0x8b, 20u << 20, 0x80040008, 0x91b00204 }
    };
    return p;
}

static bool ci_reason(const rl_ci_plan *p, const char *reason)
{
    rl_ci_witness w;
    if (!rl_ps_versions_lock())
        return false;
    const char *why = rl_ci_check_locked(p, &w);
    bool ok = same_reason(why, reason) && (why ? !w.owner.count : !rl_ci_recheck_locked(&w));
    rl_ps_versions_unlock();
    if (!ok)
        fprintf(stderr, "expected %s, got %s\n", reason ? reason : "success", why ? why : "success");
    return ok;
}

TEST(orbis_ci_reversed_launch)
{
    CHECK(ci_setup());
    uint32_t indices[16] = { 8, 9, 10, 11, 12, 13, 14, 15, 0, 1, 2, 3, 4, 5, 6, 7 };
    const char *path = getenv("RELIFT_CI_JOIN_PLAN");
    if (path) {
        FILE *f = fopen(path, "rb");
        CHECK(f);
        CHECK_EQ(fread(indices, sizeof *indices, 16, f), 16);
        CHECK(fgetc(f) == EOF && !ferror(f));
        CHECK_EQ(fclose(f), 0);
    }
    rl_ci_plan p = {
        .users = 16, .count = 2,
        .sites = { { .user = indices[0] }, { .user = indices[8], .store = true } },
        .user = { (uint32_t)(ci_store >> 8) | 0x8b, (20u << 20) | (3u << 30), 0x8000c003, 0x91b00204, 0, 0, 0, 0,
                  (uint32_t)(ps_gpu >> 8), (20u << 20) | (2u << 30), 0x80008003, 0x90500204 }
    };
    for (unsigned i = 0; i < 16; ++i)
        CHECK_EQ(indices[i], (i + 8) % 16);
    p.user[11] ^= 1;
    CHECK(ci_reason(&p, "image_selectors"));
    p.user[11] ^= 1;
    rl_ci_witness w;
    CHECK(rl_ps_versions_lock());
    CHECK(!rl_ci_check_locked(&p, &w));
    CHECK(!rl_ci_recheck_locked(&w));
    rl_ps_versions_unlock();
    CHECK_EQ(w.input_words, 32);
    CHECK_EQ(w.level[0].view.width, 15);
    CHECK_EQ(w.level[0].view.height, 3);
    CHECK_EQ(w.level[1].view.width, 16);
    CHECK_EQ(w.level[1].view.height, 4);
    for (unsigned i = 0; i < 16; ++i) {
        CHECK_EQ(w.input[i], p.user[i]);
        CHECK_EQ(w.input[16 + i], p.user[indices[i]]);
    }
    if (path)
        for (unsigned i = 0; i < w.input_words; ++i)
            fprintf(stderr, "CI_JOIN %u %08" PRIx32 "\n", i, w.input[i]);
}

TEST(orbis_ci_shapes)
{
    CHECK(ci_setup());
    rl_ci_plan p = ci_plan();
    p.sites[p.count++] = p.sites[1];
    rl_ci_witness w;
    CHECK(rl_ps_versions_lock());
    CHECK(!rl_ci_check_locked(&p, &w));
    CHECK_EQ(w.owner.count, 2);
    CHECK_EQ(w.level[0].view.width, 33);
    CHECK_EQ(w.level[0].view.height, 17);
    CHECK_EQ(w.level[0].slice_stride, 8192);
    CHECK_EQ(w.level[1].view.address, ci_store);
    CHECK_EQ(w.level[1].view.pipe_bank_xor, 0x8b);
    CHECK_EQ(w.level[1].slice_stride, 65536);
    CHECK(!memcmp(p.user, w.input, sizeof p.user));
    CHECK(!memcmp(p.user, w.input + 16, sizeof p.user));
    CHECK(!memcmp(p.user + 8, w.input + 32, 32));
    CHECK(!rl_ci_recheck_locked(&w));
    rl_ps_versions_unlock();
    static const struct { unsigned word; uint32_t change; const char *why; } bad[] = {
        { 1, 1u << 20, "image_format" }, { 1, 256, "image_control" },
        { 2, 1u << 31, "image_control" }, { 2, 1u << 12, "image_control" },
        { 3, 1u << 28, "image_type" }, { 3, 7u << 28, "image_samples" },
        { 3, 1, "image_selectors" }, { 3, 1u << 25, "image_control" },
        { 3, 1u << 12, "image_mip_tail" }, { 3, 1u << 16, "image_mip_tail" },
        { 3, 1u << 20, "image_swizzle" }, { 4, 1, "image_control" },
        { 5, 16, "image_mip_tail" }, { 5, 1, "image_control" },
        { 6, 1u << 21, "image_metadata" }, { 7, 1, "image_metadata" },
        { 0, 1, "image_alignment" }, { 8, 16, "image_xor" }
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) {
        p = ci_plan();
        p.user[bad[i].word] ^= bad[i].change;
        CHECK(ci_reason(&p, bad[i].why));
    }
    p = ci_plan();
    p.user[0] = UINT32_MAX - 15;
    p.user[1] |= 255;
    CHECK(ci_reason(&p, "image_span"));
    p = ci_plan();
    p.user[10] |= 32;
    CHECK(ci_reason(&p, "PS owner mapping"));
    p = ci_plan();
    p.sites[0].store = true;
    p.count = 1;
    CHECK(ci_reason(&p, "PS owner rights"));
    p.count = 2;
    CHECK(ci_reason(&p, "image_binding"));
    p = ci_plan();
    p.sites[1].user = 0;
    CHECK(ci_reason(&p, "image_feedback"));
    p = ci_plan();
    p.users = 15;
    CHECK(ci_reason(&p, "image_source"));
    p.count = 0;
    CHECK(ci_reason(&p, "image_plan"));
    p = ci_plan();
    p.count = RL_CI_SITES;
    CHECK(ci_reason(&p, NULL));
    ++p.count;
    CHECK(ci_reason(&p, "image_plan"));
}

TEST(orbis_ci_overlap)
{
    uint64_t io = ci_setup();
    CHECK(io);
    rl_ci_plan p = ci_plan();
    p.buffers = 1;
    p.buffer[0] = (rl_ps_draw_range){ ci_store + 65532, 4, false };
    CHECK(ci_reason(&p, "image_buffer_alias"));
    p.buffer[0] = (rl_ps_draw_range){ ps_gpu + 8192, 3, false };
    CHECK(ci_reason(&p, NULL));
    p.buffer[0].addr = ps_gpu;
    CHECK(ci_reason(&p, NULL));
    p.buffer[0].target = true;
    CHECK(ci_reason(&p, "image_buffer_alias"));
    p.buffer[0] = (rl_ps_draw_range){ ci_table, 4, true };
    p.buffer[1] = (rl_ps_draw_range){ ci_table + 4, 4, false };
    p.buffers = 2;
    CHECK(ci_reason(&p, NULL));
    p.buffer[0].bytes++;
    bool refused_one_byte = ci_reason(&p, "image_buffer_alias");
    CHECK(refused_one_byte);
    p.buffers = 1;
    p.buffer[0].bytes = 0;
    CHECK(ci_reason(&p, "image_range"));
    p.buffer[0].bytes = SIZE_MAX;
    CHECK(ci_reason(&p, "image_range"));
    p.buffer[0] = (rl_ps_draw_range){ ps_gpu + 8192, 4, true };
    CHECK(ci_reason(&p, "PS owner rights"));
    p.buffer[0] = (rl_ps_draw_range){ ci_table, page_bytes, false };
    CHECK(ci_reason(&p, NULL));
    p.buffer[0].bytes++;
    CHECK(ci_reason(&p, "PS owner mapping"));
    p.buffers = 0;
    p.descriptions = 1;
    p.description[0] = (rl_ps_draw_range){ ci_store + 65520, 16, false };
    CHECK(ci_reason(&p, "image_descriptor_alias"));
    p.description[0].addr = ci_table;
    CHECK(ci_reason(&p, NULL));
    p.description[0].target = true;
    CHECK(ci_reason(&p, "image_plan"));
    p.descriptions = 0;
    CHECK_EQ(ps_map(io, ci_table + 2 * page_bytes, 8 * page_bytes, 1, RL_ORBIS_PROT_GPU_READ), 0);
    CHECK(ci_reason(&p, "PS owner alias"));
}

#include <sys/types.h>

extern _Thread_local ssize_t (*test_orbis_pread_size)(size_t, off_t);
static _Thread_local unsigned ci_reads;

static ssize_t ci_fail_copy(size_t bytes, off_t offset)
{
    (void)offset;
    if (bytes == 64) {
        ++ci_reads;
        return 0;
    }
    return (ssize_t)bytes;
}

TEST(orbis_ci_sources)
{
    CHECK(ci_setup());
    rl_ci_plan p = ci_plan();
    uint64_t end = ci_table + page_bytes;
    CHECK(rl_orbis_agc_write(end - 64, p.user, 64));
    ci_pointer(p.user, end - 64);
    p.sites[0] = (rl_ci_site){ .words = 16, .reached = true };
    p.sites[1] = (rl_ci_site){ .words = 16, .first = 8, .store = true, .reached = true };
    CHECK(ci_reason(&p, NULL));
    test_orbis_pread_size = ci_fail_copy;
    p.sites[1].reached = false;
    bool stopped = ci_reason(&p, "image_source_unreached");
    unsigned early = ci_reads;
    p.sites[1].reached = true;
    bool failed = ci_reason(&p, "image_source_copy");
    test_orbis_pread_size = NULL;
    CHECK(stopped && !early && failed && ci_reads == 1);
    p.sites[0].words = 4;
    p.sites[1].words = 8;
    p.sites[1].first = 0;
    p.sites[1].offset = 32;
    CHECK(ci_reason(&p, NULL));
    p.buffers = 1;
    p.buffer[0] = (rl_ps_draw_range){ end - 4, 4, true };
    CHECK(ci_reason(&p, "image_descriptor_alias"));
    p.count = 1;
    p.sites[0].words = 16;
    CHECK(ci_reason(&p, "image_descriptor_alias"));
    p.buffers = 0;
    ci_pointer(p.user, end - 32);
    CHECK(ci_reason(&p, "PS owner mapping"));
    p.sites[0].words = 4;
    ci_pointer(p.user, end - 16);
    CHECK(ci_reason(&p, "PS owner mapping"));
    p.sites[0].reached = false;
    CHECK(ci_reason(&p, "image_source_unreached"));
    p.sites[0].reached = true;
    p.sites[0].user = 1;
    CHECK(ci_reason(&p, "image_source"));
    p.sites[0].user = 0;
    p.sites[0].first = 4;
    CHECK(ci_reason(&p, "image_source"));
    p.sites[0].first = 0;
    p.sites[0].offset = 1;
    CHECK(ci_reason(&p, "image_source"));
    p.sites[0].offset = 0;
    ci_pointer(p.user, (UINT64_C(1) << 48) - 4);
    CHECK(ci_reason(&p, "image_source_address"));
    p = ci_plan();
    CHECK(rl_orbis_agc_write(ci_store, p.user + 8, 32));
    ci_pointer(p.user + 8, ci_store);
    p.sites[1] = (rl_ci_site){ .user = 8, .words = 8, .store = true, .reached = true };
    CHECK(ci_reason(&p, "image_descriptor_alias"));
}

TEST(orbis_ci_stale)
{
    CHECK(ci_setup());
    rl_ci_plan p = ci_plan();
    CHECK(rl_orbis_agc_write(ci_table, p.user, 64));
    ci_pointer(p.user, ci_table);
    p.sites[0] = (rl_ci_site){ .words = 16, .reached = true };
    p.buffers = 1;
    p.buffer[0] = (rl_ps_draw_range){ ci_table + 64, 4, false };
    uint64_t changed[] = { ci_store + 65535, ci_table + 63, ci_table + 64 };
    rl_ci_witness w;
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(rl_ps_versions_lock());
        CHECK(!rl_ci_check_locked(&p, &w));
        CHECK(!rl_ci_recheck_locked(&w));
        rl_ps_versions_unlock();
        uint8_t byte = 17;
        CHECK(rl_orbis_agc_write(changed[i], &byte, 1));
        CHECK(rl_ps_versions_lock());
        CHECK(same_reason(rl_ci_recheck_locked(&w), "PS owner version changed"));
        rl_ps_versions_unlock();
    }
    CHECK(same_reason(rl_ci_check_locked(&p, &w), "PS owner unavailable"));
    CHECK_EQ(w.owner.count, 0);
}

TEST(orbis_ci_remap)
{
    uint64_t io = ci_setup();
    CHECK(io);
    rl_ci_plan p = ci_plan();
    rl_ci_witness w;
    CHECK(rl_ps_versions_lock());
    CHECK(!rl_ci_check_locked(&p, &w));
    rl_ps_versions_unlock();
    CHECK_EQ(rl_orbis_munmap(ps_gpu, 2 * page_bytes), 0);
    CHECK_EQ(ps_map(io, ps_gpu, 2 * page_bytes, 2, RL_ORBIS_PROT_GPU_READ), 0);
    CHECK(rl_ps_versions_lock());
    CHECK(same_reason(rl_ci_recheck_locked(&w), "PS owner mapping changed"));
    rl_ps_versions_unlock();
    CHECK(ci_reason(&p, NULL));
    CHECK_EQ(ps_map(io, ci_table + 2 * page_bytes, page_bytes, 1, RL_ORBIS_PROT_GPU_WRITE), 0);
    p.user[0] = (uint32_t)((ci_table + 2 * page_bytes) >> 8);
    CHECK(ci_reason(&p, "PS owner rights"));
}

static int64_t ci_cpu(const rl_ci_plan *p, unsigned repeats, bool check)
{
    struct timespec start, end;
    rl_ci_witness w;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &start))
        return -1;
    for (unsigned i = 0; i < repeats; ++i) {
        if (!rl_ps_versions_lock())
            return -1;
        const char *why = check ? rl_ci_check_locked(p, &w) : NULL;
        rl_ps_versions_unlock();
        if (why)
            return -1;
    }
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &end))
        return -1;
    return (end.tv_sec - start.tv_sec) * INT64_C(1000000000) + end.tv_nsec - start.tv_nsec;
}

TEST(orbis_ci_cpu_pairs)
{
    CHECK(ci_setup());
    rl_ci_plan p = ci_plan();
    p.buffers = 1;
    p.buffer[0] = (rl_ps_draw_range){ ci_table + 64, 512, false };
    CHECK(rl_orbis_agc_write(ci_table, p.user, 64));
    for (unsigned table = 0; table < 2; ++table) {
        if (table) {
            ci_pointer(p.user, ci_table);
            p.sites[0] = (rl_ci_site){ .words = 16, .reached = true };
            p.sites[1] = (rl_ci_site){ .words = 16, .first = 8, .store = true, .reached = true };
        }
        CHECK(ci_reason(&p, NULL));
        CHECK(ci_cpu(&p, 2048, true) > 0);
        for (unsigned pair = 0; pair < 12; ++pair) {
            int64_t ns[2];
            for (unsigned i = 0; i < 2; ++i) {
                unsigned arm = i ^ (pair & 1);
                ns[arm] = ci_cpu(&p, 1024, arm != 0);
                CHECK(ns[arm] > 0);
            }
            fprintf(stderr, "CI_PAIR %u %u 1024 %" PRId64 " %" PRId64 "\n", table, pair, ns[0], ns[1]);
        }
    }
}
