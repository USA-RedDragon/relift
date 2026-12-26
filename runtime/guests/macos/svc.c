/**
 * @file svc.c
 * @brief `svc #0x80`: the number in x16 picks a BSD system call (positive), a Mach trap (negative) or the platform call
 * (0x80000000, code in x3: 2 sets the thread's TSD base, TPIDRRO_EL0). A BSD call returns its results in x0 and x1 with
 * the carry flag clear, or the errno in x0 with the carry flag set; a Mach trap returns its result in x0. Every call
 * is logged with RELIFT_TRACE_OS=1, and one the layer does not answer is reported once (rl_report_unknown) and fails
 * with ENOSYS or KERN_FAILURE.
 */
#include "mac_priv.h"
#include "mach_ipc.h"
#include "mach_vm.h"

#include <errno.h>
#include <string.h>

enum {
    PLATFORM_CALL = 0x80000000u,
    MAC_ENOSYS = 78,
    KERN_FAILURE = 5,
    /* coverage: macos/mach-traps -3 */
    ARM_TRAP_ABSTIME = 3,
    /* coverage: macos/mach-traps -4 */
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
    case EINPROGRESS: return 36;
    case EALREADY: return 37;
    case EDESTADDRREQ: return 39;
    case EMSGSIZE: return 40;
    case EPROTOTYPE: return 41;
    case ENOPROTOOPT: return 42;
    case EPROTONOSUPPORT: return 43;
#ifdef ESOCKTNOSUPPORT
    case ESOCKTNOSUPPORT: return 44;
#endif
    case EAFNOSUPPORT: return 47;
    case EADDRINUSE: return 48;
    case EADDRNOTAVAIL: return 49;
    case ENETDOWN: return 50;
    case ENETUNREACH: return 51;
    case ENETRESET: return 52;
    case ECONNABORTED: return 53;
    case ECONNRESET: return 54;
    case ENOBUFS: return 55;
    case EISCONN: return 56;
    case ENOTCONN: return 57;
#ifdef ESHUTDOWN
    case ESHUTDOWN: return 58;
#endif
    case ETIMEDOUT: return 60;
    case ECONNREFUSED: return 61;
#ifdef EHOSTDOWN
    case EHOSTDOWN: return 64;
#endif
    case EHOSTUNREACH: return 65;
    default: return e > 0 && e <= 34 ? e : 22;
    }
}

bool mac_user_span(uint64_t at, uint64_t n, uint32_t need)
{
    if (!n)
        return true;
    if (!at || !rl_vm_contains(&mac.vm, at, n))
        return false;
    while (n) {
        rl_vm_block b = rl_vm_query(&mac.vm, at);
        if ((b.perm & need) != need || at - b.addr >= b.size)
            return false;
        uint64_t available = b.size - (at - b.addr);
        if (n <= available)
            return true;
        at += available;
        n -= available;
    }
    return true;
}

bool mac_copyin(void *dst, uint64_t at, uint64_t n)
{
    if (!mac_user_span(at, n, RL_VM_R))
        return false;
    if (n)
        memcpy(dst, mac_host(at), n);
    return true;
}

bool mac_copyout(uint64_t at, const void *src, uint64_t n)
{
    if (!mac_user_span(at, n, RL_VM_W))
        return false;
    if (n)
        memcpy(mac_host(at), src, n);
    return true;
}

bool mac_get_str(char *buf, uint64_t at, size_t n)
{
    while (n) {
        size_t part = MAC_PAGE - (at & (MAC_PAGE - 1));
        if (part > n)
            part = n;
        if (!mac_user_span(at, part, RL_VM_R))
            return false;
        const uint8_t *p = mac_host(at), *end = memchr(p, 0, part);
        memcpy(buf, p, end ? (size_t)(end - p) + 1 : part);
        if (end)
            return true;
        at += part;
        buf += part;
        n -= part;
    }
    return false;
}

void mac_log_call(const char *kind, const char *name, int64_t nr, const uint64_t a[8])
{
    rl_log(RL_LOG_INFO, "macos", "%s %lld %s (0x%llx, 0x%llx, 0x%llx, 0x%llx)", kind, (long long)nr, name ? name : "?",
           (unsigned long long)a[0], (unsigned long long)a[1], (unsigned long long)a[2], (unsigned long long)a[3]);
}

#if !defined(RL_MAC_X64)
static int bsd_call(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[8])
{
    bool trace = rl_cfg()->trace_os;
    mac_thread_enter(c, c->pc + 4);
    if (trace)
        mac_log_call("bsd", mac_bsd_name(nr), nr, a);
    uint64_t r[2] = { 0, 0 };
    int pend = 0;
    int err = mac_bsd(c, mem, nr, a, r, &pend);
    if (pend) {
        if (nr == 184)
            mac_signal_check(c, c->pc);
        return RL_PENDING;
    }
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
    return mac_signal_check(c, c->pc + 4);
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
            mac_log_call("platform", "platform_syscall", (int64_t)c->x[3], a);
        if (c->x[3] == 2)
            c->tpidrro_el0 = c->x[0];
        else if (c->x[3] == 3)
            c->x[0] = c->tpidrro_el0;
        return RL_OK;
    }
    /* coverage: macos/bsd-syscalls 0 */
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
        mac_log_call("mach", mac_mach_name(t), nr, a);
    mac_thread_enter(c, c->pc + 4);
    c->x[0] = mac_mach(c, mem, t, a);
    if (rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "macos", "  = 0x%llx", (unsigned long long)c->x[0]);
    return mac_signal_check(c, c->pc + 4);
}

static void put8(uint64_t at, uint8_t v) { rl_vm_kernel_write(&mac.vm, at, &v, 1); }
static void put16(uint64_t at, uint16_t v) { rl_vm_kernel_write(&mac.vm, at, &v, 2); }
static inline void put32(uint64_t at, uint32_t v) { rl_vm_kernel_write(&mac.vm, at, &v, 4); }
static inline void put64(uint64_t at, uint64_t v) { rl_vm_kernel_write(&mac.vm, at, &v, 8); }
#endif

/**
 * @brief The commpage's CPU capability bits (cpu_capabilities.h). The feature bits are relift's macOS CPU profile
 * (cpu_profile.c, generated with the hw.optional sysctls from one table in guests/macos/guest/src/profile.rs, so the
 * two never disagree and no feature relift does not lift is advertised). The rest describe the machine and change no
 * instruction's meaning: 128-byte cache lines, TLS in TPIDRRO_EL0 (kFastThreadLocalStorage), WFE events, and 8 CPUs
 * as hw.ncpu on the Mac the sysctl table was read from.
 */
#if !defined(RL_MAC_X64)
#define CAPS_MACHINE (0x40ull | 0x80ull | 0x1000ull | (8ull << 16))

/** @brief USER_TIMEBASE_SPEC: mach_absolute_time reads CNTVCT_EL0 (not CNTVCTSS_EL0 or Apple's ACNTVCT). */
#define USER_TIMEBASE_SPEC 1

void mac_commpage(void)
{
    static const uint64_t pages[2] = { MAC_COMMPAGE, MAC_COMMPAGE_RO };
    for (int i = 0; i < 2; i++) {
        uint64_t b = pages[i];
        rl_vm_set(&mac.vm, b, MAC_PAGE, RL_VM_RW, 1, RL_VM_FRESH);
        rl_vm_kernel_write(&mac.vm, b, "commpage 64-bit", 16);
        uint64_t caps = mac_cpu_commpage_features | CAPS_MACHINE;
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

#endif

static uint64_t t_sem_signal(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    return mac_sem_signal((uint32_t)a[0], false);
}

static uint64_t t_sem_signal_all(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    return mac_sem_signal((uint32_t)a[0], true);
}

static uint64_t t_sem_wait(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    return mac_sem_wait((uint32_t)a[0], -1);
}

static uint64_t t_sem_wait_signal(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    uint32_t kr = mac_sem_signal((uint32_t)a[1], false);
    return kr ? kr : mac_sem_wait((uint32_t)a[0], -1);
}

/** @brief semaphore_timedwait_trap: sec and nsec as the trap passes them. */
static uint64_t t_sem_timedwait(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    return mac_sem_wait((uint32_t)a[0], (int64_t)(uint32_t)a[1] * 1000000000 + (int64_t)(uint32_t)a[2]);
}

static uint64_t t_sem_timedwait_signal(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    uint32_t kr = mac_sem_signal((uint32_t)a[1], false);
    return kr ? kr : mac_sem_wait((uint32_t)a[0], (int64_t)(uint32_t)a[2] * 1000000000 + (int64_t)(uint32_t)a[3]);
}

static uint64_t t_mach_msg2(rl_ctx *c, const uint64_t a[8])
{
    return mac_mach_msg2(c, a);
}

/** @brief mach_timebase_info: 125/3 (24 MHz ticks) on Apple silicon; 1/1 for an x86_64 process, whose ticks are
 * nanoseconds (rdtsc and the commpage's scale, runtime/tools/macos/x86cap.c). */
#if defined(RL_MAC_X64)
static const uint32_t timebase[2] = { 1, 1 };
#else
static const uint32_t timebase[2] = { 125, 3 };
#endif

/** @brief The Mac answers KERN_SUCCESS even when the info address cannot be written (oracle timer1.c). */
static uint64_t t_timebase_info(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    mac_copyout(a[0], timebase, sizeof timebase);
    return 0;
}

/** @brief The Mach traps the layer answers, by trap number: one handler per number, each entry naming the xnu trap it
 * answers (tests/test_macos.c checks every name against names.c, from xnu's mach_trap_table). */
static const mac_trap mach_traps[] = {
    /* coverage: macos/mach-traps 10 */
    [10] = { "_kernelrpc_mach_vm_allocate_trap", mac_t_vm_allocate },
    /// coverage: macos/mach-traps 11
    [11] = { "_kernelrpc_mach_vm_purgable_control_trap", mac_t_vm_purgable_control },
    /* coverage: macos/mach-traps 12 */
    [12] = { "_kernelrpc_mach_vm_deallocate_trap", mac_t_vm_deallocate },
    [13] = { "task_dyld_process_info_notify_get_trap", mac_t_dyld_notify_get },
    /* coverage: macos/mach-traps 14 */
    [14] = { "_kernelrpc_mach_vm_protect_trap", mac_t_vm_protect },
    /* coverage: macos/mach-traps 15 */
    [15] = { "_kernelrpc_mach_vm_map_trap", mac_t_vm_map },
    /* coverage: macos/mach-traps 16 */
    [16] = { "_kernelrpc_mach_port_allocate_trap", mac_t_port_allocate },
    /* coverage: macos/mach-traps 18 */
    [18] = { "_kernelrpc_mach_port_deallocate_trap", mac_t_port_deallocate },
    /* coverage: macos/mach-traps 19 */
    [19] = { "_kernelrpc_mach_port_mod_refs_trap", mac_t_port_mod_refs },
    /// coverage: macos/mach-traps 20
    [20] = { "_kernelrpc_mach_port_move_member_trap", mac_t_port_move_member },
    /* coverage: macos/mach-traps 21 */
    [21] = { "_kernelrpc_mach_port_insert_right_trap", mac_t_port_insert_right },
    /// coverage: macos/mach-traps 22
    [22] = { "_kernelrpc_mach_port_insert_member_trap", mac_t_port_insert_member },
    /// coverage: macos/mach-traps 23
    [23] = { "_kernelrpc_mach_port_extract_member_trap", mac_t_port_extract_member },
    /* coverage: macos/mach-traps 24 */
    [24] = { "_kernelrpc_mach_port_construct_trap", mac_t_port_construct },
    /* coverage: macos/mach-traps 25 */
    [25] = { "_kernelrpc_mach_port_destruct_trap", mac_t_port_destruct },
    /* coverage: macos/mach-traps 26 */
    [26] = { "mach_reply_port", mac_t_reply_port },
    /* coverage: macos/mach-traps 27 */
    [27] = { "thread_self_trap", mac_t_thread_self },
    /* coverage: macos/mach-traps 28 */
    [28] = { "task_self_trap", mac_t_task_self },
    /* coverage: macos/mach-traps 29 */
    [29] = { "host_self_trap", mac_t_host_self },
    /// coverage: macos/mach-traps 31
    [31] = { "mach_msg_trap", mac_t_mach_msg },
    /// coverage: macos/mach-traps 32
    [32] = { "mach_msg_overwrite_trap", mac_t_mach_msg_overwrite },
    /* coverage: macos/mach-traps 33 */
    [33] = { "semaphore_signal_trap", t_sem_signal },
    /* coverage: macos/mach-traps 34 */
    [34] = { "semaphore_signal_all_trap", t_sem_signal_all },
    [35] = { "semaphore_signal_thread_trap", mac_t_sem_signal_thread },
    /* coverage: macos/mach-traps 36 */
    [36] = { "semaphore_wait_trap", t_sem_wait },
    /* coverage: macos/mach-traps 37 */
    [37] = { "semaphore_wait_signal_trap", t_sem_wait_signal },
    /* coverage: macos/mach-traps 38 */
    [38] = { "semaphore_timedwait_trap", t_sem_timedwait },
    /* coverage: macos/mach-traps 39 */
    [39] = { "semaphore_timedwait_signal_trap", t_sem_timedwait_signal },
    /// coverage: macos/mach-traps 40
    [40] = { "_kernelrpc_mach_port_get_attributes_trap", mac_t_port_get_attributes },
    /* coverage: macos/mach-traps 41 */
    [41] = { "_kernelrpc_mach_port_guard_trap", mac_t_port_guard },
    /* coverage: macos/mach-traps 42 */
    [42] = { "_kernelrpc_mach_port_unguard_trap", mac_t_port_unguard },
    [43] = { "mach_generate_activity_id", mac_t_activity_id },
    [44] = { "task_name_for_pid", mac_t_task_name_for_pid },
    [45] = { "task_for_pid", mac_t_task_for_pid },
    [46] = { "pid_for_task", mac_t_pid_for_task },
    /* coverage: macos/mach-traps 47 */
    [47] = { "mach_msg2_trap", t_mach_msg2 },
    [48] = { "macx_swapon", mac_t_macx },
    [49] = { "macx_swapoff", mac_t_macx_swapoff },
    /* coverage: macos/mach-traps 50 */
    [50] = { "thread_get_special_reply_port", mac_t_special_reply_port },
    [51] = { "macx_triggers", mac_t_macx },
    [52] = { "macx_backing_store_suspend", mac_t_macx },
    [53] = { "macx_backing_store_recovery", mac_t_macx },
    [58] = { "pfz_exit", mac_t_pfz_exit },
    [59] = { "swtch_pri", mac_t_swtch_pri },
    [60] = { "swtch", mac_t_swtch },
    [61] = { "thread_switch", mac_t_thread_switch },
    [62] = { "clock_sleep_trap", mac_t_clock_sleep },
    [63] = { "mach_vm_reclaim_update_kernel_accounting_trap", mac_t_reclaim_account },
    /// coverage: macos/mach-traps 70
    [70] = { "host_create_mach_voucher_trap", mac_t_voucher_create },
    /// coverage: macos/mach-traps 72
    [72] = { "mach_voucher_extract_attr_recipe_trap", mac_t_voucher_extract },
    /// coverage: macos/mach-traps 76
    [76] = { "_kernelrpc_mach_port_type_trap", mac_t_port_type },
    /// coverage: macos/mach-traps 77
    [77] = { "_kernelrpc_mach_port_request_notification_trap", mac_t_port_request_notification },
    /* coverage: macos/mach-traps 89 */
    [89] = { "mach_timebase_info_trap", t_timebase_info },
    [90] = { "mach_wait_until_trap", mac_t_wait_until },
    [91] = { "mk_timer_create_trap", mac_t_timer_create },
    [92] = { "mk_timer_destroy_trap", mac_t_timer_destroy },
    [93] = { "mk_timer_arm_trap", mac_t_timer_arm },
    [94] = { "mk_timer_cancel_trap", mac_t_timer_cancel },
    [95] = { "mk_timer_arm_leeway_trap", mac_t_timer_arm_leeway },
    [96] = { "debug_control_port_for_pid", mac_t_debug_port_for_pid },
    [100] = { "iokit_user_client_trap", mac_t_iokit_user_client },
};

const mac_trap *mac_mach_trap(uint32_t nr)
{
    if (nr >= sizeof mach_traps / sizeof *mach_traps || !mach_traps[nr].fn)
        return NULL;
    return &mach_traps[nr];
}

uint64_t mac_mach(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[8])
{
    (void)mem;
    const mac_trap *t = mac_mach_trap(nr);
    if (t)
        return t->fn(c, a);
    if (rl_report_unknown(0x4d41430000000000ull | nr, "macos", "Mach trap %u (%s) is not implemented (returns KERN_FAILURE)", nr,
                          mac_mach_name(nr) ? mac_mach_name(nr) : "?"))
        rl_log(RL_LOG_WARN, "macos", "arguments 0x%llx 0x%llx 0x%llx", (unsigned long long)a[0], (unsigned long long)a[1],
               (unsigned long long)a[2]);
    return KERN_FAILURE;
}