static bool holder_busy(void)
{
    rl_ps_submit s = {0};
    const char *why = submit_begin(&s);
    if (!why)
        rl_ps_submit_recheck(&s, RL_PS_STOP);
    return same_reason(why, "PS submit PM4");
}

static uint64_t holder_io;
static bool holder_first, holder_indirect, holder_chain, holder_drew, holder_tail;

static bool holder_fetch(uint64_t addr, void *dst, size_t n)
{
    if (addr == holder_io)
        holder_first = holder_busy();
    if (addr == holder_io + 64)
        holder_indirect = holder_busy();
    if (addr == holder_io + 128)
        holder_chain = holder_busy();
    return rl_orbis_agc_read(addr, dst, n);
}

static bool holder_draw(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d)
{
    (void)p;
    (void)k;
    rl_orbis_pm4 *nested = user;
    rl_orbis_pm4_submit(nested, holder_io + 192, 1);
    holder_drew = d->count == 6 && d->instances == 7 && holder_busy();
    return true;
}

static void holder_done(bool ok)
{
    holder_tail = ok && holder_busy();
}

TEST(orbis_ps_holder_nested)
{
    holder_io = owner_setup();
    CHECK(holder_io && holder_ready());
    uint64_t ib = holder_io + 64, chain = holder_io + 128;
    uint32_t ring[] = { 0xc0023f00, (uint32_t)ib, (uint32_t)(ib >> 32), 4 };
    uint32_t hop[] = { 0xc0023f00, (uint32_t)chain, (uint32_t)(chain >> 32), 0x100009 };
    uint32_t draw[] = { 0xc0026900, 0x81, 0x80000000, 0x40004000, 0xc0002f00, 7, 0xc0012d00, 6, 2 };
    uint32_t filler = 0x80000000;
    CHECK(rl_orbis_write(holder_io, ring, sizeof ring));
    CHECK(rl_orbis_write(ib, hop, sizeof hop));
    CHECK(rl_orbis_write(chain, draw, sizeof draw));
    CHECK(rl_orbis_write(holder_io + 192, &filler, sizeof filler));
    rl_orbis_pm4 *nested = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){0});
    CHECK(nested);
    rl_orbis_pm4_callbacks cb = { .user = nested, .draw = holder_draw };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
    CHECK(p);
    p->read = holder_fetch;
    p->observe_done = holder_done;
    rl_orbis_pm4_submit(p, holder_io, 4);
    CHECK(holder_first);
    CHECK(holder_indirect);
    CHECK(holder_chain);
    CHECK(holder_drew);
    CHECK(holder_tail);
    CHECK(holder_ready());
    CHECK(!rl_orbis_pm4_run(p, holder_io, 3));
    CHECK(strstr(p->error, "runs past"));
    CHECK(holder_ready());
    rl_orbis_pm4_free(p);
    rl_orbis_pm4_free(nested);
}

static uint64_t holder_src, holder_dst;
static bool holder_reading, holder_writing;

static bool holder_read(uint64_t addr, void *dst, size_t n)
{
    if (addr == holder_src)
        holder_reading = holder_busy();
    return rl_orbis_agc_read(addr, dst, n);
}

static bool holder_write(uint64_t addr, const void *src, size_t n)
{
    if (addr == holder_dst)
        holder_writing = holder_busy();
    return rl_orbis_agc_write(addr, src, n);
}

TEST(orbis_ps_holder_transfers)
{
    uint64_t io = owner_setup(), mem;
    CHECK(io && holder_ready());
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAgcDcbDmaData,sceAgcDcbCopyData", 1), 0);
    CHECK_EQ(rl_orbis_mmap(0, page_bytes, rw, RL_ORBIS_MAP_ANON | RL_ORBIS_MAP_PRIVATE, -1, 0, &mem), 0);
    holder_src = mem;
    holder_dst = mem + 32;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){0});
    CHECK(p);
    p->ordered_memory = true;
    p->read = holder_read;
    p->write = holder_write;
    for (unsigned dma = 0; dma < 2; ++dma) {
        uint32_t value = 17 + dma, got;
        uint32_t words[] = { dma ? 0xc0055000u : 0xc0044000u, dma ? 0x80000000u : 0x100202u,
                             (uint32_t)mem, (uint32_t)(mem >> 32), (uint32_t)holder_dst, (uint32_t)(holder_dst >> 32), 4 };
        holder_reading = holder_writing = false;
        CHECK(rl_orbis_write(io, words, sizeof words));
        CHECK(rl_orbis_write(mem, &value, sizeof value));
        CHECK(rl_orbis_pm4_run(p, io, 6 + dma));
        CHECK(rl_orbis_read(holder_dst, &got, sizeof got));
        CHECK_EQ(got, value);
        CHECK(holder_reading);
        CHECK(holder_writing);
        CHECK(holder_ready());
    }
    rl_orbis_pm4_free(p);
}

TEST(orbis_ps_holder_retired)
{
    uint64_t io = owner_setup();
    uint32_t word = 0x80000000;
    CHECK(io && rl_orbis_write(io, &word, sizeof word));
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){0});
    CHECK(p);
    rl_ps_submit s = {0};
    CHECK(!submit_begin(&s));
    rl_ps_spans *out = submit_output(23, owner_ranges[2].addr);
    CHECK(out);
    CHECK(!rl_ps_submit_recheck(&s, RL_PS_COMPLETE));
    CHECK(rl_orbis_pm4_run(p, io, 1));
    CHECK(!rl_ps_submit_publish(&s, rl_ps_spans_publish_locked, out));
    CHECK_EQ(s.action, RL_PS_RESTART);
    CHECK(submit_value(0));
    rl_ps_spans_free(out);
    CHECK(!submit_begin(&s));
    CHECK(rl_orbis_pm4_run(p, io, 1));
    CHECK(same_reason(rl_ps_submit_recheck(&s, RL_PS_REPEAT), "PS retry PM4 changed"));
    CHECK_EQ(s.action, RL_PS_STOP);
    CHECK(holder_ready());
    rl_orbis_pm4_free(p);
}

static atomic_bool holder_waiting, holder_go, holder_entered, holder_release, holder_finished;
static bool holder_abandon;

static bool holder_park(uint64_t addr, void *dst, size_t n)
{
    holder_entered = true;
    if (holder_abandon)
        pthread_exit(&holder_abandon);
    while (!holder_release)
        sched_yield();
    return rl_orbis_agc_read(addr, dst, n);
}

static void *holder_worker(void *arg)
{
    holder_waiting = true;
    while (!holder_go)
        sched_yield();
    bool ok = rl_orbis_pm4_run(arg, holder_io, 1);
    holder_finished = true;
    return ok ? NULL : arg;
}

static rl_orbis_pm4 *holder_start(pthread_t *worker)
{
    uint32_t word = 0x80000000;
    if (!rl_orbis_write(holder_io, &word, sizeof word))
        return NULL;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){0});
    if (!p)
        return NULL;
    p->read = holder_park;
    if (pthread_create(worker, NULL, holder_worker, p)) {
        rl_orbis_pm4_free(p);
        return NULL;
    }
    while (!holder_waiting)
        sched_yield();
    holder_go = true;
    return p;
}

TEST(orbis_ps_holder_race)
{
    holder_io = owner_setup();
    CHECK(holder_io);
    pthread_t worker;
    rl_orbis_pm4 *p = holder_start(&worker);
    CHECK(p);
    rl_ps_submit s = {0};
    const char *first = submit_begin(&s);
    while (!holder_entered && !holder_finished)
        sched_yield();
    const char *during = first ? submit_begin(&s) : rl_ps_submit_recheck(&s, RL_PS_COMPLETE);
    holder_release = true;
    void *failed;
    CHECK_EQ(pthread_join(worker, &failed), 0);
    CHECK(holder_entered && !failed);
    if (same_reason(first, "PS submit untracked PM4")) {
        CHECK(same_reason(during, first));
        CHECK(same_reason(submit_begin(&s), first));
    } else {
        CHECK(!first || same_reason(first, "PS submit PM4"));
        CHECK(same_reason(during, "PS submit PM4"));
        CHECK(holder_ready());
    }
    rl_orbis_pm4_free(p);
}

TEST(orbis_ps_holder_late)
{
    holder_io = owner_setup();
    CHECK(holder_io);
    pthread_t worker;
    rl_orbis_pm4 *p = holder_start(&worker);
    CHECK(p);
    while (!holder_entered && !holder_finished)
        sched_yield();
    rl_ps_submit s = {0};
    const char *why = submit_begin(&s);
    holder_release = true;
    void *failed;
    CHECK_EQ(pthread_join(worker, &failed), 0);
    CHECK(holder_entered && !failed);
    CHECK(same_reason(why, "PS submit untracked PM4"));
    CHECK(same_reason(submit_begin(&s), why));
    rl_orbis_pm4_free(p);
}

TEST(orbis_ps_holder_abandon)
{
    holder_io = owner_setup();
    CHECK(holder_io && holder_ready());
    holder_abandon = true;
    pthread_t worker;
    rl_orbis_pm4 *p = holder_start(&worker);
    CHECK(p);
    void *result;
    CHECK_EQ(pthread_join(worker, &result), 0);
    CHECK(result == &holder_abandon && holder_entered && !holder_finished);
    rl_orbis_pm4_free(p);
    CHECK(holder_busy());
    CHECK(holder_busy());
}

TEST(orbis_ps_holder_publish)
{
    holder_io = owner_setup();
    CHECK(holder_io);
    rl_ps_submit s = {0};
    CHECK(!submit_begin(&s));
    rl_ps_spans *out = submit_output(47, owner_ranges[2].addr);
    CHECK(out);
    CHECK(!rl_ps_submit_recheck(&s, RL_PS_COMPLETE));
    pthread_t worker;
    rl_orbis_pm4 *p = holder_start(&worker);
    CHECK(p);
    while (!holder_entered && !holder_finished)
        sched_yield();
    const char *why = rl_ps_submit_publish(&s, rl_ps_spans_publish_locked, out);
    holder_release = true;
    void *failed;
    CHECK_EQ(pthread_join(worker, &failed), 0);
    CHECK(holder_entered && !failed);
    CHECK(same_reason(why, "PS submit PM4"));
    CHECK(s.action == RL_PS_STOP && submit_value(0));
    CHECK(holder_ready());
    rl_orbis_pm4_free(p);
    rl_ps_spans_free(out);
}
