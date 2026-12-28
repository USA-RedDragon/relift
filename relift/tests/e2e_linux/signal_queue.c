#if defined(__powerpc__) && !defined(__powerpc64__)
enum { pid = 20, tid = 207, kill = 37, tkill = 208, tgkill = 250, mask = 174, pending = 175, wait32 = 176, wait64 = 421,
       altstack = 185, quit = 234 };
static long call(long nr, long p0, long p1, long p2, long p3, long p4, long p5)
{
    register long r0 __asm__("r0") = nr;
    register long r3 __asm__("r3") = p0;
    register long r4 __asm__("r4") = p1;
    register long r5 __asm__("r5") = p2;
    register long r6 __asm__("r6") = p3;
    register long r7 __asm__("r7") = p4;
    register long r8 __asm__("r8") = p5;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5), "r"(r6), "r"(r7), "r"(r8) : "cr0", "memory");
    return r3;
}
#elif defined(__riscv)
enum { pid = 172, tid = 178, kill = 129, tgkill = 131, mask = 135, pending = 136, quit = 94 };
#if __riscv_xlen == 32
enum { wait64 = 421 };
#else
enum { wait64 = 137 };
#endif
static long call(long nr, long p0, long p1, long p2, long p3, long p4, long p5)
{
    register long a0 __asm__("a0") = p0;
    register long a1 __asm__("a1") = p1;
    register long a2 __asm__("a2") = p2;
    register long a3 __asm__("a3") = p3;
    register long a4 __asm__("a4") = p4;
    register long a5 __asm__("a5") = p5;
    register long a7 __asm__("a7") = nr;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5), "r"(a7) : "memory");
    return a0;
}
#elif defined(__x86_64__)
enum { pid = 39, tid = 186, kill = 62, tkill = 200, tgkill = 234, mask = 14, pending = 127, wait32 = 128, wait64 = 128,
       altstack = 131, quit = 231 };
static long call(long nr, long p0, long p1, long p2, long p3, long p4, long p5)
{
    register long r10 __asm__("r10") = p3;
    register long r8 __asm__("r8") = p4;
    register long r9 __asm__("r9") = p5;
    long result;
    __asm__ volatile("syscall" : "=a"(result) : "a"(nr), "D"(p0), "S"(p1), "d"(p2), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return result;
}
#endif

enum { usr = 10, rt = 35, sig_block = 0, sig_setmask = 2, guard = 0x29adf371 };

struct sigset {
    unsigned long words[8 / sizeof(long)];
};

static struct sigset singleton(unsigned signum)
{
    struct sigset one;
#if __SIZEOF_LONG__ == 4
    one.words[0] = signum <= 32 ? 1UL << ((signum - 1) & 31) : 0;
    one.words[1] = signum > 32 ? 1UL << ((signum - 1) & 31) : 0;
#else
    one.words[0] = 1UL << (signum - 1);
#endif
    return one;
}

static int has(struct sigset set, unsigned signum)
{
    return !!(set.words[(signum - 1) / (8 * sizeof(long))] & (1UL << ((signum - 1) % (8 * sizeof(long)))));
}

static long four(long nr, long a, long b, long c, long d)
{
    return call(nr, a, b, c, d, 0, 0);
}

static int take(long nr, unsigned signum, const void *timeout, long process, int code)
{
    struct sigset request = singleton(signum);
    struct { unsigned word[32]; unsigned end; } info;
    enum { union_offset = sizeof(long) == 8 ? 4 : 3 };
    info.end = guard;
    if (four(nr, (long)&request, (long)&info, (long)timeout, 8) != signum ||
        info.word[0] != signum || info.word[1] || (int)info.word[2] != code || info.word[union_offset] != (unsigned)process ||
        info.end != guard || four(nr, (long)&request, 0, (long)timeout, 8) != -11)
        return 0;
    return 1;
}

static int signals(void)
{
    struct sigset one = singleton(usr), two = singleton(rt), saved;
    long process = four(pid, 0, 0, 0, 0), thread = four(tid, 0, 0, 0, 0);
    if (process < 1 || thread < 1 || four(mask, sig_block, (long)&one, (long)&saved, 8) ||
        four(mask, sig_block, (long)&two, 0, 8) || four(mask, 123, (long)&one, 0, 8) != -22 ||
        four(mask, sig_block, (long)&one, 0, 4) != -22)
        return 171;
    if (four(kill, process, 0, 0, 0) || four(kill, process, usr, 0, 0) || four(kill, process, 1000, 0, 0) != -22 ||
        four(tgkill, process, thread, rt, 0) || four(tgkill, 0, thread, rt, 0) != -22)
        return 172;
    struct { struct sigset v; unsigned end; } p;
    p.end = guard;
    if (four(pending, (long)&p.v, 8, 0, 0) || !has(p.v, usr) || !has(p.v, rt) || p.end != guard ||
        four(pending, (long)&p.v, 9, 0, 0) != -22)
        return 173;
    long long zero[2] = {0, 0};
    if (!take(wait64, usr, zero, process, 0) || !take(wait64, rt, zero, process, -6))
        return 174;
#if !defined(__riscv)
    long narrow[2] = {0, 0};
    if (four(tkill, thread, usr, 0, 0) || four(tkill, 0, usr, 0, 0) != -22 ||
        !take(wait32, usr, narrow, process, -6))
        return 175;
#endif
    zero[1] = 1000000000;
    if (four(wait64, (long)&one, 0, (long)zero, 8) != -22 ||
        four(pending, (long)&p.v, 8, 0, 0) || has(p.v, usr) || has(p.v, rt) ||
        four(mask, sig_setmask, (long)&saved, 0, 8))
        return 176;
#if !defined(__riscv)
    static _Alignas(16) char alternate[65536];
    struct stack { void *sp; int flags; unsigned long size; } next = {alternate, 0, sizeof alternate}, now;
    struct { struct stack v; unsigned end; } original;
    original.end = guard;
    if (four(altstack, 0, (long)&original.v, 0, 0) || original.v.flags != 2 || original.end != guard ||
        four(altstack, (long)&next, 0, 0, 0) || four(altstack, 0, (long)&now, 0, 0) ||
        now.sp != alternate || now.flags || now.size != sizeof alternate)
        return 177;
    next.flags = 2;
    if (four(altstack, (long)&next, 0, 0, 0) || four(altstack, 0, (long)&now, 0, 0) || now.flags != 2)
        return 178;
#endif
    return 0;
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    four(quit, signals(), 0, 0, 0);
    __builtin_unreachable();
}
