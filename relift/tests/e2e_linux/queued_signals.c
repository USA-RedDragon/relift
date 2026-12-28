#if defined(__powerpc__)
static long call(long nr, long a, long b, long c, long d)
{
    register long r0 __asm__("r0") = nr, r3 __asm__("r3") = a, r4 __asm__("r4") = b;
    register long r5 __asm__("r5") = c, r6 __asm__("r6") = d;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5), "r"(r6) : "memory", "cr0");
    return r3;
}
#elif defined(__riscv)
static long call(long nr, long a, long b, long c, long d)
{
    register long a0 __asm__("a0") = a, a1 __asm__("a1") = b, a2 __asm__("a2") = c;
    register long a3 __asm__("a3") = d, a7 __asm__("a7") = nr;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a7) : "memory");
    return a0;
}
#elif defined(__x86_64__)
static long call(long nr, long a, long b, long c, long d)
{
    register long r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "+a"(nr) : "D"(a), "S"(b), "d"(c), "r"(r10) : "rcx", "r11", "memory");
    return nr;
}
#else
#error Unsupported Linux ABI
#endif

#if defined(__powerpc__)
enum { pid = 20, tid = 207, mask = 174, pending = 175, receive = 421, suspend = 178, queue = 177, thread = 322, quit = 1 };
#elif defined(__riscv)
enum { pid = 172, tid = 178, mask = 135, pending = 136, receive = sizeof(long) == 4 ? 421 : 137, suspend = 133, queue = 138, thread = 240, quit = 93 };
#else
enum { pid = 39, tid = 186, mask = 14, pending = 127, receive = 128, suspend = 130, queue = 129, thread = 297, quit = 60 };
#endif

static unsigned long bits[8 / sizeof(long)] = {512}, seen[8 / sizeof(long)];
static int info[32], out[32];
static long long zero[2];

static void delivered(int sig)
{
    call(quit, sig == 10 ? 0 : 30, 0, 0, 0);
    __builtin_unreachable();
}

static int check(void)
{
    long p = call(pid, 0, 0, 0, 0), t = call(tid, 0, 0, 0, 0);
    if (p <= 0 || t <= 0 || call(mask, 0, (long)bits, 0, 8))
        return 21;
    if (call(suspend, 0, 7, 0, 0) != -22 || call(suspend, 0, 8, 0, 0) != -14)
        return 22;
    info[2] = -1;
    int value = sizeof(long) == 4 ? 5 : 6;
    info[value] = 12345;
    if (call(queue, p, 10, 0, 0) != -14 || call(thread, p, t, 10, 0) != -14)
        return 23;
    if (call(queue, p, 10, (long)info, 0) || call(pending, (long)seen, 8, 0, 0) || !(seen[0] & 512))
        return 24;
    if (call(receive, (long)bits, (long)out, (long)zero, 8) != 10 || out[0] != 10 || out[2] != -1 || out[value] != 12345)
        return 25;
    info[value] = 6789;
    if (call(thread, p, t, 10, (long)info) || call(receive, (long)bits, (long)out, (long)zero, 8) != 10 || out[value] != 6789)
        return 26;
#if defined(__riscv)
    if (call(130, 0, 10, 0, 0) != -22 || call(130, t, 10, 0, 0) || call(receive, (long)bits, (long)out, (long)zero, 8) != 10 || out[2] != -6)
        return 27;
#endif
    static unsigned long action[5];
    action[0] = (unsigned long)delivered;
#if defined(__x86_64__)
    action[1] = 0x04000000;
    action[2] = (unsigned long)delivered;
    long install = 13;
#elif defined(__powerpc__)
    long install = 173;
#else
    long install = 134;
#endif
    if (call(install, 10, (long)action, 0, 8) || call(queue, p, 10, (long)info, 0))
        return 28;
    call(suspend, (long)zero, 8, 0, 0);
    return 29;
}

__attribute__((noreturn)) void _start(void)
{
    call(quit, check(), 0, 0, 0);
    __builtin_unreachable();
}
