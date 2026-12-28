static inline long call(long nr, unsigned long a, unsigned long b, unsigned long c, unsigned long d)
{
    long out;
    register unsigned long r10 __asm__("r10") = d;
    __asm__ volatile ("syscall" : "=a" (out) : "a" (nr), "D" (a), "S" (b), "d" (c), "r" (r10) : "rcx", "r11", "memory");
    return out;
}

__attribute__((noreturn)) static void finish(int rc)
{
    call(231, rc, 0, 0, 0);
    __builtin_unreachable();
}

static long number_at(long dir, const char *path)
{
    long fd = call(257, dir, (unsigned long)path, 0, 0);
    if (fd < 0)
        return -1;
    char buf[24];
    long len = call(0, fd, (unsigned long)buf, sizeof buf, 0);
    call(3, fd, 0, 0, 0);
    long result = 0;
    if (len < 2 || buf[len - 1] != '\n')
        return -2;
    for (long i = 0; i < len - 1; i++) {
        if (buf[i] < '0' || buf[i] > '9')
            return -3;
        result = result * 10 + buf[i] - '0';
    }
    return result;
}

static long number(const char *path) { return number_at(-100, path); }
static long used(void) { return number("/proc/sys/fs/aio-nr"); }

static int start_flag, done_flag, child_tid;
static unsigned long ask, other_ctx;
static long other_result;
__attribute__((used, aligned(16))) static char worker_stack[65536];

static void wake(int *p)
{
    __atomic_store_n(p, 1, __ATOMIC_RELEASE);
    call(202, (unsigned long)p, 1, 1, 0);
}

static void await(int *p)
{
    long timeout[2] = { 5, 0 };
    while (!__atomic_load_n(p, __ATOMIC_ACQUIRE)) {
        long r = call(202, (unsigned long)p, 0, 0, (unsigned long)timeout);
        if (r && r != -11 && r != -4)
            finish(77);
    }
}

__attribute__((noreturn, used)) static void compete(void)
{
    await(&start_flag);
    other_result = call(206, ask, (unsigned long)&other_ctx, 0, 0);
    wake(&done_flag);
    call(60, 0, 0, 0, 0);
    __builtin_unreachable();
}

extern long spawn(int *tid);

__asm__(".text\n"
        ".global spawn\n"
        ".type spawn,@function\n"
        "spawn:\n"
        "mov %rdi,%rdx\n"
        "mov %rdi,%r10\n"
        "xor %r8d,%r8d\n"
        "lea worker_stack+65536(%rip),%rsi\n"
        "mov $0x350f00,%edi\n"
        "mov $56,%eax\n"
        "syscall\n"
        "test %rax,%rax\n"
        "jnz 1f\n"
        "call compete\n"
        "ud2\n"
        "1: ret\n"
        ".size spawn, .-spawn\n");

static void concurrent_setup(long max, long before)
{
    ask = (max - before - 5) / 2 + 1;
    if (spawn(&child_tid) <= 0)
        finish(78);
    wake(&start_flag);
    unsigned long ours = 0;
    long r = call(206, ask, (unsigned long)&ours, 0, 0);
    await(&done_flag);
    long timeout[2] = { 5, 0 };
    for (int tid; (tid = __atomic_load_n(&child_tid, __ATOMIC_ACQUIRE));) {
        long code = call(202, (unsigned long)&child_tid, 0, tid, (unsigned long)timeout);
        if (code && code != -11 && code != -4)
            finish(83);
    }
    if (!((r == 0 && other_result == -11) || (r == -11 && other_result == 0)))
        finish(79);
    if (used() != before + 5 + (long)ask || call(207, ours ? ours : other_ctx, 0, 0, 0) || used() != before + 5)
        finish(80);
}

__asm__(".text\n"
        ".global _start\n"
        ".type _start,@function\n"
        "_start:\n"
        "mov (%rsp),%rdi\n"
        "lea 8(%rsp),%rsi\n"
        "call launch\n"
        "ud2\n"
        ".size _start, .-_start\n");

static void setup_after_fork(long before)
{
    int ready[2], release[2];
    if (call(22, (unsigned long)ready, 0, 0, 0) || call(22, (unsigned long)release, 0, 0, 0))
        finish(87);
    long child = call(57, 0, 0, 0, 0);
    if (child < 0)
        finish(88);
    char byte = 'y';
    if (!child) {
        call(3, ready[0], 0, 0, 0);
        call(3, release[1], 0, 0, 0);
        unsigned long ctx = 0;
        if (call(206, 3, (unsigned long)&ctx, 0, 0) ||
            call(1, ready[1], (unsigned long)&byte, 1, 0) != 1 ||
            call(0, release[0], (unsigned long)&byte, 1, 0) != 1 ||
            call(207, ctx, 0, 0, 0))
            finish(89);
        finish(0);
    }
    call(3, ready[1], 0, 0, 0);
    call(3, release[0], 0, 0, 0);
    long n = call(0, ready[0], (unsigned long)&byte, 1, 0);
    long value = used();
    if (n == 1)
        call(1, release[1], (unsigned long)&byte, 1, 0);
    call(3, ready[0], 0, 0, 0);
    call(3, release[1], 0, 0, 0);
    unsigned status = 0;
    if (call(61, child, (unsigned long)&status, 0, 0) != child || status)
        finish(90);
    if (n != 1 || value != before + 3 || used() != before)
        finish(91);
}

__attribute__((noreturn, used)) static void launch(long argc, char **argv)
{
    if (argc == 2 && argv[1][0] == 'n')
        finish(0);
    if (argc == 2 && argv[1][0] == 'f') {
        unsigned long ctx = 0;
        long rc = call(206, 1, (unsigned long)&ctx, 0, 0);
        if (rc == -12 && !ctx)
            finish(0);
        if (!rc && ctx && !call(207, ctx, 0, 0, 0))
            finish(85);
        finish(86);
    }
    if (argc == 2) {
        long expected = 0;
        for (char *p = argv[1]; *p; p++)
            expected = expected * 10 + *p - '0';
        finish(used() == expected ? 0 : 76);
    }
    long max = number("/proc/sys/fs/aio-max-nr"), before = used();
    if (max <= 13 || max >= 0x400000 || before < 0 || before > max - 12)
        finish(61);
    setup_after_fork(before);
    unsigned long ctx = 0;
    if (call(206, max + 1, (unsigned long)&ctx, 0, 0) != -11 || ctx || used() != before)
        finish(62);
    if (call(206, 5, (unsigned long)&ctx, 0, 0) || used() != before + 5)
        finish(63);
    long dir = call(257, -100, (unsigned long)"/proc/sys/fs", 00200000, 0);
    if (dir < 0 || number_at(dir, "aio-nr") != before + 5 || number_at(dir, "aio-max-nr") != max)
        finish(84);
    call(3, dir, 0, 0, 0);
    int fds[2];
    if (call(22, (unsigned long)fds, 0, 0, 0) || call(436, 3, ~0u, 0, 0) || used() != before + 5)
        finish(81);
    char *no_args[] = { (char *)"absent", 0 };
    char *no_env[] = { 0 };
    if (call(59, (unsigned long)"/proc/self/fd/2147483647", (unsigned long)no_args, (unsigned long)no_env, 0) != -2 || used() != before + 5)
        finish(82);
    concurrent_setup(max, before);
    for (int mode = 0; mode < 3; mode++) {
        int ready[2];
        if (call(22, (unsigned long)ready, 0, 0, 0))
            finish(64);
        long child = call(57, 0, 0, 0, 0);
        if (child < 0)
            finish(65);
        if (!child) {
            call(3, ready[0], 0, 0, 0);
            if (call(207, ctx, 0, 0, 0) != -22)
                finish(66);
            unsigned long child_ctx = 0;
            if (call(206, 7, (unsigned long)&child_ctx, 0, 0) || used() != before + 12)
                finish(67);
            if (call(1, ready[1], (unsigned long)"1", 1, 0) != 1)
                finish(68);
            if (mode == 0) {
                long timeout[2] = { 4, 0 };
                call(35, (unsigned long)timeout, 0, 0, 0);
                finish(69);
            }
            if (mode == 2) {
                char expected[24];
                char *p = expected + sizeof expected;
                *--p = 0;
                for (long value = before + 5; value; value /= 10)
                    *--p = '0' + value % 10;
                char *args[] = { argv[0], p, 0 };
                char *env[] = { 0 };
                call(59, (unsigned long)"/proc/self/exe", (unsigned long)args, (unsigned long)env, 0);
                finish(70);
            }
            finish(0);
        }
        call(3, ready[1], 0, 0, 0);
        char byte;
        long n = call(0, ready[0], (unsigned long)&byte, 1, 0);
        call(3, ready[0], 0, 0, 0);
        unsigned status = 0;
        if (n != 1 || byte != '1') {
            call(61, child, (unsigned long)&status, 0, 0);
            finish(status >> 8 ? (int)(status >> 8) : 71);
        }
        if (mode == 0 && (used() != before + 12 || call(62, child, 9, 0, 0)))
            finish(72);
        if (call(61, child, (unsigned long)&status, 0, 0) != child || status != (mode == 0 ? 9u : 0u))
            finish(73);
        if (used() != before + 5)
            finish(74);
    }
    if (call(207, ctx, 0, 0, 0) || used() != before)
        finish(75);
    finish(0);
}
