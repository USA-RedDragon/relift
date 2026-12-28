#if defined(__riscv)
enum { bind = 235, get = 236, set = 237, migrate = 238, move = 239, map = 222, unmap = 215, quit = 93 };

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
#elif defined(__powerpc__) && !defined(__powerpc64__)
enum { bind = 259, get = 260, set = 261, migrate = 258, move = 301, map = 192, unmap = 91, quit = 1 };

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
#elif defined(__x86_64__)
enum { bind = 237, get = 239, set = 238, migrate = 256, move = 279, map = 9, unmap = 11, quit = 60 };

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

enum { home = 450, unavailable = 169, policy_bind = 2, policy_default = 0, mems_allowed = 4, query_addr = 2 };

static long check(void)
{
    struct { unsigned long words[2], guard; } mask = {{~0UL, ~0UL}, 0x7fae31UL};
    const long maxnode = sizeof mask.words * 8;
    long rc = call(get, 0, (long)mask.words, maxnode, 0, mems_allowed, 0);
#if defined(__x86_64__)
    if (rc == -1 || rc == -38)
        return unavailable;
#else
    unsigned absent = (rc == -38) |
        ((call(bind, 1, 4096, policy_default, 0, 0, 0) == -38) << 1) |
        ((call(set, -1, 0, 0, 0, 0, 0) == -38) << 2) |
        ((call(migrate, 0, maxnode, 1, 1, 0, 0) == -38) << 3) |
        ((call(move, 0, 1, 1, 0, 1, 0) == -38) << 4) |
        ((call(home, 1, 4096, 0, 0, 0, 0) == -38) << 5);
    if (absent)
        return 64 + absent;
    if (mask.words[0] != 1 || mask.words[1])
        return 171;
#endif
    if (rc || !mask.words[0] || mask.guard != 0x7fae31UL)
        return 170;
    unsigned long node_bit = mask.words[0] & (0UL - mask.words[0]);
    unsigned long selected[2] = {node_bit, 0};
    if (call(get, 0, (long)mask.words, maxnode, 0, 8, 0) != -22 ||
        call(set, -1, (long)selected, maxnode, 0, 0, 0) != -22)
        return 172;
    if (call(set, policy_bind, (long)selected, maxnode, 0, 0, 0))
        return 173;
    struct { int value, guard; } mode = {-1, 0x12345678};
    mask.words[0] = mask.words[1] = ~0UL;
    if (call(get, (long)&mode.value, (long)mask.words, maxnode, 0, 0, 0) ||
        mode.value != policy_bind || mode.guard != 0x12345678 || mask.words[0] != node_bit ||
        mask.words[1] || mask.guard != 0x7fae31UL || call(set, policy_default, 0, 0, 0, 0, 0))
        return 174;
    long addr = call(map, 0, 4096, 3, 0x22, -1, 0);
    if ((unsigned long)addr >= (unsigned long)-4095)
        return 175;
    if (call(bind, addr, 4096, policy_bind, (long)selected, maxnode, 0))
        return 176;
    mode.value = -1;
    if (call(get, (long)&mode.value, (long)mask.words, maxnode, addr, query_addr, 0) ||
        mode.value != policy_bind || mode.guard != 0x12345678 || mask.words[0] != node_bit)
        return 177;
    unsigned long node = 0;
    for (unsigned long bit = node_bit; bit > 1; bit >>= 1)
        ++node;
    rc = call(home, addr, 4096, node, 0, 0, 0);
#if defined(__x86_64__)
    if (rc && rc != -1 && rc != -38 && rc != -95)
#else
    if (rc)
#endif
        return 178;
    *(volatile char *)addr = 'n';
    long pages[] = {addr, 0};
    int status[] = {-8192, -8192, 0x12345678};
    rc = call(move, 0, 2, (long)pages, 0, (long)status, 0);
#if defined(__x86_64__)
    if ((rc == 0 && (status[0] != (int)node || status[1] != -14)) || (rc && rc != -1 && rc != -38))
#else
    int nodes[] = {0, 0};
    if (rc || status[0] || status[1] != -14 || call(move, 0, 1, (long)pages, (long)nodes, (long)status, 2) ||
        status[0] || status[1] != -14)
#endif
        return 179;
    if (status[2] != 0x12345678)
        return 179;
    rc = call(migrate, 0, maxnode, (long)selected, (long)selected, 0, 0);
#if defined(__x86_64__)
    if (rc < 0 && rc != -1 && rc != -38)
#else
    if (rc)
#endif
        return 180;
    return call(unmap, addr, 4096, 0, 0, 0, 0) ? 181 : 0;
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    call(quit, check(), 0, 0, 0, 0, 0);
    __builtin_unreachable();
}
