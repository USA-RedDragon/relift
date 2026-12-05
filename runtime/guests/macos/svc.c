/**
 * @file svc.c
 * @brief `svc #0x80`: the number in x16 picks a BSD system call (positive), a Mach trap (negative) or the platform call
 * (0x80000000, code in x3: 2 sets the thread's TSD base, TPIDRRO_EL0). A BSD call returns its results in x0 and x1 with
 * the carry flag clear, or the errno in x0 with the carry flag set; a Mach trap returns its result in x0. Every call
 * is logged with RELIFT_TRACE_OS=1, and one the layer does not answer is reported once (rl_report_unknown) and fails
 * with ENOSYS or KERN_FAILURE.
 */
#include "mac_priv.h"

#include <errno.h>
#include <string.h>

enum {
    PLATFORM_CALL = 0x80000000u,
    MAC_ENOSYS = 78,
    KERN_FAILURE = 5,
    ARM_TRAP_ABSTIME = 3,
    ARM_TRAP_CONTTIME = 4,
};

int mac_errno(int e)
{
    switch (e) {
    case EAGAIN: return 35;
    case EDEADLK: return 11;
    case ENAMETOOLONG: return 63;
    case ENOLCK: return 77;
    case ENOSYS: return MAC_ENOSYS;
    case ENOTEMPTY: return 66;
    case ELOOP: return 62;
    case ENOTSOCK: return 38;
    case EOPNOTSUPP: return 102;
    case EOVERFLOW: return 84;
    default: return e > 0 && e <= 34 ? e : 22;
    }
}

bool mac_get_str(char *buf, uint64_t at, size_t n)
{
    for (size_t i = 0; i + 1 < n; i++) {
        if (!rl_vm_contains(&mac.vm, at + i, 1))
            return false;
        buf[i] = (char)mac.vm.base[at + i];
        if (!buf[i])
            return true;
    }
    buf[n - 1] = 0;
    return true;
}

static void log_call(const char *kind, const char *name, int64_t nr, const uint64_t a[8])
{
    rl_log(RL_LOG_INFO, "macos", "%s %lld %s (0x%llx, 0x%llx, 0x%llx, 0x%llx)", kind, (long long)nr, name ? name : "?",
           (unsigned long long)a[0], (unsigned long long)a[1], (unsigned long long)a[2], (unsigned long long)a[3]);
}

static int bsd_call(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[8])
{
    bool trace = rl_cfg()->trace_os;
    if (trace)
        log_call("bsd", mac_bsd_name(nr), nr, a);
    uint64_t r[2] = { 0, 0 };
    int pend = 0;
    int err = mac_bsd(c, mem, nr, a, r, &pend);
    if (pend)
        return RL_PENDING;
    if (err) {
        c->x[0] = (uint64_t)err;
        c->nzcv[2] = 1;
    } else {
        c->x[0] = r[0];
        c->x[1] = r[1];
        c->nzcv[2] = 0;
    }
    if (trace)
        rl_log(RL_LOG_INFO, "macos", "  = %s0x%llx", err ? "errno " : "", (unsigned long long)c->x[0]);
    return RL_OK;
}

int rl_svc(rl_ctx *c, uint8_t *mem, uint32_t imm)
{
    (void)imm;
    rl_clrex(&c->excl);
    int64_t nr = (int64_t)(int32_t)(uint32_t)c->x[16];
    uint64_t a[8];
    for (int i = 0; i < 8; i++)
        a[i] = c->x[i];
    if ((uint32_t)c->x[16] == PLATFORM_CALL) {
        if (rl_cfg()->trace_os)
            log_call("platform", "platform_syscall", (int64_t)c->x[3], a);
        if (c->x[3] == 2)
            c->tpidrro_el0 = c->x[0];
        else if (c->x[3] == 3)
            c->x[0] = c->tpidrro_el0;
        return RL_OK;
    }
    if (nr == 0) {
        for (int i = 0; i < 7; i++)
            a[i] = c->x[i + 1];
        a[7] = 0;
        return bsd_call(c, mem, (uint32_t)c->x[0], a);
    }
    if (nr > 0)
        return bsd_call(c, mem, (uint32_t)nr, a);
    uint32_t t = (uint32_t)(-nr);
    if (t == ARM_TRAP_ABSTIME || t == ARM_TRAP_CONTTIME) {
        c->x[0] = rl_mrs_cntpct(c);
        return RL_OK;
    }
    if (rl_cfg()->trace_os)
        log_call("mach", mac_mach_name(t), nr, a);
    c->x[0] = mac_mach(c, mem, t, a);
    if (rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "macos", "  = 0x%llx", (unsigned long long)c->x[0]);
    return RL_OK;
}

static void put8(uint64_t at, uint8_t v) { rl_vm_kernel_write(&mac.vm, at, &v, 1); }
static void put16(uint64_t at, uint16_t v) { rl_vm_kernel_write(&mac.vm, at, &v, 2); }
static void put32(uint64_t at, uint32_t v) { rl_vm_kernel_write(&mac.vm, at, &v, 4); }
static void put64(uint64_t at, uint64_t v) { rl_vm_kernel_write(&mac.vm, at, &v, 8); }

/**
 * @brief The commpage's CPU capability bits (cpu_capabilities.h): the CPU relift models for macOS
 * (`Features::APPLE_M2` in cpus/arm64), so libSystem's resolvers only pick code relift lifts and runs exactly. Every
 * instruction-set bit is a feature of that profile; the rest describe the machine:
 * - FP16, AdvSIMD, AdvSIMD half-precision conversions, VFP, FMA, FHM, the ARMv8 Crypto extension, CRC32, LSE, LSE2,
 *   SHA512, SHA3, FCMA, FlagM, FlagM2, DotProd, RDM, SB, FRINTTS, LRCPC, LRCPC2, JSCVT, PAuth, DPB, DPB2, CSV2, CSV3
 *   and DIT: in the profile, each lifted from the Sail model.
 * - 128-byte cache lines, TLS in TPIDRRO_EL0 (kFastThreadLocalStorage), WFE events and uncacheable normal memory: the
 *   M2's, which change no instruction's meaning.
 * - 8 CPUs, as hw.ncpu on the Mac the sysctl table was read from.
 * Left clear although the M2 sets them: kHasArmv8GPI (FEAT_PACIMP, Apple's own pointer authentication algorithm;
 * relift computes QARMA5, the profile's PACQARMA5) and kHasFP_SyncExceptions (FPCR trap enables, which relift does not
 * implement). No bit names MTE, ECV or Apple's SPRR and TPRO registers; those paths are chosen elsewhere (USER_TIMEBASE
 * below; the Apple-parameter and sysctl answers for TPRO).
 */
#define CAPS_ISA                                                                                                      \
    (0x8ull | 0x100ull | 0x200ull | 0x400ull | 0x2000ull | 0x4000ull | 0x1000000ull | 0x2000000ull | 0x4000000ull |   \
     0x80000000ull | 0x100000000ull | 0x200000000ull | 0x10000000000ull | 0x20000000000ull | 0x40000000000ull |       \
     0x80000000000ull | 0x200000000000ull | 0x400000000000ull | 0x1000000000000ull | 0x2000000000000ull |              \
     0x4000000000000ull | 0x8000000000000ull | 0x10000000000000ull | 0x20000000000000ull | 0x40000000000000ull |       \
     0x80000000000000ull | 0x100000000000000ull | 0x200000000000000ull)
#define CAPS_MACHINE (0x40ull | 0x80ull | 0x800ull | 0x1000ull)
#define CAPS_NCPU (8ull << 16)
#define CAPS (CAPS_ISA | CAPS_MACHINE | CAPS_NCPU)

/** @brief USER_TIMEBASE_SPEC: mach_absolute_time reads CNTVCT_EL0 (not CNTVCTSS_EL0 or Apple's ACNTVCT). */
#define USER_TIMEBASE_SPEC 1

void mac_commpage(void)
{
    static const uint64_t pages[2] = { MAC_COMMPAGE, MAC_COMMPAGE_RO };
    for (int i = 0; i < 2; i++) {
        uint64_t b = pages[i];
        rl_vm_set(&mac.vm, b, MAC_PAGE, RL_VM_RW, 1, RL_VM_FRESH);
        rl_vm_kernel_write(&mac.vm, b, "commpage 64-bit", 16);
        uint64_t caps = CAPS;
        put64(b + 0x10, caps);
        put16(b + 0x1E, 3);
        put32(b + 0x20, (uint32_t)caps);
        put8(b + 0x22, 8);
        put8(b + 0x24, 14);
        put8(b + 0x25, 14);
        put16(b + 0x26, 128);
        put8(b + 0x2F, 2);
        put8(b + 0x34, 8);
        put8(b + 0x35, 8);
        put8(b + 0x36, 8);
        put8(b + 0x37, 14);
        put64(b + 0x38, 8ull << 30);
        put32(b + 0x80, 0xda33d83du);
        put64(b + 0x88, 0);
        put8(b + 0x90, USER_TIMEBASE_SPEC);
        put8(b + 0x91, 1);
        rl_vm_set(&mac.vm, b, MAC_PAGE, RL_VM_R, 1, RL_VM_KEEP);
    }
}

uint32_t mac_new_port(void)
{
    uint32_t n = mac.next_port;
    mac.next_port += 0x100;
    return n;
}

/** @brief The semaphore traps: 33 signal, 34 signal_all, 36 wait, 37 wait_signal, 38 timedwait, 39 timedwait_signal
 * (sec and nsec as the trap passes them). */
static uint64_t sem_trap(uint32_t nr, const uint64_t a[8])
{
    uint32_t p = (uint32_t)a[0];
    switch (nr) {
    case 33:
        return mac_sem_signal(p, false);
    case 34:
        return mac_sem_signal(p, true);
    case 36:
        return mac_sem_wait(p, -1);
    case 37: {
        uint32_t kr = mac_sem_signal((uint32_t)a[1], false);
        return kr ? kr : mac_sem_wait(p, -1);
    }
    case 38:
        return mac_sem_wait(p, (int64_t)(uint32_t)a[1] * 1000000000 + (int64_t)(uint32_t)a[2]);
    default: {
        uint32_t kr = mac_sem_signal((uint32_t)a[1], false);
        return kr ? kr : mac_sem_wait(p, (int64_t)(uint32_t)a[2] * 1000000000 + (int64_t)(uint32_t)a[3]);
    }
    }
}

uint64_t mac_mach(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[8])
{
    (void)c;
    (void)mem;
    switch (nr) {
    case 26:
    case 50:
        return mac_new_port();
    case 27:
        return 0x203;
    case 28:
        return 0x103;
    case 29:
        return 0x303;
    case 10: {
        uint64_t at = 0;
        rl_vm_kernel_read(&mac.vm, &at, a[1], 8);
        if (!(a[3] & 1) && at) {
            uint64_t size = (a[2] + MAC_PAGE - 1) & ~(MAC_PAGE - 1);
            rl_vm_set(&mac.vm, at, size, RL_VM_RW, 1, RL_VM_FRESH);
        } else {
            at = mac_alloc(a[2], 3);
            if (!at)
                return 3;
        }
        put64(a[1], at);
        return 0;
    }
    case 15: {
        uint64_t at = mac_alloc(a[2], (uint32_t)a[5] | 3);
        if (!at)
            return 3;
        put64(a[1], at);
        return 0;
    }
    case 12:
        return 0;
    case 14: {
        uint64_t lo = a[1] & ~(MAC_PAGE - 1), hi = (a[1] + a[2] + MAC_PAGE - 1) & ~(MAC_PAGE - 1);
        rl_vm_set(&mac.vm, lo, hi - lo, mac_vm_perm((uint32_t)a[4]), 1, RL_VM_KEEP);
        return 0;
    }
    case 16: {
        uint32_t n = mac_new_port();
        put32(a[2], n);
        return 0;
    }
    case 24: {
        uint32_t n = mac_new_port();
        put32(a[3], n);
        return 0;
    }
    case 18:
    case 19:
    case 21:
    case 25:
    case 33:
    case 34:
    case 36:
    case 37:
    case 38:
    case 39:
        return sem_trap(nr, a);
    case 35:
    case 41:
    case 42:
    case 59:
    case 61:
        return 0;
    case 47:
        return mac_mach_msg2(c, a);
    case 89:
        put32(a[0], 125);
        put32(a[0] + 4, 3);
        return 0;
    default:
        if (rl_report_unknown(0x4d41430000000000ull | nr, "macos", "Mach trap %u (%s) is not implemented (returns KERN_FAILURE)", nr,
                              mac_mach_name(nr) ? mac_mach_name(nr) : "?"))
            rl_log(RL_LOG_WARN, "macos", "arguments 0x%llx 0x%llx 0x%llx", (unsigned long long)a[0], (unsigned long long)a[1],
                   (unsigned long long)a[2]);
        return KERN_FAILURE;
    }
}
