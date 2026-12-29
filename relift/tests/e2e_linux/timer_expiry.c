#if defined(__mips__) && _MIPS_SIM == _ABIN32
typedef long long word;
#else
typedef long word;
#endif
#if defined(__x86_64__)
enum { quit = 60 };
static word call(long n, word a, word b, long c, long d, long e, long f)
{
    register long r10 __asm__("r10") = d, r8 __asm__("r8") = e, r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "+a"(n) : "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return n;
}
#elif defined(__riscv)
enum { quit = 93 };
static word call(long n, word a, word b, long c, long d, long e, long f)
{
    register long a7 __asm__("a7") = n, a0 __asm__("a0") = a, a1 __asm__("a1") = b;
    register long a2 __asm__("a2") = c, a3 __asm__("a3") = d, a4 __asm__("a4") = e, a5 __asm__("a5") = f;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a7), "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5) : "memory");
    return a0;
}
#elif defined(__powerpc__) && !defined(__powerpc64__)
enum { quit = 1 };
static word call(long n, word a, word b, long c, long d, long e, long f)
{
    register long r0 __asm__("r0") = n, r3 __asm__("r3") = a, r4 __asm__("r4") = b, r5 __asm__("r5") = c;
    register long r6 __asm__("r6") = d, r7 __asm__("r7") = e, r8 __asm__("r8") = f;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5), "r"(r6), "r"(r7), "r"(r8) : "memory", "cr0");
    return r3;
}
#elif defined(__mips__)
#if _MIPS_SIM == _ABIO32
enum { quit = 4001 };
#elif _MIPS_SIM == _ABIN32
enum { quit = 6058 };
#else
enum { quit = 5058 };
#endif
static word call(long n, word a, word b, long c, long d, long e, long f)
{
    register word v0 __asm__("$2") = n, a0 __asm__("$4") = a, a1 __asm__("$5") = b;
    register long a2 __asm__("$6") = c, a3 __asm__("$7") = d, a4 __asm__("$8") = e, a5 __asm__("$9") = f;
#if _MIPS_SIM == _ABIO32
    __asm__ volatile("addiu $sp,$sp,-32\n\tsw %5,16($sp)\n\tsw %6,20($sp)\n\tsyscall\n\taddiu $sp,$sp,32"
                     : "+r"(v0), "+r"(a3) : "r"(a0), "r"(a1), "r"(a2), "r"(a4), "r"(a5) : "memory");
#else
    __asm__ volatile("syscall" : "+r"(v0), "+r"(a3) : "r"(a0), "r"(a1), "r"(a2), "r"(a4), "r"(a5) : "memory");
#endif
    return a3 ? -v0 : v0;
}
#else
#error Unsupported Linux ABI
#endif

struct layout { long set, get, wide; };
#if defined(__x86_64__)
enum { create = 283, poll_fd = 7, rd = 0, close_fd = 3, nonblock = 2048, mask = 14, wait_sig = 128,
       block = 0, bytes = 8, set = 38, get = 36, alarm = 37, virt = 26, prof = 27 };
static const struct layout layouts[] = { {286, 287, 1} };
#elif defined(__riscv)
enum { create = 85, rd = 63, close_fd = 57, nonblock = 2048, poll_fd = __riscv_xlen == 32 ? 414 : 73 };
#if __riscv_xlen == 32
static const struct layout layouts[] = { {411, 410, 1} };
#else
static const struct layout layouts[] = { {86, 87, 1} };
#endif
#elif defined(__powerpc__)
enum { create = 306, poll_fd = 167, rd = 3, close_fd = 6, nonblock = 2048 };
static const struct layout layouts[] = { {311, 312, 0}, {411, 410, 1} };
#else
enum { nonblock = 128, block = 1, bytes = 16, virt = 28, prof = 29 };
#if _MIPS_SIM == _ABIO32
enum { create = 4321, poll_fd = 4188, rd = 4003, close_fd = 4006, mask = 4195, wait_sig = 4197, set = 4104, get = 4105, alarm = 4027 };
static const struct layout layouts[] = { {4323, 4322, 0}, {4411, 4410, 1} };
#elif _MIPS_SIM == _ABIN32
enum { create = 6284, poll_fd = 6007, rd = 6000, close_fd = 6003, mask = 6014, wait_sig = 6126, set = 6036, get = 6035, alarm = 6037 };
static const struct layout layouts[] = { {6286, 6285, 0}, {6411, 6410, 1} };
#else
enum { create = 5280, poll_fd = 5007, rd = 5000, close_fd = 5003, mask = 5014, wait_sig = 5126, set = 5036, get = 5035, alarm = 5037 };
static const struct layout layouts[] = { {5282, 5281, 1} };
#endif
#endif

union spec { long small[4]; long long big[4]; };
static struct { long long left; union spec value; long long right; } out;
static union spec request;
static unsigned long long counter[3];

static void prepare(int wide, long interval, long delay)
{
    out.left = out.right = -7;
    for (int i = 0; i < 4; ++i) {
        out.value.big[i] = -8;
        long v = i == 1 ? interval : i == 3 ? delay : 0;
        if (wide) request.big[i] = v;
        else request.small[i] = v;
    }
}

static int valid(int wide, long interval, int armed)
{
    if (out.left != -7 || out.right != -7 || (!wide && (out.value.big[2] != -8 || out.value.big[3] != -8))) return 0;
    for (int i = 0; i < 4; ++i) {
        long long v = wide ? out.value.big[i] : out.value.small[i];
        if (i == 3 && armed) {
            if (v <= 0 || v > interval) return 0;
        } else if (v != (i == 1 ? interval : 0)) return 0;
    }
    return 1;
}

static int descriptor(const struct layout *k, long clock)
{
    word fd = call(create, clock, nonblock | 0x80000, 0, 0, 0, 0);
    long ptr = (long)&request, old = (long)&out.value, count = (long)(counter + 1);
    if (fd == -38) return 51;
    if (fd < 0 || call(rd, fd, count, 8, 0, 0, 0) != -11 || call(rd, fd, count, 7, 0, 0, 0) != -22) return 11;
    prepare(k->wide, 0, 1000000000);
    if (call(k->set, fd, 0, ptr, 0, 0, 0) != -22 || call(k->set, fd, 0, 1, 0, 0, 0) != -14 ||
        call(k->get, fd, 1, 0, 0, 0, 0) != -14 || call(k->set, fd, 4, ptr, 0, 0, 0) != -22) return 12;
    prepare(k->wide, 0, 1);
    if (call(k->set, fd, clock ? 1 : 3, ptr, old, 0, 0) || !valid(k->wide, 0, 0)) return 13;
    counter[0] = counter[2] = 123;
    if (call(rd, fd, count, 8, 0, 0, 0) != 8 || counter[1] != 1 || counter[0] != 123 || counter[2] != 123) return 14;
    if (call(rd, fd, count, 8, 0, 0, 0) != -11 || call(close_fd, fd, 0, 0, 0, 0, 0)) return 15;
    if (call(k->get, fd, old, 0, 0, 0, 0) != -9 || call(k->set, fd, 0, ptr, old, 0, 0) != -9) return 16;
    fd = call(create, clock, nonblock, 0, 0, 0, 0);
    if (fd < 0) return 17;
    prepare(k->wide, 40000000, 5000000);
    if (call(k->set, fd, 0, ptr, old, 0, 0) || !valid(k->wide, 0, 0)) return 18;
    for (int i = 0; i < 2; ++i) {
        counter[1] = 0;
        struct { int fd; short events, ready; } watch = { (int)fd, 1, 0 };
#if defined(__riscv)
        long long timeout[2] = {1, 0};
        if (call(poll_fd, (long)&watch, 1, (long)timeout, 0, 8, 0) != 1 || watch.ready != 1) return 23;
#else
        if (call(poll_fd, (long)&watch, 1, 1000, 0, 0, 0) != 1 || watch.ready != 1) return 23;
#endif
        word r = call(rd, fd, count, 8, 0, 0, 0);
        if (r != 8 || !counter[1] || counter[1] > 10000) return 19;
    }
    prepare(k->wide, 0, 0);
    if (call(k->get, fd, old, 0, 0, 0, 0) || !valid(k->wide, 40000000, 1)) return 20;
    prepare(k->wide, 0, 0);
    if (call(k->set, fd, 0, ptr, old, 0, 0) || !valid(k->wide, 40000000, 1)) return 21;
    if (call(k->get, fd, old, 0, 0, 0, 0) || !valid(k->wide, 0, 0) || call(close_fd, fd, 0, 0, 0, 0, 0)) return 22;
    return 0;
}

#if !defined(__powerpc__) && !defined(__riscv)
static int intervals(void)
{
    static unsigned long signals[4];
    static long deadline[2] = {2, 0}, zero[2];
    long ptr = (long)&request, old = (long)&out.value;
    signals[0] = (1u << 13) | (1u << (virt - 1)) | (1u << (prof - 1));
    if (call(mask, block, (long)signals, 0, bytes, 0, 0)) return 30;
    if (call(alarm, 3, 0, 0, 0, 0, 0) || call(alarm, 0, 0, 0, 0, 0, 0) != 3) return 31;
    if (call(alarm, 1, 0, 0, 0, 0, 0) || call(wait_sig, (long)signals, 0, (long)deadline, bytes, 0, 0) != 14) return 32;
    if (call(get, 3, old, 0, 0, 0, 0) != -22 || call(set, 3, ptr, 0, 0, 0, 0) != -22) return 33;
    for (int which = 0; which < 3; ++which) {
        prepare(sizeof(long) == 8, 0, 1000000);
        if (call(set, which, ptr, old, 0, 0, 0) != -22 || call(set, which, 1, 0, 0, 0, 0) != -14 ||
            call(get, which, 1, 0, 0, 0, 0) != -14) return 34;
        prepare(sizeof(long) == 8, 100000, 20000);
        if (call(set, which, ptr, old, 0, 0, 0) || !valid(sizeof(long) == 8, 0, 0)) return 35;
        if (call(get, which, old, 0, 0, 0, 0) || !valid(sizeof(long) == 8, 100000, 1)) return 36;
        int expected = which == 0 ? 14 : which == 1 ? virt : prof;
        for (int j = 0; j < 2; ++j) {
            word r = -11;
            for (int n = 0; n < 50000 && r == -11; ++n) {
                for (volatile int spin = 0; spin < 10000; ++spin) {}
                r = call(wait_sig, (long)signals, 0, (long)zero, bytes, 0, 0);
            }
            if (r != expected) return 37 + which;
        }
        prepare(sizeof(long) == 8, 0, 0);
        if (call(set, which, ptr, old, 0, 0, 0) || !valid(sizeof(long) == 8, 100000, 1)) return 40 + which;
        if (call(get, which, old, 0, 0, 0, 0) || !valid(sizeof(long) == 8, 0, 0)) return 43 + which;
    }
    return 0;
}
#endif

#if defined(__x86_64__)
static int readiness(void)
{
    struct { unsigned events; unsigned long long data; } __attribute__((packed)) ev = {1, 0x123456789abcdef0ull};
    long fd = call(create, 1, nonblock, 0, 0, 0, 0);
    if (fd < 0 || fd >= 64) return 61;
    long ep = call(291, 0, 0, 0, 0, 0, 0);
    if (ep < 0 || call(233, ep, 1, fd, (long)&ev, 0, 0)) return 62;
    unsigned long mask = 1ul << fd;
    long tv[2] = {0, 0};
    if (call(23, fd + 1, (long)&mask, 0, 0, (long)tv, 0) || mask) return 63;
    if (call(232, ep, (long)&ev, 1, 0, 0, 0)) return 64;
    prepare(1, 0, 5000000);
    if (call(286, fd, 0, (long)&request, 0, 0, 0)) return 65;
    ev.events = 0;
    ev.data = 0;
    if (call(232, ep, (long)&ev, 1, 1000, 0, 0) != 1 || ev.events != 1 || ev.data != 0x123456789abcdef0ull) return 66;
    long copy = call(32, fd, 0, 0, 0, 0, 0);
    if (copy < 0 || call(rd, copy, (long)counter, 8, 0, 0, 0) != 8 || counter[0] != 1) return 67;
    if (call(232, ep, (long)&ev, 1, 0, 0, 0) || call(rd, fd, (long)counter, 8, 0, 0, 0) != -11) return 68;
    if (call(286, copy, 0, (long)&request, 0, 0, 0)) return 69;
    mask = 1ul << fd;
    tv[0] = 1;
    tv[1] = 0;
    if (call(23, fd + 1, (long)&mask, 0, 0, (long)tv, 0) != 1 || mask != (1ul << fd)) return 71;
    prepare(1, 0, 0);
    if (call(286, copy, 0, (long)&request, 0, 0, 0) || call(rd, fd, (long)counter, 8, 0, 0, 0) != -11) return 72;
    if (call(close_fd, copy, 0, 0, 0, 0, 0) || call(close_fd, ep, 0, 0, 0, 0, 0) || call(close_fd, fd, 0, 0, 0, 0, 0)) return 73;
    return 0;
}
#endif

#if !defined(__mips__)
#if defined(__x86_64__)
enum { make_timer = 222, overrun = 225, drop_timer = 226 };
static const struct layout posix[] = { {223, 224, 1} };
#elif defined(__powerpc__)
enum { make_timer = 240, overrun = 243, drop_timer = 244 };
static const struct layout posix[] = { {241, 242, 0}, {409, 408, 1} };
#else
enum { make_timer = 107, overrun = 109, drop_timer = 111 };
#if __riscv_xlen == 32
static const struct layout posix[] = { {409, 408, 1} };
#else
static const struct layout posix[] = { {110, 108, 1} };
#endif
#endif

static int posix_timer(const struct layout *k, long clock)
{
    static struct { long value; int signo, notify; unsigned char pad[64 - sizeof(long) - 8]; } event;
    static int ids[3] = {71, -1, 73};
    long ev = (long)&event, key = (long)(ids + 1), ptr = (long)&request, old = (long)&out.value;
    event.notify = 1;
    word rc = call(make_timer, clock, ev, key, 0, 0, 0);
    if (rc == -38) return 101;
    if (rc || ids[0] != 71 || ids[2] != 73 || ids[1] < 0) return 102;
    int id = ids[1];
    prepare(k->wide, 0, 0);
    if (call(k->get, id, old, 0, 0, 0, 0) || !valid(k->wide, 0, 0) || call(overrun, id, 0, 0, 0, 0, 0)) return 103;
    event.notify = 99;
    if (call(make_timer, clock, ev, key, 0, 0, 0) != -22 || call(make_timer, clock, 1, key, 0, 0, 0) != -14 ||
        call(make_timer, clock, 0, 1, 0, 0, 0) != -14) return 104;
    prepare(k->wide, 0, 1000000000);
    if (call(k->set, id, 0, ptr, 0, 0, 0) != -22 || call(k->set, id, 0, 1, 0, 0, 0) != -14 ||
        call(k->get, id, 1, 0, 0, 0, 0) != -14) return 105;
    prepare(k->wide, 900000000, 900000000);
    if (call(k->set, id, 0, ptr, old, 0, 0) || !valid(k->wide, 0, 0)) return 106;
    prepare(k->wide, 0, 0);
    if (call(k->get, id, old, 0, 0, 0, 0) || !valid(k->wide, 900000000, 1)) return 107;
    prepare(k->wide, 0, 1);
    if (call(k->set, id, 1, ptr, old, 0, 0) || !valid(k->wide, 900000000, 1)) return 108;
    prepare(k->wide, 0, 0);
    if (call(k->get, id, old, 0, 0, 0, 0) || !valid(k->wide, 0, 0) || call(drop_timer, id, 0, 0, 0, 0, 0)) return 109;
    if (call(k->get, id, old, 0, 0, 0, 0) != -22 || call(k->set, id, 0, ptr, 0, 0, 0) != -22 ||
        call(overrun, id, 0, 0, 0, 0, 0) != -22 || call(drop_timer, id, 0, 0, 0, 0, 0) != -22) return 110;
    return 0;
}
#endif

static int run(void)
{
#if !defined(__mips__)
    for (unsigned i = 0; i < sizeof posix / sizeof posix[0]; ++i) {
        for (int clock = 0; clock < 2; ++clock) {
            int r = posix_timer(posix + i, clock);
            if (r) return r;
        }
    }
#endif
#if defined(__x86_64__)
    int ready = readiness();
    if (ready) return ready;
#endif
#if !defined(__powerpc__) && !defined(__riscv)
    int rc = intervals();
    if (rc) return rc;
#endif
    for (unsigned i = 0; i < sizeof layouts / sizeof layouts[0]; ++i) {
        for (int clock = 0; clock < 2; ++clock) {
            int r = descriptor(layouts + i, clock);
            if (r) return r;
        }
    }
    if (call(create, 99, 0, 0, 0, 0, 0) != -22 || call(create, 1, 4, 0, 0, 0, 0) != -22) return 50;
    return 0;
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    call(quit, run(), 0, 0, 0, 0, 0);
    __builtin_unreachable();
}
