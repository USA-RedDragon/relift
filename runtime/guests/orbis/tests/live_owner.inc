#include "live_owner.h"

enum live_case { LIVE_OFF, LIVE_DIRECT, LIVE_SYNC, LIVE_PENDING, LIVE_EARLIER, LIVE_TRANSIENT, LIVE_SECOND, LIVE_CLOSE, LIVE_LOSS };
static enum live_case live_case_id;
static atomic_bool live_checked, live_waiting, live_resume, live_acb_here, live_acb_go, live_cancel;
static atomic_uint live_visits;
static rl_live_token live_previous;

static void live_expect(const char *rule, rl_live_result got, rl_live_result want)
{
    if (got != want) {
        fprintf(stderr, "live rule %s: got %d expected %d\n", rule, (int)got, (int)want);
        _exit(171);
    }
}

typedef struct live_probe {
    const rl_orbis_pm4 *pm4;
    rl_live_token id;
} live_probe;

static void *live_foreign(void *arg)
{
    live_probe *probe = arg;
    live_expect("thread", rl_ps_live_end(probe->pm4, probe->id), RL_LIVE_OUTSIDE);
    atomic_store(&live_cancel, true);
    return NULL;
}

static void live_observe(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet)
{
    (void)packet;
    rl_live_token id = {0}, other = {0};
    if (p->acb) {
        live_expect("compute", rl_ps_live_begin(p, &live_cancel, &id), RL_LIVE_COMPUTE);
        live_acb_here = true;
        while (!live_acb_go)
            sched_yield();
        return;
    }
    unsigned visit = atomic_fetch_add(&live_visits, 1);
    if (visit && live_case_id != LIVE_DIRECT && live_case_id != LIVE_SYNC)
        return;
    if (live_case_id == LIVE_EARLIER) {
        live_acb_go = true;
        while (rl_orbis_acb_outstanding())
            sched_yield();
        live_expect("earlier", rl_ps_live_begin(p, &live_cancel, &id), RL_LIVE_ACB);
        return;
    }
    live_expect("admit", rl_ps_live_begin(p, &live_cancel, &id), RL_LIVE_OK);
    if (!id.serial || !id.generation || (id.ticket != 0) != (live_case_id != LIVE_DIRECT))
        _exit(183);
    live_expect("nested", rl_ps_live_begin(p, &live_cancel, &other), RL_LIVE_BUSY);
    live_expect("entry", rl_ps_live_entry(), RL_LIVE_NESTED);
    rl_orbis_call dcb = { .a = { DCB } }, acb = { .a = { 0x20, DCB + 16 } };
    if (h_sceAgcDriverSubmitDcb(&dcb) != UINT64_MAX || h_sceAgcDriverSubmitAcb(&acb) != UINT64_MAX)
        _exit(172);
    if (live_previous.serial)
        live_expect("stale-walk", rl_ps_live_end(p, live_previous), RL_LIVE_STALE);
    live_previous = id;
    rl_live_token bad = id;
    bad.generation ^= 1;
    live_expect("generation", rl_ps_live_end(p, bad), RL_LIVE_STALE);
    bad = id;
    bad.ticket ^= 1;
    live_expect("ticket", rl_ps_live_end(p, bad), RL_LIVE_STALE);
    static const rl_orbis_pm4 different;
    live_expect("pm4", rl_ps_live_end(&different, id), RL_LIVE_FOREIGN);
    if (live_case_id == LIVE_DIRECT || live_case_id == LIVE_SYNC) {
        live_probe probe = { p, id };
        pthread_t helper;
        if (pthread_create(&helper, NULL, live_foreign, &probe) || pthread_join(helper, NULL))
            _exit(173);
        live_expect("cancel", rl_ps_live_end(p, id), RL_LIVE_CANCELLED);
        live_cancel = false;
        live_expect("retry", rl_ps_live_begin(p, &live_cancel, &other), RL_LIVE_OK);
        live_expect("stale", rl_ps_live_end(p, id), RL_LIVE_STALE);
        live_expect("finish", rl_ps_live_end(p, other), RL_LIVE_OK);
        live_expect("twice", rl_ps_live_end(p, other), RL_LIVE_STALE);
    } else if (live_case_id == LIVE_LOSS) {
        if (rl_vkdev_result(RLVK_ERROR_DEVICE_LOST) != RLVK_ERROR_DEVICE_LOST)
            _exit(174);
        live_expect("loss", rl_ps_live_end(p, id), RL_LIVE_LOST);
    } else {
        live_waiting = true;
        while (!live_resume && !rl_orbis_queue_cancelled())
            sched_yield();
        if (live_case_id == LIVE_CLOSE)
            live_expect("shutdown", rl_ps_live_end(p, id), RL_LIVE_CANCELLED);
        else if (live_case_id == LIVE_PENDING)
            live_expect("pending", rl_ps_live_end(p, id), RL_LIVE_ACB);
        else if (live_case_id == LIVE_SECOND)
            live_expect("second", rl_ps_live_end(p, id), RL_LIVE_DCB);
        else
            live_expect("retired", rl_ps_live_end(p, id), RL_LIVE_CHANGED);
        live_acb_go = true;
        live_checked = true;
    }
}

static void live_start(void)
{
    if (rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE))
        _exit(175);
    uint8_t *mem = rl_orbis_mem();
    const uint32_t words[] = { 0xc0033700, 0x100200, FENCE, 0, 7, 0xc0033700, 0x100200, FENCE + 4, 0, 9 };
    memcpy(mem + WORDS, words, sizeof words);
    bool sync = live_case_id == LIVE_SYNC || live_case_id == LIVE_LOSS;
    for (unsigned i = 0; i < 3; ++i) {
        rl_st64(mem, DCB + i * 16, WORDS + (i == 1 ? 20 : 0));
        rl_st32(mem, DCB + i * 16 + 8, 5);
        rl_st32(mem, DCB + i * 16 + 12, i == 2 || (!i && sync));
    }
    rl_orbis_call dcb = { .a = { DCB } };
    if (live_case_id == LIVE_EARLIER) {
        rl_orbis_call acb = { .a = { 0x20, DCB + 16 } };
        if (h_sceAgcDriverSubmitAcb(&acb))
            _exit(181);
        while (!live_acb_here)
            sched_yield();
        dcb.a[0] = DCB + 32;
        if (h_sceAgcDriverSubmitDcb(&dcb))
            _exit(182);
        return;
    }
    if (h_sceAgcDriverSubmitDcb(&dcb))
        _exit(176);
    if (sync || live_case_id == LIVE_DIRECT) {
        if (live_case_id != LIVE_LOSS && h_sceAgcDriverSubmitDcb(&dcb))
            _exit(177);
        return;
    }
    while (!live_waiting)
        sched_yield();
    if (live_case_id == LIVE_CLOSE) {
        rl_orbis_queue_shutdown();
        return;
    }
    if (live_case_id == LIVE_SECOND) {
        if (h_sceAgcDriverSubmitDcb(&dcb))
            _exit(178);
    } else {
        rl_orbis_call acb = { .a = { 0x20, DCB + 16 } };
        if (h_sceAgcDriverSubmitAcb(&acb))
            _exit(179);
        while (!live_acb_here)
            sched_yield();
        if (live_case_id == LIVE_TRANSIENT) {
            live_acb_go = true;
            while (rl_orbis_acb_outstanding())
                sched_yield();
        }
    }
    live_resume = true;
    while (!live_checked || rl_orbis_acb_outstanding())
        sched_yield();
    dcb.a[0] = DCB + 32;
    if (h_sceAgcDriverSubmitDcb(&dcb))
        _exit(180);
}

static void live_check(enum live_case mode)
{
    alarm(20);
    live_case_id = mode;
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", mode == LIVE_DIRECT ? "" : "AgcQueueWorkers", 1), 0);
    rl_orbis_program program = { .name = "live", .gfx10 = true, .import_count = 1 };
    CHECK_EQ(rl_orbis_run(&program), 67);
    unsigned expected = mode == LIVE_CLOSE || mode == LIVE_LOSS || mode == LIVE_EARLIER ? 1u : 2u;
    CHECK_EQ(atomic_load(&live_visits), mode == LIVE_SECOND ? 3u : expected);
    CHECK_EQ(rl_ps_live_entry(), RL_LIVE_OK);
    if (mode == LIVE_CLOSE) {
        CHECK(atomic_load(&live_checked));
    } else {
        CHECK_EQ(rl_ld32(rl_orbis_mem(), FENCE), 7);
    }
    if (mode == LIVE_PENDING || mode == LIVE_TRANSIENT || mode == LIVE_EARLIER)
        CHECK_EQ(rl_ld32(rl_orbis_mem(), FENCE + 4), 9);
    alarm(0);
}

TEST(orbis_live_direct) { live_check(LIVE_DIRECT); }
TEST(orbis_live_sync) { live_check(LIVE_SYNC); }
TEST(orbis_live_earlier) { live_check(LIVE_EARLIER); }
TEST(orbis_live_pending) { live_check(LIVE_PENDING); }
TEST(orbis_live_transient) { live_check(LIVE_TRANSIENT); }
TEST(orbis_live_second) { live_check(LIVE_SECOND); }
TEST(orbis_live_close) { live_check(LIVE_CLOSE); }
TEST(orbis_live_loss) { live_check(LIVE_LOSS); }
