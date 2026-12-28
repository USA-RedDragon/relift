#if defined(__powerpc__) && !defined(__powerpc64__)
#define N_OPENAT 286
#define N_MKDIRAT 287
#define N_READ 3
#define N_WRITE 4
#define N_CLOSE 6
#define N_EXIT 1
#define N_FCHDIR 133
#define N_FTRUNCATE 93
#define N_FACCESSAT2 439
#define O_DIRECTORY 040000

static long call4(long nr, long p0, long p1, long p2, long p3)
{
    register long r0 __asm__("r0") = nr;
    register long r3 __asm__("r3") = p0;
    register long r4 __asm__("r4") = p1;
    register long r5 __asm__("r5") = p2;
    register long r6 __asm__("r6") = p3;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5), "r"(r6) : "cr0", "memory");
    return r3;
}
#elif defined(__x86_64__)
#define N_OPENAT 257
#define N_MKDIRAT 258
#define N_READ 0
#define N_WRITE 1
#define N_CLOSE 3
#define N_EXIT 60
#define N_FCHDIR 81
#define N_FTRUNCATE 77
#define N_FACCESSAT2 439
#define O_DIRECTORY 0200000

static long call4(long nr, long p0, long p1, long p2, long p3)
{
    register long r10 __asm__("r10") = p3;
    __asm__ volatile("syscall" : "+a"(nr) : "D"(p0), "S"(p1), "d"(p2), "r"(r10) : "rcx", "r11", "memory");
    return nr;
}
#endif

static long run(void)
{
    static const char dir[] = "basic-ppc-dir";
    static const char filename[] = "file";
    static const char content[] = "read";
    if (call4(N_MKDIRAT, -100, (long)dir, 0700, 0))
        return 1;
    long fd = call4(N_OPENAT, -100, (long)dir, O_DIRECTORY, 0);
    if (fd < 0)
        return 2;
    long dfd = fd;
#if !defined(OMIT_FCHDIR)
    if (call4(N_FCHDIR, dfd, 0, 0, 0))
        return 2;
#endif
    if (call4(N_FACCESSAT2, -100, (long)filename, 0, 0) != -2)
        return 3;
    fd = call4(N_OPENAT, -100, (long)filename, 0101, 0600);
    if (fd < 0 || call4(N_WRITE, fd, (long)content, 4, 0) != 4)
        return 4;
    if (call4(N_FACCESSAT2, dfd, (long)filename, 0, 0) || call4(N_CLOSE, dfd, 0, 0, 0))
        return 8;
    if (call4(N_FTRUNCATE, fd, -1, 0, 0) != -22 || call4(N_FTRUNCATE, fd, 2, 0, 0) || call4(N_CLOSE, fd, 0, 0, 0))
        return 5;
    if (call4(N_FACCESSAT2, -100, (long)filename, 0, 0) || call4(N_FACCESSAT2, -100, (long)filename, 0, 0x80000000) != -22)
        return 6;
    fd = call4(N_OPENAT, -100, (long)filename, 0, 0);
    char buf[4];
    if (fd < 0 || call4(N_READ, fd, (long)buf, 4, 0) != 2 || buf[0] != 'r' || buf[1] != 'e' || call4(N_CLOSE, fd, 0, 0, 0))
        return 7;
    return 0;
}

__attribute__((noreturn)) void _start(void)
{
    call4(N_EXIT, run(), 0, 0, 0);
    __builtin_unreachable();
}
