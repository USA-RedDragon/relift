#if defined(__i386__)
#define N_OPEN 5
#define N_SENDFILE 187
#define N_TRUNCATE64 194
#define O_LARGEFILE 0100000
static long call4(long n, long x, long y, long z, long w)
{
    __asm__ volatile("int $0x80" : "+a"(n) : "b"(x), "c"(y), "d"(z), "S"(w) : "memory");
    return n;
}
#elif defined(__arm__)
#define N_OPEN 5
#define N_SENDFILE 187
#define N_TRUNCATE64 194
#define O_LARGEFILE 0400000
static long call4(long n, long x, long y, long z, long w)
{
    register long r0 __asm__("r0") = x, r1 __asm__("r1") = y, r2 __asm__("r2") = z, r3 __asm__("r3") = w, r7 __asm__("r7") = n;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r7) : "memory", "cc");
    return r0;
}
#elif defined(__powerpc__) && !defined(__powerpc64__)
#define N_OPEN 5
#define N_SENDFILE 186
#define N_TRUNCATE64 194
#define O_LARGEFILE 0200000
static long call4(long n, long x, long y, long z, long w)
{
    register long r0 __asm__("r0") = n, r3 __asm__("r3") = x, r4 __asm__("r4") = y, r5 __asm__("r5") = z, r6 __asm__("r6") = w;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5), "r"(r6) : "memory", "cr0");
    return r3;
}
#else
#error This fixture requires a Linux ABI with a 32-bit sendfile offset
#endif

static long run(void)
{
    static const char input[] = "sf-source", output[] = "sf-dest", text[] = "abc";
    long in = call4(N_OPEN, (long)input, 0102 | O_LARGEFILE, 0600, 0);
    long out = call4(N_OPEN, (long)output, 0102 | O_LARGEFILE, 0600, 0);
    if (in < 0 || out < 0 || call4(4, in, (long)text, 3, 0) != 3)
        return 1;
#if defined(__powerpc__)
    if (call4(N_TRUNCATE64, in, 0, 0, (long)0x80000002UL))
#elif defined(__arm__)
    if (call4(N_TRUNCATE64, in, 0, (long)0x80000002UL, 0))
#else
    if (call4(N_TRUNCATE64, in, (long)0x80000002UL, 0, 0))
#endif
        return 2;
    struct { int off; unsigned guard; } arg = { 1, 0x13579bdf };
    if (call4(N_SENDFILE, out, in, (long)&arg.off, 1) != 1 || arg.off != 2 || arg.guard != 0x13579bdf)
        return 3;
    arg.off = -1;
    if (call4(N_SENDFILE, out, in, (long)&arg.off, 1) != -22 || arg.off != -1 || arg.guard != 0x13579bdf)
        return 4;
    arg.off = 0x7ffffffe;
    if (call4(N_SENDFILE, out, in, (long)&arg.off, 2) != 1 || arg.off != 0x7fffffff || arg.guard != 0x13579bdf)
        return 5;
    if (call4(N_SENDFILE, out, in, (long)&arg.off, 1) != -75 || arg.off != 0x7fffffff || arg.guard != 0x13579bdf)
        return 6;
    if (call4(19, out, 0, 1, 0) != 2 || call4(19, in, 0, 1, 0) != 3)
        return 7;
    return 0;
}

__attribute__((noreturn)) void _start(void)
{
    call4(1, run(), 0, 0, 0);
    __builtin_unreachable();
}
