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

extern _Thread_local size_t test_orbis_reject_delta;
static const uint64_t ps_color = UINT64_C(0x201000000) + 128;
static const uint32_t ps_rw = RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;

typedef struct ps_frame {
    uint32_t left, pixels[16], right;
} ps_frame;

static bool ps_frame_is(const ps_frame *expected)
{
    ps_frame got;
    return rl_orbis_agc_read(ps_color - 4, &got, sizeof got) && !memcmp(&got, expected, sizeof got);
}

static uint64_t ps_color_setup(ps_frame *frame)
{
    uint64_t io = ps_refill_setup();
    memset(frame, 0x53, sizeof *frame);
    if (!io || ps_map(io, ps_color - 128, 4 * page_bytes, 1, ps_rw) ||
        !rl_orbis_agc_write(ps_color - 4, frame, sizeof *frame))
        return 0;
    return io;
}

static const char *ps_open_color(rl_ps_refill *r, uint64_t target)
{
    rl_ps_site sites[] = { ps_site(0, 1), ps_site(8, 2) };
    return rl_ps_refill_color(r, RL_PS_ISOLATED_FIXTURE, sites, 2, target, sizeof r->pixels);
}

static bool ps_render(rl_ps_refill *r, unsigned char color)
{
    for (unsigned i = 0; i < 2; ++i) {
        memset(r->pixels, 0xcd, sizeof r->pixels);
        rl_ps_request q = ps_request(r, i);
        if (rl_ps_refill_step(r, &q, &ps_clean) != RL_PS_REPEAT ||
            memcmp(r->pixels, r->original, sizeof r->pixels))
            return false;
    }
    memset(r->pixels, color, sizeof r->pixels);
    return rl_ps_refill_step(r, &ps_empty, &ps_clean) == RL_PS_COMPLETE;
}

TEST(orbis_ps_refill_preflight)
{
    ps_frame frame;
    uint64_t io = ps_color_setup(&frame);
    CHECK(io);
    rl_ps_refill r;
    rl_ps_site s = ps_site(0, 1);
    CHECK(same_reason(rl_ps_refill_color(&r, RL_PS_UNPROVEN, &s, 1, ps_color, 64), "PS retry writers"));
    CHECK(same_reason(rl_ps_refill_color(&r, RL_PS_ISOLATED_FIXTURE, &s, 1, ps_color, 32),
                      "PS retry color target"));
    CHECK(same_reason(ps_open_color(&r, ps_gpu), "PS retry color target"));
    CHECK(same_reason(ps_open_color(&r, ps_color + 1), "PS retry color target"));
    CHECK(same_reason(ps_open_color(&r, ps_color - 128 + page_bytes - 4), "PS retry target"));
    uint64_t alias = ps_color - 128 + 2 * page_bytes;
    CHECK_EQ(ps_map(io, alias, 4 * page_bytes, 1, rw), 0);
    CHECK(same_reason(ps_open_color(&r, ps_color), "PS retry color target"));
    CHECK(same_reason(ps_open_color(&r, alias), "PS retry target"));
    CHECK_EQ(rl_orbis_munmap(alias, page_bytes), 0);
    test_orbis_reject_delta = 4 * page_bytes;
    CHECK(same_reason(ps_open_color(&r, ps_color), "PS retry color mapping"));
    CHECK(!test_orbis_reject_delta && !r.target_token && !r.epoch);
    CHECK(ps_frame_is(&frame));
    CHECK(!ps_begin(&r, &s, 1));
    CHECK_EQ(rl_ps_refill_step(&r, &ps_empty, &ps_clean), RL_PS_COMPLETE);
    CHECK_EQ(rl_ps_refill_commit(&r), RL_PS_STOP);
    CHECK(same_reason(r.stop, "PS retry color missing"));
    rl_ps_refill_end();
    CHECK(!ps_open_color(&r, ps_color));
    CHECK_EQ(rl_ps_refill_commit(&r), RL_PS_STOP);
    CHECK(same_reason(r.stop, "PS retry incomplete"));
    rl_ps_refill_end();
    CHECK(!ps_open_color(&r, ps_color));
    CHECK(ps_render(&r, 0xfd));
    rl_video_range edge = { ps_color + sizeof r.pixels, 1 };
    CHECK(rl_orbis_video_register(1, 0, 1, &edge));
    CHECK_EQ(rl_ps_refill_commit(&r), RL_PS_STOP);
    CHECK(same_reason(r.stop, "PS retry color target"));
    CHECK(!r.target_token && ps_frame_is(&frame));
    rl_ps_refill_end();
    CHECK(rl_orbis_video_cancel(1));
}

TEST(orbis_ps_refill_publish)
{
    ps_frame frame;
    CHECK(ps_color_setup(&frame));
    rl_ps_refill r;
    CHECK(!ps_open_color(&r, ps_color));
    CHECK(r.target_token && !memcmp(frame.pixels, r.original, sizeof r.original));
    CHECK(ps_render(&r, 0xa7));
    CHECK(ps_frame_is(&frame));
    CHECK(rl_ps_versions_lock());
    rl_versions_write_locked(ps_gpu + 15, 1);
    rl_ps_versions_unlock();
    CHECK(rl_ps_refill_commit(&r) == RL_PS_RESTART);
    CHECK(ps_discarded(&r) && r.repeats == 3 && ps_frame_is(&frame));
    CHECK(!memcmp(frame.pixels, r.pixels, sizeof r.pixels));
    CHECK(ps_render(&r, 0x36));
    uint64_t token = r.target_token;
    CHECK_EQ(rl_ps_refill_commit(&r), RL_PS_COMMITTED);
    CHECK(!rl_orbis_unchanged(ps_color, sizeof r.pixels, token));
    memset(frame.pixels, 0x36, sizeof frame.pixels);
    CHECK(ps_frame_is(&frame));
    memset(r.pixels, 0, sizeof r.pixels);
    CHECK_EQ(rl_ps_refill_commit(&r), RL_PS_STOP);
    CHECK(ps_frame_is(&frame));
    rl_ps_refill_end();
}

TEST(orbis_ps_refill_changed_input)
{
    ps_frame frame;
    ps_writer w = { ps_color_setup(&frame), { 11, 22, 33 } };
    CHECK(w.io && !ps_write_alias(&w));
    rl_ps_site sites[] = { ps_site(0, 1), ps_site(RL_ORBIS_PAGE - 4, 2) };
    rl_ps_refill r;
    CHECK(!rl_ps_refill_color(&r, RL_PS_ISOLATED_FIXTURE, sites, 2, ps_color, sizeof r.pixels));
    CHECK(ps_render(&r, 0xb3));
    CHECK_EQ(r.entries[1].data[1], 22);
    w.value[1] = 44;
    CHECK(!ps_write_alias(&w));
    CHECK_EQ(rl_ps_refill_commit(&r), RL_PS_RESTART);
    CHECK(ps_discarded(&r) && ps_frame_is(&frame));
    CHECK(ps_render(&r, 0xf3));
    CHECK_EQ(r.entries[1].data[1], 44);
    r.target_token = 0;
    CHECK_EQ(rl_ps_refill_commit(&r), RL_PS_STOP);
    CHECK(same_reason(r.stop, "PS retry writers") && ps_frame_is(&frame));
    rl_ps_refill_end();
}

TEST(orbis_ps_refill_changed_target)
{
    ps_frame frame;
    CHECK(ps_color_setup(&frame));
    rl_ps_refill r;
    CHECK(!ps_open_color(&r, ps_color));
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(ps_render(&r, 0xbc));
        ++frame.pixels[15];
        CHECK(rl_orbis_agc_write(ps_color + 60, &frame.pixels[15], 4));
        CHECK_EQ(rl_ps_refill_commit(&r), i ? RL_PS_STOP : RL_PS_RESTART);
        CHECK(ps_discarded(&r) && ps_frame_is(&frame));
        if (!i) {
            CHECK(!memcmp(frame.pixels, r.original, sizeof r.original));
            CHECK(!memcmp(frame.pixels, r.pixels, sizeof r.pixels));
        }
    }
    static const uint32_t zero[16];
    CHECK(!r.target_token && !memcmp(zero, r.original, sizeof zero) && !memcmp(zero, r.pixels, sizeof zero));
    CHECK(same_reason(r.stop, "PS retry version changed"));
    rl_ps_refill_end();
}

typedef struct ps_contender {
    pthread_barrier_t *ready;
    unsigned char color;
    rl_ps_action verdict;
    uint32_t reloaded[16];
} ps_contender;

static void *ps_compete(void *arg)
{
    ps_contender *c = arg;
    rl_ps_refill r;
    bool ready = !ps_open_color(&r, ps_color) && ps_render(&r, c->color);
    int rc = pthread_barrier_wait(c->ready);
    if (!ready || (rc && rc != PTHREAD_BARRIER_SERIAL_THREAD))
        return arg;
    c->verdict = rl_ps_refill_commit(&r);
    memcpy(c->reloaded, r.pixels, sizeof c->reloaded);
    rl_ps_refill_end();
    return NULL;
}

TEST(orbis_ps_refill_race)
{
    ps_frame frame;
    CHECK(ps_color_setup(&frame));
    pthread_barrier_t ready;
    CHECK_EQ(pthread_barrier_init(&ready, NULL, 2), 0);
    ps_contender c[] = { { .ready = &ready, .color = 0x3d }, { .ready = &ready, .color = 0xa9 } };
    pthread_t worker;
    CHECK_EQ(pthread_create(&worker, NULL, ps_compete, c), 0);
    void *other = ps_compete(c + 1), *first;
    CHECK_EQ(pthread_join(worker, &first), 0);
    CHECK_EQ(pthread_barrier_destroy(&ready), 0);
    CHECK(!other && !first);
    unsigned winner = c[0].verdict == RL_PS_COMMITTED ? 0 : 1;
    CHECK_EQ(c[winner].verdict, RL_PS_COMMITTED);
    CHECK_EQ(c[!winner].verdict, RL_PS_RESTART);
    memset(frame.pixels, c[winner].color, sizeof frame.pixels);
    CHECK(ps_frame_is(&frame));
    CHECK(!memcmp(c[!winner].reloaded, frame.pixels, sizeof frame.pixels));
}
