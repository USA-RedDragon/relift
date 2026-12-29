#if defined(__mips__)
#if _MIPS_SIM == _ABIO32
enum { base = 4000, old = 4238, wide = 4422, quit = 4001 };
#elif _MIPS_SIM == _ABIN32
enum { base = 6000, old = 6194, wide = 6422, quit = 6058 };
#else
enum { base = 5000, old = 5194, wide = old, quit = 5058 };
#endif
static long call(long nr, long a, long b, long c, long d, long e, long f)
{
    register long v0 __asm__("$2") = nr;
    register long a0 __asm__("$4") = a, a1 __asm__("$5") = b, a2 __asm__("$6") = c, a3 __asm__("$7") = d;
#if _MIPS_SIM == _ABIO32
    __asm__ volatile("addiu $sp,$sp,-32\n\tsw %5,16($sp)\n\tsw %6,20($sp)\n\tsyscall\n\taddiu $sp,$sp,32"
                     : "+r"(v0), "+r"(a3) : "r"(a0), "r"(a1), "r"(a2), "r"(e), "r"(f) : "memory");
#else
    register long a4 __asm__("$8") = e, a5 __asm__("$9") = f;
    __asm__ volatile("syscall" : "+r"(v0), "+r"(a3) : "r"(a0), "r"(a1), "r"(a2), "r"(a4), "r"(a5) : "memory");
#endif
    return a3 ? -v0 : v0;
}
#elif defined(__powerpc__)
enum { base = 0, old = 221, wide = 422, quit = 1, set = 300, get = 299 };
static long call(long nr, long a, long b, long c, long d, long e, long f)
{
    register long r0 __asm__("r0") = nr, r3 __asm__("r3") = a, r4 __asm__("r4") = b;
    register long r5 __asm__("r5") = c, r6 __asm__("r6") = d;
    register long r7 __asm__("r7") = e, r8 __asm__("r8") = f;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5), "r"(r6), "r"(r7), "r"(r8) : "memory", "cr0");
    return r3;
}
#elif defined(__riscv)
enum { base = 0, old = sizeof(long) == 4 ? 422 : 98, wide = old, quit = 93, set = 99, get = 100 };
static long call(long nr, long a, long b, long c, long d, long e, long f)
{
    register long a0 __asm__("a0") = a, a1 __asm__("a1") = b, a2 __asm__("a2") = c;
    register long a3 __asm__("a3") = d, a7 __asm__("a7") = nr;
    register long a4 __asm__("a4") = e, a5 __asm__("a5") = f;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5), "r"(a7) : "memory");
    return a0;
}
#elif defined(__x86_64__)
enum { base = 0, old = 202, wide = old, quit = 60, set = 273, get = 274 };
static long call(long nr, long a, long b, long c, long d, long e, long f)
{
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e, r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "+a"(nr) : "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return nr;
}
#else
#error Unsupported Linux ABI
#endif

enum { waitv = base + 449, wake = base + 454, wait = base + 455, requeue = base + 456, flags = 130 };
struct entry {
    unsigned long long value;
#if __SIZEOF_LONG__ == 8
    unsigned long addr;
#elif __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    unsigned pad, addr;
#else
    unsigned addr, pad;
#endif
    unsigned flags, reserved;
};
_Static_assert(sizeof(struct entry) == 24, "futex_waitv stride");
static unsigned words[2] = {0x1234567, 91};
static struct entry pair[2] = {{.value = 0x1234567, .flags = flags}, {.value = 92, .flags = flags}};
static long long bad[2] = {0, 1000000000};
static long narrow[2] = {0, 1000000000};

static int check(void)
{
    long addr = (long)words;
    pair[0].addr = (unsigned long)words;
    pair[1].addr = (unsigned long)(words + 1);
    if (call(waitv, (long)pair, 2, 0, 0, 1, 0) != -11)
        return 51;
    pair[1].reserved = 1;
    if (call(waitv, (long)pair, 2, 0, 0, 1, 0) != -22)
        return 52;
    pair[1].reserved = 0;
    if (call(waitv, (long)pair, 2, 0, (long)bad, 1, 0) != -22)
        return 53;
    if (call(wake, addr, 3, 1, flags, 0, 0) || call(wake, addr, 0, 1, flags, 0, 0) != -22)
        return 54;
    if (call(wait, addr, 7, 1, flags, 0, 1) != -11 || call(wait, addr, 7, 1, flags, (long)bad, 1) != -22)
        return 55;
    if (call(wait, addr, 7, 1, flags, (long)1, 1) != -14 || call(wait, addr, 7, 1, flags, (long)bad, 3) != -22)
        return 56;
    if (call(requeue, (long)pair, 0, 0, 1, 0, 0))
        return 57;
    pair[0].value = 3;
    if (call(requeue, (long)pair, 0, 0, 1, 0, 0) != -11)
        return 58;
    if ((old != wide && call(old, addr, 128, 7, (long)narrow, 0, 0) != -22) ||
        call(wide, addr, 128, 7, (long)bad, 0, 0) != -22)
        return 59;
    if (call(old, addr, 128, 7, 0, 0, 0) != -11 || call(wide, addr, 129, 1, 0, 0, 0))
        return 60;
#if !defined(__mips__)
    static unsigned long head[3], out[3] = {0, 0, 97};
    head[0] = (unsigned long)head;
    if (call(set, (long)head, sizeof head - 1, 0, 0, 0, 0) != -22 || call(set, (long)head, sizeof head, 0, 0, 0, 0))
        return 61;
    if (call(get, 0, (long)out, (long)(out + 1), 0, 0, 0) || out[0] != (unsigned long)head || out[1] != sizeof head || out[2] != 97)
        return 62;
    if (call(get, 0, 1, (long)(out + 1), 0, 0, 0) != -14 || call(set, 0, sizeof head, 0, 0, 0, 0))
        return 63;
#endif
    return 0;
}

__attribute__((noreturn)) void _start(void)
{
    call(quit, check(), 0, 0, 0, 0, 0);
    __builtin_unreachable();
}
