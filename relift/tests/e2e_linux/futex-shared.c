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

__attribute__((noreturn)) void _start(void)
{
    long base = call(9, 0, 4096, 3, 0x21, -1, 0);
    if (base <= 0)
        finish(71);
    volatile unsigned *sync = (volatile unsigned *)base;
    long child = call(57, 0, 0, 0, 0, 0, 0);
    if (child < 0)
        finish(72);
    if (child == 0) {
        const long expiry[2] = {3, 0};
        sync[1] = 1;
        long rc = call(202, base, 0, 0, (long)expiry, 0, 0);
        finish(rc == 0 ? 0 : 73);
    }
    unsigned status = 0;
    while (sync[1] == 0) {
        if (call(61, child, (long)&status, 1, 0, 0, 0) != 0)
            finish(76);
        call(24, 0, 0, 0, 0, 0, 0);
    }
    long woke = 0, reaped = 0;
    while (woke == 0 && reaped == 0) {
        if (call(202, base, 129, 1, 0, 0, 0) != 0)
            finish(74);
        woke = call(202, base, 1, 1, 0, 0, 0);
        if (woke != 1)
            reaped = call(61, child, (long)&status, 1, 0, 0, 0);
        call(24, 0, 0, 0, 0, 0, 0);
    }
    if (reaped == 0)
        reaped = call(61, child, (long)&status, 0, 0, 0, 0);
    if (woke != 1 || reaped != child || status != 0)
        finish(75);
    finish(0);
}