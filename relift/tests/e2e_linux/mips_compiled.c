static const char message[] = "mips compiled C\n";
static volatile unsigned schedule[] = {0, 1, 2, 3, 4, 5, 6, 7, 0, 5};
static volatile unsigned total;

__attribute__((noinline)) static unsigned mix(unsigned value, unsigned salt)
{
    return (value * 3u) ^ salt;
}

__attribute__((noinline)) static unsigned choose(unsigned opcode, unsigned value)
{
    static void *const choices[] = {&&a, &&b, &&c, &&d, &&e, &&f, &&g, &&h};
    if (opcode >= sizeof choices / sizeof choices[0])
        return 0;
    goto *choices[opcode];
a: return mix(value, 11);
b: return mix(value + 1, 12);
c: return mix(value + 2, 13);
d: return mix(value + 3, 14);
e: return mix(value + 4, 15);
f: return mix(value + 5, 16);
g: return mix(value + 6, 17);
h: return mix(value + 7, 18);
}

static unsigned syscall3(unsigned number, unsigned arg0, const void *arg1, unsigned arg2)
{
    register unsigned v0 __asm__("$2") = number;
    register unsigned a0 __asm__("$4") = arg0;
    register const void *a1 __asm__("$5") = arg1;
    register unsigned a2 __asm__("$6") = arg2;
    __asm__ volatile("syscall" : "+r" (v0) : "r" (a0), "r" (a1), "r" (a2) : "$7", "memory");
    return v0;
}

__attribute__((noreturn)) void _start(void)
{
    unsigned sum = 0;
    for (unsigned i = 0; i < sizeof schedule / sizeof schedule[0]; ++i)
        sum += choose(schedule[i], i);
    total = sum;
    unsigned written = syscall3(4004, 1, message, sizeof message - 1);
    syscall3(EXIT_NR, written == sizeof message - 1 ? sum & 255 : 99, 0, 0);
    __builtin_unreachable();
}
