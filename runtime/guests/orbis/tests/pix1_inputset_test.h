#include "pix1_issue.h"

static void pix_pointer(uint32_t *words, uint64_t address)
{
    words[0] = (uint32_t)address;
    words[1] = (uint32_t)(address >> 32);
}

static bool pix_seed(uint64_t io, const uint32_t data[32])
{
    uint64_t alias = ps_gpu + 5 * page_bytes;
    return !ps_map(io, alias, 2 * page_bytes, 1, rw) &&
           rl_orbis_write(alias, data, 128) && !rl_orbis_munmap(alias, page_bytes);
}

static uint64_t pix_setup(uint32_t data[32])
{
    uint64_t io = owner_setup();
    for (unsigned i = 0; i < 32; ++i)
        data[i] = 210 + i;
    pix_pointer(data + 17, ps_gpu + 32);
    pix_pointer(data + 8, ps_gpu);
    data[10] = 16;
    data[11] = 0;
    return io && pix_seed(io, data) ? io : 0;
}

static rl_pix1_program pix_program(void)
{
    rl_pix1_program p = {
        .ticket = 51, .authored = true, .isolated = true, .users = 2, .written = 3, .required = 3,
        .max_storage_bytes = 4096, .known = owner_ranges + 2, .known_count = 1, .count = 3,
        .hints = { { 1, RL_PIX1_PAIR, 0, 0, 64, 16 }, { 2, RL_PIX1_PAIR, 1, 1, 0, 16 },
                   { 3, RL_PIX1_BUFFER, 2, 0, 8, 8 } }
    };
    pix_pointer(p.user, ps_gpu);
    return p;
}

TEST(orbis_pix_input_exact)
{
    uint32_t data[32];
    uint64_t io = pix_setup(data);
    CHECK(io);
    rl_pix1_program p = pix_program();
    const unsigned first[] = { 16, 8, 2 };
    for (unsigned n = 1; n <= 3; ++n) {
        p.count = n;
        rl_pix1_set *set = NULL;
        CHECK(!rl_pix1_resolve(&p, &set));
        const rl_pix1_inputs *in = rl_pix1_projection(set);
        rl_pix1_source source;
        CHECK(!rl_pix1_inputs_source(in, p.ticket, &source));
        CHECK_EQ(source.range_count, n);
        CHECK_EQ(source.range_capacity, n);
        CHECK_EQ(source.written, 3);
        CHECK(!memcmp(source.users, p.user, sizeof p.user));
        CHECK(!rl_pix1_at(set, 0) && !rl_pix1_at(set, n + 1));
        for (unsigned j = 0; j < n; ++j) {
            const rl_pix1_range *row = rl_pix1_at(set, j + 1);
            CHECK(row && row->version && row->copy);
            CHECK_EQ(row->addr, ps_gpu + 4 * first[j]);
            CHECK_EQ(row->bytes, p.hints[j].bytes);
            CHECK(row->copy == source.ranges[n - 1 - j].copy);
            CHECK(!memcmp(row->copy, data + first[j], row->bytes));
        }
        if (n == 3) {
            uint32_t changed[32] = {0};
            CHECK(pix_seed(io, changed));
            CHECK(!memcmp(rl_pix1_at(set, 3)->copy, data + 2, 8));
        }
        rl_pix1_release(set);
    }
}

static unsigned pix_changed_at, pix_observed;
static bool pix_target, pix_changed;

static void pix_change(unsigned count)
{
    pix_observed = count;
    if (count != pix_changed_at || !rl_ps_versions_lock())
        return;
    rl_versions_write_locked(pix_target ? owner_ranges[2].addr : ps_gpu + 68, 4);
    pix_changed = true;
    rl_ps_versions_unlock();
}

static bool pix_stop(const rl_pix1_program *p, const char *reason)
{
    rl_pix1_set *set = NULL;
    const char *why = rl_pix1_resolve(p, &set);
    bool stopped = !set && same_reason(why, reason);
    rl_pix1_release(set);
    return stopped;
}

TEST(orbis_pix_input_stale)
{
    uint32_t data[32];
    CHECK(pix_setup(data));
    rl_pix1_program p = pix_program();
    p.after_copy = pix_change;
    for (unsigned i = 1; i <= 3; ++i) {
        pix_changed_at = i;
        pix_changed = false;
        answer_reads = 0;
        test_orbis_pread_size = answer_trace;
        CHECK(pix_stop(&p, "PIX1 version changed"));
        test_orbis_pread_size = NULL;
        CHECK(pix_changed);
        bool stopped_before_child = pix_observed == i && answer_reads == (i == 3 ? 40 : 16 * i);
        CHECK(stopped_before_child);
    }
    pix_target = true;
    pix_changed_at = 1;
    CHECK(pix_stop(&p, "PS owner version changed"));
    CHECK_EQ(pix_observed, 1);
}

static uint64_t pix_io;

static void pix_overwrite(unsigned count)
{
    uint32_t changed[32] = {0};
    pix_observed = count;
    if (count == 1)
        pix_changed = pix_seed(pix_io, changed);
}

TEST(orbis_pix_input_change)
{
    uint32_t data[32], changed;
    pix_io = pix_setup(data);
    CHECK(pix_io && data[17]);
    rl_pix1_program p = pix_program();
    p.after_copy = pix_overwrite;
    pix_changed = false;
    CHECK(pix_stop(&p, "PS owner mapping changed"));
    CHECK(pix_changed && pix_observed == 1);
    CHECK(rl_orbis_agc_read(ps_gpu + 68, &changed, 4));
    CHECK_EQ(changed, 0);
}

TEST(orbis_pix_input_roots)
{
    uint32_t data[32];
    CHECK(pix_setup(data));
    rl_pix1_program p = pix_program();
    p.hints[2].kind = RL_PIX1_PAIR;
    rl_pix1_set *set = NULL;
    CHECK(!rl_pix1_resolve(&p, &set));
    CHECK(!memcmp(rl_pix1_at(set, 3)->copy, data + 2, 8));
    rl_pix1_release(set);
    p.count = 1;
    p.users = 32;
    p.written = p.required = UINT32_C(15) << 28;
    p.hints[0] = (rl_pix1_read){ 1, RL_PIX1_BUFFER, 0, 28, 4, 4 };
    pix_pointer(p.user + 28, ps_gpu);
    p.user[29] |= 1u << 16;
    p.user[30] = 8;
    CHECK(!rl_pix1_resolve(&p, &set));
    CHECK_EQ(rl_pix1_projection(set)->source.users[0], 0);
    CHECK(!memcmp(rl_pix1_at(set, 1)->copy, data + 1, 4));
    rl_pix1_release(set);
    p.user[29] += 1u << 16;
    CHECK(pix_stop(&p, "PIX1 buffer controls"));
}

TEST(orbis_pix_input_program)
{
    uint32_t data[32];
    CHECK(pix_setup(data));
    rl_pix1_program p = pix_program();
    p.authored = false;
    CHECK(pix_stop(&p, "PIX1 live reads unsupported"));
    p.authored = true;
    p.isolated = false;
    CHECK(pix_stop(&p, "PIX1 writers unsealed"));
    p.isolated = true;
    p.repeat = true;
    CHECK(pix_stop(&p, "PIX1 repeat unsupported"));
    p.repeat = false;
    p.ticket = 0;
    CHECK(pix_stop(&p, "PIX1 program"));
    p = pix_program();
    p.count = RL_PIX1_ROWS + 1;
    CHECK(pix_stop(&p, "PIX1 range limit"));
    p = pix_program();
    p.known = owner_ranges;
    CHECK(pix_stop(&p, "PIX1 targets"));
    p = pix_program();
    p.written = 1;
    CHECK(pix_stop(&p, "PIX1 unwritten input"));
    p.required = 1;
    CHECK(pix_stop(&p, "PIX1 unwritten input"));
    p = pix_program();
    p.hints[2].site = 4;
    CHECK(pix_stop(&p, "PIX1 site"));
    p.hints[2].site = 3;
    p.hints[2].kind = 0;
    CHECK(pix_stop(&p, "PIX1 site"));
    p = pix_program();
    p.hints[1].parent = 2;
    CHECK(pix_stop(&p, "PIX1 dependency"));
    p.hints[1].parent = 1;
    p.hints[1].word = UINT32_MAX;
    CHECK(pix_stop(&p, "PIX1 dependency"));
    p = pix_program();
    p.hints[2].word = 1;
    CHECK(pix_stop(&p, "PIX1 dependency"));
    p = pix_program();
    const unsigned bad[] = { 0, 2, 12, 68, UINT32_MAX };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        p.hints[2].bytes = bad[i];
        CHECK(pix_stop(&p, "PIX1 extent"));
    }
    p = pix_program();
    p.hints[0].offset = 2;
    CHECK(pix_stop(&p, "PIX1 extent"));
    p = pix_program();
    pix_pointer(p.user, (UINT64_C(1) << 48) - 68);
    CHECK(pix_stop(&p, "PIX1 address"));
    pix_pointer(p.user, ps_gpu + 1);
    CHECK(pix_stop(&p, "PIX1 address"));
    p = pix_program();
    p.hints[2].offset = 12;
    CHECK(pix_stop(&p, "PIX1 buffer bounds"));
    p = pix_program();
    p.hints[2].parent = 1;
    CHECK(pix_stop(&p, "PIX1 buffer controls"));
    p = pix_program();
    p.hints[1].offset = 32;
    CHECK(pix_stop(&p, "PIX1 input overlap"));
    p = pix_program();
    rl_orbis_versions_enable(false);
    CHECK(pix_stop(&p, "PIX1 versions unavailable"));
}

TEST(orbis_pix_input_mapping)
{
    uint32_t data[32];
    uint64_t io = pix_setup(data);
    CHECK(io);
    rl_pix1_program p = pix_program();
    p.count = 1;
    p.hints[0].offset = 0;
    pix_pointer(p.user, owner_ranges[2].addr + 4);
    answer_reads = 0;
    test_orbis_pread_size = answer_trace;
    CHECK(pix_stop(&p, "PIX1 target overlap"));
    pix_pointer(p.user, owner_ranges[1].addr);
    CHECK(pix_stop(&p, "PS retry writers"));
    pix_pointer(p.user, ps_gpu + 6 * page_bytes);
    CHECK(pix_stop(&p, "PS read unmapped"));
    CHECK_EQ(answer_reads, 0);
    test_orbis_pread_size = NULL;
    CHECK_EQ(ps_map(io, ps_gpu + 6 * page_bytes, 2 * page_bytes, 1, rw), 0);
    pix_pointer(p.user, ps_gpu);
    CHECK(pix_stop(&p, "PS read unsupported view"));
    CHECK_EQ(rl_orbis_munmap(ps_gpu + 6 * page_bytes, page_bytes), 0);
    CHECK_EQ(ps_map(io, ps_gpu + 6 * page_bytes, 2 * page_bytes, 1, RL_ORBIS_PROT_GPU_WRITE), 0);
    pix_pointer(p.user, ps_gpu + 6 * page_bytes);
    CHECK(pix_stop(&p, "PS read denied"));
    CHECK_EQ(rl_orbis_munmap(ps_gpu + 6 * page_bytes, page_bytes), 0);
    pix_pointer(p.user, ps_gpu);
    p.hints[0].bytes = 64;
    ci_reads = 0;
    test_orbis_pread_size = ci_fail_copy;
    CHECK(pix_stop(&p, "PS read copy failed"));
    test_orbis_pread_size = NULL;
    CHECK_EQ(ci_reads, 1);
    p.count = RL_PIX1_ROWS;
    for (unsigned i = 0; i < p.count; ++i)
        p.hints[i] = (rl_pix1_read){ i + 1, RL_PIX1_PAIR, 0, 0, 64 * i, 64 };
    rl_pix1_set *set = NULL;
    CHECK(!rl_pix1_resolve(&p, &set));
    CHECK(rl_pix1_at(set, RL_PIX1_ROWS));
    rl_pix1_release(set);
}

#ifdef RL_ORBIS_TEST_PIX1_ALLOC
#include "ps_inputs.h"
static _Thread_local bool pix_deny_storage;
rl_ps_inputs *__real_rl_ps_inputs_new(void);
rl_ps_inputs *__wrap_rl_ps_inputs_new(void);
rl_ps_inputs *__wrap_rl_ps_inputs_new(void)
{
    if (!pix_deny_storage)
        return __real_rl_ps_inputs_new();
    pix_deny_storage = false;
    return NULL;
}

TEST(orbis_pix_input_allocation)
{
    rl_pix1_program p = pix_program();
    pix_deny_storage = true;
    CHECK(pix_stop(&p, "PIX1 allocation"));
    CHECK(!pix_deny_storage);
}
#endif

TEST(orbis_pix_input_cpu)
{
    uint32_t data[32];
    CHECK(pix_setup(data));
    rl_pix1_program p = pix_program();
    for (unsigned n = 1; n <= 3; ++n) {
        p.count = n;
        for (unsigned sample = 0; sample <= 5; ++sample) {
            struct timespec start, end;
            CHECK_EQ(clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &start), 0);
            for (unsigned draw = 0; draw < 256; ++draw) {
                rl_pix1_set *set = NULL;
                CHECK(!rl_pix1_resolve(&p, &set));
                rl_pix1_release(set);
            }
            CHECK_EQ(clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &end), 0);
            int64_t ns = (end.tv_sec - start.tv_sec) * INT64_C(1000000000) + end.tv_nsec - start.tv_nsec;
            CHECK(ns > 0);
            if (sample)
                fprintf(stderr, "PIX_INPUT_CPU %u %u 256 %" PRId64 "\n", n, sample, ns);
        }
    }
}

TEST(orbis_pix_issue_contract)
{
    uint32_t data[32];
    CHECK(pix_setup(data));
    rl_pix1_row row = { .key = { .layout_version = 1, .stage = 1, .controls.users = 2, .user_mask = 3 } };
    rl_pix1_link link = { .row = &row, .ticket = 51, .written = 3 };
    pix_pointer(link.users, ps_gpu);
    rl_pix1_program p = pix_program();
    p.count = 0;
    rl_pix1_issue plan = { .pin = &row, .ticket = link.ticket };
    CHECK(pix_stop(&p, "PIX1 program"));
    CHECK(same_reason(rl_pix1_convert(&link, NULL, &p), "PIX1 missing plan"));
    CHECK(same_reason(rl_pix1_convert(&link, &plan, &p), "PIX1 missing plan"));
    plan.form = RL_PIX1_NO_READS;
    CHECK(!rl_pix1_convert(&link, &plan, &p));
    CHECK(p.no_reads && !p.count);
    rl_pix1_set *set = NULL;
    CHECK(!rl_pix1_resolve(&p, &set));
    const rl_pix1_inputs *empty = rl_pix1_projection(set);
    CHECK(empty && !empty->source.range_count && !empty->source.range_capacity && !rl_pix1_at(set, 1));
    rl_pix1_release(set);
    p.no_reads = false;
    rl_pix1_site site[] = { { 1, 1, 0, 4 }, { 2, 1, 2, 2 } };
    row.requirements.sites = site;
    row.requirements.site_count = row.key.limits.ranges = 2;
    CHECK(same_reason(rl_pix1_convert(&link, &plan, &p), "PIX1 incomplete plan"));
    rl_pix1_demand d[] = {
        { 1, 0, RL_PIX1_PAIR, RL_PIX1_USER, 0, 0, 64, 16 },
        { 2, 2, RL_PIX1_PAIR, RL_PIX1_READ, 1, 1, 4, 8 }
    };
    plan = (rl_pix1_issue){ &row, link.ticket, 3, RL_PIX1_EXACT, 2, d };
    d[1].bytes = 4;
    bool size_refused = same_reason(rl_pix1_convert(&link, &plan, &p), "PIX1 issue size");
    CHECK(size_refused);
    d[1].bytes = 8;
    d[1].parent = 0;
    CHECK(same_reason(rl_pix1_convert(&link, &plan, &p), "PIX1 missing dependency"));
    d[1].parent = 1;
    d[0].origin = RL_PIX1_READ;
    d[0].parent = 2;
    CHECK(same_reason(rl_pix1_convert(&link, &plan, &p), "PIX1 cyclic or forward dependency"));
    d[0].origin = RL_PIX1_USER;
    d[0].parent = 0;
    d[1].site = 1;
    CHECK(same_reason(rl_pix1_convert(&link, &plan, &p), "PIX1 duplicate site"));
    d[1].site = 2;
    plan.count = RL_PIX1_ROWS + 1;
    CHECK(same_reason(rl_pix1_convert(&link, &plan, &p), "PIX1 issue limit"));
    plan.count = 2;
    d[1].offset = UINT32_MAX;
    CHECK(same_reason(rl_pix1_convert(&link, &plan, &p), "PIX1 issue offset"));
    d[1].offset = 4;
    d[1].word = 3;
    CHECK(same_reason(rl_pix1_convert(&link, &plan, &p), "PIX1 dependency slice"));
    d[1].word = 1;
    d[1].node = 3;
    CHECK(same_reason(rl_pix1_convert(&link, &plan, &p), "PIX1 issue site"));
    d[1].node = 2;
    site[1].kind = 2;
    CHECK(same_reason(rl_pix1_convert(&link, &plan, &p), "PIX1 unproved extent"));
    site[1].kind = 1;
    d[1].kind = RL_PIX1_BUFFER;
    CHECK(same_reason(rl_pix1_convert(&link, &plan, &p), "PIX1 issue kind"));
    d[1].kind = RL_PIX1_PAIR;
    plan.authorized = 1;
    CHECK(same_reason(rl_pix1_convert(&link, &plan, &p), "PIX1 issue authority"));
    plan.authorized = 3;
    plan.ticket++;
    CHECK(same_reason(rl_pix1_convert(&link, &plan, &p), "PIX1 issue identity"));
    plan.ticket--;
    CHECK(!p.count && !p.no_reads);
    CHECK(!rl_pix1_convert(&link, &plan, &p));
    CHECK(!rl_pix1_resolve(&p, &set));
    CHECK(!memcmp(rl_pix1_at(set, 1)->copy, data + 16, 16));
    CHECK(!memcmp(rl_pix1_at(set, 2)->copy, data + 9, 8));
    rl_pix1_release(set);
}
