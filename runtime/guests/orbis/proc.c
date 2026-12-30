/**
 * @file proc.c
 * @brief Raw process queries for the single guest process and its threads.
 */
#include "orbis_int.h"
#include "hle_handlers.h"

#include <stdatomic.h>

enum {
    PROC_PID = RL_ORBIS_PROC_PID, PROC_PARENT = 0, PROC_UID = RL_ORBIS_PROC_UID, PROC_GID = 1000,
    UMASK_DEFAULT = 022, UMASK_ALLPERMS = 07777,
    LIMIT_NOFILE = 8, LIMIT_COUNT = 15,
    USAGE_CHILDREN = -1, USAGE_SELF = 0, USAGE_THREAD = 1,
    SCHED_OTHER_GUEST = 2, SCHED_RR_GUEST = 3,
};

static atomic_uint g_umask = UMASK_DEFAULT;
static atomic_int g_nice;

unsigned rl_orbis_creation_mode(unsigned mode)
{
    return mode & ~atomic_load_explicit(&g_umask, memory_order_relaxed);
}

void rl_orbis_proc_file_identity(uint32_t *uid, uint32_t *gid, uint16_t *mode)
{
    *uid = PROC_UID;
    *gid = PROC_GID;
    *mode = (uint16_t)rl_orbis_creation_mode(*mode);
}
static atomic_bool g_identity_logged;

void rl_orbis_proc_reset(void)
{
    atomic_store_explicit(&g_umask, UMASK_DEFAULT, memory_order_relaxed);
    atomic_store_explicit(&g_nice, 0, memory_order_relaxed);
    atomic_store_explicit(&g_identity_logged, false, memory_order_relaxed);
}

static void virtual_identity_notice(uint32_t nr)
{
    if (!atomic_exchange_explicit(&g_identity_logged, true, memory_order_relaxed))
        rl_log(RL_LOG_WARN, "orbis-process", "syscall %u: returning unmeasured virtual process IDs or credential status", nr);
}

static bool copy_in(uint64_t addr, void *out, size_t n)
{
    return rl_orbis_guest_accessible(addr, n, RL_VM_R) && rl_orbis_read(addr, out, n);
}

static int64_t copy_out(uint64_t addr, const void *in, size_t n)
{
    return rl_orbis_guest_accessible(addr, n, RL_VM_W) && rl_orbis_write(addr, in, n) ? 0 : -RL_ORBIS_EFAULT;
}

static const char *limits(bool set, uint32_t which, uint64_t addr, int64_t *result)
{
    int64_t requested[2];
    if (set && !copy_in(addr, requested, sizeof requested)) {
        *result = -RL_ORBIS_EFAULT;
        return NULL;
    }
    if (which >= LIMIT_COUNT) {
        *result = -RL_ORBIS_EINVAL;
        return NULL;
    }
    if (which != LIMIT_NOFILE)
        return set ? "setrlimit: resource not modeled" : "getrlimit: resource not modeled";

    const int64_t cap = rl_orbis_fd_limit();
    const int64_t current[2] = { cap, cap };
    if (!set) {
        *result = copy_out(addr, current, sizeof current);
        return NULL;
    }
    for (size_t i = 0; i < 2; ++i)
        if (requested[i] < 0 || requested[i] > cap) {
            *result = -RL_ORBIS_EPERM;
            return NULL;
        }
    if (requested[0] != cap || requested[1] != cap)
        return "setrlimit: descriptor limit changes not enforced";
    *result = 0;
    return NULL;
}

static const char *usage(int32_t who, uint64_t addr, int64_t *result)
{
    switch (who) {
    case USAGE_CHILDREN: {
        const int64_t zero[18] = { 0 };
        *result = copy_out(addr, zero, sizeof zero);
        return NULL;
    }
    case USAGE_SELF: return "getrusage: guest process accounting unavailable";
    case USAGE_THREAD: return "getrusage: guest thread accounting unavailable";
    default:
        *result = -RL_ORBIS_EINVAL;
        return NULL;
    }
}

static int64_t sched_query(uint32_t nr, int32_t pid, uint64_t addr)
{
    rl_orbis_sched sched;
    if ((pid != 0 && pid != PROC_PID) || !rl_orbis_proc_sched(pid == 0, &sched))
        return -RL_ORBIS_ESRCH;
    if (nr == 330)
        return sched.policy;
    return copy_out(addr, &sched.priority, sizeof sched.priority);
}

/** @brief FreeBSD eec2228f kern_sysctl.c sys___sysctl and sysctl_old_user;
 * kern_mib.c exposes CTL_HW.HW_PAGESIZE as a read-only int.
 */
static const char *sysctl_query(const rl_orbis_call *k, int64_t *result)
{
    uint32_t name[24], count = (uint32_t)k->a[1];
    uint64_t old = k->a[2], lenp = k->a[3], capacity = 0;
    const uint32_t page = RL_ORBIS_PAGE;
    if (count < 2 || count > 24) {
        *result = -RL_ORBIS_EINVAL;
        return NULL;
    }
    *result = -RL_ORBIS_EFAULT;
    if (!copy_in(k->a[0], name, count * sizeof *name) || (lenp && !copy_in(lenp, &capacity, sizeof capacity)) ||
        (old && capacity && !rl_orbis_guest_accessible(old, capacity, RL_VM_W)) ||
        (k->a[4] && k->a[5] && !rl_orbis_guest_accessible(k->a[4], k->a[5], RL_VM_R)))
        return NULL;
    if (count != 2 || name[0] != 6 || name[1] != 7)
        return "__sysctl: unsupported MIB";
    if (k->a[4]) {
        *result = -RL_ORBIS_EPERM;
        return NULL;
    }
    uint64_t used = old && capacity < sizeof page ? capacity : sizeof page;
    if ((old && used && copy_out(old, &page, used)) || (lenp && copy_out(lenp, &used, sizeof used)))
        return NULL;
    *result = used < sizeof page ? -RL_ORBIS_ENOMEM : 0;
    return NULL;
}

static int64_t retain_ids(const rl_orbis_call *k, unsigned count, uint32_t existing)
{
    for (unsigned i = 0; i < count; i++) {
        const uint32_t id = (uint32_t)k->a[i];
        if (id != existing && !(count > 1 && id == UINT32_MAX))
            return -RL_ORBIS_EPERM;
    }
    return 0;
}

static const char *reject_group_change(uint32_t count, uint64_t addr, int64_t *result)
{
    uint32_t group;
    if (count > INT32_MAX)
        *result = -RL_ORBIS_EINVAL;
    else if (count > 1)
        return "setgroups: guest group-list limit is unverified";
    else if (count && !copy_in(addr, &group, sizeof group))
        *result = -RL_ORBIS_EFAULT;
    else
        *result = -RL_ORBIS_EPERM;
    return NULL;
}

static int64_t proc_nice(uint32_t nr, uint32_t which, uint32_t who, int32_t requested)
{
    enum { NICE_PROCESS = 0, NICE_GROUP = 1, NICE_USER = 2 };
    switch (which) {
    case NICE_PROCESS: case NICE_GROUP:
        if (who && who != PROC_PID)
            return -RL_ORBIS_ESRCH;
        break;
    case NICE_USER:
        if (who && who != PROC_UID)
            return -RL_ORBIS_ESRCH;
        break;
    default:
        return -RL_ORBIS_EINVAL;
    }
    int current = atomic_load_explicit(&g_nice, memory_order_relaxed);
    if (nr == 100)
        return current;
    const int next = requested > 20 ? 20 : requested < -20 ? -20 : requested;
    do {
        if (next < current)
            return -RL_ORBIS_EACCES;
    } while (!atomic_compare_exchange_weak_explicit(&g_nice, &current, next, memory_order_relaxed,
                                                      memory_order_relaxed));
    return 0;
}

static int64_t sched_modify(const rl_orbis_call *k, uint32_t nr, uint32_t pid)
{
    int32_t priority;
    if (!copy_in(k->a[nr == 327 ? 1 : 2], &priority, sizeof priority))
        return -RL_ORBIS_EFAULT;
    if (pid && pid != PROC_PID)
        return -RL_ORBIS_ESRCH;
    if (nr == 329) {
        rl_orbis_sched current;
        return rl_orbis_proc_sched(pid == 0, &current) ? -RL_ORBIS_EPERM : -RL_ORBIS_ESRCH;
    }
    return -rl_orbis_proc_setprio(pid == 0, priority);
}

static const char *wait_without_children(const rl_orbis_call *k, bool wait6, int64_t *result)
{
    enum { WAIT_NOHANG = 1, WAIT_STOPPED = 2, WAIT_CONTINUED = 4, WAIT_NOWAIT = 8, WAIT_EXITED = 16, WAIT_TRAPPED = 32 };
    const uint32_t known = WAIT_NOHANG | WAIT_STOPPED | WAIT_CONTINUED | WAIT_NOWAIT | WAIT_EXITED | WAIT_TRAPPED;
    const uint32_t events = WAIT_STOPPED | WAIT_CONTINUED | WAIT_EXITED | WAIT_TRAPPED;
    const uint32_t compat = UINT32_C(0x80000000);
    const uint32_t options = (uint32_t)k->a[wait6 ? 3 : 2];
    if ((options & ~(known | compat)) || (wait6 && !(options & events)))
        *result = -RL_ORBIS_EINVAL;
    else
        *result = -RL_ORBIS_ECHILD;
    return NULL;
}

const char *rl_orbis_proc_syscall(rl_orbis_call *k, uint32_t nr, int64_t *result)
{
    const uint32_t a = (uint32_t)k->a[0];
    switch (nr) {
    case 20: case 24: case 25: case 39: case 43: case 47: case 79: case 81: case 253: case 360: case 361:
        virtual_identity_notice(nr);
        break;
    default: break;
    }
    switch (nr) {
    case 7: return wait_without_children(k, false, result);
    case 677: return wait_without_children(k, true, result);
    case 96: case 100:
        *result = proc_nice(nr, a, (uint32_t)k->a[1], (int32_t)k->a[2]);
        return NULL;
    case 327: case 329:
        *result = sched_modify(k, nr, a);
        return NULL;
    case 82: {
        const int32_t group = (int32_t)k->a[1];
        if (group < 0)
            *result = -RL_ORBIS_EINVAL;
        else if (a && a != PROC_PID)
            *result = -RL_ORBIS_ESRCH;
        else if (group && group != PROC_PID)
            *result = -RL_ORBIS_EPERM;
        else
            return "setpgid: virtual session leadership is not modeled";
        return NULL;
    }
    case 147:
        *result = -RL_ORBIS_EPERM;
        return NULL;
    case 310:
        if (!a || a == PROC_PID)
            return "getsid: virtual session ID is not modeled";
        *result = -RL_ORBIS_ESRCH;
        return NULL;
    case 37: {
        const uint32_t sig = (uint32_t)k->a[1];
        if (sig > 128) {
            *result = -RL_ORBIS_EINVAL;
            return NULL;
        }
        if ((int32_t)a <= 0)
            return "kill: process-group selectors are not modeled";
        if (a != PROC_PID) {
            *result = -RL_ORBIS_ESRCH;
            return NULL;
        }
        *result = 0;
        return sig ? rl_orbis_process_signal(k, sig) : NULL;
    }
    case 202: return sysctl_query(k, result);
    case 456: {
        const uint32_t sig = (uint32_t)k->a[1];
        if (sig > 128 || (int32_t)a <= 0)
            *result = -RL_ORBIS_EINVAL;
        else if (a != PROC_PID)
            *result = -RL_ORBIS_ESRCH;
        else if (sig)
            return "sigqueue: queued signal payloads are not modeled";
        else
            *result = 0;
        return NULL;
    }
    case 481:
        if (a != PROC_PID && (a != UINT32_MAX || k->a[1] == UINT64_MAX)) {
            *result = -RL_ORBIS_ESRCH;
            return NULL;
        }
        return rl_orbis_thr_kill2(k->c, k->a[1], (int32_t)k->a[2], result);
    case 207:
        if (a != 0 && a != PROC_PID) {
            *result = -RL_ORBIS_ESRCH;
            break;
        }
        virtual_identity_notice(nr);
        *result = PROC_PID;
        break;
    case 20: case 81: *result = PROC_PID; break;
    case 24: case 25: *result = PROC_UID; break;
    case 39: *result = PROC_PARENT; break;
    case 43: case 47: *result = PROC_GID; break;
    case 23: case 183: *result = retain_ids(k, 1, PROC_UID); break;
    case 181: case 182: *result = retain_ids(k, 1, PROC_GID); break;
    case 126: *result = retain_ids(k, 2, PROC_UID); break;
    case 127: *result = retain_ids(k, 2, PROC_GID); break;
    case 311: *result = retain_ids(k, 3, PROC_UID); break;
    case 312: *result = retain_ids(k, 3, PROC_GID); break;
    case 80: return reject_group_change(a, k->a[1], result);
    case 60: *result = atomic_exchange_explicit(&g_umask, a & UMASK_ALLPERMS, memory_order_relaxed); break;
    case 117: return usage((int32_t)a, k->a[1], result);
    case 194: case 195: return limits(nr == 195, a, k->a[1], result);
    case 79: {
        const uint32_t group = PROC_GID;
        *result = a ? copy_out(k->a[1], &group, sizeof group) : 0;
        if (!*result)
            *result = 1;
        break;
    }
    case 253: *result = 0; break;
    case 360: case 361: {
        const uint32_t id = nr == 360 ? PROC_UID : PROC_GID;
        *result = 0;
        for (unsigned i = 0; i < 3; i++) {
            int64_t e = k->a[i] ? copy_out(k->a[i], &id, sizeof id) : 0;
            if (!*result)
                *result = e;
        }
        break;
    }
    case 328: case 330: *result = sched_query(nr, (int32_t)a, k->a[1]); break;
    case 331: *result = (int64_t)h_sched_yield(k); break;
    case 332: case 333:
        if (a != RL_ORBIS_SCHED_FIFO && a != SCHED_OTHER_GUEST && a != SCHED_RR_GUEST)
            *result = -RL_ORBIS_EINVAL;
        else
            *result = nr == 332 ? RL_ORBIS_PRIO_MAX : RL_ORBIS_PRIO_MIN;
        break;
    case 334:
        if (a && a != PROC_PID)
            *result = -RL_ORBIS_ESRCH;
        else if (!k->a[1] || !rl_orbis_guest_accessible(k->a[1], 2 * sizeof(int64_t), RL_VM_W))
            *result = -RL_ORBIS_EFAULT;
        else
            return "sched_rr_get_interval: guest scheduler quantum unavailable";
        break;
    default: return "process syscall not modeled";
    }
    return NULL;
}
