typedef unsigned long word;

#ifndef NR_SETUP
#define NR_SETUP 206
#define NR_DESTROY 207
#define NR_EXIT 231
#endif

static long syscall2(long nr, word a, word b)
{
#if defined(__x86_64__)
    long ret;
    __asm__ volatile ("syscall" : "=a" (ret) : "a" (nr), "D" (a), "S" (b) : "rcx", "r11", "memory");
    return ret;
#elif defined(__i386__)
    __asm__ volatile ("int $0x80" : "+a" (nr) : "b" (a), "c" (b) : "memory");
    return nr;
#elif defined(__aarch64__)
    register word x0 __asm__("x0") = a;
    register word x1 __asm__("x1") = b;
    register long x8 __asm__("x8") = nr;
    __asm__ volatile ("svc #0" : "+r" (x0) : "r" (x1), "r" (x8) : "memory");
    return (long)x0;
#elif defined(__arm__)
    register word r0 __asm__("r0") = a;
    register word r1 __asm__("r1") = b;
    register long r7 __asm__("r7") = nr;
    __asm__ volatile ("svc #0" : "+r" (r0) : "r" (r1), "r" (r7) : "memory");
    return (long)r0;
#elif defined(__riscv)
    register word a0 __asm__("a0") = a;
    register word a1 __asm__("a1") = b;
    register long a7 __asm__("a7") = nr;
    __asm__ volatile ("ecall" : "+r" (a0) : "r" (a1), "r" (a7) : "memory");
    return (long)a0;
#elif defined(__powerpc__)
    register long r0 __asm__("r0") = nr;
    register word r3 __asm__("r3") = a;
    register word r4 __asm__("r4") = b;
    __asm__ volatile ("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r" (r3), "+r" (r0) : "r" (r4) : "cr0", "memory");
    return (long)r3;
#elif defined(__mips__)
    register long v0 __asm__("$2") = nr;
    register word a0 __asm__("$4") = a;
    register word a1 __asm__("$5") = b;
    register word failed __asm__("$7");
    __asm__ volatile ("syscall" : "+r" (v0), "=r" (failed) : "r" (a0), "r" (a1) : "memory");
    if (failed)
        return -v0;
    return v0;
#endif
}

__attribute__((noreturn)) static void finish(int status)
{
    syscall2(NR_EXIT, (word)status, 0);
    __builtin_unreachable();
}

static word ctx[65];

__attribute__((noreturn)) void _start(void)
{
    if (syscall2(NR_SETUP, 0, 1) != -14)
        finish(31);
    if (syscall2(NR_SETUP, 0, (word)ctx) != -22 || ctx[0])
        finish(32);
    ctx[0] = 1;
    if (syscall2(NR_SETUP, 1, (word)ctx) != -22 || ctx[0] != 1)
        finish(33);
    ctx[0] = 0;
#ifdef SETUP_LIMITS
    if (syscall2(NR_SETUP, 0x400001, (word)ctx) != -22 || ctx[0])
        finish(34);
    if (syscall2(NR_SETUP, 0x80000000, (word)ctx) != -11 || ctx[0])
        finish(35);
#else
    for (unsigned i = 0; i < 65; i++) {
        if (syscall2(NR_SETUP, 1, (word)&ctx[i]) != 0 || !ctx[i] || (ctx[i] & 4095))
            finish(i < 64 ? 36 : 37);
        const unsigned *ring = (const unsigned *)ctx[i];
        if (ring[0] != i || ring[1] < 127 || ring[2] || ring[3] || ring[4] != 0xa10a10a1 ||
            ring[5] != 1 || ring[6] || ring[7] != 32)
            finish(38);
    }
    if (syscall2(NR_DESTROY, ctx[17], 0))
        finish(39);
    ctx[17] = 0;
    if (syscall2(NR_SETUP, 1, (word)&ctx[17]) || ((const unsigned *)ctx[17])[0] != 17)
        finish(40);
    for (unsigned i = 0; i < 65; i++)
        if (syscall2(NR_DESTROY, ctx[i], 0))
            finish(41);
#endif
    finish(0);
}
