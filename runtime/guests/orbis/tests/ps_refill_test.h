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
    CHECK(ps_stop(&r, &ps_empty, &ps_clean, "PS retry version changed"));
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
    CHECK(same_reason(r.stop, "PS retry version changed"));
    rl_ps_refill_end();
    rl_orbis_versions_enable(false);
    CHECK(same_reason(ps_begin(&r, &s, 1), "PS retry writers"));
}
