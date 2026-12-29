#if defined(__mips__)
#if _MIPS_SIM == _ABIO32
enum { adj = 4124, clock_adj = 4341, wide_adj = 4405, quit = 4001 };
#elif _MIPS_SIM == _ABIN32
enum { adj = 6154, clock_adj = 6305, wide_adj = 6405, quit = 6058 };
#else
enum { adj = 5154, clock_adj = 5300, wide_adj = 0, quit = 5058 };
#endif
static long call(long nr, long a, long b, long c, long d)
{
    register long v0 __asm__("$2") = nr;
    register long a0 __asm__("$4") = a, a1 __asm__("$5") = b, a2 __asm__("$6") = c, a3 __asm__("$7") = d;
    __asm__ volatile("syscall" : "+r"(v0), "+r"(a3) : "r"(a0), "r"(a1), "r"(a2) : "memory");
    return a3 ? -v0 : v0;
}
#elif defined(__powerpc__)
enum { adj = 124, clock_adj = 347, wide_adj = 405, quit = 1 };
static long call(long nr, long a, long b, long c, long d)
{
    register long r0 __asm__("r0") = nr, r3 __asm__("r3") = a, r4 __asm__("r4") = b;
    register long r5 __asm__("r5") = c, r6 __asm__("r6") = d;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5), "r"(r6) : "memory", "cr0");
    return r3;
}
#elif defined(__riscv)
enum { adj = __riscv_xlen == 64 ? 171 : 0, clock_adj = adj ? 266 : 0, wide_adj = adj ? 0 : 405, quit = 93 };
static long call(long nr, long a, long b, long c, long d)
{
    register long a0 __asm__("a0") = a, a1 __asm__("a1") = b, a2 __asm__("a2") = c;
    register long a3 __asm__("a3") = d, a7 __asm__("a7") = nr;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a7) : "memory");
    return a0;
}
#elif defined(__x86_64__)
enum { adj = 159, clock_adj = 305, wide_adj = 0, quit = 60 };
static long call(long nr, long a, long b, long c, long d)
{
    register long r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "+a"(nr) : "D"(a), "S"(b), "d"(c), "r"(r10) : "rcx", "r11", "memory");
    return nr;
}
#else
#error Unsupported Linux ABI
#endif

#if defined(__mips__)
enum { unsupported = 122 };
#else
enum { unsupported = 95 };
#endif
static union {
    unsigned words[54];
    long long wide[27];
} tx;

static long invoke(long nr, long id, long ptr)
{
    return nr == adj ? call(nr, ptr, 0, 0, 0) : call(nr, id, ptr, 0, 0);
}

static int check(long nr, int wide)
{
    unsigned end = wide ? 52 : 32;
    for (unsigned i = 0; i <= end; ++i)
        tx.words[i] = 0xffffffffU;
    tx.words[0] = 0;
    long state = invoke(nr, 0, (long)&tx);
    if (state < 0 || state > 5 || tx.words[0] || tx.words[end] != 0xffffffffU)
        return 1;
    long long sec = wide ? tx.wide[9] : (int)tx.words[9];
    long long frac = wide ? tx.wide[10] : (int)tx.words[10];
    long long tick = wide ? tx.wide[11] : (int)tx.words[11];
    if (sec <= 0 || frac < 0 || frac >= 1000000000 || tick <= 0 || tick > 1000000)
        return 2;
    if (tx.words[wide ? 40 : 20] == 0xffffffffU || invoke(nr, 0, 1) != -14)
        return 3;
    if (nr != adj && (invoke(nr, 1, (long)&tx) != -unsupported || invoke(nr, 10, (long)&tx) != -22))
        return 4;
    tx.words[0] = 0x8000;
    if (invoke(nr, 0, (long)&tx) != -22)
        return 5;
    tx.words[0] = 0xa001;
    state = invoke(nr, 0, (long)&tx);
    return state < 0 || state > 5 || tx.words[end] != 0xffffffffU ? 6 : 0;
}

__attribute__((noreturn)) void _start(void)
{
    int rc = adj ? check(adj, sizeof(long) == 8) : 0;
    if (!rc && clock_adj) {
        rc = check(clock_adj, sizeof(long) == 8);
        if (rc)
            rc += 10;
    }
    if (!rc && wide_adj) {
        rc = check(wide_adj, 1);
        if (rc)
            rc += 20;
    }
    call(quit, rc, 0, 0, 0);
    __builtin_unreachable();
}
