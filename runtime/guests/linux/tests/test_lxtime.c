/**
 * @file test_lxtime.c
 * @brief The time calls of sys_time.c and sys_ptimer.c on aarch64, through
 * rl_svc: every clock id's reads, resolutions and sleeps, the clock setting
 * and NTP calls an unprivileged process makes, utime and utimes, alarm, and
 * POSIX timers with their SI_TIMER siginfo and overrun counts. The expected
 * results are the ones Linux 7.2 gives the same calls (oracle/time.c and
 * oracle/ptimer.c of the lane that added them).
 */
#include "arm64.h"
#include "compat.h"
#include "hostio.h"
#include "linux_priv.h"
#include "lxmisc.h"
#include "runner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

static const rl_linux_segment segments[] = {
    { 0x400000, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { 0x401000, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static uint8_t image[2 * L_PAGE];
static const uint8_t image_id[32] = { 0 };
static const rl_linux_module modules[] = {
    {
        .name = "prog",
        .role = RL_LINUX_MAIN,
        .file = image,
        .file_size = sizeof image,
        .segments = segments,
        .segment_count = 2,
        .base = 0x400000,
        .span = 3 * L_PAGE,
        .entry = 0x400000,
        .phdr = 0x400040,
        .phent = 56,
        .phnum = 3,
    },
};
static rl_linux_program prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = modules,
    .module_count = 1,
    .code_lo = 0x400000,
    .code_hi = 0x403000,
    .stack_size = 0x800000,
    .hwcap = 0xfb,
    .image_id = image_id,
};

static char *g_args[] = { "prog" };

static rl_ctx *boot(void)
{
    memset(image, 0, sizeof image);
    rl_ctx *c = NULL;
    if (lx_start(&prog, 1, g_args, &c) != 0)
        return NULL;
    lx_time_main_here();
    return c;
}

static int64_t sys(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    c->x[0] = a0;
    c->x[1] = a1;
    c->x[2] = a2;
    c->x[3] = a3;
    c->x[4] = a4;
    c->x[5] = a5;
    c->x[8] = nr;
    int rc = rl_svc(c, rl_mem_base(), 0);
    return rc == RL_PENDING ? INT64_MIN : (int64_t)c->x[0];
}

static uint8_t *at(uint64_t a) { return rl_mem_base() + a; }

static int64_t rd64(uint64_t a)
{
    int64_t v;
    memcpy(&v, at(a), 8);
    return v;
}

static void wr64s(uint64_t a, const int64_t *v, size_t n) { memcpy(at(a), v, n * 8); }

static int64_t cpu_clock(int32_t pid, int which, bool thread) { return (int64_t)(int32_t)(((~(uint32_t)pid) << 3) | (uint32_t)which | (thread ? 4u : 0u)); }

enum { M = 0x401000, TS = 0x401800 };

TEST(every_clock_id_reads_resolves_and_sleeps_as_the_kernel_answers)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    static const struct {
        int32_t id;
        int64_t get, res, sleep;
    } t[] = {
        { 0, 0, 0, 0 }, { 1, 0, 0, 0 }, { 2, 0, 0, 0 }, { 3, 0, 0, -L_ENOTSUP }, { 4, 0, 0, -L_ENOTSUP },
        { 5, 0, 0, -L_ENOTSUP }, { 6, 0, 0, -L_ENOTSUP }, { 7, 0, 0, 0 }, { 8, 0, 0, -L_EPERM }, { 9, 0, 0, -L_EPERM },
        { 10, -L_EINVAL, -L_EINVAL, -L_EINVAL }, { 11, 0, 0, 0 }, { 12, -L_EINVAL, -L_EINVAL, -L_EINVAL },
        { 15, -L_EINVAL, -L_EINVAL, -L_EINVAL }, { 16, -L_ENODEV, 0, -L_ENOTSUP }, { 23, -L_ENODEV, 0, -L_ENOTSUP },
        { 24, -L_EINVAL, -L_EINVAL, -L_EINVAL }, { 100, -L_EINVAL, -L_EINVAL, -L_EINVAL },
    };
    int64_t zero[2] = { 0, 0 };
    wr64s(M, zero, 2);
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        CHECK_EQ(sys(c, NR_clock_gettime, (uint64_t)(int64_t)t[i].id, TS, 0, 0, 0, 0), t[i].get);
        CHECK_EQ(sys(c, NR_clock_getres, (uint64_t)(int64_t)t[i].id, TS, 0, 0, 0, 0), t[i].res);
        CHECK_EQ(sys(c, NR_clock_getres, (uint64_t)(int64_t)t[i].id, 0, 0, 0, 0, 0), t[i].res);
        CHECK_EQ(sys(c, NR_clock_nanosleep, (uint64_t)(int64_t)t[i].id, 0, M, 0, 0, 0), t[i].sleep);
        CHECK_EQ(sys(c, NR_clock_nanosleep, (uint64_t)(int64_t)t[i].id, L_TIMER_ABSTIME, M, 0, 0, 0), t[i].sleep);
    }
    CHECK_EQ(sys(c, NR_clock_getres, 1, TS, 0, 0, 0, 0), 0);
    CHECK_EQ(rd64(TS), 0);
    CHECK_EQ(rd64(TS + 8), 1);
    CHECK_EQ(sys(c, NR_clock_getres, 5, TS, 0, 0, 0, 0), 0);
    CHECK(rd64(TS + 8) >= 1000000);
    int64_t bad[2] = { 0, 1000000000 };
    wr64s(M + 0x20, bad, 2);
    CHECK_EQ(sys(c, NR_clock_nanosleep, 0, 0, M + 0x20, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_clock_nanosleep, 4, 0, M + 0x20, 0, 0, 0), -L_ENOTSUP);
    CHECK_EQ(sys(c, NR_clock_nanosleep, 0, 0, 8, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_clock_nanosleep, 0, 2, M, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_clock_nanosleep, 8, 2, M, 0, 0, 0), -L_EINVAL);
}

TEST(process_and_thread_cpu_clocks_name_live_processes_and_threads_only)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    int64_t zero[2] = { 0, 0 };
    wr64s(M, zero, 2);
    int32_t self = lx.pid, tid = lx_cur()->tid;
    static const struct {
        int pid;
        int which;
        bool thread;
        int64_t get, sleep, settime;
    } t[] = {
        { 0, 0, false, 0, 0, -L_EPERM }, { 0, 1, false, 0, 0, -L_EPERM }, { 0, 2, false, 0, 0, -L_EPERM },
        { 0, 3, false, -L_EINVAL, -L_ENOTSUP, -L_EINVAL }, { 0, 2, true, 0, -L_EINVAL, -L_EPERM },
        { 1, 2, false, 0, 0, -L_EPERM }, { 1, 2, true, 0, -L_EINVAL, -L_EPERM }, { 3, 2, false, -L_EINVAL, -L_EINVAL, -L_EINVAL },
        { 3, 2, true, -L_EINVAL, -L_EINVAL, -L_EINVAL },
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        int32_t pid = t[i].pid == 0 ? 0 : t[i].pid == 1 ? (t[i].thread ? tid : self) : 999999;
        int64_t id = cpu_clock(pid, t[i].which, t[i].thread);
        CHECK_EQ(sys(c, NR_clock_gettime, (uint64_t)id, TS, 0, 0, 0, 0), t[i].get);
        if (t[i].which != 3)
            CHECK_EQ(sys(c, NR_clock_nanosleep, (uint64_t)id, 0, M, 0, 0, 0), t[i].sleep);
        CHECK_EQ(sys(c, NR_clock_settime, (uint64_t)id, M, 0, 0, 0, 0), t[i].settime);
    }
    int64_t fdclk = (int64_t)(int32_t)((~0u << 3) | 3u);
    CHECK_EQ(sys(c, NR_clock_gettime, (uint64_t)fdclk, TS, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_clock_nanosleep, (uint64_t)fdclk, 0, M, 0, 0, 0), -L_ENOTSUP);
    int64_t before, after;
    CHECK_EQ(sys(c, NR_clock_gettime, L_CLOCK_PROCESS_CPUTIME_ID, TS, 0, 0, 0, 0), 0);
    before = rd64(TS) * 1000000000 + rd64(TS + 8);
    volatile uint64_t spin = 0;
    for (int i = 0; i < 20000000; i++)
        spin += (uint64_t)i;
    CHECK_EQ(sys(c, NR_clock_gettime, L_CLOCK_PROCESS_CPUTIME_ID, TS, 0, 0, 0, 0), 0);
    after = rd64(TS) * 1000000000 + rd64(TS + 8);
    CHECK(after > before);
}

TEST(an_absolute_sleep_waits_for_the_clock_and_a_relative_one_counts_monotonic_time)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    for (int32_t id = 0; id <= 11; id++) {
        if (id == 3 || id == 4 || id == 5 || id == 6 || id == 8 || id == 9 || id == 10)
            continue;
        CHECK_EQ(sys(c, NR_clock_gettime, (uint64_t)id, TS, 0, 0, 0, 0), 0);
        int64_t now = rd64(TS) * 1000000000 + rd64(TS + 8);
        int64_t wake = now + (id == 2 ? 2000000 : 20000000);
        int64_t ts[2] = { wake / 1000000000, wake % 1000000000 };
        wr64s(M, ts, 2);
        uint64_t t0 = rl_clock_ns();
        if (id == 2) {
            volatile int stop = 0;
            (void)stop;
        }
        CHECK_EQ(sys(c, NR_clock_nanosleep, (uint64_t)id, L_TIMER_ABSTIME, M, 0, 0, 0), 0);
        CHECK_EQ(sys(c, NR_clock_gettime, (uint64_t)id, TS, 0, 0, 0, 0), 0);
        CHECK(rd64(TS) * 1000000000 + rd64(TS + 8) >= wake);
        if (id != 2)
            CHECK(rl_clock_ns() - t0 >= 15000000ull);
    }
    int64_t rel[2] = { 0, 20000000 };
    wr64s(M, rel, 2);
    uint64_t t0 = rl_clock_ns();
    CHECK_EQ(sys(c, NR_nanosleep, M, M + 0x40, 0, 0, 0, 0), 0);
    CHECK(rl_clock_ns() - t0 >= 20000000ull);
    CHECK_EQ(rd64(M + 0x40), 0);
    CHECK_EQ(rd64(M + 0x48), 0);
}

TEST(setting_a_clock_is_refused_after_the_kernels_argument_checks)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    int64_t z[2] = { 0, 0 }, bad[2] = { 0, 1000000000 }, neg[2] = { -1, 0 };
    wr64s(M, z, 2);
    wr64s(M + 0x10, bad, 2);
    wr64s(M + 0x20, neg, 2);
    CHECK_EQ(sys(c, NR_clock_settime, 0, M, 0, 0, 0, 0), -L_EPERM);
    for (int id = 1; id <= 11; id++)
        CHECK_EQ(sys(c, NR_clock_settime, (uint64_t)id, M, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_clock_settime, 16, M, 0, 0, 0, 0), -L_ENODEV);
    CHECK_EQ(sys(c, NR_clock_settime, 0, M + 0x10, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_clock_settime, 0, M + 0x20, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_clock_settime, 0, 8, 0, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_clock_settime, 1, 8, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_clock_settime, 99, 8, 0, 0, 0, 0), -L_EINVAL);
    int64_t tv[2] = { 1, 0 }, tvb[2] = { 1, 1000001 }, tvn[2] = { 1, -1 }, tvm[2] = { 1, 1000000 }, tvs[2] = { -1, 0 };
    wr64s(M + 0x40, tv, 2);
    wr64s(M + 0x50, tvb, 2);
    wr64s(M + 0x60, tvn, 2);
    wr64s(M + 0x70, tvm, 2);
    wr64s(M + 0x80, tvs, 2);
    uint32_t tz[2] = { 0, 0 }, tzb[2] = { 15 * 60 + 1, 0 };
    memcpy(at(M + 0x90), tz, 8);
    memcpy(at(M + 0x98), tzb, 8);
    CHECK_EQ(sys(c, NR_settimeofday, 0, 0, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_settimeofday, M + 0x40, 0, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_settimeofday, M + 0x50, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_settimeofday, M + 0x60, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_settimeofday, M + 0x70, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_settimeofday, M + 0x80, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_settimeofday, 0, M + 0x90, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_settimeofday, 0, M + 0x98, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_settimeofday, 8, 0, 0, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_settimeofday, 0, 8, 0, 0, 0, 0), -L_EFAULT);
}

TEST(adjtimex_reads_the_ntp_state_and_refuses_every_change)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t tx = 0x401400;
    memset(at(tx), 0, 208);
    int64_t st = sys(c, NR_adjtimex, tx, 0, 0, 0, 0, 0);
    CHECK(st >= 0 && st <= 5);
    int64_t tick;
    memcpy(&tick, at(tx + 88), 8);
    CHECK(tick >= 9000 && tick <= 11000);
    int64_t tol;
    memcpy(&tol, at(tx + 64), 8);
    CHECK_EQ(tol, 32768000);
    static const struct {
        uint32_t modes;
        int64_t r;
    } m[] = { { 1, -L_EPERM }, { 0x8001, -L_EPERM }, { 0x8000, -L_EINVAL }, { 0x4000, -L_EPERM }, { 0x2000, -L_EPERM }, { 0x100, -L_EPERM } };
    for (size_t i = 0; i < sizeof m / sizeof m[0]; i++) {
        memset(at(tx), 0, 208);
        memcpy(at(tx), &m[i].modes, 4);
        CHECK_EQ(sys(c, NR_adjtimex, tx, 0, 0, 0, 0, 0), m[i].r);
    }
    uint32_t ss = 0xa001;
    memset(at(tx), 0, 208);
    memcpy(at(tx), &ss, 4);
    CHECK(sys(c, NR_adjtimex, tx, 0, 0, 0, 0, 0) >= 0);
    CHECK_EQ(sys(c, NR_adjtimex, 8, 0, 0, 0, 0, 0), -L_EFAULT);
    memset(at(tx), 0, 208);
    CHECK(sys(c, NR_clock_adjtime, 0, tx, 0, 0, 0, 0) >= 0);
    uint32_t one = 1;
    memcpy(at(tx), &one, 4);
    CHECK_EQ(sys(c, NR_clock_adjtime, 0, tx, 0, 0, 0, 0), -L_EPERM);
    memset(at(tx), 0, 208);
    for (int id = 1; id <= 11; id++)
        if (id != 10)
            CHECK_EQ(sys(c, NR_clock_adjtime, (uint64_t)id, tx, 0, 0, 0, 0), -L_ENOTSUP);
    CHECK_EQ(sys(c, NR_clock_adjtime, 10, tx, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_clock_adjtime, 16, tx, 0, 0, 0, 0), -L_ENODEV);
    CHECK_EQ(sys(c, NR_clock_adjtime, 0, 8, 0, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_clock_adjtime, 1, 8, 0, 0, 0, 0), -L_EFAULT);
}

TEST(alarm_returns_the_old_seconds_rounded_and_shares_itimer_real)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    lx_cur()->blocked |= 1ull << (L_SIGALRM - 1);
    CHECK_EQ(lx_time_call(NR_lx_alarm)(c, rl_mem_base(), (uint64_t[6]){ 5 }), 0);
    CHECK_EQ(lx_time_call(NR_lx_alarm)(c, rl_mem_base(), (uint64_t[6]){ 3 }), 5);
    CHECK_EQ(sys(c, NR_getitimer, 0, M, 0, 0, 0, 0), 0);
    CHECK(rd64(M + 16) == 2 || rd64(M + 16) == 3);
    CHECK_EQ(rd64(M), 0);
    int64_t it[4] = { 0, 100000, 0, 400000 };
    wr64s(M + 0x40, it, 4);
    CHECK_EQ(sys(c, NR_setitimer, 0, M + 0x40, 0, 0, 0, 0), 0);
    CHECK_EQ(lx_time_call(NR_lx_alarm)(c, rl_mem_base(), (uint64_t[6]){ 0 }), 1);
    CHECK_EQ(sys(c, NR_getitimer, 0, M, 0, 0, 0, 0), 0);
    CHECK(rd64(M) == 0 && rd64(M + 8) == 0 && rd64(M + 16) == 0 && rd64(M + 24) == 0);
    CHECK_EQ(lx_time_call(NR_lx_alarm)(c, rl_mem_base(), (uint64_t[6]){ 0xffffffffu }), 0);
    CHECK_EQ(lx_time_call(NR_lx_alarm)(c, rl_mem_base(), (uint64_t[6]){ 0 }), 0xffffffffu);
    lx_cur()->blocked &= ~(1ull << (L_SIGALRM - 1));
}

#ifndef _WIN32
TEST(utime_and_utimes_set_file_times_with_the_kernels_checks)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    char host[512];
    snprintf(host, sizeof host, "%s/lxtime-%d", getenv("TMPDIR") ? getenv("TMPDIR") : ".", (int)getpid());
    FILE *f = fopen(host, "w");
    CHECK(f != NULL);
    fclose(f);
    memcpy(at(M + 0x200), host, strlen(host) + 1);
    int64_t ub[2] = { 1000, 2000 };
    wr64s(M, ub, 2);
    CHECK_EQ(lx_time_call(NR_lx_utime)(c, rl_mem_base(), (uint64_t[6]){ M + 0x200, M }), 0);
    struct stat sb;
    CHECK_EQ(stat(host, &sb), 0);
    CHECK_EQ((int64_t)sb.st_atime, 1000);
    CHECK_EQ((int64_t)sb.st_mtime, 2000);
    CHECK_EQ(lx_time_call(NR_lx_utime)(c, rl_mem_base(), (uint64_t[6]){ M + 0x200, 0 }), 0);
    CHECK_EQ(lx_time_call(NR_lx_utime)(c, rl_mem_base(), (uint64_t[6]){ M + 0x200, 8 }), -L_EFAULT);
    CHECK_EQ(lx_time_call(NR_lx_utime)(c, rl_mem_base(), (uint64_t[6]){ 8, M }), -L_EFAULT);
    CHECK_EQ(lx_time_call(NR_lx_utime)(c, rl_mem_base(), (uint64_t[6]){ 0, M }), -L_EFAULT);
    memcpy(at(M + 0x300), "/nonexistent/x", 15);
    CHECK_EQ(lx_time_call(NR_lx_utime)(c, rl_mem_base(), (uint64_t[6]){ M + 0x300, M }), -L_ENOENT);
    at(M + 0x380)[0] = 0;
    CHECK_EQ(lx_time_call(NR_lx_utime)(c, rl_mem_base(), (uint64_t[6]){ M + 0x380, M }), -L_ENOENT);
    int64_t tv[4] = { 3000, 5, 4000, 999999 };
    wr64s(M + 0x40, tv, 4);
    CHECK_EQ(lx_time_call(NR_lx_utimes)(c, rl_mem_base(), (uint64_t[6]){ M + 0x200, M + 0x40 }), 0);
    CHECK_EQ(stat(host, &sb), 0);
    CHECK_EQ((int64_t)sb.st_atime, 3000);
    CHECK_EQ((int64_t)sb.st_mtime, 4000);
    int64_t tvx[4] = { 3000, 1000000, 4000, 0 }, tvy[4] = { 3000, 0, 4000, -1 }, tvz[4] = { -5, 0, 4000, 0 };
    wr64s(M + 0x80, tvx, 4);
    wr64s(M + 0xc0, tvy, 4);
    wr64s(M + 0x100, tvz, 4);
    CHECK_EQ(lx_time_call(NR_lx_utimes)(c, rl_mem_base(), (uint64_t[6]){ M + 0x200, M + 0x80 }), -L_EINVAL);
    CHECK_EQ(lx_time_call(NR_lx_utimes)(c, rl_mem_base(), (uint64_t[6]){ M + 0x200, M + 0xc0 }), -L_EINVAL);
    CHECK_EQ(lx_time_call(NR_lx_utimes)(c, rl_mem_base(), (uint64_t[6]){ M + 0x200, 0 }), 0);
    CHECK_EQ(lx_time_call(NR_lx_utimes)(c, rl_mem_base(), (uint64_t[6]){ M + 0x200, 8 }), -L_EFAULT);
    CHECK_EQ(lx_time_call(NR_lx_utimes)(c, rl_mem_base(), (uint64_t[6]){ M + 0x300, M + 0x40 }), -L_ENOENT);
    CHECK_EQ(lx_time_call(NR_lx_utimes)(c, rl_mem_base(), (uint64_t[6]){ M + 0x200, M + 0x100 }), 0);
    CHECK_EQ(stat(host, &sb), 0);
    CHECK_EQ((int64_t)sb.st_atime, -5);
    unlink(host);
}
#endif

/** @brief A guest struct sigevent at addr (64-bit): value, signo, notify, thread id. */
static void put_sigevent(uint64_t addr, uint64_t value, int32_t signo, int32_t notify, int32_t tid)
{
    memset(at(addr), 0, 64);
    memcpy(at(addr), &value, 8);
    memcpy(at(addr + 8), &signo, 4);
    memcpy(at(addr + 12), &notify, 4);
    memcpy(at(addr + 16), &tid, 4);
}

static int32_t rd32(uint64_t a)
{
    int32_t v;
    memcpy(&v, at(a), 4);
    return v;
}

TEST(timer_create_checks_the_clock_and_the_sigevent_and_numbers_from_zero)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t id = 0x401700, ev = 0x401600;
    CHECK_EQ(sys(c, NR_timer_create, 1, 0, id, 0, 0, 0), 0);
    CHECK_EQ(rd32(id), 0);
    CHECK_EQ(sys(c, NR_timer_create, 1, 0, id, 0, 0, 0), 0);
    CHECK_EQ(rd32(id), 1);
    CHECK_EQ(sys(c, NR_timer_delete, 0, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_timer_create, 0, 0, id, 0, 0, 0), 0);
    CHECK_EQ(rd32(id), 2);
    CHECK_EQ(sys(c, NR_timer_delete, 0, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_timer_delete, (uint64_t)-1, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_timer_delete, 999, 0, 0, 0, 0, 0), -L_EINVAL);
    static const struct {
        int32_t clock;
        int64_t r;
    } t[] = { { 0, 0 }, { 1, 0 }, { 2, 0 }, { 3, 0 }, { 4, -L_ENOTSUP }, { 5, -L_ENOTSUP }, { 6, -L_ENOTSUP }, { 7, 0 },
              { 8, -L_EPERM }, { 9, -L_EPERM }, { 10, -L_EINVAL }, { 11, 0 }, { 12, -L_EINVAL }, { 16, -L_ENOTSUP },
              { 24, -L_EINVAL }, { -6, 0 }, { -2, 0 } };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        int64_t r = sys(c, NR_timer_create, (uint64_t)(int64_t)t[i].clock, 0, id, 0, 0, 0);
        CHECK_EQ(r, t[i].r);
        if (r == 0)
            CHECK_EQ(sys(c, NR_timer_delete, (uint64_t)rd32(id), 0, 0, 0, 0, 0), 0);
    }
    put_sigevent(ev, 0, L_SIGUSR1, 0, 0);
    CHECK_EQ(sys(c, NR_timer_create, 1, ev, 8, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_timer_create, 1, 8, id, 0, 0, 0), -L_EFAULT);
    put_sigevent(ev, 0, L_SIGUSR1, 3, 0);
    CHECK_EQ(sys(c, NR_timer_create, 1, ev, id, 0, 0, 0), -L_EINVAL);
    put_sigevent(ev, 0, L_SIGUSR1, 4, lx_cur()->tid);
    CHECK_EQ(sys(c, NR_timer_create, 1, ev, id, 0, 0, 0), 0);
    put_sigevent(ev, 0, L_SIGUSR1, 4, 999999);
    CHECK_EQ(sys(c, NR_timer_create, 1, ev, id, 0, 0, 0), -L_EINVAL);
    put_sigevent(ev, 0, L_SIGUSR1, 6, lx_cur()->tid);
    CHECK_EQ(sys(c, NR_timer_create, 1, ev, id, 0, 0, 0), -L_EINVAL);
    put_sigevent(ev, 0, 0, 0, 0);
    CHECK_EQ(sys(c, NR_timer_create, 1, ev, id, 0, 0, 0), -L_EINVAL);
    put_sigevent(ev, 0, 65, 0, 0);
    CHECK_EQ(sys(c, NR_timer_create, 1, ev, id, 0, 0, 0), -L_EINVAL);
    put_sigevent(ev, 0, 64, 0, 0);
    CHECK_EQ(sys(c, NR_timer_create, 1, ev, id, 0, 0, 0), 0);
    put_sigevent(ev, 0, 0, 2, 0);
    CHECK_EQ(sys(c, NR_timer_create, 1, ev, id, 0, 0, 0), -L_EINVAL);
    put_sigevent(ev, 0, 0, 1, 0);
    CHECK_EQ(sys(c, NR_timer_create, 1, ev, id, 0, 0, 0), 0);
    int32_t none = rd32(id);
    int64_t five[4] = { 0, 0, 5, 0 };
    wr64s(M, five, 4);
    CHECK_EQ(sys(c, NR_timer_settime, (uint64_t)none, 0, M, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_timer_gettime, (uint64_t)none, M + 0x40, 0, 0, 0, 0), 0);
    CHECK(rd64(M + 0x50) == 4 || rd64(M + 0x50) == 5);
}

TEST(timer_settime_and_gettime_report_the_setting_and_reject_bad_ones)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t id = 0x401700, ev = 0x401600;
    put_sigevent(ev, 0x1234, L_SIGUSR1, 0, 0);
    CHECK_EQ(sys(c, NR_timer_create, 1, ev, id, 0, 0, 0), 0);
    uint64_t t = (uint64_t)rd32(id);
    CHECK_EQ(sys(c, NR_timer_settime, t, 0, 0, 0, 0, 0), -L_EINVAL);
    int64_t bad[4] = { 0, 0, 0, 1000000000 }, badi[4] = { 0, -1, 1, 0 }, off[4] = { 0, 0, 0, 0 };
    wr64s(M, bad, 4);
    wr64s(M + 0x20, badi, 4);
    wr64s(M + 0x40, off, 4);
    CHECK_EQ(sys(c, NR_timer_settime, t, 0, M, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_timer_settime, t, 0, M + 0x20, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_timer_settime, 999, 0, M + 0x40, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_timer_settime, t, 0, 8, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_timer_settime, t, 2, M + 0x40, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_timer_gettime, t, M + 0x80, 0, 0, 0, 0), 0);
    CHECK(rd64(M + 0x80) == 0 && rd64(M + 0x88) == 0 && rd64(M + 0x90) == 0 && rd64(M + 0x98) == 0);
    CHECK_EQ(sys(c, NR_timer_gettime, t, 8, 0, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_timer_gettime, 999, M + 0x80, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_timer_getoverrun, t, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_timer_getoverrun, 999, 0, 0, 0, 0, 0), -L_EINVAL);
    int64_t later[4] = { 2, 0, 10, 0 };
    wr64s(M + 0x100, later, 4);
    CHECK_EQ(sys(c, NR_timer_settime, t, 0, M + 0x100, M + 0x140, 0, 0), 0);
    CHECK_EQ(rd64(M + 0x150), 0);
    CHECK_EQ(sys(c, NR_timer_gettime, t, M + 0x80, 0, 0, 0, 0), 0);
    CHECK_EQ(rd64(M + 0x80), 2);
    CHECK(rd64(M + 0x90) == 9 || rd64(M + 0x90) == 10);
    CHECK_EQ(sys(c, NR_timer_settime, t, 0, M + 0x40, M + 0x140, 0, 0), 0);
    CHECK_EQ(rd64(M + 0x140), 2);
    CHECK(rd64(M + 0x150) == 9 || rd64(M + 0x150) == 10);
}

TEST(a_periodic_timer_queues_one_si_timer_signal_and_counts_the_overrun)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    lx_cur()->blocked |= 1ull << (L_SIGUSR1 - 1);
    const uint64_t id = 0x401700, ev = 0x401600;
    put_sigevent(ev, 0x1234, L_SIGUSR1, 0, 0);
    CHECK_EQ(sys(c, NR_timer_create, 1, ev, id, 0, 0, 0), 0);
    int32_t t = rd32(id);
    int64_t fast[4] = { 0, 1000000, 0, 1000000 };
    wr64s(M, fast, 4);
    CHECK_EQ(sys(c, NR_timer_settime, (uint64_t)t, 0, M, 0, 0, 0), 0);
    rl_sleep_ns(50000000);
    uint8_t info[L_SIGINFO_BYTES];
    CHECK_EQ(lx_signal_take_info(1ull << (L_SIGUSR1 - 1), info), L_SIGUSR1);
    int32_t code, timerid, overrun;
    memcpy(&code, info + 8, 4);
    memcpy(&timerid, info + 16, 4);
    memcpy(&overrun, info + 20, 4);
    uint64_t value;
    memcpy(&value, info + 24, 8);
    CHECK_EQ(code, -2);
    CHECK_EQ(timerid, t);
    CHECK_EQ(value, 0x1234);
    CHECK(overrun >= 20);
    int64_t ov = sys(c, NR_timer_getoverrun, (uint64_t)t, 0, 0, 0, 0, 0);
    CHECK_EQ(ov, overrun);
    int64_t off[4] = { 0, 0, 0, 0 };
    wr64s(M, off, 4);
    CHECK_EQ(sys(c, NR_timer_settime, (uint64_t)t, 0, M, M + 0x40, 0, 0), 0);
    CHECK_EQ(rd64(M + 0x48), 1000000);
    CHECK_EQ(sys(c, NR_timer_getoverrun, (uint64_t)t, 0, 0, 0, 0, 0), 0);
    lx_signal_take_info(1ull << (L_SIGUSR1 - 1), info);
    CHECK_EQ(sys(c, NR_clock_gettime, 1, TS, 0, 0, 0, 0), 0);
    int64_t past[4] = { 0, 0, rd64(TS) - 1, 0 };
    wr64s(M, past, 4);
    CHECK_EQ(sys(c, NR_timer_settime, (uint64_t)t, L_TIMER_ABSTIME, M, 0, 0, 0), 0);
    uint64_t t0 = rl_clock_ns();
    int got = 0;
    while (!got && rl_clock_ns() - t0 < 1000000000ull) {
        got = lx_signal_take_info(1ull << (L_SIGUSR1 - 1), info);
        if (!got)
            rl_sleep_ns(1000000);
    }
    CHECK_EQ(got, L_SIGUSR1);
    memcpy(&overrun, info + 20, 4);
    CHECK_EQ(overrun, 0);
    CHECK_EQ(sys(c, NR_timer_delete, (uint64_t)t, 0, 0, 0, 0, 0), 0);
    lx_cur()->blocked &= ~(1ull << (L_SIGUSR1 - 1));
}

TEST(a_default_timer_sends_sigalrm_with_its_id_as_value_and_a_cpu_timer_fires_on_processor_time)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    lx_cur()->blocked |= (1ull << (L_SIGALRM - 1)) | (1ull << (L_SIGUSR2 - 1));
    const uint64_t id = 0x401700, ev = 0x401600;
    CHECK_EQ(sys(c, NR_timer_create, 1, 0, id, 0, 0, 0), 0);
    int32_t t = rd32(id);
    int64_t once[4] = { 0, 0, 0, 5000000 };
    wr64s(M, once, 4);
    CHECK_EQ(sys(c, NR_timer_settime, (uint64_t)t, 0, M, 0, 0, 0), 0);
    uint8_t info[L_SIGINFO_BYTES];
    uint64_t t0 = rl_clock_ns();
    int got = 0;
    while (!got && rl_clock_ns() - t0 < 1000000000ull) {
        got = lx_signal_take_info(1ull << (L_SIGALRM - 1), info);
        if (!got)
            rl_sleep_ns(1000000);
    }
    CHECK_EQ(got, L_SIGALRM);
    uint64_t value;
    memcpy(&value, info + 24, 8);
    CHECK_EQ(value, (uint64_t)t);
    put_sigevent(ev, 77, L_SIGUSR2, 0, 0);
    CHECK_EQ(sys(c, NR_timer_create, L_CLOCK_PROCESS_CPUTIME_ID, ev, id, 0, 0, 0), 0);
    int32_t cpu = rd32(id);
    int64_t twenty[4] = { 0, 0, 0, 20000000 };
    wr64s(M, twenty, 4);
    CHECK_EQ(sys(c, NR_timer_settime, (uint64_t)cpu, 0, M, 0, 0, 0), 0);
    got = 0;
    t0 = rl_clock_ns();
    volatile uint64_t spin = 0;
    while (!got && rl_clock_ns() - t0 < 5000000000ull) {
        for (int i = 0; i < 1000000; i++)
            spin += (uint64_t)i;
        got = lx_signal_take_info(1ull << (L_SIGUSR2 - 1), info);
    }
    CHECK_EQ(got, L_SIGUSR2);
    memcpy(&value, info + 24, 8);
    CHECK_EQ(value, 77);
    CHECK_EQ(sys(c, NR_timer_delete, (uint64_t)cpu, 0, 0, 0, 0, 0), 0);
    lx_cur()->blocked &= ~((1ull << (L_SIGALRM - 1)) | (1ull << (L_SIGUSR2 - 1)));
}

static void wr32(uint64_t a, uint32_t v) { rl_vm_kernel_write(&lx.vm, a, &v, 4); }

TEST(timer_create_takes_the_id_it_is_given_after_pr_timer_create_restore_ids)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t id = 0x401700, ev = 0x401600;
    wr32(id, 77);
    CHECK_EQ(sys(c, NR_timer_create, 1, 0, id, 0, 0, 0), 0);
    CHECK_EQ(rd32(id), 0);
    CHECK_EQ(sys(c, NR_prctl, 77, 1, 0, 0, 0, 0), 0);
    wr32(id, 100);
    CHECK_EQ(sys(c, NR_timer_create, 1, 0, id, 0, 0, 0), 0);
    CHECK_EQ(rd32(id), 100);
    CHECK_EQ(sys(c, NR_timer_create, 1, 0, id, 0, 0, 0), -L_EBUSY);
    wr32(id, 0xffffffffu);
    CHECK_EQ(sys(c, NR_timer_create, 1, 0, id, 0, 0, 0), -L_EINVAL);
    wr32(id, 0x7fffffffu);
    CHECK_EQ(sys(c, NR_timer_create, 1, 0, id, 0, 0, 0), 0);
    CHECK_EQ(rd32(id), 0x7fffffffu);
    wr32(id, 5000000);
    CHECK_EQ(sys(c, NR_timer_create, 1, 0, id, 0, 0, 0), 0);
    CHECK_EQ(rd32(id), 5000000u);
    CHECK_EQ(sys(c, NR_timer_create, 1, 0, 16, 0, 0, 0), -L_EFAULT);
    uint32_t bad[16] = { 0 };
    bad[3] = 99;
    rl_vm_kernel_write(&lx.vm, ev, bad, sizeof bad);
    wr32(id, 100);
    CHECK_EQ(sys(c, NR_timer_create, 1, ev, id, 0, 0, 0), -L_EBUSY);
    wr32(id, 101);
    CHECK_EQ(sys(c, NR_timer_create, 1, ev, id, 0, 0, 0), -L_EINVAL);
    wr32(id, 102);
    CHECK_EQ(sys(c, NR_timer_create, 99, 0, id, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_timer_gettime, 5000000, 0x401800, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_timer_delete, 5000000, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_timer_delete, 5000000, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_prctl, 77, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_timer_create, 1, 0, id, 0, 0, 0), 0);
    CHECK_EQ(rd32(id), 102u);
    CHECK_EQ(sys(c, NR_timer_delete, 0x7fffffff, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_timer_delete, 100, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_timer_delete, 102, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_timer_delete, 0, 0, 0, 0, 0, 0), 0);
}
