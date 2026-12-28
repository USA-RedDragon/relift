#if defined(__powerpc__) && !defined(__powerpc64__)
enum { brk = 45, mmap = 90, mmap2 = 192, mremap = 163, munmap = 91, mprotect = 125, madvise = 205,
       pipe2 = 317, read = 3, write = 4, close = 6, quit = 1 };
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
enum { brk = 214, mmap = 222, mremap = 216, munmap = 215, mprotect = 226, madvise = 233,
       pipe2 = 59, read = 63, write = 64, close = 57, quit = 93 };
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
enum { brk = 12, mmap = 9, mremap = 25, munmap = 11, mprotect = 10, madvise = 28,
       pipe2 = 293, read = 0, write = 1, close = 3, quit = 60 };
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

enum { span = 65536, prot_none = 0, prot_rw = 3, private_anon = 0x22, remap_fixed = 2, remap_move = 1 };

static long four(long nr, long a, long b, long c, long d)
{
    return call(nr, a, b, c, d, 0, 0);
}

static int err(long a)
{
    return (unsigned long)a >= (unsigned long)-4095;
}

static int vm(void)
{
    long heap = four(brk, 0, 0, 0, 0);
    if (!heap || err(heap))
        return 181;
    unsigned long next = (unsigned long)heap + span;
    if (next < (unsigned long)heap || four(brk, (long)next, 0, 0, 0) != (long)next)
        return 182;
    volatile unsigned char *h = (void *)heap;
    if (h[0] || h[span - 1])
        return 183;
    h[0] = 22;
    h[span - 1] = 44;
    if (four(brk, 1, 0, 0, 0) != (long)next || h[0] != 22 || h[span - 1] != 44 ||
        four(brk, heap, 0, 0, 0) != heap || four(brk, 0, 0, 0, 0) != heap)
        return 184;
    long m = call(mmap, 0, 2 * span, prot_rw, private_anon, -1, 0);
#if defined(__powerpc__)
    long dst = call(mmap2, 0, 3 * span, prot_none, private_anon, -1, 0);
#else
    long dst = call(mmap, 0, 3 * span, prot_none, private_anon, -1, 0);
#endif
    if (err(m) || err(dst) || m == dst || call(mmap, 0, 0, prot_rw, private_anon, -1, 0) != -22)
        return 185;
    volatile unsigned char *b = (void *)m;
    if (b[0] || b[2 * span - 1])
        return 186;
    b[0] = 12;
    b[2 * span - 1] = 63;
    int fds[2];
    unsigned char r = 0;
    if (four(pipe2, (long)&fds, 0, 0, 0) || four(mprotect, m + span, span, prot_none, 0) ||
        four(write, fds[1], m + span, 1, 0) != -14 || four(mprotect, m + 1, span, prot_rw, 0) != -22 ||
        four(mprotect, m + span, span, prot_rw, 0) || four(write, fds[1], m, 1, 0) != 1 ||
        four(read, fds[0], (long)&r, 1, 0) != 1 || r != 12)
        return 187;
    if (call(mremap, m, 2 * span, 3 * span, remap_fixed, dst, 0) != -22 ||
        call(mremap, m, 2 * span, 3 * span, remap_move | remap_fixed, dst, 0) != dst ||
        four(write, fds[1], m, 1, 0) != -14)
        return 188;
    b = (void *)dst;
    if (b[0] != 12 || b[2 * span - 1] != 63 || b[3 * span - 1] ||
        four(madvise, dst + 1, span, 4, 0) != -22 || four(madvise, dst, span, 4, 0) || b[0] ||
        b[2 * span - 1] != 63)
        return 189;
    if (four(munmap, dst + 1, span, 0, 0) != -22 || four(munmap, dst, 3 * span, 0, 0) ||
        four(write, fds[1], dst, 1, 0) != -14 || four(close, fds[0], 0, 0, 0) || four(close, fds[1], 0, 0, 0))
        return 190;
    return 0;
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    four(quit, vm(), 0, 0, 0);
    __builtin_unreachable();
}
