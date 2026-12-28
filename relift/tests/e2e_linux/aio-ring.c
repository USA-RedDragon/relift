static inline long call(long nr, long a, long b, long c, long d, long e, long f)
{
    long out;
    register long arg4 __asm__("r10") = d;
    register long arg5 __asm__("r8") = e;
    register long arg6 __asm__("r9") = f;
    __asm__ volatile ("syscall" : "=a" (out) : "a" (nr), "D" (a), "S" (b), "d" (c),
                      "r" (arg4), "r" (arg5), "r" (arg6) : "rcx", "r11", "memory");
    return out;
}

__attribute__((noreturn)) static void finish(int status)
{
    call(231, status, 0, 0, 0, 0, 0);
    __builtin_unreachable();
}

struct request {
    unsigned long tag;
    unsigned key, flags;
    unsigned short op, priority;
    int fd;
    unsigned long buf, size, offset, reserved;
    unsigned notify;
    int counter;
};

static long ctx, event[4];
static struct request poll_req = { .tag = 71, .op = 5, .buf = 1, .notify = 1 };
static struct request *list[] = { &poll_req };

static long reap(long dest)
{
    const long timeout[2] = {1, 0};
    return call(208, ctx, 1, 1, dest, (long)timeout, 0);
}

static long counter(int fd)
{
    long value = 0;
    long n = call(0, fd, (long)&value, 8, 0, 0, 0);
    return n == 8 ? value : n;
}

__attribute__((noreturn)) void _start(void)
{
    poll_req.fd = call(290, 1, 2048, 0, 0, 0, 0);
    poll_req.counter = call(290, 0, 2048, 0, 0, 0, 0);
    if (poll_req.fd < 0 || poll_req.counter < 0)
        finish(100);
    for (int page = 0; page <= 1; page++) {
        for (int mode = 0; mode <= 2; mode++) {
            ctx = 0;
            if (call(206, 512, (long)&ctx, 0, 0, 0, 0))
                finish(101);
            for (int i = 0; i < 127 * page; i++) {
                if (call(209, ctx, 1, (long)list, 0, 0, 0) != 1 || reap((long)event) != 1)
                    finish(102);
            }
            if (page && counter(poll_req.counter) != 127)
                finish(103);
            long addr = ctx + 4096 * page;
            if (call(mode == 2 ? 11 : 10, addr, 4096, mode, 0, 0, 0))
                finish(104);
            int accessible = page || mode == 1;
            long expected = accessible ? 1 : -22;
            if (call(209, ctx, 1, (long)list, 0, 0, 0) != expected || reap((long)event) != expected ||
                counter(poll_req.counter) != (accessible ? 1 : -11))
                finish(105 + 3 * page + mode);
            if (mode != 2 && call(10, addr, 4096, 3, 0, 0, 0))
                finish(111);
            if (call(207, ctx, 0, 0, 0, 0, 0) != (!page && mode == 2 ? -22 : 0))
                finish(112);
        }
    }
    ctx = 0;
    if (call(206, 4, (long)&ctx, 0, 0, 0, 0))
        finish(113);
    long out = call(9, 0, 8192, 3, 0x22, -1, 0);
    if (out < 0 || call(11, out + 4096, 4096, 0, 0, 0, 0))
        finish(113);
    for (int i = 1; i <= 2; i++) {
        poll_req.tag = i;
        if (call(209, ctx, 1, (long)list, 0, 0, 0) != 1)
            finish(114);
    }
    if (call(208, ctx, 0, 2, out + 4096 - 32, 0, 0) != -14 || *(long *)(out + 4096 - 32) != 1)
        finish(115);
    long events[8];
    if (call(208, ctx, 0, 2, (long)events, 0, 0) != 2 || events[0] != 1 || events[4] != 2)
        finish(116);
    finish(call(207, ctx, 0, 0, 0, 0, 0) ? 117 : 0);
}
