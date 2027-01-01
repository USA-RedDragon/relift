#if defined(__powerpc__) && !defined(__powerpc64__)
enum { set_groups = 81, fs_u = 138, fs_g = 139, get_caps = 183, set_caps = 184, tid = 207 };
enum { set_u = 23, set_g = 46, re_u = 70, re_g = 71, res_u = 164, res_g = 169,
       read_u = 165, read_g = 170, groups = 80, output = 4, quit = 1 };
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
enum { set_groups = 159, fs_u = 151, fs_g = 152, get_caps = 90, set_caps = 91, tid = 178 };
enum { set_u = 146, set_g = 144, re_u = 145, re_g = 143, res_u = 147, res_g = 149,
       read_u = 148, read_g = 150, groups = 158, output = 64, quit = 93 };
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
enum { set_groups = 116, fs_u = 122, fs_g = 123, get_caps = 125, set_caps = 126, tid = 186 };
enum { set_u = 105, set_g = 106, re_u = 113, re_g = 114, res_u = 117, res_g = 119,
       read_u = 118, read_g = 120, groups = 115, output = 1, quit = 60 };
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

static unsigned ids[6], list[65536], copy[65536];

static int read_ids(unsigned *v)
{
    return call(read_u, (long)v, (long)(v + 1), (long)(v + 2), 0, 0, 0) ||
           call(read_g, (long)(v + 3), (long)(v + 4), (long)(v + 5), 0, 0, 0);
}

static int emit(unsigned x)
{
    unsigned char b[4];
    for (unsigned i = 0; i < 4; ++i)
        b[i] = x >> (8 * i);
    return call(output, 1, (long)b, 4, 0, 0, 0) != 4;
}

static int check_extra(long count)
{
    enum { v1 = 0x19980330u, v2 = 0x20071026u, v3 = 0x20080522u };
    unsigned missing = 0;
    for (int g = 0; g < 2; ++g) {
        const long nr = g ? fs_g : fs_u, id = ids[g * 3];
        const long cases[] = { -1, (long)0xffffffffu, id, (long)(0x100000000ULL | (unsigned)id), id == 1 ? 2 : 1, -1 };
        for (unsigned k = 0; k < sizeof cases / sizeof cases[0]; ++k) {
            long r = call(nr, cases[k], 0, 0, 0, 0, 0);
            if (r == -38)
                missing |= 1u << g;
            if (emit(r))
                return 31;
        }
    }
    const long sets[][2] = { { count, (long)list }, { 0, 0 }, { 1, 1 }, { -1, 1 }, { 65537, 1 } };
    for (unsigned i = 0; i < sizeof sets / sizeof sets[0]; ++i) {
        long r = call(set_groups, sets[i][0], sets[i][1], 0, 0, 0, 0);
        if (r == -38)
            missing |= 4;
        if (emit(r) || call(groups, 65536, (long)copy, 0, 0, 0, 0) != count)
            return 32;
        for (long j = 0; j < count; ++j)
            if (copy[j] != list[j])
                return 33;
    }
    unsigned self = call(tid, 0, 0, 0, 0, 0, 0);
    unsigned header[2], data[8];
    long h = (long)header, p = (long)(data + 1);
    const long caps[][5] = {
        { get_caps, v1, 0, h, p }, { get_caps, v2, self, h, p }, { get_caps, v3, 0, h, p },
        { get_caps, 0, 0, h, 0 }, { get_caps, 0, 0, h, p }, { get_caps, v3, -1, h, p },
        { get_caps, v3, 0, 1, p }, { get_caps, v3, 0, h, 1 }, { get_caps, v3, 0, h, 0 },
        { get_caps, v3, 2000000000, h, p },
        { set_caps, v1, 0, h, p }, { set_caps, v2, self, h, p }, { set_caps, v3, 0, h, p },
        { set_caps, 0, 0, h, p }, { set_caps, v3, -1, h, p }, { set_caps, v3, 0, h, 1 },
        { set_caps, v3, 0, 1, p }, { set_caps, v3, 0, h, 0 }, { get_caps, v3, self, h, p },
    };
    for (unsigned i = 0; i < sizeof caps / sizeof caps[0]; ++i) {
        const long *a = caps[i];
        header[0] = a[1];
        header[1] = a[2];
        data[0] = data[7] = 0xdefacedu;
        for (int j = 1; j <= 6; ++j)
            data[j] = a[0] == get_caps ? 0x456789abu : 0;
        long r = call(a[0], a[3], a[4], 0, 0, 0, 0);
        if (r == -38)
            missing |= a[0] == get_caps ? 8 : 16;
        if (header[1] != (unsigned)a[2] || emit(r) || emit(header[0]))
            return 34;
        for (int j = 0; j < 8; ++j)
            if (emit(data[j]))
                return 35;
    }
    return missing ? 64 + missing : 0;
}

static int run(void)
{
    unsigned header[2] = { 0x20080522u, 0 }, caps[6];
    if (call(get_caps, (long)header, (long)caps, 0, 0, 0, 0) || caps[0] || caps[1] || caps[3] || caps[4])
        return 11;
    if (emit(caps[2]) || emit(caps[5]))
        return 11;
    if (caps[2] || caps[5]) {
        unsigned empty[6] = { 0 };
        if (call(set_caps, (long)header, (long)empty, 0, 0, 0, 0) ||
            call(get_caps, (long)header, (long)caps, 0, 0, 0, 0) ||
            caps[0] || caps[1] || caps[2] || caps[3] || caps[4] || caps[5])
            return 11;
    }
    if (read_ids(ids) || !ids[0] || ids[0] != ids[1] || ids[0] != ids[2] || ids[3] != ids[4] || ids[3] != ids[5])
        return 12;
    long n = call(groups, 65536, (long)list, 0, 0, 0, 0);
    if (n < 0 || n > 65536 || emit(n))
        return 13;
    for (long i = 0; i < n; ++i)
        if (emit(list[i]))
            return 14;
    unsigned missing = 0;
    for (int g = 0; g < 2; ++g) {
        const long one = g ? set_g : set_u, two = g ? re_g : re_u, three = g ? res_g : res_u;
        const long self = ids[g * 3], other = self == 1 ? 2 : 1;
        const long keep = (long)0xffffffffu;
        const long wide = (long)(0x1234567800000000ULL | (unsigned)self);
        const long cases[][4] = {
            { one, self, 0, 0 }, { one, wide, 0, 0 }, { one, keep, 0, 0 }, { one, other, 0, 0 },
            { two, -1, -1, 0 }, { two, wide, keep, 0 }, { two, keep, self, 0 }, { two, self, self, 0 },
            { two, self, other, 0 }, { two, other, self, 0 },
            { three, keep, keep, keep }, { three, wide, -1, -1 }, { three, -1, self, -1 },
            { three, -1, -1, wide }, { three, self, self, self }, { three, other, self, self },
            { three, self, other, self }, { three, self, self, other },
        };
        for (unsigned k = 0; k < sizeof cases / sizeof cases[0]; ++k) {
            const long *a = cases[k];
            long rc = call(a[0], a[1], a[2], a[3], 0, 0, 0);
            if (rc == -38)
                missing |= 1u << (3 * g + (a[0] == one ? 0 : a[0] == two ? 1 : 2));
            unsigned after[6];
            if (emit(rc) || read_ids(after) || call(groups, 65536, (long)copy, 0, 0, 0, 0) != n)
                return 22;
            for (unsigned i = 0; i < 6; ++i)
                if (after[i] != ids[i] || emit(after[i]))
                    return 23;
            for (long i = 0; i < n; ++i)
                if (copy[i] != list[i])
                    return 24;
        }
    }
    return missing ? 64 + missing : check_extra(n);
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    call(quit, run(), 0, 0, 0, 0, 0);
    __builtin_unreachable();
}
