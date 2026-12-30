static void *ps_map_during_wait(void *arg)
{
    uint64_t addr, at = UINT64_C(0x202000000);
    int flags = RL_ORBIS_MAP_FIXED | RL_ORBIS_MAP_PRIVATE | RL_ORBIS_MAP_ANON;
    return !rl_orbis_mmap(at, page_bytes, 3, flags, -1, 0, &addr) && addr == at ? NULL : arg;
}

static void *ps_video_during_wait(void *arg)
{
    return rl_orbis_video_begin(1, 0, 0) ? NULL : arg;
}

TEST(orbis_ps_refill_wait)
{
    CHECK(ps_refill_setup());
    rl_video_range range = { ps_gpu + page_bytes, 4 };
    CHECK(rl_orbis_video_register(1, 0, 1, &range));
    CHECK(rl_orbis_video_enqueue(1, 0, 0));
    rl_ps_refill r;
    rl_ps_site s = ps_site(0, 1);
    CHECK(!ps_begin(&r, &s, 1));
    rl_ps_request q = ps_request(&r, 0);
    CHECK_EQ(rl_ps_refill_step(&r, &q, &ps_clean), RL_PS_REPEAT);
    pthread_t mapper, video;
    CHECK_EQ(pthread_create(&mapper, NULL, ps_map_during_wait, &r), 0);
    CHECK_EQ(pthread_create(&video, NULL, ps_video_during_wait, &r), 0);
    void *mapped, *begun;
    CHECK_EQ(pthread_join(mapper, &mapped), 0);
    CHECK_EQ(pthread_join(video, &begun), 0);
    CHECK(!mapped && !begun);
    CHECK(rl_orbis_video_end(1, 0));
    CHECK(rl_orbis_video_cancel(1));
    CHECK_EQ(rl_ps_refill_step(&r, &ps_empty, &ps_clean), RL_PS_RESTART);
    rl_ps_refill_end();
}

TEST(orbis_ps_refill_witness)
{
    CHECK(ps_refill_setup());
    rl_ps_refill r;
    rl_ps_site s = ps_site(0, 1);
    CHECK(!ps_begin(&r, &s, 1));
    rl_ps_request q = ps_request(&r, 0);
    CHECK_EQ(rl_ps_refill_step(&r, &q, &ps_clean), RL_PS_REPEAT);
    CHECK(r.entries[0].token);
    CHECK(ps_stop(&r, &q, &ps_clean, "PS retry stale"));
    CHECK(!ps_begin(&r, &s, 1));
    q = ps_request(&r, 0);
    CHECK_EQ(rl_ps_refill_step(&r, &q, &ps_clean), RL_PS_REPEAT);
    r.entries[0].token = 0;
    CHECK(ps_stop(&r, &ps_empty, &ps_clean, "PS retry writers"));
    CHECK(!ps_begin(&r, &s, 1));
    q = ps_request(&r, 0);
    CHECK_EQ(rl_ps_refill_step(&r, &q, &ps_clean), RL_PS_REPEAT);
    CHECK(rl_ps_versions_lock());
    rl_versions_write_locked(ps_gpu + 3, 1);
    rl_ps_versions_unlock();
    CHECK(rl_ps_refill_step(&r, &ps_empty, &ps_clean) != RL_PS_COMPLETE);
    CHECK(!r.stop && r.restarted && !r.count);
    rl_ps_refill_end();
    rl_orbis_versions_enable(false);
    CHECK(same_reason(ps_begin(&r, &s, 1), "PS retry writers"));
}

TEST(orbis_ps_refill_no_token)
{
    CHECK(ps_refill_setup());
    rl_ps_refill r;
    rl_ps_site s = ps_site(0, 1);
    rl_video_range adjacent = { ps_gpu + 4, 1 };
    CHECK(rl_orbis_video_register(1, 0, 1, &adjacent));
    CHECK(!ps_begin(&r, &s, 1));
    rl_ps_request q = ps_request(&r, 0);
    CHECK(ps_stop(&r, &q, &ps_clean, "PS retry writers"));
    CHECK(rl_orbis_video_cancel(1));
}

static bool ps_discarded(const rl_ps_refill *r)
{
    static const rl_ps_entry empty[RL_PS_REPEATS];
    return !r->complete && !r->bytes && !r->count && !memcmp(r->entries, empty, sizeof empty);
}

TEST(orbis_ps_refill_restart)
{
    ps_writer w = { ps_refill_setup(), { 11, 22, 33 } };
    CHECK(w.io && !ps_write_alias(&w));
    rl_ps_site sites[] = { ps_site(RL_ORBIS_PAGE - 4, 2), ps_site(RL_ORBIS_PAGE + 4, 1) };
    rl_ps_refill r;
    CHECK(!ps_begin(&r, sites, 2));
    sites[0].base = 0;
    rl_ps_request q = ps_request(&r, 0);
    CHECK_EQ(rl_ps_refill_step(&r, &q, &ps_clean), RL_PS_REPEAT);
    CHECK_EQ(r.entries[0].data[0], 11);
    CHECK_EQ(r.entries[0].data[1], 22);
    uint64_t first = r.epoch;
    w = (ps_writer){ w.io, { 44, 55, 66 } };
    CHECK(!ps_write_alias(&w));
    q = ps_request(&r, 1);
    CHECK(rl_ps_refill_step(&r, &q, &ps_clean) == RL_PS_RESTART);
    CHECK(ps_discarded(&r));
    CHECK(r.epoch != first && r.sites[0].base == ps_gpu && r.repeats == 2);
    for (unsigned i = 0; i < 2; ++i) {
        q = ps_request(&r, i);
        CHECK_EQ(rl_ps_refill_step(&r, &q, &ps_clean), RL_PS_REPEAT);
    }
    CHECK_EQ(r.entries[0].data[0], 44);
    CHECK_EQ(r.entries[0].data[1], 55);
    CHECK_EQ(r.entries[1].data[0], 66);
    CHECK_EQ(rl_ps_refill_step(&r, &ps_empty, &ps_clean), RL_PS_COMPLETE);
    rl_ps_refill_end();
}

TEST(orbis_ps_refill_conflict)
{
    ps_writer w = { ps_refill_setup(), { 11, 22, 33 } };
    CHECK(w.io && !ps_write_alias(&w));
    rl_ps_site s = ps_site(RL_ORBIS_PAGE - 4, 2);
    rl_ps_refill r;
    CHECK(!ps_begin(&r, &s, 1));
    for (unsigned i = 0; i < 2; ++i) {
        rl_ps_request q = ps_request(&r, 0);
        CHECK_EQ(rl_ps_refill_step(&r, &q, &ps_clean), RL_PS_REPEAT);
        CHECK_EQ(r.entries[0].data[0], w.value[0]);
        ++w.value[0];
        CHECK(!ps_write_alias(&w));
        rl_ps_action action = rl_ps_refill_step(&r, &ps_empty, &ps_clean);
        CHECK_EQ(action, i ? RL_PS_STOP : RL_PS_RESTART);
        CHECK(ps_discarded(&r));
    }
    CHECK_EQ(r.repeats, 3);
    CHECK(ps_stop(&r, &ps_empty, &ps_clean, "PS retry version changed"));
    CHECK(!ps_begin(&r, &s, 1));
    rl_ps_request old = ps_request(&r, 0);
    CHECK(!ps_write_alias(&w));
    CHECK_EQ(rl_ps_refill_step(&r, &old, &ps_clean), RL_PS_RESTART);
    CHECK(ps_discarded(&r));
    CHECK(ps_stop(&r, &old, &ps_clean, "PS retry stale"));
}

TEST(orbis_ps_refill_budget)
{
    CHECK(ps_refill_setup());
    rl_ps_site sites[RL_PS_SITE_LIMIT];
    for (unsigned i = 0; i < RL_PS_SITE_LIMIT; ++i)
        sites[i] = ps_site(256 + 4 * i, 1);
    for (unsigned n = 31; n <= 32; ++n) {
        rl_ps_refill r;
        CHECK(!ps_begin(&r, sites, RL_PS_SITE_LIMIT));
        for (unsigned i = 0; i < n; ++i) {
            rl_ps_request q = ps_request(&r, i);
            CHECK_EQ(rl_ps_refill_step(&r, &q, &ps_clean), RL_PS_REPEAT);
        }
        CHECK(rl_ps_versions_lock());
        rl_versions_write_locked(ps_gpu + 256, 1);
        rl_ps_versions_unlock();
        rl_ps_action action = rl_ps_refill_step(&r, &ps_empty, &ps_clean);
        CHECK_EQ(action, n == 31 ? RL_PS_RESTART : RL_PS_STOP);
        CHECK(ps_discarded(&r));
        CHECK_EQ(r.repeats, 32);
        rl_ps_request q = ps_request(&r, 0);
        CHECK(ps_stop(&r, &q, &ps_clean, "PS retry limit 32"));
    }
}
