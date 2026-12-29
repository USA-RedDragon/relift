#if defined(__mips__)
#if _MIPS_SIM == _ABIO32
enum { base = 4000, quit = 4001 };
#elif _MIPS_SIM == _ABIN32
enum { base = 6000, quit = 6058 };
#else
enum { base = 5000, quit = 5058 };
#endif
static long call(long nr, long a, long b, long c, long d)
{
    register long v0 __asm__("$2") = nr;
    register long a0 __asm__("$4") = a, a1 __asm__("$5") = b, a2 __asm__("$6") = c, a3 __asm__("$7") = d;
    __asm__ volatile("syscall" : "+r"(v0), "+r"(a3) : "r"(a0), "r"(a1), "r"(a2) : "memory");
    return a3 ? -v0 : v0;
}
#elif defined(__powerpc__)
enum { base = 0, quit = 1 };
static long call(long nr, long a, long b, long c, long d)
{
    register long r0 __asm__("r0") = nr, r3 __asm__("r3") = a, r4 __asm__("r4") = b;
    register long r5 __asm__("r5") = c, r6 __asm__("r6") = d;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5), "r"(r6) : "memory", "cr0");
    return r3;
}
#elif defined(__riscv)
enum { base = 0, quit = 93 };
static long call(long nr, long a, long b, long c, long d)
{
    register long a0 __asm__("a0") = a, a1 __asm__("a1") = b, a2 __asm__("a2") = c;
    register long a3 __asm__("a3") = d, a7 __asm__("a7") = nr;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a7) : "memory");
    return a0;
}
#elif defined(__x86_64__)
enum { base = 0, quit = 60 };
static long call(long nr, long a, long b, long c, long d)
{
    register long r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "+a"(nr) : "D"(a), "S"(b), "d"(c), "r"(r10) : "rcx", "r11", "memory");
    return nr;
}
#else
#error Unsupported Linux ABI
#endif

enum { get = base + 459, set = base + 460, list = base + 461, unsupported = base ? 122 : 95 };
static unsigned size[2] = {0, 0x12345678};
static unsigned long long ids[65];
static unsigned long long ctx[5] = {100, 0, 32, 0, 97};

static int check(void)
{
    if (call(list, (long)ids, (long)size, 0, 0) != -7 || !size[0] || size[0] > 512 || size[0] % 8 || ids[0])
        return 51;
    unsigned required = size[0];
    size[0] = 512;
    ids[required / 8] = 83;
    long n = call(list, (long)ids, (long)size, 0, 0);
    if (n != required / 8 || size[0] != required || ids[n] != 83 || size[1] != 0x12345678)
        return 52;
    unsigned found = 0;
    for (long i = 0; i < n; ++i)
        found += ids[i] == 100;
    if (found != 1)
        return 53;
#if !defined(__x86_64__)
    if (n != 1)
        return 54;
#endif
    if (call(list, 1, 1, 1, 0) != -22 || call(list, 1, (long)size, 0, 0) != -14 || size[0] != required)
        return 55;
    size[0] = 32;
    if (call(get, 0, (long)ctx, (long)size, 0) != -22 || call(get, 100, (long)ctx, (long)size, 2) != -22)
        return 56;
    if (call(get, 100, 1, (long)size, 1) != -14 || call(get, 100, (long)ctx, 1, 0) != -14)
        return 57;
    if (call(get, 100, (long)ctx, (long)size, 1) != -unsupported || size[0] || size[1] != 0x12345678)
        return 58;
    if (call(set, 100, (long)ctx, 31, 0) != -22 || call(set, 100, (long)ctx, 32, 1) != -22)
        return 59;
    if (call(set, 100, 1, 32, 0) != -14 || call(set, 100, (long)ctx, 32, 0) != -unsupported)
        return 60;
    ctx[3] = 1;
    if (call(set, 100, (long)ctx, 32, 0) != -22 || ctx[4] != 97)
        return 61;
    return 0;
}

__attribute__((noreturn)) void _start(void)
{
    call(quit, check(), 0, 0, 0);
    __builtin_unreachable();
}
