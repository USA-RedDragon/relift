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
static int fd[3], alias[3];
static unsigned phase;

static void wait_phase(unsigned n)
{
    while (__atomic_load_n(&phase, __ATOMIC_ACQUIRE) < n)
        call(24, 0, 0, 0, 0, 0, 0);
}

__attribute__((used, noreturn)) static void child(void)
{
    for (unsigned i = 0; i < 3; i++) {
        wait_phase(i * 2 + 1);
        long delay[2] = {0, 100000000};
        if (call(35, (long)delay, 0, 0, 0, 0, 0))
            finish(91);
        if (call(3, fd[i], 0, 0, 0, 0, 0))
            finish(92);
        if (i == 1 && call(283, 1, 2048, 0, 0, 0, 0) != fd[i])
            finish(93);
        long spec[4] = {0, 0, 0, 1};
        if (call(286, alias[i], 1, (long)spec, 0, 0, 0))
            finish(94);
        __atomic_store_n(&phase, i * 2 + 2, __ATOMIC_RELEASE);
    }
    call(60, 0, 0, 0, 0, 0, 0);
    __builtin_unreachable();
}

__attribute__((noreturn)) void _start(void)
{
    for (unsigned i = 0; i < 3; i++) {
        fd[i] = (int)call(283, 1, 0, 0, 0, 0, 0);
        alias[i] = (int)call(32, fd[i], 0, 0, 0, 0, 0);
        if (fd[i] < 0 || alias[i] < 0)
            finish(95);
    }
    if (spawn() < 0)
        finish(96);
    for (unsigned i = 0; i < 3; i++) {
        struct { int fd; short events, revents; } p = {fd[i], 1, 0};
        unsigned long word = 0;
        __atomic_store_n(&phase, i * 2 + 1, __ATOMIC_RELEASE);
        if (i == 2) {
            if (call(0, fd[i], (long)&word, 8, 0, 0, 0) != 8 || word != 1)
                finish(99);
        } else {
            long ready = call(7, (long)&p, 1, 400, 0, 0, 0);
            if (!i && (ready != 1 || p.revents != 32))
                finish(97);
            if (i && (ready || p.revents))
                finish(98);
            if (call(0, alias[i], (long)&word, 8, 0, 0, 0) != 8 || word != 1)
                finish(100);
        }
        wait_phase(i * 2 + 2);
        if (!i && call(32, alias[i], 0, 0, 0, 0, 0) != fd[i])
            finish(101);
    }
    finish(0);
}
