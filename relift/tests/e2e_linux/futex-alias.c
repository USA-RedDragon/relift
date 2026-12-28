static long call(long nr, long a, long b, long c, long d, long e, long f)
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

static volatile long first, second, waiter;
static volatile unsigned ready, done;

__attribute__((noreturn, used)) static void child(void)
{
    const long expiry[2] = {3, 0};
    ready = 1;
    waiter = call(202, first, 0, 0, (long)expiry, 0, 0);
    done = 1;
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
    static const char name[] = "futex-alias-test";
    long file = call(319, (long)name, 0, 0, 0, 0, 0);
    if (file < 0 || call(77, file, 4096, 0, 0, 0, 0) != 0)
        finish(79);
    first = call(9, 0, 4096, 3, 1, file, 0);
    second = call(9, 0, 4096, 3, 1, file, 0);
    if (first <= 0 || second <= 0 || first == second || spawn() <= 0)
        finish(80);
    while (!ready)
        call(24, 0, 0, 0, 0, 0, 0);
    long woke = 0;
    while (!done && !woke) {
        if (call(202, second, 129, 1, 0, 0, 0) != 0)
            finish(81);
        woke = call(202, second, 1, 1, 0, 0, 0);
        call(24, 0, 0, 0, 0, 0, 0);
    }
    while (!done)
        call(24, 0, 0, 0, 0, 0, 0);
    finish(woke == 1 && waiter == 0 ? 0 : 82);
}
