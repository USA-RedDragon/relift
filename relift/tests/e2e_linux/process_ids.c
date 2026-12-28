#if defined(__powerpc__) && !defined(__powerpc64__)
enum { pid = 20, ppid = 64, tid = 207, uid = 24, euid = 49, gid = 47, egid = 50,
       resuid = 165, resgid = 170, pgid = 132, sid = 147, quit = 234 };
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
enum { pid = 172, ppid = 173, tid = 178, uid = 174, euid = 175, gid = 176, egid = 177,
       resuid = 148, resgid = 150, quit = 94 };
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
enum { pid = 39, ppid = 110, tid = 186, uid = 102, euid = 107, gid = 104, egid = 108,
       resuid = 118, resgid = 120, pgid = 121, sid = 124, quit = 231 };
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

static long one(long nr, long a)
{
    return call(nr, a, 0, 0, 0, 0, 0);
}

static int identity(void)
{
    long me = one(pid, 0), thread = one(tid, 0), parent = one(ppid, 0);
    if (me <= 0 || thread != me || parent <= 0 || parent == me)
        return 60;
#if !defined(__riscv)
    long group = one(pgid, 0), session = one(sid, 0);
    if (group <= 0 || session <= 0 || one(pgid, me) != group || one(sid, me) != session)
        return 61;
#endif
    static const int calls[2][3] = {{resuid, uid, euid}, {resgid, gid, egid}};
    for (int i = 0; i < 2; i++) {
        unsigned v[4] = {~0u, ~0u, ~0u, 0x12345678};
        long nr = calls[i][0];
        if (call(nr, (long)&v[0], (long)&v[1], (long)&v[2], 0, 0, 0) || v[3] != 0x12345678)
            return 62 + i;
        if (v[0] != (unsigned)call(calls[i][1], -1, 2, 3, 4, 5, 6) ||
            v[1] != (unsigned)call(calls[i][2], 6, 5, 4, 3, 2, -1) || v[2] == ~0u)
            return 64 + i;
#if defined(IDENTITY_EXPECTED)
        static const unsigned expected[2][3] = IDENTITY_EXPECTED;
        for (int j = 0; j < 3; j++)
            if (v[j] != expected[i][j])
                return 69 + i;
#endif
        unsigned shared = ~0u;
        if (call(nr, (long)&shared, (long)&shared, (long)&shared, 0, 0, 0) || shared != v[2])
            return 71 + i;
        for (int fail = 0; fail < 3; fail++) {
            unsigned out[4] = {~0u, ~0u, ~0u, 0x89abcdef};
            if (call(nr, fail == 0 ? 0 : (long)&out[0], fail == 1 ? 1 : (long)&out[1],
                     fail == 2 ? 1 : (long)&out[2], 0, 0, 0) != -14 || out[3] != 0x89abcdef)
                return 66 + i;
            for (int j = 0; j < 3; j++)
                if (out[j] != (j < fail ? v[j] : ~0u))
                    return 73 + i;
        }
    }
    return 0;
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    one(quit, identity());
    __builtin_unreachable();
}
