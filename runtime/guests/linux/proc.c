/**
 * @file proc.c
 * @brief The process, time and information system calls: exit, identity,
 * clocks and sleeping, random bytes, limits, futex for one thread, and the
 * rest of what a libc asks the kernel at start-up.
 */
#include "hostio.h"
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "linux_priv.h"
#include "sys_keys.h"

#include <string.h>

void lx_proc_init(void)
{
    for (int i = 0; i < L_RLIM_NLIMITS; i++)
        lx.rlim[i][0] = lx.rlim[i][1] = L_RLIM_INFINITY;
    lx.rlim[L_RLIMIT_STACK][0] = lx.stack_hi - lx.stack_lo;
    lx.rlim[L_RLIMIT_CORE][0] = 0;
    lx.rlim[L_RLIMIT_NOFILE][0] = LX_MAX_FDS;
    lx.rlim[L_RLIMIT_NOFILE][1] = LX_MAX_FDS;
    lx.rlim[L_RLIMIT_NPROC][0] = lx.rlim[L_RLIMIT_NPROC][1] = 4096;
    lx.rlim[L_RLIMIT_MEMLOCK][0] = lx.rlim[L_RLIMIT_MEMLOCK][1] = 64 * 1024;
    lx.umask = 022;
    lx.pid = hio_pid();
    lx_futex_init();
    lx.next_tid = lx.pid + 1;
    lx_px_init();
    lx_prctl_start();
    lx_keys_init();
}

static int64_t sys_exit_group(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)mem;
    rl_pend_exit_process(c, (uint32_t)a[0] & 0xff);
    return LX_PENDING;
}

static int64_t sys_exit(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)mem;
    lx_mutex_lock(&lx_big);
    lx.exit_status = (uint32_t)a[0] & 0xff;
    int others = lx.live - 1;
    lx_mutex_unlock(&lx_big);
    if (others <= 0) {
        rl_pend_exit_process(c, lx.exit_status);
        return LX_PENDING;
    }
    rl_pend_exit_thread(c);
    return LX_PENDING;
}

static int64_t sys_set_tid_address(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    lx_cur()->clear_child_tid = a[0];
    return lx_cur()->tid;
}

static int64_t sys_getpid(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    (void)a;
    return lx.pid;
}

static int64_t sys_gettid(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    (void)a;
    return lx_cur()->tid;
}

static int64_t sys_getppid(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    (void)a;
    return hio_ppid();
}

static int64_t clock_ns(uint32_t clk, int64_t *ns)
{
    switch (clk) {
    case L_CLOCK_REALTIME:
    case L_CLOCK_REALTIME_COARSE:
        *ns = hio_realtime_ns();
        return 0;
    case L_CLOCK_MONOTONIC:
    case L_CLOCK_MONOTONIC_RAW:
    case L_CLOCK_MONOTONIC_COARSE:
    case L_CLOCK_BOOTTIME:
        *ns = (int64_t)rl_clock_ns();
        return 0;
    case L_CLOCK_PROCESS_CPUTIME_ID:
    case L_CLOCK_THREAD_CPUTIME_ID:
        *ns = hio_cputime_ns();
        return 0;
    default:
        return -L_EINVAL;
    }
}

static int64_t sys_gettimeofday(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (a[0]) {
        int64_t ns = hio_realtime_ns();
        if (!lx_put_timeval(a[0], ns / 1000000000, (ns % 1000000000) / 1000))
            return -L_EFAULT;
    }
    if (a[1]) {
        uint32_t tz[2] = { 0, 0 };
        if (!lx_put_u32s(a[1], tz, 2))
            return -L_EFAULT;
    }
    return 0;
}

static int64_t sys_sched_yield(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    (void)a;
    rl_host_yield();
    return 0;
}

void lx_uname_fill(l_utsname *u)
{
    memset(u, 0, sizeof *u);
    strcpy(u->sysname, "Linux");
    strcpy(u->release, "6.1.0-relift");
    strcpy(u->version, "#1 SMP relift");
    strcpy(u->machine, lx_arch_platform);
    lx_uts_names(u->nodename, u->domainname);
}

static int64_t sys_uname(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    l_utsname u;
    lx_uname_fill(&u);
    return lx_put(a[0], &u, sizeof u) ? 0 : -L_EFAULT;
}

static int64_t sys_getrandom(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    uint64_t len = a[1];
    if (a[2] & ~7ull)
        return -L_EINVAL;
    if (len > 33554431u)
        len = 33554431u;
    if (!lx_ok(a[0], len, RL_VM_W))
        return -L_EFAULT;
    if (len && !rl_host_random(mem + lx_arch_untag(a[0]), len))
        return -L_EAGAIN;
    return (int64_t)len;
}

static int64_t rlimit_get(uint32_t res, uint64_t out)
{
    if (res >= L_RLIM_NLIMITS)
        return -L_EINVAL;
    return (lx_rlim32 ? lx_put_ulongs(out, lx.rlim[res], 2) : lx_put_u64s(out, lx.rlim[res], 2)) ? 0 : -L_EFAULT;
}

static int64_t rlimit_set(uint32_t res, uint64_t in)
{
    if (res >= L_RLIM_NLIMITS)
        return -L_EINVAL;
    uint64_t v[2];
    if (!(lx_rlim32 ? lx_get_longs(in, (int64_t *)v, 2) : lx_get_u64s(in, v, 2)))
        return -L_EFAULT;
    if (v[0] > v[1])
        return -L_EINVAL;
    if (v[1] > lx.rlim[res][1])
        return -L_EPERM;
    lx.rlim[res][0] = v[0];
    lx.rlim[res][1] = v[1];
    return 0;
}

static int64_t sys_getrlimit(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return rlimit_get((uint32_t)a[0], a[1]);
}

static int64_t sys_setrlimit(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return rlimit_set((uint32_t)a[0], a[1]);
}

static int64_t sys_prlimit64(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (a[0] != 0 && (int32_t)a[0] != lx.pid)
        return -L_ESRCH;
    uint32_t res = (uint32_t)a[1];
    if (res >= L_RLIM_NLIMITS)
        return -L_EINVAL;
    if (a[3]) {
        int64_t rc = rlimit_get(res, a[3]);
        if (rc < 0)
            return rc;
    }
    return a[2] ? rlimit_set(res, a[2]) : 0;
}

static int64_t sys_sysinfo(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return lx_put_sysinfo(a[0], rl_clock_ns() / 1000000000, rl_os_memory_bytes(), 1) ? 0 : -L_EFAULT;
}

static bool futex2_flags(uint32_t flags)
{
    return (flags & ~128u) == 2;
}

static int futex2_timeout(uint64_t address, uint32_t clock_id, int64_t *timeout)
{
    *timeout = -1;
    if (!address)
        return 0;
    if (clock_id != L_CLOCK_REALTIME && clock_id != L_CLOCK_MONOTONIC)
        return -L_EINVAL;
    l_timespec ts;
    if (!lx_get_timespec(address, &ts))
        return -L_EFAULT;
    if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000)
        return -L_EINVAL;
    int64_t end = ts.sec > (INT64_MAX - ts.nsec) / 1000000000 ? INT64_MAX : ts.sec * 1000000000 + ts.nsec;
    int64_t now = clock_id == L_CLOCK_REALTIME ? hio_realtime_ns() : (int64_t)rl_clock_ns();
    *timeout = end > now ? end - now : 0;
    return 0;
}

static int futex2_entries(uint64_t address, lx_futex_entry *entries, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++, address += 24) {
        uint64_t fields[2];
        uint32_t flags[2];
        if (!lx_get_u64s(address, fields, 2) || !lx_get_u32s(address + 16, flags, 2))
            return -L_EFAULT;
        if (!futex2_flags(flags[0]) || flags[1] || fields[0] > UINT32_MAX)
            return -L_EINVAL;
        uint64_t args[6] = {fields[1]};
        lx_arch_untag_args(NR_futex, args);
        entries[i] = (lx_futex_entry){args[0], (uint32_t)fields[0], flags[0]};
    }
    return 0;
}

static int64_t sys_futex_waitv(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    lx_futex_entry entries[128];
    uint32_t count = (uint32_t)a[1];
    if (!a[0] || !count || count > 128 || (uint32_t)a[2])
        return -L_EINVAL;
    int64_t timeout;
    int rc = futex2_timeout(a[3], (uint32_t)a[4], &timeout);
    if (!rc)
        rc = futex2_entries(a[0], entries, count);
    return rc ? rc : lx_futex_waitv(entries, count, timeout, UINT32_MAX);
}

static int64_t sys_futex_wait(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (!futex2_flags((uint32_t)a[3]) || a[1] > UINT32_MAX || a[2] > UINT32_MAX)
        return -L_EINVAL;
    int64_t timeout;
    int rc = futex2_timeout(a[4], (uint32_t)a[5], &timeout);
    if (rc)
        return rc;
    if (!a[2] || (a[0] & 3))
        return -L_EINVAL;
    if (!(a[3] & L_FUTEX_PRIVATE)) {
        lx_futex_entry entry = {a[0], (uint32_t)a[1], 2};
        return lx_futex_waitv(&entry, 1, timeout, (uint32_t)a[2]);
    }
    return lx_futex_wait(a[0], (uint32_t)a[1], timeout, (uint32_t)a[2]);
}

static int64_t sys_futex_wake(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (!futex2_flags((uint32_t)a[3]) || !a[1] || a[1] > UINT32_MAX || (a[0] & 3))
        return -L_EINVAL;
    if (!(a[3] & 128) && !lx_ok(a[0], 4, RL_VM_R))
        return -L_EFAULT;
    if (!(a[3] & L_FUTEX_PRIVATE))
        return lx_futex_shared(a[0], (uint32_t)a[2], (uint32_t)a[1], NULL, 0, NULL);
    return lx_futex_wake(a[0], (uint32_t)a[2], (uint32_t)a[1]);
}

static int64_t sys_futex_requeue(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if ((uint32_t)a[1])
        return -L_EINVAL;
    lx_futex_entry pair[2];
    int rc = futex2_entries(a[0], pair, 2);
    if (rc)
        return rc;
    if ((int32_t)a[2] < 0 || (int32_t)a[3] < 0 || ((pair[0].addr | pair[1].addr) & 3))
        return -L_EINVAL;
    if (!lx_ok(pair[0].addr, 4, RL_VM_R) || (!(pair[1].flags & 128) && !lx_ok(pair[1].addr, 4, RL_VM_R)))
        return -L_EFAULT;
    if (pair[0].flags != pair[1].flags)
        return -L_EINVAL;
    if (!(pair[0].flags & L_FUTEX_PRIVATE))
        return lx_futex_shared(pair[0].addr, (uint32_t)a[2], ~0u, &pair[1].addr, (uint32_t)a[3], &pair[0].value);
    return lx_futex_cmp_requeue(pair[0].addr, (uint32_t)a[2], pair[1].addr, (uint32_t)a[3], &pair[0].value);
}

static int64_t sys_futex(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t op = (uint32_t)a[1];
    uint32_t cmd = op & (uint32_t)L_FUTEX_CMD_MASK;
    bool shared = !(op & L_FUTEX_PRIVATE);
    if ((op & L_FUTEX_CLOCK_REALTIME) && cmd != L_FUTEX_WAIT_BITSET)
        return -L_ENOSYS;
    switch (cmd) {
    case L_FUTEX_WAIT:
    case L_FUTEX_WAIT_BITSET: {
        uint32_t bits = cmd == L_FUTEX_WAIT_BITSET ? (uint32_t)a[5] : ~0u;
        if (bits == 0)
            return -L_EINVAL;
        int64_t timeout = -1;
        if (a[3]) {
            l_timespec ts;
            if (!lx_get_timespec(a[3], &ts))
                return -L_EFAULT;
            if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000)
                return -L_EINVAL;
            timeout = ts.sec > (INT64_MAX - ts.nsec) / 1000000000 ? INT64_MAX : ts.sec * 1000000000 + ts.nsec;
            if (cmd == L_FUTEX_WAIT_BITSET) {
                int64_t now;
                int64_t rc = clock_ns((op & L_FUTEX_CLOCK_REALTIME) ? L_CLOCK_REALTIME : L_CLOCK_MONOTONIC, &now);
                if (rc < 0)
                    return rc;
                timeout = timeout > now ? timeout - now : 0;
            }
        }
        if (a[0] & 3)
            return -L_EINVAL;
        if (shared) {
            lx_futex_entry entry = {a[0], (uint32_t)a[2], 2};
            return lx_futex_waitv(&entry, 1, timeout, bits);
        }
        return lx_futex_wait(a[0], (uint32_t)a[2], timeout, bits);
    }
    case L_FUTEX_WAKE:
    case L_FUTEX_WAKE_BITSET: {
        uint32_t bits = cmd == L_FUTEX_WAKE_BITSET ? (uint32_t)a[5] : ~0u;
        if (bits == 0 || (a[0] & 3))
            return -L_EINVAL;
        if (shared ? !lx_ok(a[0], 4, RL_VM_R) : !rl_vm_contains(&lx.vm, a[0], 4))
            return -L_EFAULT;
        uint32_t n = (uint32_t)a[2] > 0x7fffffffu ? 0x7fffffffu : (uint32_t)a[2];
        return shared ? lx_futex_shared(a[0], n, bits, NULL, 0, NULL) : lx_futex_wake(a[0], n, bits);
    }
    case L_FUTEX_REQUEUE:
    case L_FUTEX_CMP_REQUEUE: {
        if ((a[0] | a[4]) & 3)
            return -L_EINVAL;
        uint32_t value = (uint32_t)a[5];
        const uint32_t *expect = cmd == L_FUTEX_CMP_REQUEUE ? &value : NULL;
        uint32_t n = (uint32_t)a[3] > 0x7fffffffu ? 0x7fffffffu : (uint32_t)a[3];
        if (shared)
            return lx_futex_shared(a[0], (uint32_t)a[2], ~0u, &a[4], n, expect);
        if (expect && !lx_ok(a[0], 4, RL_VM_R))
            return -L_EFAULT;
        return lx_futex_cmp_requeue(a[0], (uint32_t)a[2], a[4], n, expect);
    }
    case L_FUTEX_WAKE_OP: {
        uint32_t v, op2 = (uint32_t)a[5];
        if (!lx_get_u32(a[4], &v))
            return -L_EFAULT;
        uint32_t oparg = (((op2 >> 12) & 0xfffu) ^ 0x800u) - 0x800u;
        uint32_t cmparg = ((op2 & 0xfffu) ^ 0x800u) - 0x800u;
        if (op2 & (8u << 28))
            oparg = 1u << (oparg & 31);
        uint32_t nv;
        switch ((op2 >> 28) & 7) {
        case 0: nv = oparg; break;
        case 1: nv = v + oparg; break;
        case 2: nv = v | oparg; break;
        case 3: nv = v & ~oparg; break;
        case 4: nv = v ^ oparg; break;
        default: return -L_ENOSYS;
        }
        if (!lx_put_u32(a[4], nv))
            return -L_EFAULT;
        int64_t woke = shared ? lx_futex_shared(a[0], (uint32_t)a[2], ~0u, NULL, 0, NULL)
                              : lx_futex_wake(a[0], (uint32_t)a[2], ~0u);
        if (woke < 0)
            return woke;
        bool hit;
        switch ((op2 >> 24) & 15) {
        case 0: hit = v == cmparg; break;
        case 1: hit = v != cmparg; break;
        case 2: hit = (int32_t)v < (int32_t)cmparg; break;
        case 3: hit = (int32_t)v <= (int32_t)cmparg; break;
        case 4: hit = (int32_t)v > (int32_t)cmparg; break;
        case 5: hit = (int32_t)v >= (int32_t)cmparg; break;
        default: return -L_ENOSYS;
        }
        if (hit) {
            int64_t more = shared ? lx_futex_shared(a[4], (uint32_t)a[3], ~0u, NULL, 0, NULL)
                                  : lx_futex_wake(a[4], (uint32_t)a[3], ~0u);
            if (more < 0)
                return more;
            woke += more;
        }
        return woke;
    }
    default:
        return -L_ENOSYS;
    }
}

lx_sys_fn *lx_proc_call(uint32_t nr)
{
    /* coverage:region linux/syscalls-arm64 */
    switch (nr) {
    case NR_exit: return sys_exit;
    case NR_exit_group: return sys_exit_group;
    case NR_set_tid_address: return sys_set_tid_address;
    case NR_getpid: return sys_getpid;
    case NR_gettid: return sys_gettid;
    case NR_getppid: return sys_getppid;
    case NR_gettimeofday: return sys_gettimeofday;
    case NR_sched_yield: return sys_sched_yield;
    case NR_uname: return sys_uname;
    case NR_getrandom: return sys_getrandom;
    case NR_getrlimit: return sys_getrlimit;
    case NR_setrlimit: return sys_setrlimit;
    case NR_prlimit64: return sys_prlimit64;
    case NR_sysinfo: return sys_sysinfo;
    case NR_futex: return sys_futex;
    case NR_futex_waitv: return sys_futex_waitv;
    case NR_futex_wake: return sys_futex_wake;
    case NR_futex_wait: return sys_futex_wait;
    case NR_futex_requeue: return sys_futex_requeue;
    default: return NULL;
    }
    /* coverage:end */
}
