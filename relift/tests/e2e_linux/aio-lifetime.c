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
static int pipefd[2];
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

static void setup(void)
{
    ctx = 0;
    if (call(206, 4, (long)&ctx, 0, 0, 0, 0) || call(293, (long)pipefd, 0, 0, 0, 0, 0))
        finish(81);
    poll_req.fd = pipefd[0];
    poll_req.counter = call(290, 0, 2048, 0, 0, 0, 0);
    if (poll_req.counter < 0 || call(209, ctx, 1, (long)list, 0, 0, 0) != 1)
        finish(82);
}

static void release(void)
{
    if (call(1, pipefd[1], (long)"a", 1, 0, 0, 0) != 1)
        finish(83);
}

#ifdef ASYNC_POLL
__attribute__((noreturn)) void _start(void)
{
    setup();
    struct poll_entry { int fd; short events, result; } notifier = { poll_req.counter, 1, 0 };
    if (counter(poll_req.counter) != -11)
        finish(101);
    int wrong[2];
    if (call(293, (long)wrong, 0, 0, 0, 0, 0) ||
        call(3, poll_req.fd, 0, 0, 0, 0, 0) ||
        call(33, wrong[0], poll_req.fd, 0, 0, 0, 0) != poll_req.fd ||
        call(1, wrong[1], (long)"x", 1, 0, 0, 0) != 1)
        finish(102);
    if (call(7, (long)&notifier, 1, 0, 0, 0, 0) != 0)
        finish(103);
    long kid = call(57, 0, 0, 0, 0, 0, 0);
    if (kid < 0)
        finish(104);
    if (!kid) {
        if (call(208, ctx, 0, 1, (long)event, 0, 0) != -22)
            finish(105);
        release();
        finish(0);
    }
    unsigned status = 0;
    if (call(61, kid, (long)&status, 0, 0, 0, 0) != kid || status)
        finish(106);
    long ready = call(7, (long)&notifier, 1, 1000, 0, 0, 0);
    if (ready != 1 || !(notifier.result & 1))
        finish(107);
    if (counter(poll_req.counter) != 1)
        finish(110);
    if (reap((long)event) != 1)
        finish(111);
    if (event[0] != 71 || event[1] != (long)&poll_req)
        finish(112);
    if (event[2] != 1 && event[2] != 65)
        finish(120 + (event[2] & 127));
    if (counter(poll_req.counter) != -11)
        finish(113);
    finish(call(207, ctx, 0, 0, 0, 0, 0) ? 109 : 0);
}
#elif defined(BLOCKING)
static volatile int phase;
static char byte;
static struct request read_req = { .tag = 72, .buf = (unsigned long)&byte, .size = 1 };

__attribute__((used, noreturn)) static void child(void)
{
    struct request *entry = &read_req;
    phase = 1;
    if (call(209, ctx, 1, (long)&entry, 0, 0, 0) != 1)
        finish(91);
    phase = 2;
    call(60, 0, 0, 0, 0, 0, 0);
    __builtin_unreachable();
}

__asm__(".pushsection .bss\n"
        ".balign 16\n"
        "stack:\n"
        ".skip 65536\n"
        "stack_end:\n"
        ".popsection\n"
        ".text\n"
        ".type spawn,@function\n"
        "spawn:\n"
        "mov $56, %eax\n"
        "mov $0x50f00, %edi\n"
        "lea stack_end(%rip), %rsi\n"
        "xor %edx, %edx\n"
        "xor %r10d, %r10d\n"
        "xor %r8d, %r8d\n"
        "syscall\n"
        "test %eax, %eax\n"
        "jnz 1f\n"
        "call child\n"
        "ud2\n"
        "1: ret\n"
        ".size spawn, .-spawn\n");

extern long spawn(void);

__attribute__((noreturn)) void _start(void)
{
    setup();
    read_req.fd = pipefd[0];
    long watchdog = call(57, 0, 0, 0, 0, 0, 0);
    if (watchdog < 0)
        finish(92);
    if (!watchdog) {
        long wait[2] = {3, 0};
        call(35, (long)wait, 0, 0, 0, 0, 0);
        release();
        finish(93);
    }
    if (spawn() <= 0)
        finish(94);
    while (!phase)
        call(24, 0, 0, 0, 0, 0, 0);
    long wait[2] = {0, 50000000};
    call(35, (long)wait, 0, 0, 0, 0, 0);
    if (call(210, ctx, (long)&poll_req, (long)event, 0, 0, 0) != -115 ||
        reap((long)event) != 1 || event[0] != 71 || event[2] || counter(poll_req.counter) != 1 || phase != 1)
        finish(95);
    release();
    if (reap((long)event) != 1 || event[0] != 72 || event[2] != 1 || byte != 'a')
        finish(96);
    unsigned status = 0;
    call(62, watchdog, 9, 0, 0, 0, 0);
    if (call(61, watchdog, (long)&status, 0, 0, 0, 0) != watchdog || status != 9)
        finish(97);
    finish(call(207, ctx, 0, 0, 0, 0, 0) ? 98 : 0);
}
#else
__attribute__((noreturn)) void _start(void)
{
    setup();
    long original = call(32, poll_req.counter, 0, 0, 0, 0, 0);
    long reader = call(32, poll_req.fd, 0, 0, 0, 0, 0);
    if (original < 0 || reader < 0 || call(3, poll_req.fd, 0, 0, 0, 0, 0) ||
        call(3, poll_req.counter, 0, 0, 0, 0, 0))
        finish(84);
    long a = call(290, 0, 2048, 0, 0, 0, 0);
    long b = call(290, 0, 2048, 0, 0, 0, 0);
    if (a != poll_req.fd || b != poll_req.counter)
        finish(85);
    release();
    int status = 0;
    if (reap(1) != -14 || reap((long)event) != 1 || event[0] != 71 || !(event[2] & 1))
        status |= 1;
    if (counter(original) != 1 || counter(b) != -11)
        status |= 2;
    if (call(207, ctx, 0, 0, 0, 0, 0))
        finish(86);
    setup();
    if (call(210, ctx, (long)&poll_req, (long)event, 0, 0, 0) != -115 ||
        reap((long)event) != 1 || event[2] != 0 || counter(poll_req.counter) != 1)
        status |= 4;
    if (call(209, ctx, 1, (long)list, 0, 0, 0) != 1 || call(207, ctx, 0, 0, 0, 0, 0) ||
        counter(poll_req.counter) != 1)
        status |= 8;
    setup();
    long kid = call(57, 0, 0, 0, 0, 0, 0);
    if (kid < 0)
        finish(87);
    if (!kid) {
        if (call(207, ctx, 0, 0, 0, 0, 0) != -22 || call(208, ctx, 0, 1, (long)event, 0, 0) != -22)
            finish(88);
        unsigned char resident = 0;
        long mapped = call(27, ctx, 4096, (long)&resident, 0, 0, 0);
        if ((!mapped && ((volatile unsigned *)ctx)[4] != 0xa10a10a1u) ||
            call(1, 1, (long)&mapped, sizeof mapped, 0, 0, 0) != sizeof mapped)
            finish(89);
        setup();
        finish(0);
    }
    unsigned result = 0;
    if (call(61, kid, (long)&result, 0, 0, 0, 0) != kid || result || counter(poll_req.counter) != -11)
        status |= 16;
    release();
    if (reap((long)event) != 1 || event[0] != 71 || counter(poll_req.counter) != 1 ||
        call(207, ctx, 0, 0, 0, 0, 0))
        status |= 32;
    finish(status);
}
#endif
