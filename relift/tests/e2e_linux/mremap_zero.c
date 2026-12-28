#if defined(__x86_64__)
enum { nr_mmap = 9, nr_munmap = 11, nr_mremap = 25, nr_exit = 60 };
static long call(long n, long a, long b, long c, long d, long e, long f)
{
    register long r10 __asm__("r10") = d, r8 __asm__("r8") = e, r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "+a"(n) : "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return n;
}
#elif defined(__i386__)
enum { nr_mmap = 192, nr_munmap = 91, nr_mremap = 163, nr_exit = 1 };
static long call(long n, long a, long b, long c, long d, long e, long f)
{
    (void)f;
    __asm__ volatile("push %%ebp\n\txor %%ebp,%%ebp\n\tint $0x80\n\tpop %%ebp"
                     : "+a"(n) : "b"(a), "c"(b), "d"(c), "S"(d), "D"(e) : "memory", "cc");
    return n;
}
#elif defined(__arm__)
enum { nr_mmap = 192, nr_munmap = 91, nr_mremap = 163, nr_exit = 1 };
static long call(long n, long a, long b, long c, long d, long e, long f)
{
    register long r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d, r4 __asm__("r4") = e, r5 __asm__("r5") = f, r7 __asm__("r7") = n;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory", "cc");
    return r0;
}
#elif defined(__powerpc__) && !defined(__powerpc64__)
enum { nr_mmap = 192, nr_munmap = 91, nr_mremap = 163, nr_exit = 1 };
static long call(long n, long a, long b, long c, long d, long e, long f)
{
    register long r0 __asm__("r0") = n, r3 __asm__("r3") = a, r4 __asm__("r4") = b, r5 __asm__("r5") = c;
    register long r6 __asm__("r6") = d, r7 __asm__("r7") = e, r8 __asm__("r8") = f;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5), "r"(r6), "r"(r7), "r"(r8) : "memory", "cr0");
    return r3;
}
#elif defined(__aarch64__)
enum { nr_mmap = 222, nr_munmap = 215, nr_mremap = 216, nr_exit = 93 };
static long call(long n, long a, long b, long c, long d, long e, long f)
{
    register long x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c;
    register long x3 __asm__("x3") = d, x4 __asm__("x4") = e, x5 __asm__("x5") = f, x8 __asm__("x8") = n;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8) : "memory", "cc");
    return x0;
}
#elif defined(__riscv)
enum { nr_mmap = 222, nr_munmap = 215, nr_mremap = 216, nr_exit = 93 };
static long call(long n, long a, long b, long c, long d, long e, long f)
{
    register long a0 __asm__("a0") = a, a1 __asm__("a1") = b, a2 __asm__("a2") = c;
    register long a3 __asm__("a3") = d, a4 __asm__("a4") = e, a5 __asm__("a5") = f, a7 __asm__("a7") = n;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5), "r"(a7) : "memory");
    return a0;
}
#elif defined(__mips__)
#if _MIPS_SIM == _ABIO32
enum { nr_mmap = 4210, nr_munmap = 4091, nr_mremap = 4167, nr_exit = 4001 };
#elif _MIPS_SIM == _ABIN32
enum { nr_mmap = 6009, nr_munmap = 6011, nr_mremap = 6024, nr_exit = 6058 };
#else
enum { nr_mmap = 5009, nr_munmap = 5011, nr_mremap = 5024, nr_exit = 5058 };
#endif
static long call(long n, long a, long b, long c, long d, long e, long f)
{
    register long v0 __asm__("$2") = n, a0 __asm__("$4") = a, a1 __asm__("$5") = b;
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

#if defined(__mips__)
enum { map_anon = 0x800 };
#else
enum { map_anon = 0x20 };
#endif

enum { span = 65536, map_shared = 1, map_private = 2, maymove = 1, fixed = 2, dontunmap = 4 };

static int is_error(long value)
{
    return (unsigned long)value >= (unsigned long)-4095;
}

static int run(void)
{
    long shared = call(nr_mmap, 0, 2 * span, 3, map_anon | map_shared, -1, 0);
    long private = call(nr_mmap, 0, span, 3, map_anon | map_private, -1, 0);
    if (is_error(shared) || is_error(private))
        return 41;
    volatile unsigned char *src = (void *)shared, *priv = (void *)private;
    src[0] = 17;
    src[span] = 29;
    src[2 * span - 1] = 37;
    priv[0] = 53;
    if (call(nr_mremap, private, 0, span, maymove, 0, 0) != -22 || priv[0] != 53)
        return 42;
    long alias = call(nr_mremap, shared + span, 0, span, maymove, 0, 0);
    if (is_error(alias) || alias == shared || alias == shared + span || alias == private)
        return 43;
    volatile unsigned char *copy = (void *)alias;
    if (copy[0] != 29 || copy[span - 1] != 37 || src[0] != 17)
        return 44;
    copy[0] = 61;
    src[2 * span - 1] = 71;
    if (src[span] != 61 || copy[span - 1] != 71)
        return 45;
    if (call(nr_mremap, shared, 0, span, 0, 0, 0) != -12 ||
        call(nr_mremap, shared, 0, span, maymove | dontunmap, 0, 0) != -22 ||
        call(nr_mremap, shared, 0, span, fixed, private, 0) != -22 || priv[0] != 53)
        return 46;
    if (call(nr_mremap, shared, 0, span, maymove | fixed, private, 0) != private || priv[0] != 17)
        return 47;
    priv[0] = 79;
    if (src[0] != 79 || call(nr_munmap, shared, 2 * span, 0, 0, 0, 0) ||
        priv[0] != 79 || copy[0] != 61 || copy[span - 1] != 71)
        return 48;
    if (call(nr_mremap, shared, 0, span, maymove, 0, 0) != -14)
        return 49;
    return call(nr_munmap, alias, span, 0, 0, 0, 0) ||
           call(nr_munmap, private, span, 0, 0, 0, 0) ? 50 : 0;
}

#if defined(__i386__) || defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    call(nr_exit, run(), 0, 0, 0, 0, 0);
    __builtin_unreachable();
}
