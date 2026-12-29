#if defined(__x86_64__)
enum { read = 0, write = 1, close = 3, exit = 60, geteuid = 107, umount2 = 166, mkdirat = 258, openat = 257 };
static long trap(long nr, long a, long b, long c, long d, long e)
{
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    __asm__ volatile("syscall" : "+a"(nr) : "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8) : "rcx", "r11", "memory");
    return nr;
}
#else
enum { read = 63, write = 64, close = 57, exit = 93, geteuid = 175, umount2 = 39, mkdirat = 34, openat = 56 };
static long trap(long nr, long a, long b, long c, long d, long e)
{
#if defined(__aarch64__)
    register long n __asm__("x8") = nr;
    register long r0 __asm__("x0") = a, r1 __asm__("x1") = b, r2 __asm__("x2") = c;
    register long r3 __asm__("x3") = d, r4 __asm__("x4") = e;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(n), "r"(r1), "r"(r2), "r"(r3), "r"(r4) : "memory");
#elif defined(__riscv) && __riscv_xlen == 64
    register long n __asm__("a7") = nr;
    register long r0 __asm__("a0") = a, r1 __asm__("a1") = b, r2 __asm__("a2") = c;
    register long r3 __asm__("a3") = d, r4 __asm__("a4") = e;
    __asm__ volatile("ecall" : "+r"(r0) : "r"(n), "r"(r1), "r"(r2), "r"(r3), "r"(r4) : "memory");
#else
#error target not supported
#endif
    return r0;
}
#endif

enum { open_tree = 428, move_mount = 429, fsopen = 430, fsconfig = 431, fsmount = 432, fspick = 433,
       mount_setattr = 442, statmount = 457, listmount = 458, CWD = -100, AT_EMPTY = 0x1000,
       O_WRONLY = 1, O_CREAT = 0100, CLOEXEC = 02000000, TREE_CLONE = 1 };

#define CALL(n, a, b, c, d, e) trap(n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e))

typedef unsigned long long u64;
struct mount_req { unsigned int size, fd; u64 id, param, ns; };
struct mount_stat { unsigned int size, opts; u64 mask, reserved[3], id; unsigned char rest[512 - 48]; };
struct attrs { u64 set, clear, propagation, user; };

static int run(void)
{
    if (CALL(geteuid, 0, 0, 0, 0, 0) || CALL(mkdirat, CWD, "first", 0700, 0, 0) ||
        CALL(mkdirat, CWD, "second", 0700, 0, 0))
        return 80;
    long fs = CALL(fsopen, "tmpfs", 1, 0, 0, 0);
    if (fs < 0 || CALL(fsconfig, fs, 1, "mode", "0700", 0) || CALL(fsconfig, fs, 6, 0, 0, 0))
        return 81;
    long tree = CALL(fsmount, fs, 1, 0, 0, 0);
    if (tree < 0 || CALL(close, fs, 0, 0, 0, 0))
        return 82;
    long mark = CALL(openat, tree, "marker", O_CREAT | O_WRONLY, 0600, 0);
    if (mark < 0 || CALL(write, mark, "M", 1, 0, 0) != 1 || CALL(close, mark, 0, 0, 0, 0) ||
        CALL(move_mount, tree, "", CWD, "first", 4) || CALL(close, tree, 0, 0, 0, 0))
        return 83;
    fs = CALL(fspick, CWD, "first", 1, 0, 0);
    if (fs < 0 || CALL(close, fs, 0, 0, 0, 0))
        return 84;
    tree = CALL(open_tree, CWD, "first", TREE_CLONE | CLOEXEC, 0, 0);
    static struct attrs attrs = { .set = 1 };
    if (tree < 0 || CALL(mount_setattr, tree, "", AT_EMPTY, &attrs, sizeof attrs))
        return 85;
    if (CALL(openat, tree, "readonly", O_CREAT | O_WRONLY, 0600, 0) != -30 ||
        CALL(move_mount, tree, "", CWD, "second", 4))
        return 86;
    static struct mount_req req = { .size = sizeof req, .param = 2 };
    req.fd = (unsigned int)tree;
    static struct mount_stat st;
    if (CALL(statmount, &req, &st, sizeof st, 1, 0) || !(st.mask & 2) || !st.id)
        return 87;
    static u64 ids[512];
    req.fd = 0;
    req.id = ~0ull;
    req.param = 0;
    long count = CALL(listmount, &req, ids, sizeof ids / sizeof *ids, 0, 0);
    if (count <= 0 || count > (long)(sizeof ids / sizeof *ids))
        return 88;
    long i = 0;
    while (i < count && ids[i] != st.id)
        ++i;
    if (i == count)
        return 89;
    char byte;
    mark = CALL(openat, tree, "marker", 0, 0, 0);
    if (mark < 0 || CALL(read, mark, &byte, 1, 0, 0) != 1 || byte != 'M' || CALL(close, mark, 0, 0, 0, 0) ||
        CALL(close, tree, 0, 0, 0, 0) || CALL(umount2, "second", 0, 0, 0, 0) || CALL(umount2, "first", 0, 0, 0, 0))
        return 90;
    static const char ok[] = "guest mount ABI: ok\n";
    return CALL(write, 1, ok, sizeof ok - 1, 0, 0) == sizeof ok - 1 ? 0 : 91;
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    CALL(exit, run(), 0, 0, 0, 0);
    __builtin_unreachable();
}
