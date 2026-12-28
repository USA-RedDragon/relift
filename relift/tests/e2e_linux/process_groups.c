#if defined(__mips__)
#if _MIPS_SIM == _ABIO32
enum { pid = 4020, setpg = 4057, getpg = 4132, getsession = 4151, newsession = 4066, group = 4065, quit = 4001 };
#elif _MIPS_SIM == _ABIN32
enum { pid = 6038, setpg = 6107, getpg = 6119, getsession = 6122, newsession = 6110, group = 6109, quit = 6058 };
#else
enum { pid = 5038, setpg = 5107, getpg = 5119, getsession = 5122, newsession = 5110, group = 5109, quit = 5058 };
#endif
static long call(long nr, long a, long b, long c)
{
#if _MIPS_SIM == _ABIN32
    register long long v0 __asm__("$2") = nr;
#else
    register long v0 __asm__("$2") = nr;
#endif
    register long a0 __asm__("$4") = a, a1 __asm__("$5") = b, a2 __asm__("$6") = c, err __asm__("$7");
    __asm__ volatile("syscall" : "+r"(v0), "=r"(err) : "r"(a0), "r"(a1), "r"(a2) : "memory");
    return (long)(err ? -v0 : v0);
}
#elif defined(__powerpc__) && !defined(__powerpc64__)
enum { pid = 20, setpg = 57, getpg = 132, getsession = 147, newsession = 66, group = 65, quit = 1 };
static long call(long nr, long a, long b, long c)
{
    register long r0 __asm__("r0") = nr, r3 __asm__("r3") = a, r4 __asm__("r4") = b, r5 __asm__("r5") = c;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5) : "memory", "cr0");
    return r3;
}
#elif defined(__riscv)
enum { pid = 172, setpg = 154, getpg = 155, getsession = 156, newsession = 157, group = -1, quit = 93 };
static long call(long nr, long a, long b, long c)
{
    register long a0 __asm__("a0") = a, a1 __asm__("a1") = b, a2 __asm__("a2") = c, a7 __asm__("a7") = nr;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a7) : "memory");
    return a0;
}
#elif defined(__x86_64__)
enum { pid = 39, setpg = 109, getpg = 121, getsession = 124, newsession = 112, group = 111, quit = 60 };
static long call(long nr, long a, long b, long c)
{
    __asm__ volatile("syscall" : "+a"(nr) : "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return nr;
}
#else
#error Unsupported Linux ABI
#endif

static int check(void)
{
    long self = call(pid, 0, 0, 0);
    long pg = call(getpg, 0, 0, 0);
    long sid = call(getsession, 0, 0, 0);
    if (self <= 0 || pg <= 0 || sid <= 0 || pg == self)
        return 10;
    if (call(getpg, self, 0, 0) != pg || call(getsession, self, 0, 0) != sid)
        return 11;
    if (group >= 0 && call(group, -1, -1, -1) != pg)
        return 12;
    if (call(getpg, -1, 0, 0) != -3 || call(getsession, -1, 0, 0) != -3)
        return 13;
    if (call(setpg, 0, -1, 0) != -22)
        return 14;
    if (call(setpg, -1, pg, 0) != -3)
        return 20;
    if (call(setpg, 0, 0, 0) || call(getpg, self, 0, 0) != self)
        return 15;
    if (call(newsession, 0, 0, 0) != -1 || call(getsession, 0, 0, 0) != sid)
        return 16;
    if (call(setpg, self, pg, 0) || call(getpg, 0, 0, 0) != pg)
        return 17;
    if (call(newsession, 0, 0, 0) != self || call(getsession, self, 0, 0) != self)
        return 18;
    if (call(getpg, 0, 0, 0) != self || call(setpg, 0, 0, 0) != -1)
        return 19;
    return 0;
}

__attribute__((noreturn)) void _start(void)
{
    call(quit, check(), 0, 0);
    __builtin_unreachable();
}
