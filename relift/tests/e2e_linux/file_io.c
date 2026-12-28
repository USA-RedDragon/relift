#if defined(__powerpc__) && !defined(__powerpc64__)
enum { lseek = 19, fsync = 118, readv = 145, writev = 146, pread = 179, pwrite = 180,
       memfd = 360, fcntl = 55, close = 6, quit = 1 };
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
enum { lseek = 62, fsync = 82, readv = 65, writev = 66, pread = 67, pwrite = 68,
       memfd = 279, fcntl = 25, close = 57, quit = 93 };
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
enum { lseek = 8, fsync = 74, readv = 19, writev = 20, pread = 17, pwrite = 18,
       memfd = 319, fcntl = 72, close = 3, quit = 60 };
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

struct iov { void *addr; unsigned long count; };

static long four(long nr, long a, long b, long c, long d)
{
    return call(nr, a, b, c, d, 0, 0);
}

static long positioned(long nr, long fd, void *p, long n, unsigned long long off)
{
#if defined(__powerpc__)
    return call(nr, fd, (long)p, n, 0, (long)(off >> 32), (long)off);
#elif defined(__riscv) && __riscv_xlen == 32
    return call(nr, fd, (long)p, n, (long)off, (long)(off >> 32), 0);
#else
    return four(nr, fd, (long)p, n, (long)off);
#endif
}

static long seek(long fd, long off, long how)
{
#if defined(__riscv) && __riscv_xlen == 32
    long long result = -1;
    long r = call(lseek, fd, off < 0 ? -1 : 0, off, (long)&result, how, 0);
    return r ? r : (long)result;
#else
    return four(lseek, fd, off, how, 0);
#endif
}

static int io(void)
{
    static const char name[] = "abi-io";
    long fd = four(memfd, (long)name, 3, 0, 0);
    if (fd < 0 || four(memfd, (long)name, 0x80000000, 0, 0) != -22 || four(fcntl, fd, 1, 0, 0) != 1 ||
        four(fcntl, fd, 1034, 0, 0) != 0)
        return 131;
    char a[] = "abc", b[] = "de", p = 'Z';
    struct iov input[3] = {{a, 3}, {b, 0}, {b, 2}};
    if (four(writev, fd, (long)input, 3, 0) != 5 || seek(fd, 0, 1) != 5 || seek(fd, -3, 1) != 2 ||
        seek(fd, -1, 0) != -22 || seek(fd, 0, 1) != 2)
        return 132;
    if (positioned(pwrite, fd, &p, 1, 3) != 1 || seek(fd, 0, 1) != 2 ||
        positioned(pread, fd, &p, 1, 2) != 1 || p != 'c' || seek(fd, 0, 1) != 2 ||
        positioned(pread, fd, &p, 1, ~0ULL) != -22)
        return 133;
    if (positioned(pwrite, fd, &p, 1, 0x100000007ULL) != 1 ||
        positioned(pread, fd, &p, 1, 0x100000006ULL) != 1 || p ||
        positioned(pread, fd, &p, 1, 0x100000007ULL) != 1 || p != 'c')
        return 134;
    char left[] = "xxxG", right[] = "xxxH";
    struct iov output[2] = {{left, 3}, {right, 2}};
    if (seek(fd, 0, 0) || four(readv, fd, (long)output, 2, 0) != 5 ||
        left[0] != 'a' || left[1] != 'b' || left[2] != 'c' || left[3] != 'G' ||
        right[0] != 'Z' || right[1] != 'e' || right[2] != 'x' || right[3] != 'H')
        return 135;
    if (four(fsync, fd, 0, 0, 0) || four(fsync, -1, 0, 0, 0) != -9)
        return 136;
    if (four(fcntl, fd, 1033, 9, 0) || four(fcntl, fd, 1034, 0, 0) != 9 ||
        positioned(pwrite, fd, &p, 1, 1) != -1 || four(fcntl, fd, 1033, 4, 0) != -1)
        return 137;
    return four(close, fd, 0, 0, 0) ? 138 : 0;
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    four(quit, io(), 0, 0, 0);
    __builtin_unreachable();
}
