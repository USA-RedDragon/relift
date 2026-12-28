/**
 * @file sys_wait.c
 * @brief Waiting for children (waitid), resource usage (getrusage, and the
 * whole struct rusage of wait4), the execution domain (personality),
 * restart_syscall, and the robust futex list each thread registers, which
 * is walked when the thread or the process ends as kernel/futex/core.c
 * walks it: every lock the thread still holds gets FUTEX_OWNER_DIED and a
 * waiter is woken.
 */
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "hostwait.h"
#include "linux_priv.h"
#include "sys_proc.h"

#include <string.h>

enum { W_NOHANG = 1, W_STOPPED = 2, W_EXITED = 4, W_CONTINUED = 8, W_NOWAIT = 0x01000000 };
enum { W_NOTHREAD = 0x20000000, W_ALL = 0x40000000, W_CLONE = (int)0x80000000 };
enum { P_ALL = 0, P_PID = 1, P_PGID = 2, P_PIDFD = 3 };
enum { FX_WAITERS = (int)0x80000000, FX_OWNER_DIED = 0x40000000, FX_TID_MASK = 0x3fffffff, ROBUST_LIMIT = 2048 };
#define READ_IMPLIES_EXEC 0x0400000u

static uint32_t g_personality;
static bool g_personality_set;

uint32_t lx_personality(void)
{
    if (!g_personality_set)
        return lx.prog && lx.prog->read_implies_exec ? READ_IMPLIES_EXEC : 0;
    return g_personality;
}

void lx_personality_restore(uint32_t v)
{
    g_personality = v;
    g_personality_set = true;
}

static int64_t sys_personality(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t old = lx_personality();
    uint32_t v = (uint32_t)a[0];
    if (v != 0xffffffffu)
        lx_personality_restore(v);
    return old;
}

static int64_t sys_restart_syscall(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    (void)a;
    return -L_EINTR;
}

static int64_t put_rusage(uint64_t addr, const int64_t ru[18]) { return lx_put_longs(addr, ru, 18) ? 0 : -L_EFAULT; }

static int64_t sys_getrusage(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int who = (int)(int32_t)a[0];
    if (who != 0 && who != -1 && who != 1)
        return -L_EINVAL;
    int64_t ru[18];
    int64_t rc = hwait_rusage(who, ru);
    return rc < 0 ? rc : put_rusage(a[1], ru);
}

static int64_t wait_status(const uint64_t a[6], int (*translate)(int))
{
    int32_t pid = (int32_t)a[0];
    uint32_t opts = (uint32_t)a[2];
    if (opts & ~(uint32_t)(W_NOHANG | W_STOPPED | W_CONTINUED | W_NOTHREAD | W_ALL | W_CLONE))
        return -L_EINVAL;
    if (pid == INT32_MIN)
        return -L_ESRCH;
    for (;;) {
        uint64_t gen = lx_child_gen();
        int32_t st = 0;
        int64_t ru[18];
        int64_t r = hwait_wait4(pid, &st, opts, ru);
        if (r > 0) {
            if (translate && st != 0xffff) {
                if ((st & 255) == 127)
                    st = (st & ~0xff00) | (translate((st >> 8) & 255) << 8);
                else if (st & 127)
                    st = (st & ~127) | translate(st & 127);
            }
            if (a[1] && !lx_put_u32(a[1], (uint32_t)st))
                return -L_EFAULT;
            if (a[3] && put_rusage(a[3], ru) < 0)
                return -L_EFAULT;
            return r;
        }
        if (r < 0 || (opts & W_NOHANG))
            return r;
        if (lx_child_wait(gen))
            return -L_ERESTARTSYS;
    }
}

static int64_t put_waitid(uint64_t addr, const hwait_info *w, int (*translate)(int))
{
    if (!addr)
        return 0;
    int32_t head[3] = { w ? L_SIGCHLD : 0, 0, w ? w->code : 0 };
    int32_t status = w ? w->status : 0;
    if (w && translate) {
        head[0] = translate(L_SIGCHLD);
        head[1] = w->code;
        head[2] = 0;
        if (w->code != 1)
            status = translate(status);
    }
    uint8_t info[L_SIGINFO_BYTES];
    uint32_t n = lx_siginfo_union_offset() + 12;
    memset(info, 0, sizeof info);
    lx_fill_siginfo(info, head, w ? (uint32_t)w->pid : 0, w ? w->uid : 0);
    uint32_t st = lx_g32((uint32_t)status);
    memcpy(info + lx_siginfo_union_offset() + 8, &st, 4);
    return lx_put(addr, info, n) ? 0 : -L_EFAULT;
}

static int64_t wait_info(const uint64_t a[6], int (*translate)(int))
{
    int which = (int)(int32_t)a[0];
    int32_t id = (int32_t)a[1];
    uint32_t opts = (uint32_t)a[3];
    if (opts & ~(uint32_t)(W_NOHANG | W_NOWAIT | W_EXITED | W_STOPPED | W_CONTINUED | W_NOTHREAD | W_ALL | W_CLONE))
        return -L_EINVAL;
    if (!(opts & (W_EXITED | W_STOPPED | W_CONTINUED)))
        return -L_EINVAL;
    switch (which) {
    case P_ALL: break;
    case P_PID:
        if (id <= 0)
            return -L_EINVAL;
        break;
    case P_PGID:
        if (id < 0)
            return -L_EINVAL;
        break;
    case P_PIDFD: return -L_EBADF;
    default: return -L_EINVAL;
    }
    for (;;) {
        uint64_t gen = lx_child_gen();
        hwait_info w;
        int64_t ru[18];
        int64_t r = hwait_waitid(which, id, opts, &w, a[4] ? ru : NULL);
        if (r < 0)
            return r;
        if (r > 0) {
            int64_t rc = put_waitid(a[2], &w, translate);
            if (rc == 0 && a[4])
                rc = put_rusage(a[4], ru);
            return rc;
        }
        if (opts & W_NOHANG) {
            if (a[4]) {
                memset(ru, 0, sizeof ru);
                if (put_rusage(a[4], ru) < 0)
                    return -L_EFAULT;
            }
            return put_waitid(a[2], NULL, translate);
        }
        if (lx_child_wait(gen))
            return -L_ERESTARTSYS;
    }
}

int64_t lx_wait_swapped(uint32_t nr, const uint64_t a[6], int (*translate)(int))
{
    return nr == NR_waitid ? wait_info(a, translate) : wait_status(a, translate);
}

static int64_t sys_wait4(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return wait_status(a, NULL);
}

static int64_t sys_waitid(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return wait_info(a, NULL);
}

static uint64_t robust_size(void) { return 3ull * lx_arch_word; }

static int64_t sys_set_robust_list(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (a[1] != robust_size())
        return -L_EINVAL;
    lx_px *px = lx_px_of(lx_cur());
    px->robust_head = a[0];
    px->robust_len = a[1];
    return 0;
}

static int64_t sys_get_robust_list(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int32_t pid = (int32_t)a[0];
    uint64_t head = 0;
    if (pid == 0) {
        head = lx_px_of(lx_cur())->robust_head;
    } else {
        lx_mutex_lock(&lx_big);
        lx_thread *t = lx.threads;
        while (t && t->tid != pid)
            t = t->next;
        if (t)
            head = lx_px_of(t)->robust_head;
        lx_mutex_unlock(&lx_big);
        if (!t)
            return pid > 0 && hio_kill(pid, 0) != -L_ESRCH ? -L_EPERM : -L_ESRCH;
    }
    if (!lx_put_ptr(a[2], robust_size()))
        return -L_EFAULT;
    return lx_put_ptr(a[1], head) ? 0 : -L_EFAULT;
}

/** @brief handle_futex_death: marks the lock word at uaddr owner-died if thread tid holds it, and wakes one waiter. */
static void futex_death(uint64_t uaddr, int32_t tid, bool pending)
{
    uaddr = lx_arch_untag(uaddr);
    if ((uaddr & 3) || !lx_ok(uaddr, 4, RL_VM_R | RL_VM_W))
        return;
    uint32_t *w = (uint32_t *)(rl_mem_base() + uaddr);
    uint32_t cur = __atomic_load_n(w, __ATOMIC_SEQ_CST);
    for (;;) {
        uint32_t v = lx_g32(cur);
        if (pending && v == 0) {
            lx_futex_exit_wake(uaddr);
            return;
        }
        if ((v & FX_TID_MASK) != (uint32_t)tid)
            return;
        uint32_t nv = (v & (uint32_t)FX_WAITERS) | FX_OWNER_DIED;
        if (__atomic_compare_exchange_n(w, &cur, lx_g32(nv), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
            if (v & (uint32_t)FX_WAITERS)
                lx_futex_exit_wake(uaddr);
            return;
        }
    }
}

/** @brief exit_robust_list: walks thread t's list (head at the address t registered), at most ROBUST_LIMIT entries. */
static void robust_walk(lx_thread *t)
{
    uint64_t head = t->px.robust_head;
    if (!head)
        return;
    t->px.robust_head = 0;
    uint64_t entry, pending;
    int64_t off;
    if (!lx_get_ptr(head, &entry) || !lx_get_longs(head + lx_arch_word, &off, 1) ||
        !lx_get_ptr(head + 2ull * lx_arch_word, &pending))
        return;
    uint64_t mask = lx_arch_word == 8 ? ~0ull : 0xffffffffull;
    bool pending_pi = pending & 1;
    pending &= ~1ull;
    for (int n = 0; (entry & ~1ull) != head && n < ROBUST_LIMIT; n++) {
        uint64_t e = entry & ~1ull;
        uint64_t next;
        if (!lx_get_ptr(e, &next))
            return;
        if (e != pending)
            futex_death((e + (uint64_t)off) & mask, t->tid, false);
        entry = next;
    }
    if (pending)
        futex_death((pending + (uint64_t)off) & mask, t->tid, !pending_pi);
}

void lx_robust_exit(lx_thread *t)
{
    lx_arch_untag_as(&t->px);
    robust_walk(t);
    lx_arch_untag_as(NULL);
}

void lx_robust_exit_all(void)
{
    lx_mutex_lock(&lx_big);
    for (lx_thread *t = lx.threads; t; t = t->next) {
        lx_arch_untag_as(&t->px);
        robust_walk(t);
    }
    lx_arch_untag_as(NULL);
    lx_mutex_unlock(&lx_big);
}

lx_px_fn *lx_wait_call(uint32_t nr)
{
    /// coverage:region linux/syscalls-arm64
    switch (nr) {
    case NR_waitid: return sys_waitid;
    case NR_wait4: return sys_wait4;
    case NR_getrusage: return sys_getrusage;
    case NR_personality: return sys_personality;
    case NR_restart_syscall: return sys_restart_syscall;
    case NR_set_robust_list: return sys_set_robust_list;
    case NR_get_robust_list: return sys_get_robust_list;
    default: return NULL;
    }
    /// coverage:end
}
