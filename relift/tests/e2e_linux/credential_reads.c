#if defined(__mips__)
#if _MIPS_SIM == _ABIO32
enum { uid = 4024, euid = 4049, gid = 4047, egid = 4050, resuid = 4186, resgid = 4191, groups = 4080, write_nr = 4004, quit = 4001 };
#elif _MIPS_SIM == _ABIN32
enum { uid = 6100, euid = 6105, gid = 6102, egid = 6106, resuid = 6116, resgid = 6118, groups = 6113, write_nr = 6001, quit = 6058 };
#else
enum { uid = 5100, euid = 5105, gid = 5102, egid = 5106, resuid = 5116, resgid = 5118, groups = 5113, write_nr = 5001, quit = 5058 };
#endif
static long call(long nr, long a, long b, long c)
{
#if _MIPS_SIM == _ABIN32
    register long long v0 __asm__("$2") = nr;
#else
    register long v0 __asm__("$2") = nr;
#endif
    register long a0 __asm__("$4") = a, a1 __asm__("$5") = b, a2 __asm__("$6") = c, err __asm__("$7");
    __asm__ volatile("syscall" : "+r"(v0), "=r"(err) : "r"(a0), "r"(a1), "r"(a2) : "memory");
    return (long)(err ? -v0 : v0);
}
#elif defined(__powerpc__) && !defined(__powerpc64__)
enum { groups = 80, write_nr = 4, quit = 1 };
static long call(long nr, long a, long b, long c)
{
    register long r0 __asm__("r0") = nr, r3 __asm__("r3") = a, r4 __asm__("r4") = b, r5 __asm__("r5") = c;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5) : "memory", "cr0");
    return r3;
}
#elif defined(__riscv)
enum { groups = 158, write_nr = 64, quit = 93 };
static long call(long nr, long a, long b, long c)
{
    register long a0 __asm__("a0") = a, a1 __asm__("a1") = b, a2 __asm__("a2") = c, a7 __asm__("a7") = nr;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a7) : "memory");
    return a0;
}
#elif defined(__x86_64__)
enum { uid = 102, euid = 107, gid = 104, egid = 108, resuid = 118, resgid = 120, groups = 115, write_nr = 1, quit = 60 };
static long call(long nr, long a, long b, long c)
{
    __asm__ volatile("syscall" : "+a"(nr) : "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return nr;
}
#else
#error Unsupported Linux ABI
#endif

_Static_assert(sizeof(unsigned) == 4, "Linux ID records are 32 bits");
#define GUARD 0x5eadb17du

static int print_word(unsigned x)
{
    volatile unsigned char bytes[4];
#if defined(__mips__)
    unsigned shifted;
    __asm__ volatile("sb %1,0(%2)\n\tsrl %0,%1,8\n\tsb %0,1(%2)\n\tsrl %0,%1,16\n\tsb %0,2(%2)\n\tsrl %0,%1,24\n\tsb %0,3(%2)"
                     : "=&r"(shifted) : "r"(x), "r"(bytes) : "memory");
#else
    for (unsigned i = 0; i < 4; ++i)
        bytes[i] = (unsigned char)(x >> (8 * i));
#endif
    return call(write_nr, 1, (long)bytes, sizeof bytes) != sizeof bytes;
}

#if defined(__mips__) || defined(__x86_64__)
static int check_ids(void)
{
    static const int nrs[2][3] = {{resuid, uid, euid}, {resgid, gid, egid}};
    for (int i = 0; i < 2; ++i) {
        unsigned v[4] = {GUARD, GUARD, GUARD, GUARD};
        int nr = nrs[i][0];
        if (call(nr, (long)&v[0], (long)&v[1], (long)&v[2]) || v[3] != GUARD)
            return 20 + i;
        long a = call(nrs[i][1], 1, -1, 7), b = call(nrs[i][2], -7, 1, -1);
        if ((unsigned long)a >= (unsigned long)-4095 || (unsigned long)b >= (unsigned long)-4095 ||
            (unsigned)a != v[0] || (unsigned)b != v[1] || v[2] == GUARD)
            return 22 + i;
        if (print_word(v[0]) || print_word(v[1]) || print_word(v[2]))
            return 24 + i;
        for (int bad = 0; bad < 3; ++bad) {
            unsigned out[4] = {GUARD, GUARD, GUARD, GUARD};
            long ptr[3] = {(long)&out[0], (long)&out[1], (long)&out[2]};
            ptr[bad] = 1;
            if (call(nr, ptr[0], ptr[1], ptr[2]) != -14 || out[3] != GUARD)
                return 26 + 3 * i + bad;
            for (int p = 0; p < 3; ++p)
                if (out[p] != (p < bad ? v[p] : GUARD))
                    return 32 + 3 * i + bad;
        }
        unsigned aliased = GUARD;
        if (call(nr, (long)&aliased, (long)&aliased, (long)&aliased) || aliased != v[2])
            return 38 + i;
    }
    return 0;
}
#endif

static unsigned gids[65537];
static int check_groups(void)
{
    long n = call(groups, 0, 1, 0);
    if (n == -38)
        return 40;
    if (n < 0 || n > 65536 || call(groups, -1, 1, 0) != -22)
        return 41;
    gids[0] = GUARD;
    if (n > 1 && (call(groups, n - 1, (long)gids, 0) != -22 || gids[0] != GUARD))
        return 42;
    if (call(groups, 65536, 1, 0) != (n ? -14 : 0))
        return 43;
    gids[n] = GUARD;
    if (call(groups, n, (long)gids, 0) != n || gids[n] != GUARD)
        return 44;
    if (print_word((unsigned)n))
        return 45;
    for (long i = 0; i < n; ++i)
        if (print_word(gids[i]))
            return 46;
    if (call(groups, 65536, (long)gids, 0) != n || gids[n] != GUARD)
        return 47;
#if __SIZEOF_LONG__ > 4
    if (call(groups, 0x100000000L, 1, 0) != n || call(groups, 0x1ffffffffL, 1, 0) != -22)
        return 48;
#endif
    return 0;
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    int rc = 0;
#if defined(__mips__) || defined(__x86_64__)
    rc = check_ids();
#endif
    if (!rc)
        rc = check_groups();
    call(quit, rc, 0, 0);
    __builtin_unreachable();
}
