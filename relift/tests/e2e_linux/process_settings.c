#if defined(__powerpc__) && !defined(__powerpc64__)
enum { sched_policy = 157, yield = 158, prctl = 171, quit = 234, getprio = 96, setprio = 97, uname = 122,
       sysinfo = 116, rusage = 77, getlim = 190, setlim = 75, legacy_getlim = 76, prlimit = 325,
       getattr = 223, setattr = 222 };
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
enum { sched_policy = 120, yield = 124, priority_max = 125, priority_min = 126, prctl = 167, quit = 94 };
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
enum { sched_policy = 145, yield = 24, priority_max = 146, priority_min = 147, prctl = 157, quit = 231,
       getprio = 140, setprio = 141, uname = 63, sysinfo = 99, rusage = 98, getlim = 97, setlim = 160,
       prlimit = 302, getattr = 204, setattr = 203 };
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

static long four(long nr, long a, long b, long c, long d)
{
    return call(nr, a, b, c, d, 0, 0);
}

static int process_settings(void)
{
    enum { set_name = 15, get_name = 16 };
    char name[17];
    name[16] = 'G';
    static const char requested[] = "more-than-fifteen-letters";
    if (four(prctl, set_name, (long)requested, 0, 0) || four(prctl, get_name, (long)name, 0, 0) ||
        name[15] || name[16] != 'G' || four(prctl, get_name, 1, 0, 0) != -14)
        return 141;
    for (unsigned i = 0; i < 15; i++)
        if (name[i] != requested[i])
            return 142;
    if (four(yield, 0, 0, 0, 0) || four(sched_policy, 0, 0, 0, 0) < 0 || four(sched_policy, -1, 0, 0, 0) != -22)
        return 143;
#if !defined(__powerpc__)
    for (long policy = 0; policy <= 8; policy++) {
        long min = four(priority_min, policy, 0, 0, 0);
        long max = four(priority_max, policy, 0, 0, 0);
#if defined(__x86_64__)
        if (policy == 7 && min == -22 && max == -22)
            continue;
#endif
        int rt = policy == 1 || policy == 2;
        int invalid = policy == 4 || policy == 8;
        if (min != (invalid ? -22 : rt ? 1 : 0) || max != (invalid ? -22 : rt ? 99 : 0))
            return 144;
    }
    if (four(priority_min, -1, 0, 0, 0) != -22 || four(priority_max, -1, 0, 0, 0) != -22 ||
        four(priority_min, 0x40000000, 0, 0, 0) != -22 || four(priority_max, 0x40000000, 0, 0, 0) != -22)
        return 144;
#endif
#if !defined(__riscv)
    long pr = four(getprio, 0, 0, 0, 0);
    if (pr < 1 || pr > 40 || four(getprio, 3, 0, 0, 0) != -22 || four(setprio, 3, 0, 0, 0) != -22 ||
        four(setprio, 0, 0, 20 - pr, 0) || four(getprio, 0, 0, 0, 0) != pr)
        return 145;
    char uts[391];
    uts[390] = 'G';
    if (four(uname, (long)uts, 0, 0, 0) || uts[0] != 'L' || uts[4] != 'x' || uts[5] || !uts[4 * 65] ||
        uts[390] != 'G' || four(uname, 1, 0, 0, 0) != -14)
        return 146;
    struct { long fields[18]; unsigned guard; } usage;
    usage.guard = 0x1234abcd;
    if (four(rusage, 0, (long)&usage, 0, 0) || usage.fields[0] < 0 || usage.fields[1] < 0 || usage.fields[1] >= 1000000 ||
        usage.fields[2] < 0 || usage.fields[3] < 0 || usage.fields[3] >= 1000000 || usage.guard != 0x1234abcd ||
        four(rusage, 50, (long)&usage, 0, 0) != -22)
        return 147;
    union { unsigned char b[120]; long w[15]; } si;
    enum { silen = __SIZEOF_LONG__ == 4 ? 64 : 112 };
    si.b[silen] = 0xa5;
    if (four(sysinfo, (long)&si, 0, 0, 0) || si.w[0] < 0 || !si.w[4] || si.b[silen] != 0xa5 ||
        four(sysinfo, 1, 0, 0, 0) != -14)
        return 148;
    enum { open_files = 7 };
    unsigned long old[3], lower[2];
    unsigned long long wide[3];
    old[2] = 0x1234abcd;
    wide[2] = 0x123456789abcdef0ULL;
    if (four(getlim, open_files, (long)&old, 0, 0) || !old[0] || old[0] > old[1] || old[2] != 0x1234abcd ||
        four(prlimit, 0, open_files, 0, (long)&wide) || wide[0] != old[0] || wide[1] != old[1] || wide[2] != 0x123456789abcdef0ULL)
        return 149;
    lower[0] = old[0] > 16 ? 16 : old[0];
    lower[1] = old[1];
    if (four(setlim, open_files, (long)&lower, 0, 0) || four(prlimit, 0, open_files, 0, (long)&wide) ||
        wide[0] != lower[0] || wide[1] != lower[1] || four(getlim, 1000, (long)&old, 0, 0) != -22)
        return 150;
#if defined(__powerpc__)
    unsigned long legacy[3];
    legacy[2] = 0x1234abcd;
    if (four(legacy_getlim, open_files, (long)&legacy, 0, 0) || legacy[0] != lower[0] ||
        legacy[1] != (lower[1] > 0x7fffffffUL ? 0x7fffffffUL : lower[1]) || legacy[2] != 0x1234abcd)
        return 151;
#endif
    enum { count = 1024 / (8 * sizeof(unsigned long)) };
    unsigned long cpus[count + 1];
    cpus[count] = 0x1234abcd;
    long width = four(getattr, 0, count * sizeof cpus[0], (long)&cpus, 0);
    if (width <= 0 || width > (long)(count * sizeof cpus[0]) || width % sizeof cpus[0] || cpus[count] != 0x1234abcd ||
        four(getattr, 0, 1, (long)&cpus, 0) != -22)
        return 152;
    unsigned any = 0;
    for (long i = 0; i < width / (long)sizeof cpus[0]; i++)
        any |= cpus[i] != 0;
    if (!any || four(setattr, 0, (unsigned long)width, (long)&cpus, 0))
        return 153;
#endif
    return 0;
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    four(quit, process_settings(), 0, 0, 0);
    __builtin_unreachable();
}