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

static volatile unsigned *seen;

static void receive(int sig)
{
    if (sig == 10)
        (*seen)++;
}

__asm__(".text\n"
        ".type restore,@function\n"
        "restore:\n"
        "mov $15,%eax\n"
        "syscall\n"
        "ud2\n"
        ".size restore, .-restore\n");

extern void restore(void);

__attribute__((noreturn)) void _start(void)
{
    long base = call(9, 0, 4096, 3, 0x21, -1, 0);
    if (base <= 0)
        finish(82);
    volatile unsigned *sync = (volatile unsigned *)base;
    long child = call(57, 0, 0, 0, 0, 0, 0);
    if (child < 0)
        finish(83);
    if (child == 0) {
        const long expiry[2] = {3, 0};
        const struct {
            void (*handler)(int);
            unsigned long flags;
            void (*restorer)(void);
            unsigned long mask;
        } act = {receive, 0x14000000, restore, 0};
        seen = sync + 1;
        if (call(13, 10, (long)&act, 0, 8, 0, 0) != 0)
            finish(84);
        if (call(202, base, 0, 0, (long)expiry, 0, 0) != -4 || *seen != 1)
            finish(85);
        long rc = call(202, base, 0, 0, 0, 0, 0);
        finish(rc == 0 && *seen == 2 ? 0 : 87);
    }
    unsigned status = 0;
    long start[2], now[2];
    call(228, 1, (long)start, 0, 0, 0, 0);
    unsigned sent = 0;
    for (;;) {
        long reaped = call(61, child, (long)&status, 1, 0, 0, 0);
        if (reaped)
            finish(reaped == child && status == 0 ? 0 : 86);
        call(228, 1, (long)now, 0, 0, 0, 0);
        if (now[0] - start[0] >= 6) {
            call(62, child, 9, 0, 0, 0, 0);
            call(61, child, (long)&status, 0, 0, 0, 0);
            finish(88);
        }
        if (sent < 2 && call(202, base, 3, 0, 1, base + 8, 0) == 1) {
            sent++;
            call(62, child, 10, 0, 0, 0, 0);
        } else if (sync[1] == 2) {
            call(202, base, 1, 1, 0, 0, 0);
        }
        call(24, 0, 0, 0, 0, 0, 0);
    }
}
