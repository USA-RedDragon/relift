#include "queue_credit.inc"
#ifdef RL_ORBIS_TEST_LIVE_OWNER
#include "live_owner.inc"
#endif

enum ticket_case { TICKET_OFF, TICKET_CLEAR, TICKET_EMPTY, TICKET_REUSE, TICKET_FATAL, TICKET_ACTIVE, TICKET_BEHIND };
static enum ticket_case ticket_mode;
static _Thread_local bool ticket_caller;
static atomic_bool ticket_paused, ticket_resume, ticket_walk;
static pthread_t ticket_thread;
static _Thread_local bool ticket_behind;
static atomic_bool ticket_queued, ticket_rewait, ticket_second_wait, ticket_written;

static bool ticket_closing(void)
{
    return ticket_mode == TICKET_ACTIVE || ticket_mode == TICKET_BEHIND;
}

static unsigned ticket_run;

int __real_pthread_cond_wait(pthread_cond_t *cond, pthread_mutex_t *lock);
void __real_rl_orbis_draw_submit(rl_orbis_pm4 *p, uint64_t addr, uint64_t dwords);
void __wrap_rl_orbis_draw_submit(rl_orbis_pm4 *p, uint64_t addr, uint64_t dwords);
void __real_rl_orbis_startup_services_reset(void);
void __wrap_rl_orbis_startup_services_reset(void);

static int ticket_wait(pthread_cond_t *cond, pthread_mutex_t *lock)
{
    if (ticket_closing()) {
        if (ticket_behind)
            ticket_queued = true;
        if (rl_orbis_queue_cancelled()) {
            if (ticket_behind)
                ticket_second_wait = true;
            else
                ticket_rewait = true;
        }
        return __real_pthread_cond_wait(cond, lock);
    }
    if (ticket_resume && ticket_mode == TICKET_EMPTY) {
        fputs("old ticket waiting in empty run\n", stderr);
        alarm(2);
    }
    int rc = __real_pthread_cond_wait(cond, lock);
    if (!rc && !ticket_resume && (ticket_mode == TICKET_REUSE ? rl_orbis_queue_cancelled() : ticket_walk)) {
        pthread_mutex_unlock(lock);
        ticket_paused = true;
        while (!ticket_resume)
            sched_yield();
        pthread_mutex_lock(lock);
    }
    return rc;
}

void __wrap_rl_orbis_draw_submit(rl_orbis_pm4 *p, uint64_t addr, uint64_t dwords)
{
    if (owner_tracking && owner_locks) {
        fputs("queue walk holds a mutex\n", stderr);
        _exit(90);
    }
    if (credit_mode)
        credit_before(addr);
#ifdef RL_ORBIS_TEST_LIVE_OWNER
    if (live_case_id)
        p->observe = live_observe;
#endif
    if (ticket_closing()) {
        if (ticket_walk || p->worker)
            _exit(93);
        ticket_walk = true;
        while (!ticket_rewait || (ticket_mode == TICKET_BEHIND && !ticket_second_wait))
            sched_yield();
    }
    __real_rl_orbis_draw_submit(p, addr, dwords);
    if (ticket_closing())
        ticket_written = true;
    if (credit_mode)
        credit_after(addr);
    if (owner_tracking && addr == WORDS)
        owner_event(6);
    if (ticket_mode && ticket_run == 1) {
        ticket_walk = true;
        if (ticket_mode == TICKET_REUSE)
            while (!rl_orbis_queue_cancelled())
                sched_yield();
    }
}

static void *ticket_submit(void *arg)
{
    ticket_caller = arg != NULL;
    ticket_behind = arg == &ticket_queued;
    rl_orbis_call k = { .a = { DCB } };
    if (h_sceAgcDriverSubmitDcb(&k))
        _exit(81);
    ticket_caller = false;
    return NULL;
}

static void ticket_stop(const char *kind, const char *text)
{
    if (ticket_caller && ticket_closing() && !strcmp(kind, "orbis-agc") &&
        !strcmp(text, "AgcQueueWorkers: queue closing")) {
        if (!ticket_written || rl_ld32(rl_orbis_mem(), FENCE) != 1) {
            fputs("ticket closed before active write\n", stderr);
            _exit(91);
        }
        pthread_exit(&ticket_thread);
    }
    if (ticket_caller && ticket_resume && !strcmp(kind, "orbis-agc") && !strcmp(text, "AgcQueueWorkers: queue closing")) {
        fprintf(stderr, "old ticket stopped: %s\n", text);
        pthread_exit(&ticket_thread);
    }
}

static void ticket_release(void)
{
    while (!ticket_paused)
        sched_yield();
    ticket_resume = true;
    void *result = NULL;
    if (pthread_join(ticket_thread, &result))
        _exit(82);
    if (ticket_mode == TICKET_REUSE && result != &ticket_thread) {
        fputs("cancelled ticket succeeded on reused number\n", stderr);
        _exit(83);
    }
}

void __wrap_rl_orbis_startup_services_reset(void)
{
    __real_rl_orbis_startup_services_reset();
#ifdef RL_ORBIS_TEST_LIVE_OWNER
    if (live_case_id)
        live_start();
#endif
    if (credit_mode)
        credit_start();
    if (generation_active)
        generation_start();
    if (owner_tracking)
        owner_start();
    if (!ticket_mode)
        return;
    ++ticket_run;
    if (ticket_run == 1 && rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE))
        _exit(84);
    uint8_t *mem = rl_orbis_mem();
    uint32_t words[] = { 0xc0064900, 0x514, 1u << 29, FENCE, 0, ticket_run, 0, 0 };
    memcpy(mem + WORDS, words, sizeof words);
    rl_st64(mem, DCB, WORDS);
    rl_st32(mem, DCB + 8, 8);
    rl_st32(mem, DCB + 12, 1);
    if (ticket_run == 1) {
        if (pthread_create(&ticket_thread, NULL, ticket_submit, &ticket_thread))
            _exit(85);
        if (ticket_closing()) {
            while (!ticket_walk)
                sched_yield();
            pthread_t second;
            bool behind = ticket_mode == TICKET_BEHIND;
            if (behind) {
                if (pthread_create(&second, NULL, ticket_submit, &ticket_queued))
                    _exit(94);
                while (!ticket_queued)
                    sched_yield();
            }
            rl_orbis_queue_shutdown();
            void *result = NULL;
            if (pthread_join(ticket_thread, &result) || result != &ticket_thread)
                _exit(92);
            if (behind && (pthread_join(second, &result) || result != &ticket_thread))
                _exit(95);
            return;
        }
        while (!(ticket_mode == TICKET_REUSE ? ticket_walk : ticket_paused))
            sched_yield();
    } else {
        if (ticket_mode == TICKET_REUSE) {
            ticket_submit(NULL);
            if (rl_ld32(mem, FENCE) != 2)
                _exit(86);
            fputs("new ticket retired\n", stderr);
        }
        ticket_release();
    }
}

static int ticket_child(void *arg)
{
    alarm(15);
    enum ticket_case mode = *(enum ticket_case *)arg;
    ticket_mode = mode == TICKET_FATAL ? TICKET_REUSE : mode;
    if (setenv("RELIFT_ORBIS_ASSUME", "AgcQueueWorkers", 1))
        return 87;
    if (ticket_closing())
        rl_orbis_set_stop_hook(ticket_stop);
    rl_orbis_program p = { .name = "ticket", .gfx10 = true, .import_count = 1 };
    if (rl_orbis_run(&p) != 67 || ticket_run != 1 || rl_ld32(rl_orbis_mem(), FENCE) != 1)
        return 88;
    if (ticket_closing())
        return 0;
    if (mode == TICKET_REUSE)
        rl_orbis_set_stop_hook(ticket_stop);
    if (ticket_mode == TICKET_CLEAR)
        ticket_release();
    else if (rl_orbis_run(&p) != 67 || ticket_run != 2)
        return 89;
    return 0;
}

static void ticket_check(enum ticket_case mode)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "queue-ticket-XXXXXX"));
    CHECK_EQ(setenv("RELIFT_REPORT_DIR", dir.path, 1), 0);
    char out[4096];
    int rc = in_child(ticket_child, &mode, out, sizeof out);
    CHECK_EQ(unsetenv("RELIFT_REPORT_DIR"), 0);
    if (rc != (mode == TICKET_FATAL ? 70 : 0))
        fprintf(stderr, "ticket case %d exit %d: %s\n", (int)mode, rc, out);
    if (mode == TICKET_REUSE) {
        CHECK(strstr(out, "new ticket retired"));
        CHECK(strstr(out, "old ticket stopped: AgcQueueWorkers: queue closing"));
    }
    if (mode == TICKET_FATAL) {
        CHECK(strstr(out, "new ticket retired"));
        CHECK(strstr(out, "AgcQueueWorkers: queue closing"));
        CHECK_EQ(rc, 70);
    } else {
        CHECK_EQ(rc, 0);
    }
}

TEST(orbis_queue_ticket_waiter_close) { ticket_check(TICKET_BEHIND); }
TEST(orbis_queue_ticket_active_close) { ticket_check(TICKET_ACTIVE); }
TEST(orbis_queue_ticket_real_stop) { ticket_check(TICKET_FATAL); }
TEST(orbis_queue_ticket_after_clear) { ticket_check(TICKET_CLEAR); }
TEST(orbis_queue_ticket_empty_restart) { ticket_check(TICKET_EMPTY); }
TEST(orbis_queue_ticket_cancelled_reuse) { ticket_check(TICKET_REUSE); }
