#if defined(__powerpc__) && !defined(__powerpc64__)
enum { epoch = 13, ticks = 43, tod = 78, sleep = 162, clock = 246, res = 247, sleep_clock = 248,
       tfd = 306, set = 311, get = 312, clock64 = 403, res64 = 406, sleep64 = 407,
       get64 = 410, set64 = 411, read = 3, close = 6, quit = 1 };
static long call(long nr, long p0, long p1, long p2, long p3, long p4, long p5)
{
    register long r0 __asm__("r0") = nr;
    register long r3 __asm__("r3") = p0;
    register long r4 __asm__("r4") = p1;
    register long r5 __asm__("r5") = p2;
    register long r6 __asm__("r6") = p3;
    register long r7 __asm__("r7") = p4;
    register long r8 __asm__("r8") = p5;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5), "r"(r6), "r"(r7), "r"(r8) : "cr0", "memory");
    return r3;
}
#elif defined(__x86_64__)
enum { epoch = 201, ticks = 100, tod = 96, sleep = 35, clock = 228, res = 229, sleep_clock = 230,
       tfd = 283, set = 286, get = 287, clock64 = 228, res64 = 229, sleep64 = 230,
       get64 = 287, set64 = 286, read = 0, close = 3, quit = 60 };
static long call(long nr, long p0, long p1, long p2, long p3, long p4, long p5)
{
    register long r10 __asm__("r10") = p3;
    register long r8 __asm__("r8") = p4;
    register long r9 __asm__("r9") = p5;
    long result;
    __asm__ volatile("syscall" : "=a"(result) : "a"(nr), "D"(p0), "S"(p1), "d"(p2), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return result;
}
#endif

struct native { long sec, fraction; };
struct wide { long long sec, fraction; };
struct timer_native { struct native interval, value; };
struct timer_wide { struct wide interval, value; };

enum { mono = 1, guard = 0x13579bdf, billion = 1000000000 };

static int wall_and_clocks(void)
{
    long sec = -1;
    long got = call(epoch, (long)&sec, 0, 0, 0, 0, 0);
    if (got != sec || sec <= 0)
        return 71;
    struct { struct native v; unsigned end, spare; } n = {{-1, -1}, guard, guard};
    if (call(tod, (long)&n.v, 0, 0, 0, 0, 0) || n.v.sec <= 0 || n.v.fraction < 0 ||
        n.v.fraction >= 1000000 || n.end != guard)
        return 72;
    struct { long values[4]; unsigned end; } t = {{-1, -1, -1, -1}, guard};
    call(ticks, (long)t.values, 0, 0, 0, 0, 0);
    for (int i = 0; i < 4; i++)
        if (t.values[i] < 0)
            return 73;
    if (t.end != guard)
        return 73;
    struct { struct wide v; unsigned end; } w = {{-1, -1}, guard};
    if (call(clock, mono, (long)&n.v, 0, 0, 0, 0) || call(clock64, mono, (long)&w.v, 0, 0, 0, 0) ||
        n.v.sec < 0 || n.v.fraction < 0 || n.v.fraction >= billion ||
        w.v.sec < n.v.sec || (w.v.sec == n.v.sec && w.v.fraction < n.v.fraction) ||
        w.v.fraction < 0 || w.v.fraction >= billion || n.end != guard || w.end != guard)
        return 74;
    if (call(res, mono, (long)&n.v, 0, 0, 0, 0) || call(res64, mono, (long)&w.v, 0, 0, 0, 0) ||
        n.v.sec || n.v.fraction <= 0 || n.v.fraction >= billion ||
        w.v.sec || w.v.fraction != n.v.fraction || n.end != guard || w.end != guard)
        return 75;
    n.v = (struct native){0, 0};
    w.v = (struct wide){0, 0};
    if (call(sleep, (long)&n.v, 0, 0, 0, 0, 0) ||
        call(sleep_clock, mono, 0, (long)&n.v, 0, 0, 0) ||
        call(sleep64, mono, 0, (long)&w.v, 0, 0, 0))
        return 76;
    n.v.fraction = w.v.fraction = billion;
    if (call(sleep, (long)&n.v, 0, 0, 0, 0, 0) != -22 ||
        call(sleep_clock, mono, 0, (long)&n.v, 0, 0, 0) != -22 ||
        call(sleep64, mono, 0, (long)&w.v, 0, 0, 0) != -22)
        return 77;
    return 0;
}

static int timerfd(void)
{
    long fd = call(tfd, mono, 02004000, 0, 0, 0, 0);
    if (fd < 0 || call(tfd, mono, 1, 0, 0, 0, 0) != -22)
        return 78;
    struct timer_native arm = {{7, 12345}, {3600, 0}};
    struct { struct timer_native v; unsigned end; } n = {{{-1, -1}, {-1, -1}}, guard};
    struct { struct timer_wide v; unsigned end; } w = {{{-1, -1}, {-1, -1}}, guard};
    if (call(set, fd, 0, (long)&arm, (long)&n.v, 0, 0) || n.v.interval.sec || n.v.interval.fraction ||
        n.v.value.sec || n.v.value.fraction || n.end != guard)
        return 79;
    if (call(get64, fd, (long)&w.v, 0, 0, 0, 0) || w.v.interval.sec != 7 || w.v.interval.fraction != 12345 ||
        w.v.value.sec <= 0 || w.v.value.sec > 3600 || w.end != guard)
        return 80;
    struct timer_wide disarm = {{0, 0}, {0, 0}};
    if (call(set64, fd, 0, (long)&disarm, (long)&w.v, 0, 0) || w.v.interval.sec != 7 ||
        w.v.interval.fraction != 12345 || w.end != guard)
        return 81;
    if (call(get, fd, (long)&n.v, 0, 0, 0, 0) || n.v.value.sec || n.v.value.fraction ||
        n.v.interval.sec || n.v.interval.fraction || n.end != guard)
        return 82;
    unsigned long long expirations = ~0ULL;
    if (call(read, fd, (long)&expirations, sizeof expirations, 0, 0, 0) != -11 ||
        expirations != ~0ULL || call(close, fd, 0, 0, 0, 0, 0))
        return 83;
    return 0;
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    int rc = wall_and_clocks();
    call(quit, rc ? rc : timerfd(), 0, 0, 0, 0, 0);
    __builtin_unreachable();
}
