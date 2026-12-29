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
    register long a0 __asm__("a0") = a, a1 __asm__("a1") = b, a2 __asm__("a2") = c;
    register long a3 __asm__("a3") = d, a4 __asm__("a4") = e, a5 __asm__("a5") = f, a7 __asm__("a7") = n;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5), "r"(a7) : "memory");
    return a0;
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

struct clocks { long get, res, sleep, wide; };
#if defined(__x86_64__)
static const struct clocks clocks[] = { {228, 229, 230, 1} };
enum { nap = 35, wall = 96, ticks = 100 };
#elif defined(__riscv) && __riscv_xlen == 32
static const struct clocks clocks[] = { {403, 406, 407, 1} };
enum { nap = 0, wall = 0, ticks = 153 };
#elif defined(__riscv)
static const struct clocks clocks[] = { {113, 114, 115, 1} };
enum { nap = 101, wall = 169, ticks = 153 };
#elif _MIPS_SIM == _ABIO32
static const struct clocks clocks[] = { {4263, 4264, 4265, 0}, {4403, 4406, 4407, 1} };
enum { nap = 4166, wall = 4078, ticks = 4043 };
#elif _MIPS_SIM == _ABIN32
static const struct clocks clocks[] = { {6226, 6227, 6228, 0}, {6403, 6406, 6407, 1} };
enum { nap = 6034, wall = 6094, ticks = 6098 };
#else
static const struct clocks clocks[] = { {5222, 5223, 5224, 1} };
enum { nap = 5034, wall = 5094, ticks = 5098 };
#endif

union record { long long big[2]; long small[2]; };
struct guarded { long long left; union record value; long long right; };
static struct guarded buf;
static long tms[6], tv[4];
static int zone[4];

static void prepare(int wide, long sec, long ns)
{
    buf.left = buf.right = -7;
    buf.value.big[1] = -8;
    if (wide) {
        buf.value.big[0] = sec;
        buf.value.big[1] = ns;
    } else {
        buf.value.small[0] = sec;
        buf.value.small[1] = ns;
    }
}

static int valid(int wide, int resolution)
{
    long long sec = wide ? buf.value.big[0] : buf.value.small[0];
    long long ns = wide ? buf.value.big[1] : buf.value.small[1];
    return buf.left == -7 && buf.right == -7 && (wide || buf.value.big[1] == -8) &&
           sec >= 0 && ns >= 0 && ns < 1000000000 && (!resolution || (sec == 0 && ns > 0));
}

#if defined(__x86_64__)
enum { install = 13, timer = 38, mask_size = 8 };
__attribute__((naked)) static void restore(void)
{
    __asm__ volatile("mov $15, %rax; syscall");
}
#elif defined(__riscv)
enum { install = 134, timer = 103, mask_size = 8 };
#elif _MIPS_SIM == _ABIO32
enum { install = 4194, timer = 4104, mask_size = 16 };
#elif _MIPS_SIM == _ABIN32
enum { install = 6013, timer = 6036, mask_size = 16 };
#else
enum { install = 5013, timer = 5036, mask_size = 16 };
#endif

static volatile int caught;
static void delivered(int sig)
{
    caught = sig;
}

static int interrupt(const struct clocks *k, int plain, int absolute, int bad)
{
    static long alarm[4] = {0, 0, 0, 50000};
    static union record request;
    long req = (long)&request, rem = bad ? 1 : (long)&buf.value;
    prepare(k->wide, -9, -9);
    if (absolute && call(k->get, 1, req, 0, 0, 0, 0)) return 71;
    if (k->wide) {
        request.big[0] = absolute ? request.big[0] + 2 : 2;
        request.big[1] = 0;
    } else {
        request.small[0] = absolute ? request.small[0] + 2 : 2;
        request.small[1] = 0;
    }
    caught = 0;
    if (call(timer, 0, (long)alarm, 0, 0, 0, 0)) return 72;
    word result = plain ? call(nap, req, rem, 0, 0, 0, 0) : call(k->sleep, 1, absolute, req, rem, 0, 0);
    if (caught != 14) return 73;
    if (result != (bad && !absolute ? -14 : -4)) return 74 + 4 * plain + 2 * absolute + bad;
    long long sec = k->wide ? buf.value.big[0] : buf.value.small[0];
    long long ns = k->wide ? buf.value.big[1] : buf.value.small[1];
    if (buf.left != -7 || buf.right != -7 || (!k->wide && buf.value.big[1] != -8)) return 82;
    if (absolute || bad) {
        if (sec != -9 || ns != -9) return 83;
    } else if (!valid(k->wide, 0) || sec >= 2 || (!sec && !ns)) return 84;
    return 0;
}

static int interrupted_sleeps(void)
{
    static unsigned long action[6];
    for (unsigned restart = 0; restart < 2; ++restart) {
#if defined(__mips__)
        action[0] = (unsigned long)restart << 28;
#if __SIZEOF_LONG__ == 8 && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        action[0] <<= 32;
#endif
        action[1] = (unsigned long)delivered;
#else
        action[0] = (unsigned long)delivered;
        action[1] = (unsigned long)restart << 28;
#if defined(__x86_64__)
        action[1] |= 0x04000000;
        action[2] = (unsigned long)restore;
#endif
#endif
        if (call(install, 14, (long)action, 0, mask_size, 0, 0)) return 85;
        for (unsigned i = 0; i < sizeof clocks / sizeof clocks[0]; ++i) {
            for (int bad = 0; bad < 2; ++bad) {
                if (!i && nap) {
                    int r = interrupt(clocks + i, 1, 0, bad);
                    if (r) return r;
                }
                for (int absolute = 0; absolute < 2; ++absolute) {
                    int r = interrupt(clocks + i, 0, absolute, bad);
                    if (r) return r;
                }
            }
        }
    }
    return 0;
}

static int run(void)
{
    long ptr = (long)&buf.value;
    unsigned missing = 0;
    for (unsigned i = 0; i < sizeof clocks / sizeof clocks[0]; ++i) {
        const struct clocks *k = clocks + i;
        long ids[] = {0, 1, 2, 3, 4, 5, 6, 7};
        for (unsigned j = 0; j < sizeof ids / sizeof ids[0]; ++j) {
            prepare(k->wide, -1, -1);
            word r = call(k->get, ids[j], ptr, 0, 0, 0, 0);
            if (r == -38) missing |= 1;
            else if (r || !valid(k->wide, 0)) return 11 + j;
            prepare(k->wide, -1, -1);
            r = call(k->res, ids[j], ptr, 0, 0, 0, 0);
            if (r == -38) missing |= 2;
            else if (r || !valid(k->wide, 1) || call(k->res, ids[j], 0, 0, 0, 0, 0)) return 21 + j;
        }
        if (!(missing & 1) && (call(k->get, 99, 1, 0, 0, 0, 0) != -22 || call(k->get, 1, 1, 0, 0, 0, 0) != -14)) return 31;
        if (!(missing & 2) && (call(k->res, 99, 0, 0, 0, 0, 0) != -22 || call(k->res, 1, 1, 0, 0, 0, 0) != -14)) return 32;
        const long cases[][5] = { {1, 0, 0, 0, 0}, {1, 0, 0, 1000000, 0}, {0, 1, 1, 0, 0}, {1, 1, 0, 0, 0},
            {1, 0, -1, 0, -22}, {0, 0, 0, 1000000000, -22}, {1, 0, 0, -1, -22}, {99, 0, 0, 0, -22} };
        for (unsigned j = 0; j < sizeof cases / sizeof cases[0]; ++j) {
            const long *a = cases[j];
            prepare(k->wide, a[2], a[3]);
            word r = call(k->sleep, a[0], a[1], ptr, 1, 0, 0);
            if (r == -38) missing |= 4;
            else if (r != a[4]) return 33 + j;
            if (!i && nap && !a[1] && a[0] != 99) {
                r = call(nap, ptr, 1, 0, 0, 0, 0);
                if (r == -38) missing |= 8;
                else if (r != a[4]) return 43 + j;
            }
        }
        if (!(missing & 4) && call(k->sleep, 1, 0, 1, 0, 0, 0) != -14) return 51;
    }
    if (nap && !(missing & 8) && call(nap, 1, 0, 0, 0, 0, 0) != -14) return 52;
    if (wall) {
        for (int i = 0; i < 4; ++i) zone[i] = tv[i] = -7;
        word r = call(wall, (long)(tv + 1), (long)(zone + 1), 0, 0, 0, 0);
        if (r == -38) missing |= 16;
        else if (r || tv[0] != -7 || tv[3] != -7 || tv[1] <= 0 || tv[2] < 0 || tv[2] >= 1000000 ||
                 zone[0] != -7 || zone[3] != -7 || zone[1] == -7 || zone[2] == -7 ||
                 call(wall, 0, 0, 0, 0, 0, 0) || call(wall, 1, 0, 0, 0, 0, 0) != -14 ||
                 call(wall, 0, 1, 0, 0, 0, 0) != -14) return 53;
    }
    for (int i = 0; i < 6; ++i) tms[i] = -7;
    word r = call(ticks, (long)(tms + 1), 0, 0, 0, 0, 0);
    if (r == -38) missing |= 32;
    else {
        if (r < 0 || tms[0] != -7 || tms[5] != -7 || call(ticks, 0, 0, 0, 0, 0, 0) < r ||
            call(ticks, 1, 0, 0, 0, 0, 0) != -14) return 54;
        for (int i = 1; i <= 4; ++i) if (tms[i] < 0) return 55;
    }
    return missing ? 64 + missing : interrupted_sleeps();
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    call(quit, run(), 0, 0, 0, 0, 0);
    __builtin_unreachable();
}
