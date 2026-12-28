#if defined(__powerpc__) && !defined(__powerpc64__)
enum { map = 192, unmap = 91, protect = 125, quit = 1, pread = 179, pwrite = 180, pipe2 = 317,
       memfd = 360, seek = 19, fcntl = 55, close = 6 };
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
enum { map = 222, unmap = 215, protect = 226, quit = 93, pread = 67, pwrite = 68, pipe2 = 59,
       memfd = 279, seek = 62, fcntl = 25, close = 57 };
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
enum { map = 9, unmap = 11, protect = 10, quit = 60, pread = 17, pwrite = 18, pipe2 = 293,
       memfd = 319, seek = 8, fcntl = 72, close = 3 };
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

static long three(long nr, long a, long b, long c)
{
    return call(nr, a, b, c, 0, 0, 0);
}

static long at(long nr, long fd, void *p, long n, unsigned long long off)
{
#if defined(__powerpc__)
    return call(nr, fd, (long)p, n, 0, (long)(off >> 32), (long)off);
#elif defined(__riscv) && __riscv_xlen == 32
    return call(nr, fd, (long)p, n, (long)off, (long)(off >> 32), 0);
#else
    return call(nr, fd, (long)p, n, (long)off, 0, 0);
#endif
}

static long current(long fd)
{
#if defined(__riscv) && __riscv_xlen == 32
    long long off = -1;
    return call(seek, fd, 0, 0, (long)&off, 1, 0) ? -1 : (long)off;
#else
    return three(seek, fd, 0, 1);
#endif
}

static int descriptor(void)
{
    static const char name[] = "positioned-matrix";
    int pipefd[2];
    long fd = three(memfd, (long)name, 1, 0);
    char bytes[4] = {'a', 'b', 'c', 'G'};
    if (fd < 0 || three(pipe2, (long)pipefd, 0, 0))
        return 127;
    if (at(pwrite, fd, bytes, 3, 0) != 3 || current(fd) ||
        at(pread, fd, bytes, 2, 2) != 1 || bytes[0] != 'c' || bytes[1] != 'b' || bytes[3] != 'G' ||
        at(pread, fd, bytes, 1, 3) || at(pwrite, fd, (void *)1, 0, 3))
        return 128;
    if (at(pread, -1, bytes, 1, 0) != -9 || at(pwrite, -1, bytes, 1, 0) != -9 ||
        at(pread, fd, bytes, 1, ~0ULL) != -22 || at(pwrite, fd, bytes, 1, ~0ULL) != -22 ||
        at(pread, fd, (void *)1, 1, 0) != -14 || at(pwrite, fd, (void *)1, 1, 0) != -14 ||
        at(pread, pipefd[0], bytes, 1, 0) != -29 || at(pwrite, pipefd[1], bytes, 1, 0) != -29)
        return 129;
    if (three(fcntl, fd, 4, 02000) || at(pwrite, fd, bytes, 1, 0) != 1 || current(fd) ||
        at(pread, fd, bytes, 4, 0) != 4 || bytes[0] != 'a' || bytes[1] != 'b' || bytes[2] != 'c' || bytes[3] != 'c')
        return 130;
    if (three(close, pipefd[0], 0, 0) || three(close, pipefd[1], 0, 0) || three(close, fd, 0, 0))
        return 131;
    return 0;
}

static int ranges(void)
{
    enum { page = 4096, rw = 3, anon = 0x20, priv = 2, fixed = 0x10 };
    long a = call(map, 0, 5 * page, rw, anon | priv, -1, 0);
    if ((unsigned long)a >= (unsigned long)-4095)
        return 121;
    volatile unsigned char *p = (volatile unsigned char *)a;
    for (int i = 0; i < 5; i++)
        p[i * page] = (unsigned char)(37 + i);
    if (three(unmap, a + 1, page, 0) != -22)
        return 132;
    if (three(unmap, a, 0, 0) != -22)
        return 133;
    if (three(unmap, a, -1L, 0) != -22 || three(unmap, a, -page + 1L, 0) != -22)
        return 134;
#if defined(__powerpc__)
    enum { prctl = 171 };
#elif defined(__riscv)
    enum { prctl = 167 };
#elif defined(__x86_64__)
    enum { prctl = 157 };
#endif
    long empty = call(prctl, 0x53564d41, 0, a, 0, 0, 0);
    long page_name = call(prctl, 0x53564d41, 0, a, page, 0, 0);
#if defined(__x86_64__)
    if ((empty || page_name) && (empty != -22 || page_name != -22))
#else
    if (empty || page_name)
#endif
        return 142;
    if (call(prctl, 0x53564d41, 0, a, -1L, 0, 0) != -22 || call(prctl, 0x53564d41, 0, a, -page, 0, 0) != -22)
        return 143;
    if (three(protect, a, 5 * page, rw) || p[0] != 37 || p[4 * page] != 41)
        return 122;
    if (three(unmap, a + page, page + 1, 0) || three(protect, a + page, 1, rw) != -12 ||
        three(protect, a + 2 * page, 1, rw) != -12 || three(protect, a + 3 * page, 1, rw) ||
        p[0] != 37 || p[3 * page] != 40 || p[4 * page] != 41)
        return 123;
    if (three(unmap, a + page, 3 * page, 0) || three(unmap, a + page, 3 * page, 0) ||
        three(protect, a + 3 * page, 1, rw) != -12 || p[0] != 37 || p[4 * page] != 41)
        return 124;
    long b = call(map, a + page, 3 * page, rw, anon | priv | fixed, -1, 0);
    if (b != a + page || p[page] || p[2 * page] || p[3 * page] || p[0] != 37 || p[4 * page] != 41)
        return 125;
    return three(unmap, a, 5 * page, 0) ? 126 : 0;
}

static int advice_ranges(void)
{
#if defined(__powerpc__)
    enum { advise = 205 };
#elif defined(__riscv)
    enum { advise = 233 };
#elif defined(__x86_64__)
    enum { advise = 28 };
#endif
    enum { page = 4096, rw = 3, anon = 0x20, priv = 2, dontneed = 4 };
    long a = call(map, 0, 2 * page, rw, anon | priv, -1, 0);
    if ((unsigned long)a >= (unsigned long)-4095)
        return 135;
    volatile unsigned char *p = (volatile unsigned char *)a;
    p[0] = 55;
    p[page] = 91;
    long r = three(advise, a, -1L, dontneed);
    if (p[0] != 55 || p[page] != 91)
        return 136;
    if (r != -22)
        return 137;
    r = three(advise, a, -page, dontneed);
    if (p[0] != 55 || p[page] != 91)
        return 138;
    if (r != -22)
        return 139;
    if (three(advise, a, 1, dontneed) || p[0] || p[page] != 91)
        return 140;
    return three(unmap, a, 2 * page, 0) ? 141 : 0;
}

static int lock_ranges(void)
{
#if defined(__powerpc__)
    enum { lock = 150, unlock = 151, lock2 = 378, sync = 144 };
#elif defined(__riscv)
    enum { lock = 228, unlock = 229, lock2 = 284, sync = 227 };
#elif defined(__x86_64__)
    enum { lock = 149, unlock = 150, lock2 = 325, sync = 26 };
#endif
    enum { page = 4096, rw = 3, anon = 0x20, priv = 2, invalidate = 2 };
    long a = call(map, 0, page, rw, anon | priv, -1, 0);
    if ((unsigned long)a >= (unsigned long)-4095)
        return 144;
    if (three(lock, a, -1L, 0) || three(lock2, a, -1L, 1))
        return 145;
    if (three(sync, a, page, invalidate))
        return 146;
    if (three(lock, a + 2, -1L, 0) || three(sync, a, page, invalidate) != -16)
        return 147;
    if (three(unlock, a, -1L, 0) || three(sync, a, page, invalidate) != -16)
        return 148;
    if (three(unlock, a, -page, 0) != -22 || three(sync, a, page, invalidate) != -16)
        return 149;
    if (three(unlock, a + 2, -1L, 0) || three(sync, a, page, invalidate))
        return 150;
    if (three(lock2, a + 2, -1L, 1) || three(sync, a, page, invalidate) != -16)
        return 151;
    if (three(unlock, a, page, 0) || three(unmap, a, page, 0))
        return 152;
    return 0;
}

static int sync_ranges(void)
{
#if defined(__powerpc__)
    enum { lock = 150, unlock = 151, sync = 144 };
#elif defined(__riscv)
    enum { lock = 228, unlock = 229, sync = 227 };
#elif defined(__x86_64__)
    enum { lock = 149, unlock = 150, sync = 26 };
#endif
    enum { page = 4096, rw = 3, anon = 0x20, priv = 2, invalidate = 2 };
    long a = call(map, 0, page, rw, anon | priv, -1, 0);
    if ((unsigned long)a >= (unsigned long)-4095 || three(lock, a, page, 0))
        return 153;
    if (three(sync, a, page, invalidate) != -16)
        return 154;
    if (three(sync, a, -1L, invalidate))
        return 155;
    if (three(sync, a, -page, invalidate) != -12)
        return 156;
    return three(unlock, a, page, 0) || three(unmap, a, page, 0) ? 157 : 0;
}

static int policy_ranges(void)
{
#if defined(__powerpc__)
    enum { bind = 259 };
#elif defined(__riscv)
    enum { bind = 235 };
#elif defined(__x86_64__)
    enum { bind = 237 };
#endif
    enum { home = 450, page = 4096, rw = 3, anon = 0x20, priv = 2 };
    long a = call(map, 0, page, rw, anon | priv, -1, 0);
    if ((unsigned long)a >= (unsigned long)-4095)
        return 16;
    long b0 = call(bind, a, -1L, 0, 0, 0, 0);
    long b1 = call(bind, a, -page, 0, 0, 0, 0);
    long h0 = call(home, a, -1L, 0, 0, 0, 0);
    long h1 = call(home, a, -page, 0, 0, 0, 0);
    int bad_bind = b0 || b1 != -22;
    int bad_home = h0 || h1 != -22;
#if defined(__x86_64__)
    if ((b0 == -1 || b0 == -38) && b0 == b1)
        bad_bind = 0;
    if ((h0 == -1 || h0 == -38) && h0 == h1)
        bad_home = 0;
#endif
    return (bad_bind ? 4 : 0) | (bad_home ? 8 : 0) | (three(unmap, a, page, 0) ? 16 : 0);
}

static int error_ranges(void)
{
#if defined(__powerpc__)
    enum { remap = 163 };
#elif defined(__riscv)
    enum { remap = 216 };
#elif defined(__x86_64__)
    enum { remap = 25 };
#endif
    enum { page = 4096, rw = 3, anon = 0x20, priv = 2, maymove = 1, seal = 462 };
    long a = call(map, 0, 2 * page, rw, anon | priv, -1, 0);
    if ((unsigned long)a >= (unsigned long)-4095)
        return 164;
    volatile unsigned char *p = (volatile unsigned char *)a;
    p[0] = 61;
    p[page] = 79;
    int bad_map = call(map, 0, 0, rw, anon | priv, -1, 0) != -22 ||
                  call(map, 0, -1L, rw, anon | priv, -1, 0) != -12 ||
                  call(map, a, -1L, rw, anon | priv | 0x10, -1, 0) != -12;
    int bad_protect = three(protect, a, -1L, 0) != -12 || three(protect, a, -page, 0) != -12 ||
                      three(protect, a, -1L, 0x80) != -12;
    int bad_remap = call(remap, a, page, -1L, maymove, 0, 0) != -22 ||
                    call(remap, a, -1L, page, maymove, 0, 0) != -22;
    if (p[0] != 61 || p[page] != 79 || three(unmap, a + page, page, 0))
        return 16;
    bad_remap |= call(remap, a + page, -1L, page, maymove, 0, 0) != -14;
    long seal_errno = sizeof(long) == 4 ? -38 : -22;
    int bad_seal = three(seal, a, -1L, 0) != seal_errno || three(seal, a, -page, 0) != seal_errno;
#if defined(__x86_64__)
    enum { protect_key = 329 };
    long k0 = call(protect_key, a, -1L, 0, -1L, 0, 0),
         k1 = call(protect_key, a, -page, 0, -1L, 0, 0);
    bad_protect |= (k0 != -12 || k1 != -12) && (k0 != -38 || k1 != -38);
#endif
    return bad_map | (bad_protect << 1) | (bad_remap << 2) | (bad_seal << 3) |
           (three(unmap, a, page, 0) ? 16 : 0);
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    int r = ranges();
    if (!r)
        r = advice_ranges();
    if (!r)
        r = descriptor();
    if (!r) {
        int mask = (lock_ranges() ? 1 : 0) | (sync_ranges() ? 2 : 0) | policy_ranges();
        r = mask ? 180 + mask : 0;
    }
    if (!r) {
        int mask = error_ranges();
        r = mask ? 200 + mask : 0;
    }
    three(quit, r, 0, 0);
    __builtin_unreachable();
}
