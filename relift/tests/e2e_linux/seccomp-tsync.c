struct rule {
    unsigned short opcode;
    unsigned char yes, no;
    unsigned value;
};

struct program {
    unsigned short len;
    const struct rule *rules;
};

static const struct rule rules[] = {
    {0x20, 0, 0, 0},
    {0x15, 0, 1, 110},
    {0x06, 0, 0, 0x00050063},
    {0x06, 0, 0, 0x7fff0000},
};
static const struct program filter = {4, rules};
static volatile unsigned phase, result;

static long call(long nr, long a, long b, long c)
{
    long result;
    register long r10 __asm__("r10") = 0;
    register long r8 __asm__("r8") = 0;
    __asm__ volatile ("syscall" : "=a" (result) : "a" (nr), "D" (a), "S" (b), "d" (c), "r" (r10), "r" (r8)
                      : "rcx", "r11", "memory");
    return result;
}

__attribute__((noreturn)) static void finish(unsigned status)
{
    call(231, status, 0, 0);
    __builtin_unreachable();
}

__attribute__((used, noreturn)) static void child(void)
{
#if DIVERGENCE
    if (call(157, 38, 1, 0) != 0 || call(317, 1, 0, (long)&filter) != 0)
        finish(72);
#endif
    phase = 1;
    while (phase != 2)
        call(24, 0, 0, 0);
    if (call(110, 0, 0, 0) != -99)
        result |= 1;
    if (call(157, 39, 0, 0) != 1 || call(157, 21, 0, 0) != 2)
        result |= 2;
    phase = 3;
    call(60, 0, 0, 0);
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
    long tid = spawn();
    if (tid <= 0)
        finish(61);
    while (phase != 1)
        call(24, 0, 0, 0);
    if (call(157, 38, 1, 0) != 0)
        finish(62);
    long tsync = call(317, 1, 1, (long)&filter);
#if DIVERGENCE
    if (tsync != tid || call(157, 21, 0, 0) != 0 || call(110, 0, 0, 0) <= 0)
        finish(63);
#else
    if (tsync != 0 || call(157, 21, 0, 0) != 2 || call(110, 0, 0, 0) != -99)
        finish(63);
#endif
    phase = 2;
    while (phase != 3)
        call(24, 0, 0, 0);
    finish(result);
}