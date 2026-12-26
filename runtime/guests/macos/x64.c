/**
 * @file x64.c
 * @brief The x86_64 Mac's kernel entry and commpage (built with RL_MAC_X64; empty for arm64).
 *
 * `syscall` takes its class from RAX bits 31:24 and its number from bits 23:0 (xnu osfmk/mach/i386/syscall_sw.h): class
 * 1 a Mach trap (positive number; its result in RAX), 2 a BSD system call (results in RAX and RDX with the carry flag
 * clear, or the errno in RAX with the carry flag set), 3 a machine-dependent call (3: thread_fast_set_cthread_self64,
 * the thread's GS base, where libpthread keeps its TSD). Arguments come in RDI, RSI, RDX, R10, R8 and R9, and past six
 * from the user stack at RSP + 8 on, as xnu's 64-bit munger copies them in. BSD call 0 is the indirect call, its number
 * in RDI. Every other trap of lifted code (an exception vector, INT n) ends the run with a report.
 *
 * The commpage is the one an x86_64 process reads on the Mac (runtime/tools/macos/x86cap.c on Mac14,3, macOS 26.4.1),
 * with the time fields relift keeps live: mach_absolute_time reads rdtsc, which is host nanoseconds in relift as under
 * Rosetta, through the page's scale (0x80000000, shift 1, base 0: one tick per nanosecond); gettimeofday's commpage
 * data stays zero, so libsyscall falls back to the system call.
 */
#if defined(RL_MAC_X64)
#include "mac_priv.h"
#include "mach_ipc.h"

#include <stdint.h>
#include <string.h>
#include <time.h>

enum {
    CLASS_MACH = 1,
    CLASS_UNIX = 2,
    CLASS_MDEP = 3,
    MDEP_SET_CTHREAD_SELF64 = 3,
    MAC_ENOSYS = 78,
};

/** @brief The arguments of a call from the registers, then the user stack; skip drops the first (the indirect call's number). */
static bool call_args(rl_ctx *c, uint64_t a[8], unsigned skip, unsigned stack)
{
    uint64_t all[9] = { c->r[RL_X64_RDI], c->r[RL_X64_RSI], c->r[RL_X64_RDX], c->r[RL_X64_R10], c->r[RL_X64_R8],
                        c->r[RL_X64_R9], 0, 0, 0 };
    uint64_t sp = c->r[RL_X64_RSP];
    if (stack && (sp > UINT64_MAX - 8 || !mac_copyin(&all[6], sp + 8, stack * 8)))
        return false;
    for (unsigned i = 0; i < 8; i++)
        a[i] = all[i + skip];
    return true;
}

static int unix_call(rl_ctx *c, uint8_t *mem, uint32_t nr)
{
    uint64_t a[8];
    unsigned skip = 0;
    if (nr == 0) {
        nr = (uint32_t)c->r[RL_X64_RDI];
        skip = 1;
    }
    unsigned past = (nr == 303 || nr == 312 || nr == 369) ? 1 : (nr == 304 || nr == 305 || nr == 374 || nr == 375) ? 2 : 0;
    if (!call_args(c, a, skip, skip + past)) {
        c->r[RL_X64_RAX] = 14;
        c->cf = 1;
        return RL_OK;
    }
    /*
     * An indirect number past the BSD table is SYS_invalid on an Intel Mac's xnu (unix_syscall64): ENOSYS. dyld makes
     * one, 0x7000004, a trap only Rosetta answers, and only for dyld's own AOT region (runtime/tools/macos/sys7.c);
     * relift is no translator, so the kernel's own answer is the one to give, not an unknown call.
     */
    if (nr >= 0x1000000u) {
        if (rl_cfg()->trace_os)
            rl_log(RL_LOG_INFO, "macos", "bsd 0x%x past the table: ENOSYS, as xnu", nr);
        c->r[RL_X64_RAX] = MAC_ENOSYS;
        c->cf = 1;
        return RL_OK;
    }
    bool trace = rl_cfg()->trace_os;
    if (trace)
        mac_log_call("bsd", mac_bsd_name(nr), nr, a);
    uint64_t r[2] = { 0, 0 };
    int pend = 0;
    mac_thread_enter(c, c->pc);
    int err = mac_bsd(c, mem, nr, a, r, &pend);
    if (pend) {
        if (nr == 184)
            mac_signal_check(c, c->pc);
        return RL_PENDING;
    }
    if (err) {
        c->r[RL_X64_RAX] = (uint64_t)err;
        c->cf = 1;
    } else {
        c->r[RL_X64_RAX] = r[0];
        c->r[RL_X64_RDX] = r[1];
        c->cf = 0;
    }
    if (trace)
        rl_log(RL_LOG_INFO, "macos", "  = %s0x%llx", err ? "errno " : "", (unsigned long long)c->r[RL_X64_RAX]);
    return mac_signal_check(c, c->pc);
}

static int x64_syscall(rl_ctx *c, uint8_t *mem)
{
    uint64_t rax = c->r[RL_X64_RAX];
    uint32_t cls = (uint32_t)(rax >> 24) & 0xff, nr = (uint32_t)rax & 0xffffff;
    uint64_t a[8];
    switch (cls) {
    case CLASS_UNIX:
        return unix_call(c, mem, nr);
    case CLASS_MACH:
        if (!call_args(c, a, 0, nr == 47 || nr == 32 ? 2 : nr == 31 || nr == 77 ? 1 : 0)) {
            c->r[RL_X64_RAX] = 1;
            return RL_OK;
        }
        if (rl_cfg()->trace_os)
            mac_log_call("mach", mac_mach_name(nr), nr, a);
        mac_thread_enter(c, c->pc);
        c->r[RL_X64_RAX] = mac_mach(c, mem, nr, a);
        if (rl_cfg()->trace_os)
            rl_log(RL_LOG_INFO, "macos", "  = 0x%llx", (unsigned long long)c->r[RL_X64_RAX]);
        return mac_signal_check(c, c->pc);
    case CLASS_MDEP:
        if (nr == MDEP_SET_CTHREAD_SELF64) {
            if (rl_cfg()->trace_os)
                rl_log(RL_LOG_INFO, "macos", "machdep thread_fast_set_cthread_self64 (0x%llx)",
                       (unsigned long long)c->r[RL_X64_RDI]);
            c->gs_base = c->r[RL_X64_RDI];
            c->r[RL_X64_RAX] = 0;
            return RL_OK;
        }
        break;
    default:
        break;
    }
    rl_report_unknown(0x5836340000000000ull | (rax & 0xffffffffull), "macos",
                      "system call class %u number %u is not implemented (returns ENOSYS)", cls, nr);
    c->r[RL_X64_RAX] = MAC_ENOSYS;
    c->cf = 1;
    return RL_OK;
}

static int x64_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    if (code == RL_X64_TRAP_SYSCALL)
        return x64_syscall(c, mem);
    int h = -1;
    if (code >= RL_X64_FAULT_BASE && code < RL_X64_FAULT_BASE + 0x20u)
        h = mac_x64_fault(c, code - RL_X64_FAULT_BASE, false);
    else if (code >= RL_X64_INT_BASE && code < RL_X64_INT_BASE + 0x100u)
        h = mac_x64_fault(c, code - RL_X64_INT_BASE, true);
    if (h >= 0)
        return h;
    if (code >= RL_X64_FAULT_BASE && code < RL_X64_FAULT_BASE + 0x20u)
        return rl_guest_fatal(c, "trap", "exception %u at guest pc 0x%016llx", code - RL_X64_FAULT_BASE,
                              (unsigned long long)c->pc);
    if (code >= RL_X64_INT_BASE && code < RL_X64_INT_BASE + 0x100u)
        return rl_guest_fatal(c, "trap", "INT 0x%02x at guest pc 0x%016llx", code - RL_X64_INT_BASE,
                              (unsigned long long)c->pc);
    return rl_guest_fatal(c, "trap", "trap 0x%x at guest pc 0x%016llx", code, (unsigned long long)c->pc);
}

/**
 * @brief SGDT and SIDT as an x86_64 process reads them on the Mac (runtime/tools/macos/cpunum.c): GDTR limit 0x97,
 * base all ones; IDTR base 0 with the CPU the thread runs on in the limit (libsystem_malloc takes its low 12 bits as
 * the CPU number for its per-CPU magazines). relift gives CPU 0: a placement hint, never an answer a program shows.
 */
static rl_u128 x64_desc(unsigned which)
{
    if (which == 0)
        return ((rl_u128)UINT64_MAX << 16) | 0x97u;
    return 0;
}

void mac_x64_install(void)
{
    rl_x64_set_desc_hook(x64_desc);
    rl_x64_set_trap_hook(x64_trap);
    rl_x64_set_trampoline(1);
}

static void put(uint64_t off, const void *v, uint64_t n) { rl_vm_kernel_write(&mac.vm, MAC_COMMPAGE + off, v, n); }
static void put8(uint64_t off, uint8_t v) { put(off, &v, 1); }
static void put16(uint64_t off, uint16_t v) { put(off, &v, 2); }
static void put32(uint64_t off, uint32_t v) { put(off, &v, 4); }
static void put64(uint64_t off, uint64_t v) { put(off, &v, 8); }

/**
 * @brief CPUID.1 EDX and ECX of the x86-64 CPU relift lifts (relift-cpu-x86's features: a bit is set exactly when
 * every form of its instructions lifts), given by the build (relift/src/macos.rs). The commpage's feature bits and the
 * hw.optional sysctls come from them, so no feature relift does not lift is advertised, as for arm64.
 */
#if !defined(RL_MAC_X86_CPUID_EDX) || !defined(RL_MAC_X86_CPUID_ECX)
#define RL_MAC_X86_CPUID_EDX 0u
#define RL_MAC_X86_CPUID_ECX 0u
#endif

/** @brief One x86 feature: its commpage bit (cpu_capabilities.h), CPUID.1 register (0 EDX, 1 ECX) and bit, sysctl. */
static const struct {
    uint64_t cap;
    unsigned reg, bit;
    const char *sysctl;
} g_feat[] = {
    { 0x1, 0, 23, "hw.optional.mmx" },
    { 0x2, 0, 25, "hw.optional.sse" },
    { 0x4, 0, 26, "hw.optional.sse2" },
    { 0x8, 1, 0, "hw.optional.sse3" },
    { 0x100, 1, 9, "hw.optional.supplementalsse3" },
    { 0x400, 1, 19, "hw.optional.sse4_1" },
    { 0x800, 1, 20, "hw.optional.sse4_2" },
    { 0x1000, 1, 25, "hw.optional.aes" },
};

static bool feat_on(unsigned i)
{
    uint32_t r = g_feat[i].reg ? (uint32_t)RL_MAC_X86_CPUID_ECX : (uint32_t)RL_MAC_X86_CPUID_EDX;
    return (r >> g_feat[i].bit) & 1;
}

/**
 * @brief The commpage capability bits: the Mac's machine bits for an x86_64 process (x86cap.c: 64-byte lines, fast
 * TLS, 64-bit, 8 CPUs and bit 62; the Mac also sets the SSE family and AES) with the feature bits relift lifts.
 */
uint64_t mac_x86_caps(void)
{
    uint64_t caps = 0x20ull | 0x80ull | 0x200ull | (8ull << 16) | (1ull << 62);
    for (unsigned i = 0; i < sizeof g_feat / sizeof *g_feat; i++)
        if (feat_on(i))
            caps |= g_feat[i].cap;
    return caps;
}

bool mac_x86_feature_sysctl(const char *name, uint32_t *value)
{
    for (unsigned i = 0; i < sizeof g_feat / sizeof *g_feat; i++)
        if (strcmp(g_feat[i].sysctl, name) == 0) {
            *value = feat_on(i);
            return true;
        }
    return false;
}

void mac_commpage(void)
{
    rl_vm_set(&mac.vm, MAC_COMMPAGE, MAC_PAGE, RL_VM_RW, 1, RL_VM_FRESH);
    put(0x000, "commpage 64-bit", 16);
    uint64_t caps = mac_x86_caps();
    put64(0x010, caps);
    put16(0x01E, 14);
    put32(0x020, (uint32_t)caps);
    put16(0x026, 64);
    put32(0x028, 0x00badbadu);
    put32(0x030, 1000);
    put8(0x034, 8);
    put8(0x035, 8);
    put8(0x036, 8);
    put8(0x037, 2);
    put64(0x038, 8ull << 30);
    put32(0x040, 0x573b5eecu);
    put32(0x048, 1);
    put8(0x04D, 14);
    put8(0x04E, 12);
    /* nanotime: tsc_base 0, scale 2^31, shift 1, ns_base 0, generation 1: ns = rdtsc. */
    put64(0x050, 0);
    put32(0x058, 0x80000000u);
    put32(0x05C, 1);
    put64(0x060, 0);
    put32(0x068, 1);
    struct timespec now, up;
    clock_gettime(CLOCK_REALTIME, &now);
    clock_gettime(CLOCK_MONOTONIC, &up);
    int64_t boot_us = ((int64_t)now.tv_sec - up.tv_sec) * 1000000 + (now.tv_nsec - up.tv_nsec) / 1000;
    put64(0x0C8, (uint64_t)boot_us);
    put64(0x100, 1);
    put32(0x10C, 0x01010101u);
    rl_vm_set(&mac.vm, MAC_COMMPAGE, MAC_PAGE, RL_VM_R, 1, RL_VM_KEEP);
}
#endif
