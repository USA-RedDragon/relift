#if defined(__mips__)
#if _MIPS_SIM == _ABIO32
enum { yield = 4162, quit = 4001 };
#elif _MIPS_SIM == _ABIN32
enum { yield = 6023, quit = 6058 };
#else
enum { yield = 5023, quit = 5058 };
#endif
static long call(long nr, long a, long b, long c, long d)
{
    register long v0 __asm__("$2") = nr;
    register long a0 __asm__("$4") = a, a1 __asm__("$5") = b, a2 __asm__("$6") = c, a3 __asm__("$7") = d;
    __asm__ volatile("syscall" : "+r"(v0), "+r"(a3) : "r"(a0), "r"(a1), "r"(a2) : "memory");
    return a3 ? -v0 : v0;
}
#elif defined(__powerpc__)
enum { yield = 158, quit = 1, set = 154, get = 155, policy = 156, interval = 161, wide = 423 };
static long call(long nr, long a, long b, long c, long d)
{
    register long r0 __asm__("r0") = nr, r3 __asm__("r3") = a, r4 __asm__("r4") = b;
    register long r5 __asm__("r5") = c, r6 __asm__("r6") = d;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5), "r"(r6) : "memory", "cr0");
    return r3;
}
#elif defined(__riscv)
enum { yield = 124, quit = 93, set = 118, get = 121, policy = 119, interval = sizeof(long) == 4 ? 423 : 127, wide = interval, getnice = 141, setnice = 140, readattr = 275, writeattr = 274, affinity = 123 };
static long call(long nr, long a, long b, long c, long d)
{
    register long a0 __asm__("a0") = a, a1 __asm__("a1") = b, a2 __asm__("a2") = c;
    register long a3 __asm__("a3") = d, a7 __asm__("a7") = nr;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a7) : "memory");
    return a0;
}
#elif defined(__x86_64__)
enum { yield = 24, quit = 60, set = 142, get = 143, policy = 144, interval = 148, wide = 148, getnice = 140, setnice = 141, readattr = 315, writeattr = 314, affinity = 204 };
static long call(long nr, long a, long b, long c, long d)
{
    register long r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "+a"(nr) : "D"(a), "S"(b), "d"(c), "r"(r10) : "rcx", "r11", "memory");
    return nr;
}
#else
#error Unsupported Linux ABI
#endif

static int check(void)
{
    if (call(yield, -1, -1, -1, -1))
        return 51;
#if !defined(__mips__)
    static int param[2] = {99, 77};
    if (call(get, 0, (long)param, 0, 0) || param[0] || param[1] != 77)
        return 52;
    if (call(set, 0, (long)param, 0, 0) || call(policy, 0, 0, (long)param, 0))
        return 53;
    param[0] = 1;
    if (call(set, 0, (long)param, 0, 0) != -22 || call(policy, 0, 0, (long)param, 0) != -22)
        return 54;
    static long long ts[3] = {-1, -1, 77};
    if (call(interval, 0, (long)ts, 0, 0) || ts[0] < 0 || ts[2] != 77)
        return 55;
#if defined(__powerpc__)
    if (ts[1] != -1)
        return 56;
#endif
    if (call(wide, 0, (long)ts, 0, 0) || ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000 || ts[2] != 77)
        return 57;
#if !defined(__powerpc__)
    long pr = call(getnice, 0, 0, 0, 0);
    if (pr <= 0 || pr > 40 || call(setnice, 0, 0, 20 - pr, 0) || call(getnice, 0, 0, 0, 0) != pr)
        return 58;
    static unsigned fields[15];
    fields[14] = 78;
    if (call(readattr, 0, (long)fields, 56, 0) || fields[0] != 56 || fields[4] != (unsigned)(20 - pr) || fields[14] != 78)
        return 59;
    if (call(writeattr, 0, (long)fields, 0, 0) || call(readattr, 0, (long)fields, 47, 0) != -22)
        return 60;
    static unsigned long bits[256];
    long bytes = call(affinity, 0, sizeof bits, (long)bits, 0);
    if (bytes <= 0 || (unsigned long)bytes > sizeof bits || call(affinity, 0, 1, (long)bits, 0) != -22)
        return 61;
    unsigned long any = 0;
    for (unsigned i = 0; i < (unsigned long)bytes / sizeof(long); i++)
        any |= bits[i];
    if (!any)
        return 62;
#endif
#endif
    return 0;
}

__attribute__((noreturn)) void _start(void)
{
    call(quit, check(), 0, 0, 0);
    __builtin_unreachable();
}
