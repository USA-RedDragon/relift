#if defined(__mips__) && _MIPS_SIM == _ABIN32
typedef long long word;
#else
typedef long word;
#endif
#if defined(__x86_64__)
enum { create = 319, put = 1, seek = 8, quit = 60 };
static word call(long n, word a, word b, long c, long d, long e, long f)
{
    register long r10 __asm__("r10") = d, r8 __asm__("r8") = e, r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "+a"(n) : "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return n;
}
#elif defined(__powerpc__) && !defined(__powerpc64__)
enum { create = 360, put = 4, seek = 19, quit = 1 };
static word call(long n, word a, word b, long c, long d, long e, long f)
{
    register long r0 __asm__("r0") = n, r3 __asm__("r3") = a, r4 __asm__("r4") = b, r5 __asm__("r5") = c;
    register long r6 __asm__("r6") = d, r7 __asm__("r7") = e, r8 __asm__("r8") = f;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5), "r"(r6), "r"(r7), "r"(r8) : "memory", "cr0");
    return r3;
}
#elif defined(__riscv)
enum { create = 279, put = 64, seek = 62, quit = 93 };
static word call(long n, word a, word b, long c, long d, long e, long f)
{
    register long a0 __asm__("a0") = a, a1 __asm__("a1") = b, a2 __asm__("a2") = c;
    register long a3 __asm__("a3") = d, a4 __asm__("a4") = e, a5 __asm__("a5") = f, a7 __asm__("a7") = n;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5), "r"(a7) : "memory");
    return a0;
}
#elif defined(__mips__)
#if _MIPS_SIM == _ABIO32
enum { create = 4354, put = 4004, seek = 4019, quit = 4001 };
#elif _MIPS_SIM == _ABIN32
enum { create = 6318, put = 6001, seek = 6008, quit = 6058 };
#else
enum { create = 5314, put = 5001, seek = 5008, quit = 5058 };
#endif
static word call(long n, word a, word b, long c, long d, long e, long f)
{
    register word v0 __asm__("$2") = n, a0 __asm__("$4") = a, a1 __asm__("$5") = b;
    register long a2 __asm__("$6") = c, a3 __asm__("$7") = d, a4 __asm__("$8") = e, a5 __asm__("$9") = f;
#if _MIPS_SIM == _ABIO32
    __asm__ volatile("addiu $sp,$sp,-32\n\tsw %5,16($sp)\n\tsw %6,20($sp)\n\tsyscall\n\taddiu $sp,$sp,32"
                     : "+r"(v0), "+r"(a3) : "r"(a0), "r"(a1), "r"(a2), "r"(a4), "r"(a5) : "memory");
#else
    __asm__ volatile("syscall" : "+r"(v0), "+r"(a3) : "r"(a0), "r"(a1), "r"(a2), "r"(a4), "r"(a5) : "memory");
#endif
    return a3 ? -v0 : v0;
}
#else
#error Unsupported Linux ABI
#endif

#if defined(__mips__) && _MIPS_SIM == _ABIO32
#define WIDE 4140
#define SMALL 4019
#define OVERFLOW 79
#elif defined(__powerpc__)
#define WIDE 140
#define SMALL 19
#define OVERFLOW 75
#elif defined(__riscv) && __riscv_xlen == 32
#define WIDE 62
#endif

typedef long long offset;
static offset position(word fd, offset at, int whence)
{
#ifdef WIDE
    struct { offset before, value, after; } out = { 31, 32, 33 };
    long rc = call(WIDE, fd, (unsigned long long)at >> 32, (unsigned)at, (long)&out.value, whence, 0);
    if (out.before != 31 || out.after != 33 || (rc && out.value != 32))
        return -999;
    return rc ? rc : out.value;
#else
    return call(seek, fd, at, whence, 0, 0, 0);
#endif
}

static int run(void)
{
    word fd = call(create, (long)"seek", 0, 0, 0, 0, 0);
    if (fd < 0 || position(fd, 65536, 0) != 65536 || call(put, fd, (long)"x", 1, 0, 0, 0) != 1)
        return 10;
    static const struct { int at, whence, result; } cases[] = {
        { -1, 2, 65536 }, { -1, 1, 65535 }, { -1, 0, -22 }, { 0, 1, 65535 },
        { 0, 3, 65536 }, { 0, 4, 0 }, { 65536, 3, 65536 }, { 65536, 4, 65537 },
        { 65537, 3, -6 }, { 65537, 4, -6 }, { 65538, 3, -6 }, { 65538, 4, -6 },
        { 0, 5, -22 }, { 0, 1, 65537 },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        if (position(fd, cases[i].at, cases[i].whence) != cases[i].result)
            return 20 + i;
    }
#ifdef SMALL
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        if (call(SMALL, fd, cases[i].at, cases[i].whence, 0, 0, 0) != cases[i].result)
            return 40 + i;
    }
#endif
    if (position(-1, 0, 3) != -9)
        return 60;
    const offset high = 0x100010000LL;
    if (position(fd, high, 0) != high || call(put, fd, (long)"y", 1, 0, 0, 0) != 1)
        return 61;
    if (position(fd, high - 1, 3) != high || position(fd, high, 4) != high + 1)
        return 62;
#ifdef SMALL
    if (position(fd, 7, 0) != 7 || call(SMALL, fd, 0, 2, 0, 0, 0) != -OVERFLOW || position(fd, 0, 1) != high + 1)
        return 63;
#endif
#ifdef WIDE
    if (call(WIDE, fd, 0, 123, 1, 0, 0) != -14 || position(fd, 0, 1) != 123)
        return 64;
#endif
    return 0;
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    call(quit, run(), 0, 0, 0, 0, 0);
    __builtin_unreachable();
}
