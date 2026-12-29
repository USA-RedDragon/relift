#if defined(__mips__)
#if _MIPS_SIM == _ABIO32
enum { install = 4194, timer = 4104, pause_nr = 4029, quit = 4001, size = 16 };
#elif _MIPS_SIM == _ABIN32
enum { install = 6013, timer = 6036, pause_nr = 6033, quit = 6058, size = 16 };
#else
enum { install = 5013, timer = 5036, pause_nr = 5033, quit = 5058, size = 16 };
#endif
static long call(long nr, long a, long b, long c, long d)
{
    register long v0 __asm__("$2") = nr;
    register long a0 __asm__("$4") = a, a1 __asm__("$5") = b, a2 __asm__("$6") = c, a3 __asm__("$7") = d;
    __asm__ volatile("syscall" : "+r"(v0), "+r"(a3) : "r"(a0), "r"(a1), "r"(a2) : "memory");
    return a3 ? -v0 : v0;
}
#elif defined(__powerpc__)
enum { install = 173, timer = 104, pause_nr = 29, quit = 1, size = 8 };
static long call(long nr, long a, long b, long c, long d)
{
    register long r0 __asm__("r0") = nr, r3 __asm__("r3") = a, r4 __asm__("r4") = b;
    register long r5 __asm__("r5") = c, r6 __asm__("r6") = d;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5), "r"(r6) : "memory", "cr0");
    return r3;
}
#elif defined(__x86_64__)
enum { install = 13, timer = 38, pause_nr = 34, quit = 60, size = 8 };
static long call(long nr, long a, long b, long c, long d)
{
    register long r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "+a"(nr) : "D"(a), "S"(b), "d"(c), "r"(r10) : "rcx", "r11", "memory");
    return nr;
}
#else
#error Unsupported Linux ABI
#endif

static void delivered(int sig)
{
    call(quit, sig == 14 ? 0 : 41, 0, 0, 0);
    __builtin_unreachable();
}

__attribute__((noreturn)) void _start(void)
{
    static long action[6];
    static long times[4] = {0, 0, 0, 100000};
#if defined(__mips__)
    action[1] = (long)delivered;
#else
    action[0] = (long)delivered;
    action[1] = 0x04000000;
    action[2] = (long)delivered;
#endif
    if (call(install, 14, (long)action, 0, size) || call(timer, 0, (long)times, 0, 0))
        call(quit, 42, 0, 0, 0);
    call(pause_nr, -1, -1, -1, -1);
    call(quit, 43, 0, 0, 0);
    __builtin_unreachable();
}
