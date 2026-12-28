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
    const long zero[2] = {0, 0};
    if (call(202, base, 0, 0, (long)zero, 0, 0) != -110)
        finish(77);
    long child = call(57, 0, 0, 0, 0, 0, 0);
    if (child < 0)
        finish(72);
    if (child == 0) {
        long expiry[2];
        if (call(228, 1, (long)expiry, 0, 0, 0, 0))
            finish(78);
        expiry[0] += 3;
        sync[1] = 1;
#if defined(VECTOR)
        const long entries[] = {0, base + 16, 130, 0, base, 2};
        long rc = call(449, (long)entries, 2, 0, (long)expiry, 1, 0);
        finish(rc == 1 ? 0 : 73);
#elif defined(MASKED)
        long rc = call(455, base, 0, 2, 2, (long)expiry, 1);
        finish(rc == 0 ? 0 : 73);
#else
        long rc = call(202, base, 9, 0, (long)expiry, 0, 2);
        finish(rc == 0 ? 0 : 73);
#endif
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
        if (call(202, base, 4, 0, 1, base + 8, 1) != -11)
            finish(79);
        woke = call(202, base, 4, 0, 1, base + 8, 0);
        if (woke == 1) {
#if defined(MASKED)
            const long pair[] = {0, base + 8, 2, 0, base + 12, 2};
            if (call(456, (long)pair, 0, 0, 1, 0, 0) != 1 ||
                call(454, base + 12, 1, 1, 2, 0, 0) != 0 ||
                call(202, base + 12, 10, 1, 0, 0, 2) != 1)
                finish(80);
#elif defined(VECTOR)
            if (call(454, base + 8, 2, 1, 2, 0, 0) != 1)
                finish(80);
#else
            if (call(202, base + 8, 3, 0, 1, base + 12, 0) != 1 ||
                call(202, base + 12, 10, 1, 0, 0, 1) != 0 ||
                call(202, base + 12, 10, 1, 0, 0, 2) != 1)
                finish(80);
#endif
        }
        if (woke != 1)
            reaped = call(61, child, (long)&status, 1, 0, 0, 0);
        call(24, 0, 0, 0, 0, 0, 0);
    }
    if (reaped == 0)
        reaped = call(61, child, (long)&status, 0, 0, 0, 0);
    if (woke != 1 || reaped != child || status != 0)
        finish(81);
    finish(0);
}