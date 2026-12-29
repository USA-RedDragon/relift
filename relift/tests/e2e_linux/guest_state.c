#if defined(__mips__)
#if _MIPS_SIM == _ABIO32
enum { node = 4074, domain = 4121, uname_nr = 4122, persona = 4136, groups = 4081, quit = 4001, wr = 4004 };
#else
#if _MIPS_SIM == _ABIN32
#define BASE 6000
#else
#define BASE 5000
#endif
enum { node = BASE + 165, domain = BASE + 166, uname_nr = BASE + 61, persona = BASE + 132,
       groups = BASE + 114, quit = BASE + 58, wr = BASE + 1 };
#endif
static long call(long nr, long x, long y, long z)
{
    register long v0 __asm__("$2") = nr;
    register long a0 __asm__("$4") = x, a1 __asm__("$5") = y, a2 __asm__("$6") = z, a3 __asm__("$7");
    __asm__ volatile("syscall" : "+r"(v0), "=r"(a3) : "r"(a0), "r"(a1), "r"(a2) : "memory");
    return a3 ? -v0 : v0;
}
#else
enum { node = 170, domain = 171, uname_nr = 63, persona = 135, groups = 116, quit = 60, wr = 1 };
static long call(long nr, long x, long y, long z)
{
    __asm__ volatile("syscall" : "+a"(nr) : "D"(x), "S"(y), "d"(z) : "rcx", "r11", "memory");
    return nr;
}
#endif

static unsigned char uts[6][65], name[64];
static unsigned gids[4] = { 3, 1, 3, ~0u };
static unsigned result[4];

static int check(void)
{
#if defined(__x86_64__)
    if (call(272, 0x04000000, 0, 0))
        return 9;
#endif
    long old = call(persona, -1, 0, 0);
    long changed = old ^ 0x20000;
    if (old < 0 || call(persona, changed, 0, 0) != old || call(persona, -1, 0, 0) != changed ||
        call(persona, old, 0, 0) != changed || call(persona, -1, 0, 0) != old)
        return 10;
    for (long i = 0; i < 64; ++i)
        name[i] = 'a' + (i & 15);
    for (long i = 0; i < 2; ++i) {
        long nr = i ? domain : node;
        unsigned char *field = uts[i ? 5 : 1];
        if (call(nr, (long)name, 64, 0) || call(nr, (long)name, 65, 0) != -22 ||
            call(nr, 1, 3, 0) != -14 || call(uname_nr, (long)uts, 0, 0) || field[64])
            return 11 + i;
        for (long j = 0; j < 64; ++j)
            if (field[j] != name[j])
                return 13 + i;
        if (call(nr, 0, 0, 0) || call(uname_nr, (long)uts, 0, 0) || field[0] ||
            call(nr, (long)name + i, 5, 0))
            return 15 + i;
    }
    if (call(uname_nr, (long)uts, 0, 0) || call(wr, 1, (long)uts[1], 65) != 65 ||
        call(wr, 1, (long)uts[5], 65) != 65)
        return 17;
    if (call(groups, 3, (long)gids, 0) || call(groups, 4, (long)gids, 0) != -22 ||
        call(groups, 1, 1, 0) != -14 || call(groups, 65537, 0, 0) != -22)
        return 18;
    if (call(groups - 1, 0, 0, 0) != 3 || call(groups - 1, 2, (long)result, 0) != -22 ||
        call(groups - 1, 4, (long)result, 0) != 3 || result[0] != 1 || result[1] != 3 ||
        result[2] != 3 || result[3] || call(groups, 0, 0, 0) || call(groups - 1, 0, 0, 0))
        return 19;
    return 0;
}

__attribute__((noreturn)) void _start(void)
{
    call(quit, check(), 0, 0);
    __builtin_unreachable();
}
