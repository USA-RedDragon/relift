static inline long call(long nr, long a, long b, long c, long d)
{
    long out;
    register long arg4 __asm__("r10") = d;
    __asm__ volatile ("syscall" : "=a" (out) : "a" (nr), "D" (a), "S" (b), "d" (c),
                      "r" (arg4) : "rcx", "r11", "memory");
    return out;
}

__attribute__((noreturn)) static void finish(int status)
{
    call(231, status, 0, 0, 0);
    __builtin_unreachable();
}


static long timer(int clock)
{
    long fd = call(283, clock, 02004000, 0, 0);
    if (fd < 0 || !(call(72, fd, 3, 0, 0) & 2048))
        finish(111);
    return fd;
}

static void arm(long fd, int flags, long sec, long ns)
{
    long spec[] = {0, 0, sec, ns};
    if (call(286, fd, flags, (long)spec, 0))
        finish(112);
}

static int ready(long fd, long ms)
{
    struct { int fd; short events, revents; } p = {(int)fd, 1, 0};
    long r = call(7, (long)&p, 1, ms, 0);
    if (r < 0 || r != p.revents)
        finish(113);
    return (int)r;
}

static void empty(long fd, int code)
{
    unsigned long word;
    if (ready(fd, 0) || call(0, fd, (long)&word, 8, 0) != -11)
        finish(code);
}

static int step(int forward)
{
    long rt = timer(0), rel = timer(0), mono = timer(1);
    long now[2], steady[2];
    if (call(228, 0, (long)now, 0, 0) || call(228, 1, (long)steady, 0, 0))
        finish(114);
    arm(rt, 3, now[0] + 600, now[1]);
    arm(rel, 2, 600, 0);
    arm(mono, 3, steady[0] + 600, steady[1]);
    empty(rt, 115);
    unsigned long word = 0;
    int failed = 0;
#ifdef CLOCK_STEP
    if (call(1, 1, (long)(forward ? "offset+60\n" : "offset-60\n"), 10, 0) != 10)
        finish(116);
    if (!ready(rt, 2000))
        failed = forward ? 1 : 2;
    else if (call(0, rt, (long)&word, 8, 0) != -125)
        finish(117);
#else
    (void)forward;
#endif
    empty(rt, 118);
    empty(rel, 119);
    empty(mono, 120);
    arm(rt, 3, 0, 1);
    if (!ready(rt, 2000) || call(0, rt, (long)&word, 8, 0) != 8 || word != 1)
        finish(121);
    empty(rt, 122);
    if (call(3, rt, 0, 0, 0) || call(3, rel, 0, 0, 0) || call(3, mono, 0, 0, 0))
        finish(123);
    return failed;
}

__attribute__((noreturn)) void _start(void)
{
    int failed = step(1);
    failed |= step(0);
    finish(failed ? 100 + failed : 0);
}
