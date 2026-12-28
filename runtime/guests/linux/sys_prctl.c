/**
 * @file sys_prctl.c
 * @brief prctl(2), every option, checked as kernel/sys.c and the security
 * modules it calls check them. Per-thread values (the name, the parent-death
 * signal, timer slack, machine-check policy, speculation controls, the
 * capability sets and securebits, core-scheduling cookies) live in the
 * thread's lx_px; per-process ones here. Nothing here changes the host's
 * state: options that would reach the host (speculation controls, I/O
 * flusher, mm layout, core scheduling of other processes) keep the guest's
 * value or answer as the kernel answers a caller without the needed
 * capability. The architecture options (TSC, pointer authentication, tagged
 * addresses) are the arch layer's (lx_arch_prctl).
 */
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "hostio.h"
#include "linux_priv.h"
#include "sys_proc.h"

#include <string.h>

enum {
    PR_SET_PDEATHSIG = 1,
    PR_GET_PDEATHSIG = 2,
    PR_GET_DUMPABLE = 3,
    PR_SET_DUMPABLE = 4,
    PR_GET_KEEPCAPS = 7,
    PR_SET_KEEPCAPS = 8,
    PR_GET_TIMING = 13,
    PR_SET_TIMING = 14,
    PR_SET_NAME = 15,
    PR_GET_NAME = 16,
    PR_GET_SECCOMP = 21,
    PR_CAPBSET_READ = 23,
    PR_CAPBSET_DROP = 24,
    PR_GET_SECUREBITS = 27,
    PR_SET_SECUREBITS = 28,
    PR_SET_TIMERSLACK = 29,
    PR_GET_TIMERSLACK = 30,
    PR_TASK_PERF_EVENTS_DISABLE = 31,
    PR_TASK_PERF_EVENTS_ENABLE = 32,
    PR_MCE_KILL = 33,
    PR_MCE_KILL_GET = 34,
    PR_SET_MM = 35,
    PR_SET_CHILD_SUBREAPER = 36,
    PR_GET_CHILD_SUBREAPER = 37,
    PR_SET_NO_NEW_PRIVS = 38,
    PR_GET_NO_NEW_PRIVS = 39,
    PR_GET_TID_ADDRESS = 40,
    PR_SET_THP_DISABLE = 41,
    PR_GET_THP_DISABLE = 42,
    PR_CAP_AMBIENT = 47,
    PR_GET_SPECULATION_CTRL = 52,
    PR_SET_SPECULATION_CTRL = 53,
    PR_SET_IO_FLUSHER = 57,
    PR_GET_IO_FLUSHER = 58,
    PR_SCHED_CORE = 62,
    PR_SET_MDWE = 65,
    PR_GET_MDWE = 66,
    PR_SET_MEMORY_MERGE = 67,
    PR_GET_MEMORY_MERGE = 68,
    PR_TIMER_CREATE_RESTORE_IDS = 77,
    PR_FUTEX_HASH = 78,
    PR_SET_PTRACER = 0x59616d61,
    PR_SET_VMA = 0x53564d41,
    PR_GET_AUXV = 0x41555856,
};

enum {
    CAP_SETPCAP = 8,
    CAP_SYS_RESOURCE = 24,
    SECURE_ALL_BITS = 0x555,
    SECURE_ALL_LOCKS = 0xaaa,
    SECBIT_NO_SETUID_FIXUP = 1 << 2,
    SECBIT_KEEP_CAPS = 1 << 4,
    SECBIT_KEEP_CAPS_LOCKED = 1 << 5,
    SECBIT_NO_CAP_AMBIENT_RAISE = 1 << 6,
    TIMER_SLACK_NS = 50000,
    MM_MAP = 14,
    MM_MAP_SIZE = 15,
    MM_MAP_BYTES = 104,
    MM_OPT_LAST = 15,
    SPEC_PRCTL = 1,
    SPEC_ENABLE = 2,
    SPEC_DISABLE = 4,
    SPEC_FORCE_DISABLE = 8,
    SPEC_DISABLE_NOEXEC = 16,
    SPEC_L1D_FLUSH = 2,
    MDWE_REFUSE_EXEC_GAIN = 1,
    MDWE_NO_INHERIT = 2,
    VMA_NAME_MAX = 80,
};

static int g_dumpable = 1;
static int g_subreaper;
static int g_thp_disable;
static int g_memory_merge;
static uint32_t g_mdwe;
static int g_restore_ids;
static uint32_t g_futex_slots;
static int64_t g_ptracer;
static uint64_t g_cookie_next = 1;
static lx_mutex g_prctl_lock = LX_MUTEX_INIT;

void lx_prctl_start(void)
{
    g_dumpable = 1;
    g_subreaper = 0;
    g_thp_disable = 0;
    g_memory_merge = 0;
    g_mdwe = 0;
    g_restore_ids = 0;
    g_futex_slots = 0;
    g_ptracer = 0;
}

uint32_t lx_mdwe(void) { return __atomic_load_n(&g_mdwe, __ATOMIC_ACQUIRE); }

bool lx_timer_restore_ids(void) { return __atomic_load_n(&g_restore_ids, __ATOMIC_ACQUIRE) != 0; }

int64_t lx_ptracer(void) { return __atomic_load_n(&g_ptracer, __ATOMIC_ACQUIRE); }

bool lx_no_new_privs(void) { return __atomic_load_n(&lx_px_of(lx_cur())->no_new_privs, __ATOMIC_ACQUIRE); }

void lx_set_no_new_privs(void) { __atomic_store_n(&lx_px_of(lx_cur())->no_new_privs, true, __ATOMIC_RELEASE); }

void lx_prctl_fork_child(void)
{
    g_prctl_lock = (lx_mutex)LX_MUTEX_INIT;
    if (g_mdwe & MDWE_NO_INHERIT)
        g_mdwe = 0;
    g_subreaper = 0;
    lx_px *px = lx_px_of(lx_cur());
    px->pdeathsig = 0;
}

void lx_prctl_clone(lx_px *child)
{
    child->slack_default = child->slack ? child->slack : child->slack_default;
    child->pdeathsig = 0;
}

static const char *comm_of(lx_px *px)
{
    if (!px->comm[0]) {
        const char *path = lx.prog && lx.prog->exec_path ? lx.prog->exec_path : "relift";
        const char *base = strrchr(path, '/');
        base = base ? base + 1 : path;
        size_t n = strlen(base);
        memcpy(px->comm, base, n < 15 ? n : 15);
        if (!px->comm[0])
            px->comm[0] = '?';
    }
    return px->comm;
}

static bool cap_valid(uint64_t cap) { return cap <= L_CAP_LAST_CAP; }

static int64_t set_securebits(lx_cred *c, uint64_t bits)
{
    uint32_t old = c->securebits;
    if ((((old & SECURE_ALL_LOCKS) >> 1) & (old ^ bits)) || (old & SECURE_ALL_LOCKS & ~bits) || (bits & ~(uint64_t)(SECURE_ALL_LOCKS | SECURE_ALL_BITS)) ||
        !lx_cred_capable(CAP_SETPCAP))
        return -L_EPERM;
    c->securebits = (uint32_t)bits;
    return 0;
}

static int64_t cap_ambient(lx_cred *c, const uint64_t a[6])
{
    if (a[1] == 4) {
        if (a[2] | a[3] | a[4])
            return -L_EINVAL;
        c->ambient = 0;
        return 0;
    }
    if (!cap_valid(a[2]) || a[3] || a[4])
        return -L_EINVAL;
    lx_capset bit = 1ull << a[2];
    switch (a[1]) {
    case 1: return (c->ambient & bit) != 0;
    case 2:
        if (!(c->permitted & bit) || !(c->inheritable & bit) || (c->securebits & SECBIT_NO_CAP_AMBIENT_RAISE))
            return -L_EPERM;
        c->ambient |= bit;
        return 0;
    case 3: c->ambient &= ~bit; return 0;
    default: return -L_EINVAL;
    }
}

static int64_t mce_kill(lx_px *px, const uint64_t a[6])
{
    if (a[3] || a[4])
        return -L_EINVAL;
    if (a[1] == 0) {
        if (a[2])
            return -L_EINVAL;
        px->mce = 0;
        return 0;
    }
    if (a[1] != 1 || a[2] > 2)
        return -L_EINVAL;
    px->mce = (uint8_t)(a[2] + 1);
    return 0;
}

static int64_t set_mm(const uint64_t a[6])
{
    uint64_t opt = a[1];
    if (a[4] || (a[3] && opt != 12 && opt != MM_MAP && opt != MM_MAP_SIZE))
        return -L_EINVAL;
    if (opt == MM_MAP_SIZE)
        return lx_put_u32(a[2], MM_MAP_BYTES) ? 0 : -L_EFAULT;
    if (opt == MM_MAP) {
        if (a[3] != MM_MAP_BYTES)
            return -L_EINVAL;
        uint8_t map[MM_MAP_BYTES];
        if (!lx_get(map, a[2], sizeof map))
            return -L_EFAULT;
        return -L_EPERM;
    }
    return -L_EPERM;
}

static bool is_x86(void) { return lx_arch_platform[0] == 'x' || lx_arch_platform[0] == 'i'; }

static int64_t spec_get(lx_px *px, const uint64_t a[6])
{
    if (a[2] || a[3] || a[4])
        return -L_EINVAL;
    if (a[1] > 2 || (!is_x86() && a[1] != 0))
        return -L_ENODEV;
    if (a[1] == SPEC_L1D_FLUSH)
        return SPEC_FORCE_DISABLE;
    uint8_t s = px->spec[a[1]];
    return SPEC_PRCTL | (s ? s : SPEC_ENABLE);
}

static int64_t spec_set(lx_px *px, const uint64_t a[6])
{
    if (a[3] || a[4])
        return -L_EINVAL;
    if (a[1] > 2 || (!is_x86() && a[1] != 0))
        return -L_ENODEV;
    if (a[1] == SPEC_L1D_FLUSH)
        return -L_EPERM;
    uint64_t v = a[2];
    bool ok = v == SPEC_ENABLE || v == SPEC_DISABLE || v == SPEC_FORCE_DISABLE || (a[1] == 0 && v == SPEC_DISABLE_NOEXEC);
    if (!ok)
        return -L_ERANGE;
    if (px->spec[a[1]] == SPEC_FORCE_DISABLE && v != SPEC_FORCE_DISABLE)
        return -L_EPERM;
    px->spec[a[1]] = (uint8_t)v;
    return 0;
}

static lx_thread *own_thread(int32_t pid)
{
    if (pid == 0)
        return lx_cur();
    return lx_signal_find_thread(pid);
}

static int64_t sched_core(const uint64_t a[6])
{
    uint64_t cmd = a[1], type = a[3], uaddr = a[4];
    int32_t pid = (int32_t)a[2];
    if (type > 2 || cmd > 3 || pid < 0 || (cmd != 0 && uaddr))
        return -L_EINVAL;
    lx_thread *t = own_thread(pid);
    if (!t)
        return hio_kill(pid, 0) == -L_ESRCH ? -L_ESRCH : -L_EPERM;
    lx_px *tp = lx_px_of(t), *me = lx_px_of(lx_cur());
    if (cmd == 0) {
        if (type != 0 || (uaddr & 7))
            return -L_EINVAL;
        return lx_put_u64(uaddr, tp->core_cookie) ? 0 : -L_EFAULT;
    }
    if (cmd == 3 && type != 0)
        return -L_EINVAL;
    lx_mutex_lock(&g_prctl_lock);
    uint64_t cookie = cmd == 1 ? g_cookie_next++ : cmd == 2 ? me->core_cookie : tp->core_cookie;
    lx_mutex_unlock(&g_prctl_lock);
    if (cmd == 3) {
        me->core_cookie = cookie;
        return 0;
    }
    if (type == 0) {
        tp->core_cookie = cookie;
        return 0;
    }
    lx_mutex_lock(&lx_big);
    for (lx_thread *x = lx.threads; x; x = x->next)
        lx_px_of(x)->core_cookie = cookie;
    lx_mutex_unlock(&lx_big);
    return 0;
}

static int64_t set_mdwe(const uint64_t a[6])
{
    if (a[2] || a[3] || a[4])
        return -L_EINVAL;
    uint64_t bits = a[1];
    if (bits & ~(uint64_t)(MDWE_REFUSE_EXEC_GAIN | MDWE_NO_INHERIT))
        return -L_EINVAL;
    if ((bits & MDWE_NO_INHERIT) && !(bits & MDWE_REFUSE_EXEC_GAIN))
        return -L_EINVAL;
    uint32_t cur = lx_mdwe();
    if (cur && cur != bits)
        return -L_EPERM;
    __atomic_store_n(&g_mdwe, (uint32_t)bits, __ATOMIC_RELEASE);
    return 0;
}

static int64_t futex_hash(const uint64_t a[6])
{
    switch (a[1]) {
    case 1:
        if (a[3])
            return -L_EINVAL;
        if (a[2] && (a[2] == 1 || (a[2] & (a[2] - 1)) || a[2] > (1u << 16)))
            return -L_EINVAL;
        g_futex_slots = (uint32_t)a[2];
        return 0;
    case 2: return g_futex_slots;
    default: return -L_EINVAL;
    }
}

static int64_t set_ptracer(const uint64_t a[6])
{
    int64_t pid = (int64_t)a[1];
    if (a[1] == (uint64_t)-1 || (lx_arch_word == 4 && (uint32_t)a[1] == 0xffffffffu))
        pid = -1;
    else if (pid != 0 && !own_thread((int32_t)pid) && hio_kill((int32_t)pid, 0) == -L_ESRCH)
        return -L_EINVAL;
    __atomic_store_n(&g_ptracer, pid, __ATOMIC_RELEASE);
    return 0;
}

static bool vma_name_ok(const char *n)
{
    for (; *n; n++) {
        unsigned char ch = (unsigned char)*n;
        if (ch < 0x20 || ch > 0x7e || ch == '[' || ch == ']' || ch == '\\' || ch == '$' || ch == '`')
            return false;
    }
    return true;
}

static int64_t set_vma(const uint64_t a[6])
{
    if (a[1] != 0)
        return -L_EINVAL;
    uint64_t start = a[2], len = a[3];
    if (start & (L_PAGE - 1))
        return -L_EINVAL;
    if (a[4]) {
        char name[VMA_NAME_MAX + 1];
        int64_t n = lx_cstr(a[4], name, sizeof name);
        if (n == -L_ENAMETOOLONG)
            return -L_EINVAL;
        if (n < 0)
            return n;
        if (!vma_name_ok(name))
            return -L_EINVAL;
    }
    uint64_t size = lx_page_up(len);
    if (lx_arch_word == 4)
        size = (uint32_t)size;
    uint64_t end = start + size;
    if ((len && !size) || end < start || (lx_arch_word == 4 && end > UINT32_MAX))
        return -L_EINVAL;
    if (end == start)
        return 0;
    return lx_mapped(start, end - start) ? 0 : -L_ENOMEM;
}

static int64_t get_auxv(const uint64_t a[6])
{
    if (a[3] || a[4])
        return -L_EINVAL;
    const uint64_t *pairs;
    size_t n = lx_auxv(&pairs);
    size_t words = n * 2, bytes = words * lx_arch_word;
    size_t len = (size_t)a[2] < bytes ? (size_t)a[2] : bytes;
    if (len) {
        uint8_t buf[512];
        for (size_t i = 0; i < words && i * lx_arch_word < sizeof buf; i++) {
            if (lx_arch_word == 4) {
                uint32_t w = lx_g32((uint32_t)pairs[i]);
                memcpy(buf + i * 4, &w, 4);
            } else {
                uint64_t w = lx_g64(pairs[i]);
                memcpy(buf + i * 8, &w, 8);
            }
        }
        if (!lx_put(a[1], buf, len))
            return -L_EFAULT;
    }
    return (int64_t)bytes;
}

static int64_t sys_prctl(rl_ctx *c, uint8_t *mem, const uint64_t a0[6])
{
    (void)c;
    (void)mem;
    uint64_t a[6];
    for (int i = 0; i < 6; i++)
        a[i] = lx_arch_word == 4 ? (uint32_t)a0[i] : a0[i];
    lx_px *px = lx_px_of(lx_cur());
    lx_cred *cr = &px->cred;
    uint32_t opt = (uint32_t)a[0];
    switch (opt) {
    case PR_SET_PDEATHSIG:
        if (a[1] > L_NSIG)
            return -L_EINVAL;
        px->pdeathsig = (int32_t)a[1];
        return 0;
    case PR_GET_PDEATHSIG: return lx_put_u32(a[1], (uint32_t)px->pdeathsig) ? 0 : -L_EFAULT;
    case PR_GET_DUMPABLE: return g_dumpable;
    case PR_SET_DUMPABLE:
        if (a[1] > 1)
            return -L_EINVAL;
        g_dumpable = (int)a[1];
        return 0;
    case PR_GET_KEEPCAPS: return (cr->securebits & SECBIT_KEEP_CAPS) != 0;
    case PR_SET_KEEPCAPS:
        if (a[1] > 1)
            return -L_EINVAL;
        if (cr->securebits & SECBIT_KEEP_CAPS_LOCKED)
            return -L_EPERM;
        cr->securebits = a[1] ? cr->securebits | SECBIT_KEEP_CAPS : cr->securebits & ~(uint32_t)SECBIT_KEEP_CAPS;
        return 0;
    case PR_GET_TIMING: return 0;
    case PR_SET_TIMING: return a[1] == 0 ? 0 : -L_EINVAL;
    case PR_SET_NAME: {
        char n[16];
        int64_t k = lx_cstr(a[1], n, 16);
        if (k == -L_ENAMETOOLONG)
            k = 15;
        else if (k < 0)
            return k;
        memset(px->comm, 0, sizeof px->comm);
        memcpy(px->comm, n, (size_t)k);
        px->comm_set = true;
        return 0;
    }
    case PR_GET_NAME: {
        char n[16] = { 0 };
        if (px->comm_set)
            memcpy(n, px->comm, 15);
        else
            memcpy(n, comm_of(px), 15);
        return lx_put(a[1], n, sizeof n) ? 0 : -L_EFAULT;
    }
    case PR_GET_SECCOMP: return __atomic_load_n(&px->seccomp, __ATOMIC_ACQUIRE);
    case 22:
        if (a[1] == 1)
            return lx_seccomp(0, 0, 0);
        return a[1] == 2 ? lx_seccomp(1, 0, a[2]) : -L_EINVAL;
    case PR_CAPBSET_READ: return cap_valid(a[1]) ? (int64_t)((cr->bounding >> a[1]) & 1) : -L_EINVAL;
    case PR_CAPBSET_DROP:
        if (!lx_cred_capable(CAP_SETPCAP))
            return -L_EPERM;
        if (!cap_valid(a[1]))
            return -L_EINVAL;
        cr->bounding &= ~(1ull << a[1]);
        return 0;
    case PR_GET_SECUREBITS: return cr->securebits;
    case PR_SET_SECUREBITS: return set_securebits(cr, a[1]);
    case PR_SET_TIMERSLACK:
        px->slack = a[1];
        return 0;
    case PR_GET_TIMERSLACK: {
        uint64_t s = px->slack ? px->slack : px->slack_default ? px->slack_default : TIMER_SLACK_NS;
        return lx_arch_word == 4 && s > 0x7fffffffu ? 0x7fffffff : (int64_t)s;
    }
    case PR_TASK_PERF_EVENTS_DISABLE:
    case PR_TASK_PERF_EVENTS_ENABLE: return 0;
    case PR_MCE_KILL: return mce_kill(px, a);
    case PR_MCE_KILL_GET:
        if (a[1] || a[2] || a[3] || a[4])
            return -L_EINVAL;
        return px->mce ? px->mce - 1 : 2;
    case PR_SET_MM: return set_mm(a);
    case PR_SET_CHILD_SUBREAPER: g_subreaper = a[1] != 0; return 0;
    case PR_GET_CHILD_SUBREAPER: return lx_put_u32(a[1], (uint32_t)g_subreaper) ? 0 : -L_EFAULT;
    case PR_SET_NO_NEW_PRIVS:
        if (a[1] != 1 || a[2] || a[3] || a[4])
            return -L_EINVAL;
        lx_set_no_new_privs();
        return 0;
    case PR_GET_NO_NEW_PRIVS: return (a[1] || a[2] || a[3] || a[4]) ? -L_EINVAL : (int64_t)lx_no_new_privs();
    case PR_GET_TID_ADDRESS: return lx_put_ptr(a[1], lx_cur()->clear_child_tid) ? 0 : -L_EFAULT;
    case PR_SET_THP_DISABLE:
        if (a[2] || a[3] || a[4])
            return -L_EINVAL;
        g_thp_disable = a[1] != 0;
        return 0;
    case PR_GET_THP_DISABLE: return (a[1] || a[2] || a[3] || a[4]) ? -L_EINVAL : g_thp_disable;
    case PR_CAP_AMBIENT: return cap_ambient(cr, a);
    case PR_GET_SPECULATION_CTRL: return spec_get(px, a);
    case PR_SET_SPECULATION_CTRL: return spec_set(px, a);
    case PR_SET_IO_FLUSHER:
    case PR_GET_IO_FLUSHER: return -L_EPERM;
    case PR_SCHED_CORE: return sched_core(a);
    case PR_SET_MDWE: return set_mdwe(a);
    case PR_GET_MDWE: return (a[1] || a[2] || a[3] || a[4]) ? -L_EINVAL : (int64_t)lx_mdwe();
    case PR_SET_MEMORY_MERGE:
        if (a[2] || a[3] || a[4])
            return -L_EINVAL;
        g_memory_merge = a[1] != 0;
        return 0;
    case PR_GET_MEMORY_MERGE: return (a[1] || a[2] || a[3] || a[4]) ? -L_EINVAL : g_memory_merge;
    case PR_TIMER_CREATE_RESTORE_IDS:
        if (a[2] || a[3] || a[4])
            return -L_EINVAL;
        if (a[1] == 2)
            return lx_timer_restore_ids();
        if (a[1] > 1)
            return -L_EINVAL;
        __atomic_store_n(&g_restore_ids, (int)a[1], __ATOMIC_RELEASE);
        return 0;
    case PR_FUTEX_HASH: return futex_hash(a);
    case PR_SET_PTRACER: return set_ptracer(a);
    case PR_SET_VMA: return set_vma(a);
    case PR_GET_AUXV: return get_auxv(a);
    default: return lx_arch_prctl(opt, a);
    }
}

lx_px_fn *lx_prctl_call(uint32_t nr)
{
    /// coverage:region linux/syscalls-arm64
    switch (nr) {
    case NR_prctl: return sys_prctl;
    default: return NULL;
    }
    /// coverage:end
}
