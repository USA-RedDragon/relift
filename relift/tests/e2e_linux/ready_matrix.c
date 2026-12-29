#if defined(__mips__)
#if _MIPS_SIM == _ABIO32
enum {
    rd = 4003, wr = 4004, openat = 4288, quit = 4001, ep_old = 4248,
    ep_new = 4326, ctl = 4249, old_wait = 4250, pw = 4313, pw2 = 4441,
    counter_old = 4319, counter = 4325, notify_old = 4284, notify = 4329, add = 4285,
    rm = 4286, select_nr = 4142, ps = 4301, ps64 = 4413, pp = 4302,
    pp64 = 4414, poll_nr = 4188, mask_nr = 4195, send = 4037, pid = 4020,
    action_nr = 4194, pipe_nr = 4328,
};
#elif _MIPS_SIM == _ABIN32
enum {
    rd = 6000, wr = 6001, openat = 6251, quit = 6058, ep_old = 6207,
    ep_new = 6289, ctl = 6208, old_wait = 6209, pw = 6276, pw2 = 6441,
    counter_old = 6282, counter = 6288, notify_old = 6247, notify = 6292, add = 6248,
    rm = 6249, select_nr = 6022, ps = 6264, ps64 = 6413, pp = 6265,
    pp64 = 6414, poll_nr = 6007, mask_nr = 6014, send = 6060, pid = 6038,
    action_nr = 6013, pipe_nr = 6291,
};
#else
enum {
    rd = 5000, wr = 5001, openat = 5247, quit = 5058, ep_old = 5207,
    ep_new = 5285, ctl = 5208, old_wait = 5209, pw = 5272, pw2 = 5441,
    counter_old = 5278, counter = 5284, notify_old = 5243, notify = 5288, add = 5244,
    rm = 5245, select_nr = 5022, ps = 5260, ps64 = -1, pp = 5261,
    pp64 = -1, poll_nr = 5007, mask_nr = 5014, send = 5060, pid = 5038,
    action_nr = 5013, pipe_nr = 5287,
};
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
#elif defined(__powerpc__)
enum {
    rd = 3, wr = 4, openat = 286, quit = 1, ep_old = 236,
    ep_new = 315, ctl = 237, old_wait = 238, pw = 303, pw2 = 441,
    counter_old = 307, counter = 314, notify_old = 275, notify = 318, add = 276,
    rm = 277, select_nr = 142, ps = 280, ps64 = 413, pp = 281,
    pp64 = 414, poll_nr = 167, mask_nr = 174, send = 37, pid = 20,
    action_nr = 173, pipe_nr = 317,
};
static long call(long nr, long a, long b, long c, long d, long e, long f)
{
    register long r0 __asm__("r0") = nr, r3 __asm__("r3") = a, r4 __asm__("r4") = b;
    register long r5 __asm__("r5") = c, r6 __asm__("r6") = d;
    register long r7 __asm__("r7") = e, r8 __asm__("r8") = f;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5), "r"(r6), "r"(r7), "r"(r8) : "memory", "cr0");
    return r3;
}
#elif defined(__riscv)
#if __riscv_xlen == 32
enum {
    rd = 63, wr = 64, openat = 56, quit = 93, ep_old = -1,
    ep_new = 20, ctl = 21, old_wait = -1, pw = 22, pw2 = 441,
    counter_old = -1, counter = 19, notify_old = -1, notify = 26, add = 27,
    rm = 28, select_nr = -1, ps = -1, ps64 = 413, pp = -1,
    pp64 = 414, poll_nr = -1, mask_nr = 135, send = 129, pid = 172,
    action_nr = 134, pipe_nr = 59,
};
#else
enum {
    rd = 63, wr = 64, openat = 56, quit = 93, ep_old = -1,
    ep_new = 20, ctl = 21, old_wait = -1, pw = 22, pw2 = 441,
    counter_old = -1, counter = 19, notify_old = -1, notify = 26, add = 27,
    rm = 28, select_nr = -1, ps = 72, ps64 = -1, pp = 73,
    pp64 = -1, poll_nr = -1, mask_nr = 135, send = 129, pid = 172,
    action_nr = 134, pipe_nr = 59,
};
#endif
static long call(long nr, long a, long b, long c, long d, long e, long f)
{
    register long a0 __asm__("a0") = a, a1 __asm__("a1") = b, a2 __asm__("a2") = c;
    register long a3 __asm__("a3") = d, a7 __asm__("a7") = nr;
    register long a4 __asm__("a4") = e, a5 __asm__("a5") = f;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5), "r"(a7) : "memory");
    return a0;
}
#elif defined(__x86_64__)
enum {
    rd = 0, wr = 1, openat = 257, quit = 60, ep_old = 213,
    ep_new = 291, ctl = 233, old_wait = 232, pw = 281, pw2 = 441,
    counter_old = 284, counter = 290, notify_old = 253, notify = 294, add = 254,
    rm = 255, select_nr = -1, ps = 270, ps64 = -1, pp = 271,
    pp64 = -1, poll_nr = 7, mask_nr = 14, send = 62, pid = 39,
    action_nr = 13, pipe_nr = 293,
};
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
enum { nb = 128, create = 0x502, bytes = 16, block = 1, usr = 16 };
#else
enum { nb = 2048, create = 0xc2, bytes = 8, block = 0, usr = 10 };
#endif

#if defined(__x86_64__)
struct __attribute__((packed)) event {
#else
struct event {
#endif
    unsigned flags;
    unsigned long long token;
};

static struct event input, output[2];
static unsigned long blocked[bytes / sizeof(long)], empty[bytes / sizeof(long)], saved[bytes / sizeof(long)];
static unsigned long action[8];
static volatile long caught;
static long ep, fd;
static int pair[2];
static unsigned long long value;

#if defined(__x86_64__)
__attribute__((naked)) static void restore(void)
{
    __asm__ volatile("mov $15, %rax; syscall");
}
#endif

static void receive(long sig)
{
    caught = sig;
}

static int events(void)
{
    if (ep_old >= 0 && (call(ep_old, 0, 0, 0, 0, 0, 0) != -22 || call(ep_old, 1, 0, 0, 0, 0, 0) < 0))
        return 1;
    if (counter_old >= 0) {
        long old = call(counter_old, 9, 0, 0, 0, 0, 0);
        if (old < 0 || call(rd, old, (long)&value, 8, 0, 0, 0) != 8 || value != 9)
            return 2;
    }
    ep = call(ep_new, 0x80000, 0, 0, 0, 0, 0);
    fd = call(counter, 0, 0x80001 | nb, 0, 0, 0, 0);
    if (ep < 0 || fd < 0 || call(rd, fd, (long)&value, 8, 0, 0, 0) != -11)
        return 3;
    input.flags = 0x80000001u;
    input.token = 0x1020304050607080ull;
    output[1].flags = 93;
    if (call(ctl, ep, 1, fd, (long)&input, 0, 0) || call(ctl, ep, 1, fd, (long)&input, 0, 0) != -17)
        return 4;
    value = 2;
    if (call(wr, fd, (long)&value, 8, 0, 0, 0) != 8 || call(pw, ep, (long)output, 1, 100, 0, 0) != 1 ||
        output[0].flags != 1 || output[0].token != input.token || output[1].flags != 93 ||
        call(pw, ep, (long)output, 1, 0, 0, 0))
        return 5;
    if (call(rd, fd, (long)&value, 8, 0, 0, 0) != 8 || value != 1)
        return 6;
    input.flags = 0x40000001;
    for (long i = 0; i < 2; ++i) {
        long nr = old_wait < 0 ? pw : old_wait;
        if (call(ctl, ep, 3, fd, (long)&input, 0, 0) || call(nr, ep, (long)output, 1, 100, 0, 0) != 1 ||
            call(nr, ep, (long)output, 1, 0, 0, 0))
            return 7;
    }
    if (call(ctl, ep, 2, fd, 0, 0, 0) || call(ctl, ep, 2, fd, 0, 0, 0) != -2)
        return 8;
    fd = call(counter, 0, nb, 0, 0, 0, 0);
    value = ~1ull;
    if (fd < 0 || call(wr, fd, (long)&value, 8, 0, 0, 0) != 8)
        return 9;
    value = 1;
    if (call(wr, fd, (long)&value, 8, 0, 0, 0) != -11 || call(rd, fd, (long)&value, 8, 0, 0, 0) != 8 || value != ~1ull)
        return 10;
    value = ~0ull;
    if (call(wr, fd, (long)&value, 8, 0, 0, 0) != -22)
        return 11;
    if (call(counter, 0, 2, 0, 0, 0, 0) != -22 || call(ep_new, 1, 0, 0, 0, 0, 0) != -22 ||
        call(notify, 1, 0, 0, 0, 0, 0) != -22)
        return 12;
    return 0;
}

static int watch(void)
{
    if (notify_old >= 0 && call(notify_old, 0, 0, 0, 0, 0, 0) < 0)
        return 13;
    long in = call(notify, nb | 0x80000, 0, 0, 0, 0, 0);
    long wd = call(add, in, (long)".", 0x100, 0, 0, 0);
    static struct { int wd; unsigned mask, cookie, len; char name[48]; } event;
    if (in < 0 || wd < 0 || call(rd, in, (long)&event, sizeof event, 0, 0, 0) != -11 ||
        call(openat, -100, (long)"f", create, 0600, 0, 0) < 0)
        return 14;
    if (call(rd, in, (long)&event, sizeof event, 0, 0, 0) != 32 || event.wd != wd || event.mask != 0x100 ||
        event.len != 16 || event.name[0] != 'f' || event.name[1])
        return 15;
    if (call(rm, in, wd, 0, 0, 0, 0) || call(rd, in, (long)&event, sizeof event, 0, 0, 0) != 16 ||
        event.wd != wd || event.mask != 0x8000 || event.len || call(rm, in, wd, 0, 0, 0, 0) != -22)
        return 16;
    return 0;
}

static long wait_for(long nr, unsigned long *mask, long size)
{
    long normal[2] = { 0, 2000000 };
    long long wide[2] = { 0, 2000000 };
    long time = nr == pp64 || nr == ps64 || nr == pw2 ? (long)wide : (long)normal;
    if (nr == pw || nr == pw2)
        return call(nr, ep, (long)output, 1, nr == pw ? 2 : time, (long)mask, size);
    if (nr == ps || nr == ps64) {
        unsigned long set = 1ul << pair[0];
        long arg[] = { (long)mask, size };
        return call(nr, pair[0] + 1, (long)&set, 0, 0, time, (long)arg);
    }
    struct { int fd; short events, revents; } p = { pair[0], 1, 0 };
    return call(nr, (long)&p, 1, time, (long)mask, size, 0);
}

static int masks(void)
{
    if (call(pipe_nr, (long)pair, nb, 0, 0, 0, 0) || pair[0] >= 32)
        return 17;
    blocked[0] = 1ul << (usr - 1);
#if defined(__mips__)
    action[1] = (unsigned long)receive;
#else
    action[0] = (unsigned long)receive;
#if defined(__x86_64__)
    action[1] = 0x4000000;
    action[2] = (unsigned long)restore;
#endif
#endif
    if (call(action_nr, usr, (long)action, 0, bytes, 0, 0) || call(mask_nr, block, (long)blocked, 0, bytes, 0, 0))
        return 18;
    long self = call(pid, 0, 0, 0, 0, 0, 0);
    static const long waits[] = { pp, pp64, ps, ps64, pw, pw2 };
    for (long i = 0; i < 6; ++i) {
        long nr = waits[i];
        if (nr < 0)
            continue;
        if (wait_for(nr, empty, 4) != -22 || wait_for(nr, (unsigned long *)1, bytes) != -14)
            return 20 + i;
        caught = 0;
        if (call(send, self, usr, 0, 0, 0, 0) || caught || wait_for(nr, blocked, bytes) || caught)
            return 30 + i;
        if (wait_for(nr, empty, bytes) != -4 || caught != usr)
            return 40 + i;
        if (call(mask_nr, block, 0, (long)saved, bytes, 0, 0) || !(saved[0] & blocked[0]))
            return 50 + i;
    }
    if (call(wr, pair[1], (long)"x", 1, 0, 0, 0) != 1)
        return 60;
    for (long i = 0; i < 4; ++i)
        if (waits[i] >= 0 && wait_for(waits[i], empty, bytes) != 1)
            return 61 + i;
    unsigned long set = 1ul << pair[0];
    long tv[2] = { 0, 1000 };
    if (select_nr >= 0 && call(select_nr, pair[0] + 1, (long)&set, 0, 0, (long)tv, 0) != 1)
        return 65;
    struct { int fd; short events, revents; } p = { pair[0], 1, 0 };
    if (poll_nr >= 0 && (call(poll_nr, (long)&p, 1, 1, 0, 0, 0) != 1 || p.revents != 1))
        return 66;
    return 0;
}

__attribute__((noreturn)) void _start(void)
{
    int rc = events();
    if (!rc)
        rc = watch();
    if (!rc)
        rc = masks();
    call(quit, rc, 0, 0, 0, 0, 0);
    __builtin_unreachable();
}
