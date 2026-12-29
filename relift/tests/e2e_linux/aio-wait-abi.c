typedef unsigned long word;

#if defined(__x86_64__)
#define CALLS 206, 207, 209, 208, 293, 56, 35, 1, 61, 231, 17
#elif defined(__i386__)
#define CALLS 245, 246, 248, 247, 331, 120, 162, 4, 114, 252, 17
#elif defined(__arm__)
#define CALLS 243, 244, 246, 245, 359, 120, 162, 4, 114, 248, 17
#elif defined(__powerpc__)
#define CALLS 227, 228, 230, 229, 317, 120, 162, 4, 114, 234, 17
#elif defined(__aarch64__) || defined(__riscv)
#define CALLS 0, 1, 2, 4, 59, 220, 101, 64, 260, 94, 17
#elif _MIPS_SIM == 1
#define CALLS 4241, 4242, 4244, 4243, 4328, 4002, 4166, 4004, 4114, 4246, 18
#elif _MIPS_SIM == 2
#define CALLS 6200, 6201, 6203, 6202, 6291, 6056, 6034, 6001, 6059, 6205, 18
#elif _MIPS_SIM == 3
#define CALLS 5200, 5201, 5203, 5202, 5287, 5056, 5034, 5001, 5059, 5205, 18
#endif

static const int calls[] = { CALLS };
enum { SETUP, DESTROY, SUBMIT, GET, PIPE, SPAWN, SLEEP, WRITE, WAIT, EXIT, CHLD };

static inline long call(int nr, word a, word b, word c, word d, word e)
{
#if defined(__x86_64__)
    long ret;
    register word r10 __asm__("r10") = d;
    register word r8 __asm__("r8") = e;
    __asm__ volatile ("syscall" : "=a" (ret) : "a" ((long)nr), "D" (a), "S" (b), "d" (c), "r" (r10), "r" (r8) : "rcx", "r11", "memory");
    return ret;
#elif defined(__i386__)
    __asm__ volatile ("int $0x80" : "+a" (nr) : "b" (a), "c" (b), "d" (c), "S" (d), "D" (e) : "memory");
    return nr;
#elif defined(__aarch64__)
    register word x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c;
    register word x3 __asm__("x3") = d, x4 __asm__("x4") = e, x8 __asm__("x8") = nr;
    __asm__ volatile ("svc #0" : "+r" (x0) : "r" (x1), "r" (x2), "r" (x3), "r" (x4), "r" (x8) : "memory");
    return x0;
#elif defined(__arm__)
    register word r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c;
    register word r3 __asm__("r3") = d, r4 __asm__("r4") = e, r7 __asm__("r7") = nr;
    __asm__ volatile ("svc #0" : "+r" (r0) : "r" (r1), "r" (r2), "r" (r3), "r" (r4), "r" (r7) : "memory");
    return r0;
#elif defined(__riscv)
    register word a0 __asm__("a0") = a, a1 __asm__("a1") = b, a2 __asm__("a2") = c;
    register word a3 __asm__("a3") = d, a4 __asm__("a4") = e, a7 __asm__("a7") = nr;
    __asm__ volatile ("ecall" : "+r" (a0) : "r" (a1), "r" (a2), "r" (a3), "r" (a4), "r" (a7) : "memory");
    return a0;
#elif defined(__powerpc__)
    register word r0 __asm__("r0") = nr, r3 __asm__("r3") = a, r4 __asm__("r4") = b;
    register word r5 __asm__("r5") = c, r6 __asm__("r6") = d, r7 __asm__("r7") = e;
    __asm__ volatile ("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r" (r3), "+r" (r0) : "r" (r4), "r" (r5), "r" (r6), "r" (r7) : "cr0", "memory");
    return r3;
#elif defined(__mips__)
    register long v0 __asm__("$2") = nr;
    register word a0 __asm__("$4") = a, a1 __asm__("$5") = b, a2 __asm__("$6") = c, a3 __asm__("$7") = d;
#if _MIPS_SIM == 1
    __asm__ volatile ("addiu $sp,$sp,-32\n\tsw %5,16($sp)\n\tsyscall\n\taddiu $sp,$sp,32"
                      : "+r" (v0), "+r" (a3) : "r" (a0), "r" (a1), "r" (a2), "r" (e) : "memory");
#else
    register word a4 __asm__("$8") = e;
    __asm__ volatile ("syscall" : "+r" (v0), "+r" (a3) : "r" (a0), "r" (a1), "r" (a2), "r" (a4) : "memory");
#endif
    return a3 ? -v0 : v0;
#endif
}

__attribute__((noreturn)) static void finish(int status)
{
    call(calls[EXIT], status, 0, 0, 0, 0);
    __builtin_unreachable();
}

struct request {
    unsigned long long data;
    unsigned key, rw_flags;
    unsigned short opcode, priority;
    int fd;
    unsigned long long buf, count, offset, reserved;
    unsigned flags, resfd;
};

_Static_assert(sizeof(struct request) == 64, "Linux IOCB size");

static word ctx;
static int pipefd[2];
static struct request req = { .data = 0x75a0193859614b02ULL, .opcode = 5, .buf = 1 };
static struct request *list[] = { &req };
static union {
    unsigned long long q[4];
    volatile unsigned w[8];
} result;
#define event result.q

__attribute__((noreturn)) void _start(void)
{
    if (call(calls[SETUP], 4, (word)&ctx, 0, 0, 0) || !ctx)
        finish(81);
    if (call(calls[PIPE], (word)pipefd, 0, 0, 0, 0))
        finish(82);
    req.fd = pipefd[0];
    if (call(calls[SUBMIT], ctx, 1, (word)list, 0, 0) != 1)
        finish(83);
    const long brief[2] = {0, 1000000};
    if (call(calls[GET], ctx, 1, 1, (word)event, (word)brief) || event[0])
        finish(84);
    long kid = call(calls[SPAWN], calls[CHLD], 0, 0, 0, 0);
    if (kid < 0)
        finish(85);
    if (!kid) {
        const long delay[2] = {0, 50000000};
#if defined(__riscv)
        long slept = call(73, 0, 0, (word)delay, 0, 0);
#else
        long slept = call(calls[SLEEP], (word)delay, 0, 0, 0, 0);
#endif
        if (call(calls[WRITE], pipefd[1], (word)"x", 1, 0, 0) != 1)
            finish(87);
        finish(slept ? 86 : 0);
    }
    const long huge[2] = {__LONG_MAX__, 999999999};
    long got = call(calls[GET], ctx, 1, 1, (word)event, (word)huge);
    unsigned status = 0;
    if (call(calls[WAIT], kid, (word)&status, 0, 0, 0) != kid || status)
        finish(88);
    if (got != 1)
        finish(89);
#if defined(__mips__) && _MIPS_SIM == 2
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    const unsigned low = 3, high = 2;
#else
    const unsigned low = 2, high = 3;
#endif
    int object_ok = result.w[low] == (word)&req && result.w[high] == 0;
#else
    int object_ok = event[1] == (word)&req;
#endif
    if (event[0] != req.data || !object_ok || !(event[2] & 1) || event[3])
        finish(90);
    if (call(calls[GET], ctx, 1, 1, (word)event, (word)brief))
        finish(91);
    finish(call(calls[DESTROY], ctx, 0, 0, 0, 0) ? 92 : 0);
}
