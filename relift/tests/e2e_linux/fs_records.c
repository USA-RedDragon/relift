#if defined(__powerpc__) && !defined(__powerpc64__)
enum { openat = 286, close = 6, write = 4, quit = 1, symlinkat = 295, stat = 195, lstat = 196, fstat = 197, fstatat = 291,
       sizeoff = 48, modeoff = 16, statlen = 104, dents = 202 };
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
enum { openat = 56, close = 57, write = 64, quit = 93, symlinkat = 36, fstat = 80, fstatat = 79,
       sizeoff = 48, modeoff = 16, statlen = 128, dents = 61 };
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
enum { openat = 257, close = 3, write = 1, quit = 60, symlinkat = 266, stat = 4, lstat = 6, fstat = 5, fstatat = 262,
       sizeoff = 48, modeoff = 24, statlen = 144, dents = 217 };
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

enum { at_cwd = -100, nofollow = 0x100, empty_path = 0x1000 };
#if defined(__powerpc__)
enum { o_directory = 040000 };
#else
enum { o_directory = 0200000 };
#endif

static long four(long nr, long a, long b, long c, long d)
{
    return call(nr, a, b, c, d, 0, 0);
}

#if !defined(__riscv) || __riscv_xlen == 64
static int record(const unsigned char *p, unsigned want, unsigned long long length)
{
    union { unsigned v; unsigned char b[4]; } m;
    union { unsigned long long v; unsigned char b[8]; } n;
    for (unsigned i = 0; i < sizeof m.b; i++)
        m.b[i] = p[modeoff + i];
    for (unsigned i = 0; i < sizeof n.b; i++)
        n.b[i] = p[sizeoff + i];
    return (m.v & 0170000u) == want && (want != 0100000u || (m.v & 0777u) == 0641u) &&
        n.v == length && p[statlen] == 0xa5;
}
#endif

#if defined(__powerpc__)
enum { fsstat = 252, fsfstat = 253, fsstat32 = 99, fsfstat32 = 100 };
#elif defined(__riscv)
enum { fsstat = 43, fsfstat = 44 };
#else
enum { fsstat = 137, fsfstat = 138 };
#endif

static int filesystems(const char *path, long fd)
{
#if __SIZEOF_LONG__ == 4
    struct fsrec {
        unsigned type, bsize;
        unsigned long long blocks, free, avail, files, ffree;
        unsigned id[2], namelen, frsize, flags, spare[4];
    };
    _Static_assert(sizeof(struct fsrec) == 88, "statfs64");
#else
    struct fsrec {
        unsigned long type, bsize, blocks, free, avail, files, ffree;
        unsigned id[2];
        unsigned long namelen, frsize, flags, spare[4];
    };
    _Static_assert(sizeof(struct fsrec) == 120, "statfs");
#endif
    struct { struct fsrec v; unsigned guard; } a, b;
    a.guard = 0x1234abcd;
    b.guard = 0x89ab5678;
    const long ap = (long)&a.v, bp = (long)&b.v;
#if __SIZEOF_LONG__ == 4
    if (four(fsstat, (long)path, sizeof a.v, ap, 0) || four(fsfstat, fd, sizeof b.v, bp, 0) ||
        four(fsstat, (long)path, sizeof a.v - 4, ap, 0) != -22 ||
        four(fsfstat, -1, sizeof b.v, bp, 0) != -9)
        return 109;
#else
    if (four(fsstat, (long)path, ap, 0, 0) || four(fsfstat, fd, bp, 0, 0) || four(fsfstat, -1, bp, 0, 0) != -9)
        return 109;
#endif
    if (!a.v.type || a.v.bsize < 512 || (a.v.bsize & (a.v.bsize - 1)) || a.v.namelen < 8 ||
        a.v.type != b.v.type || a.v.bsize != b.v.bsize || a.v.blocks != b.v.blocks || a.v.namelen != b.v.namelen ||
        a.v.id[0] != b.v.id[0] || a.v.id[1] != b.v.id[1] || a.guard != 0x1234abcd || b.guard != 0x89ab5678)
        return 110;
#if defined(__powerpc__)
    unsigned x[17], y[17];
    x[16] = 0x1234abcd;
    y[16] = 0x89ab5678;
    long path_rc = four(fsstat32, (long)path, (long)x, 0, 0);
    long fd_rc = four(fsfstat32, fd, (long)y, 0, 0);
    if (x[16] != 0x1234abcd || y[16] != 0x89ab5678 || path_rc != fd_rc || (path_rc && path_rc != -75) ||
        four(fsfstat32, -1, (long)y, 0, 0) != -9)
        return 111;
    if (!path_rc && (x[0] != a.v.type || y[0] != a.v.type || x[1] != a.v.bsize || y[1] != a.v.bsize ||
        x[2] != a.v.blocks || y[2] != a.v.blocks || x[9] != a.v.namelen || y[9] != a.v.namelen))
        return 112;
#endif
    return 0;
}

static int records(void)
{
    static const char path[] = "authored", link[] = "alias", dot[] = ".", contents[] = "paper";
    long fd = four(openat, at_cwd, (long)path, 0102, 0600);
    if (fd < 0 || four(write, fd, (long)contents, sizeof contents - 1, 0) != sizeof contents - 1 ||
        four(symlinkat, (long)path, at_cwd, (long)link, 0))
        return 101;
    enum { fchmodat2 = 452 };
    if (four(fchmodat2, fd, (long)"", 0641, empty_path) ||
        four(fchmodat2, at_cwd, (long)link, 0641, nofollow) != -95 ||
        four(fchmodat2, at_cwd, (long)path, 0600, 0x80000000) != -22)
        return 113;
#if !defined(__riscv) || __riscv_xlen == 64
    _Alignas(8) unsigned char buf[statlen + 1];
    buf[statlen] = 0xa5;
    const long arg = (long)buf;
    const unsigned reg = 0100000u, sym = 0120000u;
    if (four(fstat, fd, arg, 0, 0) || !record(buf, reg, sizeof contents - 1) || four(fstat, -1, arg, 0, 0) != -9)
        return 102;
    if (four(fstatat, fd, (long)"", arg, empty_path) || !record(buf, reg, sizeof contents - 1) ||
        four(fstatat, at_cwd, (long)link, arg, nofollow) || !record(buf, sym, sizeof path - 1) ||
        four(fstatat, at_cwd, (long)link, arg, 0) || !record(buf, reg, sizeof contents - 1) ||
        four(fstatat, at_cwd, (long)"missing", arg, 0) != -2)
        return 103;
#if !defined(__riscv)
    if (four(stat, (long)link, arg, 0, 0) || !record(buf, reg, sizeof contents - 1) ||
        four(lstat, (long)link, arg, 0, 0) || !record(buf, sym, sizeof path - 1))
        return 104;
#endif
#endif
    int fs_rc = filesystems(path, fd);
    if (fs_rc)
        return fs_rc;
    long dir = four(openat, at_cwd, (long)dot, o_directory, 0);
    _Alignas(8) unsigned char bufents[513];
    bufents[512] = 0xb6;
    if (dir < 0 || four(dents, fd, (long)bufents, 512, 0) != -20)
        return 105;
    long n = four(dents, dir, (long)bufents, 512, 0);
    if (n <= 0 || n > 512 || bufents[512] != 0xb6)
        return 106;
    unsigned seen = 0;
    for (long off = 0; off < n;) {
        if (n - off < 20)
            return 107;
        union { unsigned short v; unsigned char b[2]; } reclen = {.b = {bufents[off + 16], bufents[off + 17]}};
        if (reclen.v < 20 || reclen.v > n - off || (reclen.v & 7))
            return 107;
        unsigned char *entry = bufents + off;
        if (reclen.v >= 19 + sizeof path) {
            unsigned i = 0;
            while (i < sizeof path && entry[19 + i] == (unsigned char)path[i])
                i++;
            if (i == sizeof path && entry[18] == 8)
                seen |= 1;
        }
        if (reclen.v >= 19 + sizeof link) {
            unsigned i = 0;
            while (i < sizeof link && entry[19 + i] == (unsigned char)link[i])
                i++;
            if (i == sizeof link && entry[18] == 10)
                seen |= 2;
        }
        off += reclen.v;
    }
    if (seen != 3 || four(dents, dir, (long)bufents, 512, 0) || four(close, dir, 0, 0, 0) || four(close, fd, 0, 0, 0))
        return 108;
    return 0;
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    four(quit, records(), 0, 0, 0);
    __builtin_unreachable();
}
