/**
 * @file sys_clone.c
 * @brief clone3(2) and the CLONE_PIDFD of clone(2), checked in the
 * kernel's order (kernel/fork.c: copy_clone_args_from_user,
 * clone3_args_valid, copy_process). A clone3 call becomes the clone call it
 * describes: its stack is the lowest address and the child starts at
 * stack + stack_size, its tls and child_tid take the clone argument slots of
 * the ABI. CLONE_PIDFD opens the child's pidfd as pidfd_open(2) does
 * (sys_pidfd.c), close-on-exec, and CLONE_CLEAR_SIGHAND resets the forked
 * child's handlers, keeping what is ignored. Choosing a pid (set_tid) needs
 * CAP_CHECKPOINT_RESTORE in the initial namespace: EPERM once the ids are
 * valid. A pidfd of a cgroup cannot be named, so CLONE_INTO_CGROUP is EBADF.
 */
#include "abi.h"
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "hostio.h"
#include "linux_priv.h"
#include "sys_fs.h"
#include "sys_proc.h"

#include <string.h>

enum {
    CLONE_NEWTIME_ = 0x80,
    CLONE_PIDFD_ = 0x1000,
    CLONE_PARENT_ = 0x8000,
    PIDFD_THREAD_ = 0200,
    VER0 = 64,
    VER2 = 88,
    MAX_LEVEL = 32,
    PID_MAX = 4194304,
};

#define CLONE_CLEAR_SIGHAND_ (1ull << 32)
#define CLONE_INTO_CGROUP_ (1ull << 33)

typedef struct clone_args {
    uint64_t flags, pidfd, child_tid, parent_tid, exit_signal, stack, stack_size, tls, set_tid, set_tid_size, cgroup;
} clone_args;

static int64_t read_args(uint64_t at, uint64_t size, clone_args *k)
{
    if (size > L_PAGE)
        return -L_E2BIG;
    if (size < VER0)
        return -L_EINVAL;
    uint8_t buf[L_PAGE];
    if (!lx_get(buf, at, size))
        return -L_EFAULT;
    for (uint64_t i = sizeof *k; i < size; i++)
        if (buf[i])
            return -L_E2BIG;
    uint64_t w[11] = { 0 };
    memcpy(w, buf, size < sizeof w ? size : sizeof w);
    for (int i = 0; i < 11; i++)
        w[i] = lx_g64(w[i]);
    *k = (clone_args){ w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10] };
    return 0;
}

static int64_t check_args(const clone_args *k, uint64_t size, int32_t tids[MAX_LEVEL])
{
    if (k->set_tid_size > MAX_LEVEL)
        return -L_EINVAL;
    if (!k->set_tid && k->set_tid_size)
        return -L_EINVAL;
    if (k->set_tid && !k->set_tid_size)
        return -L_EINVAL;
    if ((k->exit_signal & ~0xffull) || k->exit_signal > L_NSIG)
        return -L_EINVAL;
    if ((k->flags & CLONE_INTO_CGROUP_) && (k->cgroup > INT32_MAX || size < VER2))
        return -L_EINVAL;
    for (uint64_t i = 0; i < k->set_tid_size; i++) {
        uint32_t v;
        if (!lx_get_u32(k->set_tid + 4 * i, &v))
            return -L_EFAULT;
        tids[i] = (int32_t)v;
    }
    if (k->flags & ~(0xffffffffull | CLONE_CLEAR_SIGHAND_ | CLONE_INTO_CGROUP_))
        return -L_EINVAL;
    if (k->flags & (L_CLONE_DETACHED | (0xff & ~CLONE_NEWTIME_)))
        return -L_EINVAL;
    if ((k->flags & (L_CLONE_SIGHAND | CLONE_CLEAR_SIGHAND_)) == (L_CLONE_SIGHAND | CLONE_CLEAR_SIGHAND_))
        return -L_EINVAL;
    if ((k->flags & (L_CLONE_THREAD | CLONE_PARENT_)) && k->exit_signal)
        return -L_EINVAL;
    if (!k->stack != !k->stack_size)
        return -L_EINVAL;
    return 0;
}

static int64_t check_process(uint64_t flags, uint64_t pidfd, uint64_t parent_tid)
{
    if ((flags & L_CLONE_THREAD) && !(flags & L_CLONE_SIGHAND))
        return -L_EINVAL;
    if ((flags & L_CLONE_SIGHAND) && !(flags & L_CLONE_VM))
        return -L_EINVAL;
    if ((flags & CLONE_PIDFD_) && (flags & L_CLONE_DETACHED))
        return -L_EINVAL;
    if ((flags & CLONE_PIDFD_) && (flags & L_CLONE_PARENT_SETTID) && pidfd == parent_tid)
        return -L_EINVAL;
    return 0;
}

static void clear_handlers(void)
{
    for (int s = 1; s <= L_NSIG; s++)
        if (lx.sig[s].handler != L_SIG_IGN)
            lx.sig[s] = (lx_sigaction){ .handler = L_SIG_DFL };
}

/** @brief Runs clone call b (flags without CLONE_PIDFD), then opens the child's pidfd into pidfd when asked and resets the child's handlers for CLONE_CLEAR_SIGHAND. */
static int64_t run(rl_ctx *c, uint8_t *mem, const uint64_t b[6], uint64_t pidfd, bool want_pidfd, bool clear)
{
    if (want_pidfd && !lx_ok(pidfd, 4, RL_VM_W))
        return -L_EFAULT;
    int64_t r = lx_sys_clone(c, mem, b);
    if (r == 0 && clear)
        clear_handlers();
    if (r <= 0 || !want_pidfd)
        return r;
    bool thread = (b[0] & L_CLONE_THREAD) != 0;
    const uint64_t pa[6] = { (uint64_t)r, thread ? PIDFD_THREAD_ : 0 };
    int64_t fd = lx_io_call(lx_sys_pidfd_call(NR_pidfd_open), c, mem, pa);
    if (fd < 0) {
        if (!thread)
            hio_kill((int32_t)r, L_SIGKILL);
        return fd;
    }
    lx_put_u32(pidfd, (uint32_t)fd);
    return r;
}

static int64_t sys_clone3(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    clone_args k;
    int64_t rc = read_args(a[0], a[1], &k);
    if (rc)
        return rc;
    int32_t tids[MAX_LEVEL];
    rc = check_args(&k, a[1], tids);
    if (rc)
        return rc;
    rc = check_process(k.flags, k.pidfd, k.parent_tid);
    if (rc)
        return rc;
    if (k.flags & CLONE_INTO_CGROUP_)
        return -L_EBADF;
    if (k.set_tid_size) {
        if (k.set_tid_size > 1)
            return -L_EINVAL;
        if (tids[0] < 1 || tids[0] >= PID_MAX)
            return -L_EINVAL;
        return -L_EPERM;
    }
    uint64_t b[6] = { 0 };
    b[0] = (k.flags & 0xffffff00ull & ~(uint64_t)CLONE_PIDFD_) | k.exit_signal;
    b[1] = k.stack ? k.stack + k.stack_size : 0;
    b[2] = k.parent_tid;
    unsigned ct = lx_arch_clone_ctid_arg();
    b[ct] = k.child_tid;
    b[ct == 3 ? 4 : 3] = k.tls;
    return run(c, mem, b, k.pidfd, (k.flags & CLONE_PIDFD_) != 0, (k.flags & CLONE_CLEAR_SIGHAND_) != 0);
}

int64_t lx_clone_call(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    if (!(a[0] & CLONE_PIDFD_))
        return lx_sys_clone(c, mem, a);
    int64_t rc = check_process(a[0], a[2], a[2]);
    if (rc)
        return rc;
    uint64_t b[6];
    memcpy(b, a, sizeof b);
    b[0] &= ~(uint64_t)CLONE_PIDFD_;
    return run(c, mem, b, a[2], true, false);
}

lx_px_fn *lx_clone_px_call(uint32_t nr)
{
    /// coverage:region linux/syscalls-arm64
    switch (nr) {
    case NR_clone3: return sys_clone3;
    default: return NULL;
    }
    /// coverage:end
}
