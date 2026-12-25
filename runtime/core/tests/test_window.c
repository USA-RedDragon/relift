/**
 * @file test_window.c
 * @brief rl_window_main: headless runs call the body inline; with a backend
 * the body runs on another thread while the caller runs the event loop, and
 * events reach the listener; pointer mapping and scaling pass through to
 * the backend when it has them.
 */
#include "runner.h"
#include "quit.h"

#include <relift/finish.h>
#include <relift/hud.h>
#include <relift/settings.h>
#include <relift/window.h>

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/time.h>
#if !defined(_WIN32)
#include <sys/wait.h>
#endif
#include <time.h>
#include <unistd.h>
#include <stdlib.h>

static pthread_t g_loop_thread;
static int g_inits, g_runs, g_wakes, g_fail_init;
static int g_events[8];
static int g_nevents;
static rl_window g_win;

static int fake_init(void)
{
    g_inits++;
    return g_fail_init ? -1 : 0;
}

static void fake_run(bool (*done)(void *user), void *user)
{
    g_runs++;
    g_loop_thread = pthread_self();
    rl_window_emit(&g_win, RL_WINDOW_FOCUS_GAINED);
    while (!done(user))
        sched_yield();
}

static void fake_wake(void) { __atomic_add_fetch(&g_wakes, 1, __ATOMIC_RELAXED); }

static const rl_window_backend g_fake = {
    .name = "fake",
    .init = fake_init,
    .run = fake_run,
    .wake = fake_wake,
};

static void on_event(void *user, rl_window *w, int event)
{
    (void)user;
    if (w == &g_win && g_nevents < 8)
        g_events[g_nevents++] = event;
}

typedef struct seen {
    pthread_t thread;
    const rl_window_backend *backend;
} seen;

static int body(void *arg)
{
    seen *s = arg;
    s->thread = pthread_self();
    s->backend = rl_window_backend_current();
    return 42;
}

static void reset(void)
{
    g_inits = g_runs = g_wakes = g_nevents = g_fail_init = 0;
    unsetenv(RL_WINDOW_ENV);
}

TEST(window_screen_aspect_is_the_headless_size_without_a_backend_desktop)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_screen_aspect() == 0.0f);
    CHECK_EQ(rl_settings_set("debug.headless_size", "5120x1440"), RL_SETTING_OK);
    float r = rl_screen_aspect();
    CHECK(r > 3.555f && r < 3.556f);
    rl_settings_reset();
}

TEST(window_main_without_backend_runs_inline)
{
    reset();
    rl_window_set_backend(&g_fake);
    g_fail_init = 1;
    seen s = { 0 };
    CHECK_EQ(rl_window_main(body, &s), 42);
    CHECK(pthread_equal(s.thread, pthread_self()));
    CHECK(s.backend == NULL);
    CHECK_EQ(g_inits, 1);
    CHECK_EQ(g_runs, 0);
    setenv(RL_WINDOW_ENV, "none", 1);
    g_fail_init = 0;
    CHECK_EQ(rl_window_main(body, &s), 42);
    CHECK_EQ(g_inits, 1);
    CHECK(s.backend == NULL);
    reset();
    rl_window_set_backend(NULL);
}

TEST(window_main_runs_the_loop_on_the_caller)
{
    reset();
    rl_window_set_backend(&g_fake);
    rl_window_set_events(on_event, NULL);
    seen s = { 0 };
    CHECK_EQ(rl_window_main(body, &s), 42);
    CHECK_EQ(g_runs, 1);
    CHECK(pthread_equal(g_loop_thread, pthread_self()));
    CHECK(!pthread_equal(s.thread, pthread_self()));
    CHECK(s.backend == &g_fake);
    CHECK(g_wakes >= 1);
    CHECK_EQ(g_nevents, 1);
    CHECK_EQ(g_events[0], RL_WINDOW_FOCUS_GAINED);
    rl_window_set_events(NULL, NULL);
    CHECK_EQ(g_nevents, 1);
    rl_window_set_backend(NULL);
}

/* I: init, S: pump start, C: close, B: body, W: wake, E: pump cleanup,
 * T: thread exit, R: return. The pump releases the guest after both closes;
 * wake holds the guest until pump cleanup. */
static struct {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    pthread_t caller;
    pthread_key_t exit_key;
    bool fail_init, released, woke, cleaned;
    size_t len;
    char marks[32];
} session_trace = { .lock = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER };

static const rl_window_backend trace_backend;

static void trace_mark(char mark)
{
    if (session_trace.len < sizeof session_trace.marks - 1)
        session_trace.marks[session_trace.len++] = mark;
}

static int trace_init(void)
{
    trace_mark(rl_window_backend_current() == NULL ? 'I' : '?');
    return session_trace.fail_init ? -1 : 0;
}

static void trace_close(void *user, rl_window *w, int event)
{
    (void)user;
    trace_mark(w == &g_win && event == RL_WINDOW_CLOSE && rl_window_backend_current() == &trace_backend ? 'C' : '?');
}

static void trace_run(bool (*done)(void *), void *user)
{
    pthread_mutex_lock(&session_trace.lock);
    trace_mark(!done(user) && pthread_equal(pthread_self(), session_trace.caller) ? 'S' : '?');
    rl_window_emit(&g_win, RL_WINDOW_CLOSE);
    rl_window_emit(&g_win, RL_WINDOW_CLOSE);
    session_trace.released = true;
    pthread_cond_broadcast(&session_trace.changed);
    while (!session_trace.woke)
        pthread_cond_wait(&session_trace.changed, &session_trace.lock);
    trace_mark(done(user) ? 'E' : '?');
    session_trace.cleaned = true;
    pthread_cond_broadcast(&session_trace.changed);
    pthread_mutex_unlock(&session_trace.lock);
}

static void trace_wake(void)
{
    pthread_mutex_lock(&session_trace.lock);
    trace_mark('W');
    session_trace.woke = true;
    pthread_cond_broadcast(&session_trace.changed);
    while (!session_trace.cleaned)
        pthread_cond_wait(&session_trace.changed, &session_trace.lock);
    pthread_mutex_unlock(&session_trace.lock);
}

static void trace_thread_exit(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&session_trace.lock);
    trace_mark(rl_window_backend_current() == &trace_backend ? 'T' : '?');
    pthread_mutex_unlock(&session_trace.lock);
}

static int trace_body(void *arg)
{
    bool inline_body = pthread_equal(pthread_self(), session_trace.caller);
    pthread_mutex_lock(&session_trace.lock);
    if (!inline_body) {
        while (!session_trace.released)
            pthread_cond_wait(&session_trace.changed, &session_trace.lock);
        if (pthread_setspecific(session_trace.exit_key, arg) != 0)
            trace_mark('?');
    }
    const rl_window_backend *expected = session_trace.fail_init ? NULL : &trace_backend;
    trace_mark(inline_body == session_trace.fail_init && rl_window_backend_current() == expected ? 'B' : '?');
    pthread_mutex_unlock(&session_trace.lock);
    return *(int *)arg;
}

static const rl_window_backend trace_backend = {
    .name = "session trace",
    .init = trace_init,
    .run = trace_run,
    .wake = trace_wake,
};

static void check_session_trace(bool fail_init, const char *expected)
{
    reset();
    session_trace.caller = pthread_self();
    session_trace.fail_init = fail_init;
    CHECK_EQ(pthread_key_create(&session_trace.exit_key, trace_thread_exit), 0);
    rl_window_set_backend(&trace_backend);
    rl_window_set_events(trace_close, NULL);
    static int result = 27;
    int rc = rl_window_main_with_code(trace_body, &result, 0);
    pthread_mutex_lock(&session_trace.lock);
    trace_mark(rl_window_backend_current() == NULL ? 'R' : '?');
    char actual[sizeof session_trace.marks];
    memcpy(actual, session_trace.marks, sizeof actual);
    pthread_mutex_unlock(&session_trace.lock);
    rl_window_set_events(NULL, NULL);
    rl_window_set_backend(NULL);
    pthread_key_delete(session_trace.exit_key);
    CHECK_EQ(rc, result);
    if (strcmp(actual, expected) != 0)
        fprintf(stderr, "window session trace: got %s, expected %s\n", actual, expected);
    CHECK(strcmp(actual, expected) == 0);
}

TEST(window_session_init_failure_runs_inline_without_pump_or_wake)
{
    check_session_trace(true, "IBR");
}

TEST(window_session_delivers_both_early_closes_and_joins_before_return)
{
    check_session_trace(false, "ISCCBWETR");
}

#if !defined(_WIN32)
static int g_closes;

static void on_close(void *user, rl_window *w, int event)
{
    (void)user;
    (void)w;
    if (event == RL_WINDOW_CLOSE)
        __atomic_add_fetch(&g_closes, 1, __ATOMIC_RELEASE);
}

static int signal_body(void *arg)
{
    int sig = *(int *)arg;
    kill(getpid(), sig);
    for (int i = 0; i < 2000 && !__atomic_load_n(&g_closes, __ATOMIC_ACQUIRE); i++)
        usleep(1000);
    return __atomic_load_n(&g_closes, __ATOMIC_ACQUIRE);
}

TEST(window_headless_sigterm_and_sigint_close)
{
    reset();
    setenv(RL_WINDOW_ENV, "headless", 1);
    rl_window_set_events(on_close, NULL);
    int sig = SIGTERM;
    CHECK_EQ(rl_window_main(signal_body, &sig), 1);
    __atomic_store_n(&g_closes, 0, __ATOMIC_RELEASE);
    sig = SIGINT;
    CHECK_EQ(rl_window_main(signal_body, &sig), 1);
    rl_window_set_events(NULL, NULL);
    reset();
}
#endif

#if !defined(_WIN32)
#if !defined(_WIN32)
static int g_quit_probe;

enum quit_case {
    RETURN_FROM_CLOSE,
    BLOCK_IN_CLOSE,
    BLOCK_IN_EXIT,
    WATCHDOG_FIRST_EXIT,
    BLOCK_IN_EXIT_WITHOUT_LISTENER,
    OVERLAP_CLOSE,
    OVERLAP_CLEANUP,
    COMPETING_EXIT,
    RETURNING_MAIN,
    EXIT_ALREADY_BLOCKED,
    INTERRUPT_SLEEP,
};

static int64_t monotonic_ms(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) != 0)
        _exit(93);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void reached_quit_stage(void)
{
    if (write(g_quit_probe, "q", 1) != 1)
        _exit(96);
}

/* Windows delivers console events on independent threads. Hold the first
 * callback until the competing request has returned, without timing guesses. */
static pthread_mutex_t quit_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t quit_changed = PTHREAD_COND_INITIALIZER;
static bool entered, released;

static void hold_first(void)
{
    pthread_mutex_lock(&quit_lock);
    if (entered)
        _exit(91); /* concurrent dispatch */
    entered = true;
    pthread_cond_signal(&quit_changed);
    while (!released)
        pthread_cond_wait(&quit_changed, &quit_lock);
    pthread_mutex_unlock(&quit_lock);
}

static void finish_cleanup(void)
{
    hold_first();
    reached_quit_stage();
}

static void *exit_first(void *unused)
{
    (void)unused;
    rl_process_exit(90);
    return NULL;
}

static void *request_first(void *unused)
{
    (void)unused;
    rl_quit_request(128 + SIGTERM);
    return NULL;
}

static void slow_cleanup(void)
{
    pthread_mutex_lock(&quit_lock);
    entered = true;
    pthread_cond_signal(&quit_changed);
    pthread_mutex_unlock(&quit_lock);
    rl_sleep_ns(100000000);
    reached_quit_stage();
}

static int competing_main(void)
{
    rl_process_exit(90);
    return 90;
}

static void overlap(enum quit_case mode)
{
    pthread_t first;
    if (mode != OVERLAP_CLOSE &&
        !rl_at_process_exit(mode == RETURNING_MAIN ? slow_cleanup : finish_cleanup))
        _exit(98);
    if (pthread_create(&first, NULL, mode == EXIT_ALREADY_BLOCKED ? exit_first : request_first, NULL) != 0)
        _exit(92);
    pthread_mutex_lock(&quit_lock);
    while (!entered)
        pthread_cond_wait(&quit_changed, &quit_lock);
    pthread_mutex_unlock(&quit_lock);
    if (mode == RETURNING_MAIN)
        exit(rl_finish_main(competing_main()));
    if (mode == EXIT_ALREADY_BLOCKED) {
        reached_quit_stage();
        rl_quit_request(128 + SIGTERM);
        for (;;)
            pause();
    }
    if (mode == COMPETING_EXIT)
        rl_process_exit(90);
    else
        rl_quit_request(128 + SIGINT);
    pthread_mutex_lock(&quit_lock);
    released = true;
    pthread_cond_signal(&quit_changed);
    pthread_mutex_unlock(&quit_lock);
    pthread_join(first, NULL);
    /* A later, intentional request must dispatch once the first has returned. */
    rl_quit_request(128 + SIGINT);
    _exit(89);
}

/* Only the watchdog can receive these signals. Spend part of every interval
 * in the handler: reusing nanosleep's remainder would omit all that time. */
static void interrupt_sleep(int sig)
{
    (void)sig;
    static volatile sig_atomic_t hits;
    if (++hits == 5)
        reached_quit_stage();
    int64_t end = monotonic_ms() + 16;
    while (monotonic_ms() < end)
        ;
}

static void interrupt_watchdog(void)
{
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGALRM);
    struct sigaction action = { .sa_handler = interrupt_sleep };
    sigemptyset(&action.sa_mask);
    struct itimerval timer = { { 0, 25000 }, { 0, 25000 } };
    if (pthread_sigmask(SIG_BLOCK, &set, NULL) || sigaction(SIGALRM, &action, NULL) ||
        setitimer(ITIMER_REAL, &timer, NULL))
        _exit(88);
    for (;;)
        pause();
}

static void block_at_exit(void)
{
    reached_quit_stage();
    for (;;)
        pause();
}

static void quit_listener(void *user, rl_window *w, int event)
{
    (void)w;
    if (event != RL_WINDOW_CLOSE)
        return;
    enum quit_case mode = *(const enum quit_case *)user;
    if (mode == INTERRUPT_SLEEP)
        interrupt_watchdog();
    if (mode == OVERLAP_CLOSE) {
        if (__atomic_add_fetch(&g_closes, 1, __ATOMIC_RELAXED) == 1) {
            hold_first();
            return;
        }
        pthread_mutex_lock(&quit_lock);
        if (!released)
            _exit(91);
        pthread_mutex_unlock(&quit_lock);
        reached_quit_stage();
        rl_process_exit(128 + SIGINT);
    }
    if (mode == BLOCK_IN_EXIT) {
        rl_process_exit(0);
        _exit(95);
    }
    reached_quit_stage();
    if (mode == BLOCK_IN_CLOSE || mode == WATCHDOG_FIRST_EXIT) {
        for (;;)
            pause();
    }
}

static int stuck_body(void *arg)
{
    /* The headless body runs only after the runtime configures signal handling. */
    if (kill(getpid(), *(const int *)arg) != 0)
        _exit(97);
    for (;;)
        pause();
    return 0;
}

static void check_quit(int sig, enum quit_case mode, uint32_t grace_ms)
{
    int probe[2];
    CHECK_EQ(pipe(probe), 0);
    int64_t start = monotonic_ms();
    pid_t pid = fork();
    if (pid == 0) {
        close(probe[0]);
        g_quit_probe = probe[1];
        reset();
        if (setenv(RL_WINDOW_ENV, "headless", 1) != 0)
            _exit(98);
        if ((mode == BLOCK_IN_EXIT || mode == WATCHDOG_FIRST_EXIT || mode == BLOCK_IN_EXIT_WITHOUT_LISTENER) &&
            !rl_at_process_exit(block_at_exit))
            _exit(98);
        if (mode != BLOCK_IN_EXIT_WITHOUT_LISTENER && mode != OVERLAP_CLEANUP && mode != COMPETING_EXIT &&
            mode != EXIT_ALREADY_BLOCKED && mode != RETURNING_MAIN)
            rl_window_set_events(quit_listener, &mode);
        rl_window_set_quit_grace(grace_ms);
        if (mode == OVERLAP_CLOSE || mode == OVERLAP_CLEANUP || mode == COMPETING_EXIT ||
            mode == EXIT_ALREADY_BLOCKED || mode == RETURNING_MAIN)
            overlap(mode);
        if (mode == INTERRUPT_SLEEP) {
            rl_quit_request(128 + SIGTERM);
            _exit(87);
        }
        rl_window_main(stuck_body, &sig);
        _exit(99);
    }
    close(probe[1]);
    if (pid < 0) {
        close(probe[0]);
        CHECK(pid > 0);
    }

    int status;
    pid_t reaped = 0;
    for (int i = 0; i < 500 && reaped == 0; i++) {
        do {
            reaped = waitpid(pid, &status, WNOHANG);
        } while (reaped < 0 && errno == EINTR);
        if (reaped == 0)
            usleep(10000);
    }
    bool timed_out = reaped == 0;
    if (timed_out) {
        kill(pid, SIGKILL);
        do {
            reaped = waitpid(pid, &status, 0);
        } while (reaped < 0 && errno == EINTR);
    }
    char marks[2];
    ssize_t n = reaped == pid ? read(probe[0], marks, sizeof marks) : -1;
    close(probe[0]);
    CHECK_EQ(reaped, pid);
    CHECK(!timed_out);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 128 + sig);
    CHECK_EQ(n, 1);
    CHECK_EQ(marks[0], 'q');
    int64_t elapsed = monotonic_ms() - start;
    if (mode == OVERLAP_CLOSE || mode == OVERLAP_CLEANUP || mode == COMPETING_EXIT || mode == RETURNING_MAIN)
        CHECK(elapsed < grace_ms);
    else {
        int64_t expected = grace_ms == UINT32_MAX ? 3000 : grace_ms;
        CHECK(elapsed >= expected - 5);
        CHECK(elapsed < expected + (mode == INTERRUPT_SLEEP ? 200 : 1500));
    }
}
#else
/** @brief The quit tests send SIGINT and SIGTERM to a forked process: Windows has neither, and ends a console process through its control handler instead. */
static void check_quit(int sig, int mode, uint32_t grace_ms)
{
    (void)sig;
    (void)mode;
    (void)grace_ms;
    t_skip("POSIX quit signals sent to a forked process; Windows has no fork, SIGINT or SIGTERM delivery to another process");
}
enum { OVERLAP_CLOSE, OVERLAP_CLEANUP, COMPETING_EXIT, RETURNING_MAIN, EXIT_ALREADY_BLOCKED, INTERRUPT_SLEEP, RETURN_FROM_CLOSE, BLOCK_IN_CLOSE, BLOCK_IN_EXIT, WATCHDOG_FIRST_EXIT, BLOCK_IN_EXIT_WITHOUT_LISTENER };
#endif

TEST(window_overlapping_quits_dispatch_once_then_allow_another_request)
{
    check_quit(SIGINT, OVERLAP_CLOSE, 1500);
}

TEST(window_overlapping_quits_let_normal_cleanup_finish_before_grace)
{
    check_quit(SIGTERM, OVERLAP_CLEANUP, 1500);
}

TEST(window_competing_exit_cannot_skip_normal_cleanup)
{
    check_quit(SIGTERM, COMPETING_EXIT, 1500);
}

TEST(window_returning_main_waits_for_cleanup_owner)
{
    check_quit(SIGTERM, RETURNING_MAIN, 600);
}

TEST(window_quit_bounds_cleanup_already_in_progress)
{
    check_quit(SIGTERM, EXIT_ALREADY_BLOCKED, 300);
}

TEST(window_interrupted_sleep_keeps_the_original_quit_deadline)
{
    check_quit(SIGTERM, INTERRUPT_SLEEP, 400);
}

TEST(window_a_quit_signal_ends_a_guest_that_ignores_the_close)
{
    check_quit(SIGTERM, RETURN_FROM_CLOSE, 300);
    check_quit(SIGINT, RETURN_FROM_CLOSE, 300);
}

TEST(window_sigterm_ends_a_process_with_a_blocked_close_listener)
{
    check_quit(SIGTERM, BLOCK_IN_CLOSE, 300);
}

TEST(window_sigterm_ends_a_process_with_a_blocked_exit_handler)
{
    check_quit(SIGTERM, BLOCK_IN_EXIT, 300);
}

TEST(window_watchdog_does_not_enter_exit_cleanup)
{
    check_quit(SIGTERM, WATCHDOG_FIRST_EXIT, 300);
}

TEST(window_sigterm_ends_blocked_exit_cleanup_without_a_listener)
{
    check_quit(SIGTERM, BLOCK_IN_EXIT_WITHOUT_LISTENER, 300);
}

TEST(window_quit_grace_rejects_the_infinite_timeout)
{
    check_quit(SIGTERM, BLOCK_IN_CLOSE, UINT32_MAX);
}
#endif

TEST(window_env_headless_and_sdl3_override)
{
    reset();
    rl_window_set_backend(&g_fake);
    seen s = { 0 };
    setenv(RL_WINDOW_ENV, "headless", 1);
    CHECK_EQ(rl_window_main(body, &s), 42);
    CHECK(s.backend == NULL);
    CHECK_EQ(g_inits, 0);
    setenv(RL_WINDOW_ENV, "sdl3", 1);
    CHECK_EQ(rl_window_main(body, &s), 42);
    CHECK(s.backend == &g_fake);
    /* An unknown value is a startup error: the program does not run and no window comes up. */
    s.backend = NULL;
    g_inits = 0;
    setenv(RL_WINDOW_ENV, "bogus", 1);
    CHECK(rl_window_main(body, &s) != 42);
    CHECK(s.backend == NULL);
    CHECK_EQ(g_inits, 0);
    reset();
    rl_window_set_backend(NULL);
}

#ifndef RL_HOST_VIDEO
TEST(window_env_sdl3_without_the_backend_is_headless)
{
    reset();
    setenv(RL_WINDOW_ENV, "sdl3", 1);
    seen s = { 0 };
    CHECK_EQ(rl_window_main(body, &s), 42);
    CHECK(s.backend == NULL);
    reset();
}
#endif

static bool g_fit;

static bool fake_point(rl_window *w, int32_t x, int32_t y, uint32_t *fx, uint32_t *fy)
{
    (void)w;
    if (x < 0 || y < 0)
        return false;
    *fx = (uint32_t)x / 2;
    *fy = (uint32_t)y / 2;
    return true;
}

static void fake_fit(rl_window *w, bool fit)
{
    (void)w;
    g_fit = fit;
}

static const rl_window_backend g_pointing = {
    .name = "pointing",
    .frame_point = fake_point,
    .set_fit = fake_fit,
};

TEST(window_frame_point_and_fit_reach_a_backend_that_has_them)
{
    rl_window plain = { .b = &g_fake }, pointing = { .b = &g_pointing };
    uint32_t x = 7, y = 7;
    CHECK(!rl_window_frame_point(&plain, 10, 10, &x, &y));
    CHECK(!rl_window_frame_point(NULL, 10, 10, &x, &y));
    CHECK_EQ(x, 7);
    rl_window_set_fit(&plain, true);
    rl_window_set_fit(NULL, true);
    CHECK(!g_fit);
    CHECK(rl_window_frame_point(&pointing, 10, 21, &x, &y));
    CHECK_EQ(x, 5);
    CHECK_EQ(y, 10);
    CHECK(!rl_window_frame_point(&pointing, -1, 0, &x, &y));
    rl_window_set_fit(&pointing, true);
    CHECK(g_fit);
    rl_window_set_fit(&pointing, false);
    CHECK(!g_fit);
}

static uint32_t g_exit_calls, g_exit_code;

static void note_exit(uint32_t code)
{
    g_exit_calls++;
    g_exit_code = code;
}

TEST(window_close_with_no_listener_ends_the_process_with_code_zero)
{
    reset();
    rl_window_set_events(NULL, NULL);
    g_exit_calls = 0;
    rl_set_exit_hook(note_exit);
    rl_window_emit(NULL, RL_WINDOW_FOCUS_GAINED);
    CHECK_EQ(g_exit_calls, 0u);
    rl_window_emit(NULL, RL_WINDOW_CLOSE);
    rl_set_exit_hook(NULL);
    CHECK_EQ(g_exit_calls, 1u);
    CHECK_EQ(g_exit_code, 0u);
}
