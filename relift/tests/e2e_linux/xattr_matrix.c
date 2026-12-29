#if defined(__mips__)
#if _MIPS_SIM == _ABIO32
enum { first = 4224, openat = 4288, symlinkat = 4297, pipe2 = 4328, write_nr = 4004, quit = 4001 };
#elif _MIPS_SIM == _ABIN32
enum { first = 6180, openat = 6251, symlinkat = 6260, pipe2 = 6291, write_nr = 6001, quit = 6058 };
#else
enum { first = 5180, openat = 5247, symlinkat = 5256, pipe2 = 5287, write_nr = 5001, quit = 5058 };
#endif
static long call(long nr, long a, long b, long c, long d, long e, long f)
{
    register long v0 __asm__("$2") = nr;
    register long a0 __asm__("$4") = a, a1 __asm__("$5") = b, a2 __asm__("$6") = c, a3 __asm__("$7") = d;
#if _MIPS_SIM == _ABIO32
    __asm__ volatile("addiu $sp,$sp,-32\n\tsw %5,16($sp)\n\tsw %6,20($sp)\n\tsyscall\n\taddiu $sp,$sp,32"
                     : "+r"(v0), "+r"(a3) : "r"(a0), "r"(a1), "r"(a2), "r"(e), "r"(f) : "memory");
#else
    register long a4 __asm__("$8") = e, a5 __asm__("$9") = f;
    __asm__ volatile("syscall" : "+r"(v0), "+r"(a3) : "r"(a0), "r"(a1), "r"(a2), "r"(a4), "r"(a5) : "memory");
#endif
    return a3 ? -v0 : v0;
}
#elif defined(__riscv)
enum { first = 5, openat = 56, symlinkat = 36, pipe2 = 59, write_nr = 64, quit = 93 };
static long call(long nr, long a, long b, long c, long d, long e, long f)
{
    register long a0 __asm__("a0") = a, a1 __asm__("a1") = b, a2 __asm__("a2") = c;
    register long a3 __asm__("a3") = d, a7 __asm__("a7") = nr;
    register long a4 __asm__("a4") = e, a5 __asm__("a5") = f;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5), "r"(a7) : "memory");
    return a0;
}
#elif defined(__x86_64__)
enum { first = 188, openat = 257, symlinkat = 266, pipe2 = 293, write_nr = 1, quit = 60 };
static long call(long nr, long a, long b, long c, long d, long e, long f)
{
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e, r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "+a"(nr) : "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return nr;
}
#else
#error Unsupported Linux ABI
#endif

#if defined(__mips__)
enum { create = 0x502, unsupported = 122, forms = 3 };
#else
enum { create = 0xc2, unsupported = 95, forms = 4 };
#endif

static unsigned char results[128];
static long used;
static int pipes[2];
static const char key[] = "user.relift", file[] = "target", link[] = "alias";
static char buf[4096];
static long fd, dir;

static void record(long rc)
{
    results[used++] = rc == -unsupported ? 95 : (unsigned char)-rc;
}

static long attr(int form, int op, long target, const char *name, char *value, unsigned long size, unsigned long flags)
{
    if (form < 3) {
        long nr = first + op * 3 + form;
        if (op == 2)
            return call(nr, target, (long)value, size, 0, 0, 0);
        return call(nr, target, (long)name, (long)value, size, flags, 0);
    }
    long at = form == 4 ? 0x100 : form == 5 ? 0x1000 : 0;
    long root = form == 5 ? target : dir, path = form == 5 ? (long)"" : target;
    if (op == 2)
        return call(465, root, path, at, (long)value, size, 0);
    if (op == 3)
        return call(466, root, path, at, (long)name, 0, 0);
    struct { unsigned long long ptr; unsigned size, flags; } args = { (unsigned long)value, size, flags };
    return call(463 + op, root, path, at, (long)name, (long)&args, sizeof args);
}

static int has_key(long n)
{
    for (long at = 0; at < n;) {
        long i = 0;
        while (at + i < n && i < (long)sizeof key && buf[at + i] == key[i])
            ++i;
        if (i == sizeof key)
            return 1;
        while (at < n && buf[at++]) {}
    }
    return 0;
}

static int check_form(int f)
{
    long target = f == 2 ? fd : f == 1 ? (long)file : (long)link;
    if (attr(f, 0, target, key, "abc", 3, 2) != -61 || attr(f, 0, target, key, "abc", 3, 1) ||
        attr(f, 0, target, key, "bad", 3, 1) != -17 || attr(f, 0, target, key, "xyz", 3, 2))
        return 1;
    buf[0] = 'Q';
    if (attr(f, 1, target, key, 0, 0, 0) != 3 || attr(f, 1, target, key, buf, 2, 0) != -34 || buf[0] != 'Q')
        return 2;
    buf[3] = 'Q';
    if (attr(f, 1, target, key, buf, 3, 0) != 3 || buf[0] != 'x' || buf[1] != 'y' || buf[2] != 'z' || buf[3] != 'Q')
        return 3;
    long n = attr(f, 2, target, 0, 0, 0, 0);
    if (n < (long)sizeof key || n >= (long)sizeof buf || attr(f, 2, target, 0, buf, 1, 0) != -34 || buf[0] != 'x')
        return 4;
    buf[n] = 'Q';
    if (attr(f, 2, target, 0, buf, n, 0) != n || buf[n] != 'Q' || !has_key(n))
        return 5;
    if (f == 1 || f == 3) {
        int l = f == 1 ? 1 : 4;
        if (attr(l, 1, (long)link, key, buf, 3, 0) != -61 || attr(l, 0, (long)link, key, "bad", 3, 0) != -1 ||
            attr(l, 3, (long)link, key, 0, 0, 0) != -1)
            return 6;
        n = attr(l, 2, (long)link, 0, buf, sizeof buf, 0);
        if (n < 0 || has_key(n))
            return 7;
    }
    if (f == 3 && attr(5, 1, fd, key, buf, 3, 0) != 3)
        return 8;
    static const char *const names[] = { "trusted.relift", "security.relift", "system.relift" };
    for (long i = 0; i < 3; ++i) {
        record(attr(f, 0, target, names[i], "v", 1, 1));
        record(attr(f, 1, target, names[i], buf, sizeof buf, 0));
        record(attr(f, 3, target, names[i], 0, 0, 0));
    }
    if (attr(f, 3, target, key, 0, 0, 0) || attr(f, 1, target, key, 0, 0, 0) != -61)
        return 9;
    return 0;
}

static int check(void)
{
    dir = call(openat, -100, (long)".", 0, 0, 0, 0);
    fd = call(openat, -100, (long)file, create, 0600, 0, 0);
    if (dir < 0 || fd < 0 || call(symlinkat, (long)file, -100, (long)link, 0, 0, 0) || call(pipe2, (long)pipes, 0, 0, 0, 0, 0))
        return 10;
    if (attr(2, 1, pipes[0], "system.relift", buf, 1, 0) != -unsupported ||
        attr(2, 1, pipes[0], key, buf, 1, 0) != -61 || attr(2, 0, pipes[0], key, "v", 1, 0) != -1 ||
        attr(2, 2, pipes[0], 0, 0, 0, 0) != 0)
        return 11;
    for (int f = 0; f < forms; ++f) {
        int rc = check_form(f);
        if (rc)
            return 20 + 10 * f + rc;
    }
    return call(write_nr, 1, (long)results, used, 0, 0, 0) == used ? 0 : 12;
}

__attribute__((noreturn)) void _start(void)
{
    call(quit, check(), 0, 0, 0, 0, 0);
    __builtin_unreachable();
}
