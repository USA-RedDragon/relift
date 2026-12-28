#if defined(__powerpc__) && !defined(__powerpc64__)
enum { mkdir = 39, chdir = 12, cwd = 182, rename = 38, rmdir = 40, unlink = 10, access = 33,
       mkdirat = 287, renameat = 293, unlinkat = 292, openat = 286, symlinkat = 295,
       readlink = 85, readlinkat = 296, chmod = 15, fchmod = 94, fchmodat = 297, faccessat = 298,
       statx = 383, umask = 60, close = 6, exit = 1 };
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
enum { chdir = 49, cwd = 17, mkdirat = 34, renameat = 276, unlinkat = 35, openat = 56, symlinkat = 36,
       readlinkat = 78, fchmod = 52, fchmodat = 53, faccessat = 48, statx = 291, umask = 166, close = 57, exit = 93 };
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
enum { mkdir = 83, chdir = 80, cwd = 79, rename = 82, rmdir = 84, unlink = 87, access = 21,
       mkdirat = 258, renameat = 264, unlinkat = 263, openat = 257, symlinkat = 266,
       readlink = 89, readlinkat = 267, chmod = 90, fchmod = 91, fchmodat = 268, faccessat = 269,
       statx = 332, umask = 95, close = 3, exit = 60 };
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

enum { at_cwd = -100, at_rmdir = 0x200, statx_mode = 2, guard = 0xa1b2c3d4 };

static long four(long nr, long a, long b, long c, long d)
{
    return call(nr, a, b, c, d, 0, 0);
}

static int mode(const char *path, unsigned expected)
{
    struct { unsigned char head[28]; unsigned short mode; unsigned char rest[226]; unsigned end; } st;
    st.end = guard;
    _Static_assert(__builtin_offsetof(__typeof__(st), end) == 256, "statx");
    return call(statx, at_cwd, (long)path, 0, statx_mode, (long)&st, 0) == 0 &&
        (st.mode & 0777u) == expected && st.end == guard;
}

static int paths(void)
{
    static const char dir[] = "paths", sub[] = "sub", first[] = "first", second[] = "second", last[] = "last", link[] = "link";
    long old = four(umask, 0027, 0, 0, 0);
    if (old < 0 || four(umask, 0027, 0, 0, 0) != 0027)
        return 41;
#if defined(__riscv)
    if (four(mkdirat, at_cwd, (long)dir, 0777, 0))
#else
    if (four(mkdir, (long)dir, 0777, 0, 0))
#endif
        return 42;
    if (!mode(dir, 0750) || four(chdir, (long)dir, 0, 0, 0) || four(mkdirat, at_cwd, (long)sub, 0777, 0))
        return 43;
    char buf[513];
    buf[512] = 'G';
    long n = four(cwd, (long)buf, 512, 0, 0);
    if (n < 7 || n > 512 || buf[n - 7] != '/' || buf[n - 6] != 'p' || buf[n - 5] != 'a' ||
        buf[n - 4] != 't' || buf[n - 3] != 'h' || buf[n - 2] != 's' || buf[n - 1] || buf[512] != 'G' ||
        four(cwd, (long)buf, 1, 0, 0) != -34)
        return 44;
    long fd = four(openat, at_cwd, (long)first, 0102, 0666);
    if (fd < 0 || !mode(first, 0640) || four(fchmod, fd, 0600, 0, 0) || !mode(first, 0600) || four(close, fd, 0, 0, 0))
        return 45;
#if !defined(__riscv)
    if (four(chmod, (long)first, 0644, 0, 0) || !mode(first, 0644) || four(access, (long)first, 0, 0, 0))
        return 46;
    if (four(rename, (long)first, (long)second, 0, 0) || four(access, (long)first, 0, 0, 0) != -2)
        return 47;
    if (four(renameat, at_cwd, (long)second, at_cwd, (long)last))
        return 48;
#else
    if (call(renameat, at_cwd, (long)first, at_cwd, (long)second, 0, 0) ||
        call(renameat, at_cwd, (long)second, at_cwd, (long)last, 0, 0))
        return 48;
#endif
    if (four(faccessat, at_cwd, (long)second, 0, 0) != -2 || four(faccessat, at_cwd, (long)last, 0, 0) ||
        four(fchmodat, at_cwd, (long)last, 0604, 0) || !mode(last, 0604))
        return 49;
    if (four(symlinkat, (long)last, at_cwd, (long)link, 0))
        return 50;
    char bytes[5] = {'X', 'X', 'X', 'X', 'G'};
#if !defined(__riscv)
    if (four(readlink, (long)link, (long)bytes, 2, 0) != 2 || bytes[0] != 'l' || bytes[1] != 'a' || bytes[2] != 'X')
        return 51;
#endif
    if (four(readlinkat, at_cwd, (long)link, (long)bytes, 4) != 4 || bytes[0] != 'l' || bytes[1] != 'a' ||
        bytes[2] != 's' || bytes[3] != 't' || bytes[4] != 'G')
        return 52;
    if (four(unlinkat, at_cwd, (long)link, 0, 0) || four(unlinkat, at_cwd, (long)sub, at_rmdir, 0))
        return 53;
#if defined(__riscv)
    if (four(unlinkat, at_cwd, (long)last, 0, 0) || four(chdir, (long)"..", 0, 0, 0) ||
        four(unlinkat, at_cwd, (long)dir, at_rmdir, 0))
#else
    if (four(unlink, (long)last, 0, 0, 0) || four(chdir, (long)"..", 0, 0, 0) || four(rmdir, (long)dir, 0, 0, 0))
#endif
        return 54;
    return four(umask, old, 0, 0, 0) != 0027 ? 55 : 0;
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    four(exit, paths(), 0, 0, 0);
    __builtin_unreachable();
}
