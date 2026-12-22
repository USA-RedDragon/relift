#include <stdint.h>

#ifndef PROBE
#define PROBE 0
#endif

static inline long call(unsigned raw, long a, long b, long d)
{
    unsigned char err;
#if defined(__aarch64__)
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = d;
    register long x16 __asm__("x16") = (int)raw;
    __asm__ volatile("svc #0x80\n\tcset %w1, cs" : "+r"(x0), "=r"(err) : "r"(x1), "r"(x2), "r"(x16) : "cc", "memory");
    return err ? -x0 : x0;
#else
    long ax = raw > 0x7fffffffu ? 0x1000000L - (int)raw : 0x2000000L + raw;
    __asm__ volatile("syscall\n\tsetc %1" : "+a"(ax), "=qm"(err) : "D"(a), "S"(b), "d"(d) : "rcx", "r11", "cc", "memory");
    return err ? -ax : ax;
#endif
}

static _Noreturn void stop(int rc)
{
    call(1, rc, 0, 0);
    __builtin_trap();
}

#if PROBE >= 1 && PROBE <= 3
static volatile int handled;
static volatile long pid;

static void handle(int sig, const uint32_t *si, const uint64_t *uc)
{
    if (sig != 14 && sig != 30)
        stop(31);
    if (!si || si[0] != (uint32_t)sig || (sig == 30 && PROBE < 3 && si[3] != (uint32_t)pid))
        stop(32);
    if (!uc || !uc[6] || uc[5] != (sizeof(void *) == 8
#if defined(__aarch64__)
                                      ? 816
#else
                                      ? 1032
#endif
                                      : 0))
        stop(33);
    handled = sig;
}

static _Noreturn void trampoline(uintptr_t catcher, long flavor, int sig, const uint32_t *si,
                                 const uint64_t *uc, long token)
{
#if defined(__aarch64__)
    catcher &= UINT64_C(0x00007fffffffffff);
#endif
    ((void (*)(int, const uint32_t *, const uint64_t *))catcher)(sig, si, uc);
    long rc = call(184, (long)uc, flavor, token);
    stop(rc < 0 ? (int)-rc : 34);
}
#endif

int main(void)
{
#if PROBE == 0
    long p = call(20, 0, 0, 0);
    long rc = call(37, p, 0, 0);
    if (rc)
        stop(rc < 0 ? (int)-rc : 1);
#elif PROBE == 4
    const uint32_t blocked = 1u << 29;
    if (call(48, 1, (long)&blocked, 0))
        stop(41);
    long rc = call(37, call(20, 0, 0, 0), 30, 0);
    if (rc)
        stop((int)-rc);
    uint32_t pending = 0;
    if (call(52, (long)&pending, 0, 0) || pending != blocked)
        stop(42);
    int sig = 0;
    rc = call(330, (long)&blocked, (long)&sig, 0);
    if (rc)
        stop((int)-rc);
    if (sig != 30 || call(52, (long)&pending, 0, 0) || pending != 0)
        stop(43);
#elif PROBE == 5
    struct timer { long isec, iusec, vsec, vusec; } old = { 0 }, next = { 1, 0, 1, 0 };
    long rc = call(86, 0, (long)&old, 0);
    if (rc)
        stop((int)-rc);
    if (old.isec || old.iusec || old.vsec || old.vusec)
        stop(44);
    if (call(83, 0, (long)&next, (long)&old) || old.vsec || old.vusec)
        stop(45);
    if (call(86, 0, (long)&old, 0) || old.isec != 1 || old.iusec || old.vsec > 1 || (!old.vsec && !old.vusec))
        stop(46);
    struct timer empty = { 0 };
    if (call(83, 0, (long)&empty, 0) || call(86, 0, (long)&old, 0) || old.isec || old.iusec || old.vsec || old.vusec)
        stop(47);
#else
    pid = call(20, 0, 0, 0);
    int sig = PROBE < 3 ? 30 : 14;
    volatile struct {
        uintptr_t handler;
        uintptr_t trampoline;
        uint32_t mask;
        uint32_t flags;
    } sa;
    sa.handler = (uintptr_t)handle;
    sa.trampoline = (uintptr_t)trampoline;
    sa.mask = 0;
    sa.flags = 0x440;
    long rc = call(46, sig, (long)&sa, 0);
    if (rc)
        stop(rc < 0 ? (int)-rc : 2);
#if PROBE == 1
    rc = call(37, pid, sig, 0);
#elif PROBE == 2
    long t = call((unsigned)-27, 0, 0, 0);
    if (t <= 0)
        stop(35);
    rc = call(328, t, sig, 0);
#else
    const uint32_t blocked = 1u << (14 - 1);
    const struct { long isec, iusec, vsec, vusec; } timer = { 0, 0, 0, 10000 };
    if (call(48, 1, (long)&blocked, 0))
        stop(36);
    rc = call(83, 0, (long)&timer, 0);
    if (rc)
        stop(rc < 0 ? (int)-rc : 3);
    rc = call(111, 0, 0, 0);
    if (rc != -4)
        stop(rc < 0 ? (int)-rc : 37);
    rc = 0;
    uint32_t mask = 0;
    if (call(48, 1, 0, (long)&mask) || !(mask & blocked))
        stop(38);
#endif
    if (rc)
        stop(rc < 0 ? (int)-rc : 4);
    if (handled != sig)
        stop(39);
#endif
    static const char ok[] = "ok\n";
    if (call(4, 1, (long)ok, sizeof ok - 1) != sizeof ok - 1)
        stop(40);
    stop(0);
}
