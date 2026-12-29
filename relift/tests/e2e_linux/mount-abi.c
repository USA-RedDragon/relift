#if defined(__x86_64__)
enum { read = 0, write = 1, close = 3, exit = 60, geteuid = 107, umount2 = 166, mkdirat = 258, openat = 257 };
static long trap(long nr, long a, long b, long c, long d, long e)
{
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    __asm__ volatile("syscall" : "+a"(nr) : "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8) : "rcx", "r11", "memory");
    return nr;
}
#elif defined(__mips__)
#ifndef MOUNT_BASE
#define MOUNT_BASE 4000
#endif
#if MOUNT_BASE == 4000
enum { read = 4003, write = 4004, close = 4006, exit = 4001, geteuid = 4049,
       umount2 = 4052, mkdirat = 4289, openat = 4288 };
#elif MOUNT_BASE == 6000
enum { read = 6000, write = 6001, close = 6003, exit = 6058, geteuid = 6105,
       umount2 = 6161, mkdirat = 6252, openat = 6251 };
#else
enum { read = 5000, write = 5001, close = 5003, exit = 5058, geteuid = 5105,
       umount2 = 5161, mkdirat = 5248, openat = 5247 };
#endif
extern long mount_trap(long nr, long a, long b, long c, long d, long e);
#define trap mount_trap
__asm__(".set push\n.set noreorder\n.text\n.globl mount_trap\n.type mount_trap,@function\n"
        "mount_trap:\n move $2,$4\n move $4,$5\n move $5,$6\n move $6,$7\n"
#if MOUNT_BASE == 4000
        "lw $7,16($sp)\n lw $8,20($sp)\n sw $8,16($sp)\n syscall\n"
#else
        "move $7,$8\n move $8,$9\n syscall\n"
#endif
        "beqz $7,1f\n nop\n subu $2,$zero,$2\n1: jr $ra\n nop\n"
        ".size mount_trap,.-mount_trap\n.set pop\n");
#elif defined(__i386__) || defined(__arm__) || defined(__powerpc__)
#if defined(__i386__)
enum { openat = 295, mkdirat = 296 };
#elif defined(__arm__)
enum { openat = 322, mkdirat = 323 };
#else
enum { openat = 286, mkdirat = 287 };
#endif
enum { read = 3, write = 4, close = 6, exit = 1, geteuid = 49, umount2 = 52 };
static long trap(long nr, long a, long b, long c, long d, long e)
{
#if defined(__i386__)
    __asm__ volatile("int $0x80" : "+a"(nr) : "b"(a), "c"(b), "d"(c), "S"(d), "D"(e) : "memory", "cc");
    return nr;
#elif defined(__arm__)
    register long n __asm__("r7") = nr;
    register long r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d, r4 __asm__("r4") = e;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(n), "r"(r1), "r"(r2), "r"(r3), "r"(r4) : "memory", "cc");
    return r0;
#else
    register long n __asm__("r0") = nr;
    register long r3 __asm__("r3") = a, r4 __asm__("r4") = b, r5 __asm__("r5") = c;
    register long r6 __asm__("r6") = d, r7 __asm__("r7") = e;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(n) : "r"(r4), "r"(r5), "r"(r6), "r"(r7) : "cr0", "memory");
    return r3;
#endif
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

#if defined(__mips__)
enum { O_CREAT = 0x100 };
#else
enum { MOUNT_BASE = 0, O_CREAT = 0100 };
#endif
enum { open_tree = MOUNT_BASE + 428, move_mount = MOUNT_BASE + 429, fsopen = MOUNT_BASE + 430,
       fsconfig = MOUNT_BASE + 431, fsmount = MOUNT_BASE + 432, fspick = MOUNT_BASE + 433,
       mount_setattr = MOUNT_BASE + 442, statmount = MOUNT_BASE + 457, listmount = MOUNT_BASE + 458,
       CWD = -100, AT_EMPTY = 0x1000, O_WRONLY = 1, CLOEXEC = 02000000, TREE_CLONE = 1 };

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

#if defined(__x86_64__) || defined(__i386__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    CALL(exit, run(), 0, 0, 0, 0);
    __builtin_unreachable();
}
