/**
 * @file sys_ns.c
 * @brief unshare(2), setns(2), kcmp(2) and bpf(2), checked in the kernel's
 * order (kernel/fork.c ksys_unshare, kernel/nsproxy.c setns, kernel/kcmp.c,
 * kernel/bpf/syscall.c). The program runs as the root of a user namespace
 * would: a guest with CAP_SYS_ADMIN gets a UTS namespace of its own (its
 * names are already its own, sys_priv.c), and joins only the namespaces it
 * is in. The other namespaces, a new user namespace and another process's
 * namespaces cannot be made or entered on every host: EPERM, as the kernel
 * answers a caller without the capability over them. bpf answers as a
 * kernel whose unprivileged BPF is disabled: its generic checks, then EPERM;
 * real eBPF programs cannot run under relift.
 */
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "hostio.h"
#include "hostns.h"
#include "linux_priv.h"
#include "mnt.h"
#include "sys_proc.h"

#include <string.h>

enum {
    CAP_SYS_CHROOT = 18,
    CAP_SYS_ADMIN = 21,
    C_NEWTIME = 0x80,
    C_NEWNS = 0x20000,
    C_NEWCGROUP = 0x02000000,
    C_NEWUTS = 0x04000000,
    C_NEWIPC = 0x08000000,
    C_NEWUSER = 0x10000000,
    C_NEWPID = 0x20000000,
    C_NEWNET = 0x40000000,
    C_NEW_ALL = C_NEWTIME | C_NEWNS | C_NEWCGROUP | C_NEWUTS | C_NEWIPC | C_NEWUSER | C_NEWPID | C_NEWNET,
    C_SHARE = L_CLONE_THREAD | L_CLONE_FS | L_CLONE_SIGHAND | L_CLONE_VM | L_CLONE_FILES | L_CLONE_SYSVSEM,
    KCMP_FILE = 0,
    KCMP_EPOLL_TFD = 7,
    KCMP_TYPES = 8,
    BPF_ATTR = 168,
    BPF_CMDS = 38,
};

static uint64_t uts_namespace;

uint64_t lx_uts_namespace_id(void) { return __atomic_load_n(&uts_namespace, __ATOMIC_ACQUIRE); }
void lx_uts_namespace_restore(uint64_t id) { __atomic_store_n(&uts_namespace, id, __ATOMIC_RELEASE); }

uint64_t lx_ns_current_id(uint32_t type)
{
    return type == LX_NS_MOUNT ? lx_mnt_namespace_id() : lx_uts_namespace_id();
}

static bool multi_threaded(void)
{
    lx_mutex_lock(&lx_big);
    bool m = lx.live > 1;
    lx_mutex_unlock(&lx_big);
    return m;
}

static int64_t sys_unshare(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t f = lx_arch_word == 4 ? (uint32_t)a[0] : a[0];
    if (f & C_NEWUSER)
        f |= L_CLONE_THREAD | L_CLONE_FS;
    if (f & L_CLONE_VM)
        f |= L_CLONE_SIGHAND;
    if (f & L_CLONE_SIGHAND)
        f |= L_CLONE_THREAD;
    if (f & C_NEWNS)
        f |= L_CLONE_FS;
    if (f & ~(uint64_t)(C_SHARE | C_NEW_ALL))
        return -L_EINVAL;
    bool multi = multi_threaded();
    if ((f & (L_CLONE_THREAD | L_CLONE_SIGHAND | L_CLONE_VM)) && multi)
        return -L_EINVAL;
    if (f & C_NEWUSER)
        return -L_EPERM;
    if (f & C_NEW_ALL) {
        if (!lx_cred_capable(CAP_SYS_ADMIN))
            return -L_EPERM;
        if (f & C_NEW_ALL & ~(uint64_t)(C_NEWUTS | C_NEWNS))
            return -L_EPERM;
    }
    if ((f & (L_CLONE_FS | L_CLONE_FILES)) && multi) {
        rl_report_unknown(0x4c58554e5348ull, "linux", "unshare of 0x%llx in a process with several threads: they share one descriptor table and working directory", (unsigned long long)f);
        return -L_EINVAL;
    }
    int64_t rc = (f & C_NEWNS) ? lx_mnt_unshare(NULL) : 0;
    if (rc == 0 && (f & C_NEWUTS))
        lx_uts_namespace_restore(lx_mnt_new_namespace_id());
    return rc;
}

static bool own_pid(int32_t pid) { return pid > 0 && (pid == lx.pid || lx_signal_find_thread(pid)); }

static bool shares_ns_state(void)
{
    lx_mutex_lock(&lx_big);
    bool shared = lx.threads && lx.threads->next;
    lx_mutex_unlock(&lx_big);
    return shared;
}

static int64_t install_ns(uint32_t type, bool copied_fs)
{
    if (type == C_NEWUSER)
        return -L_EINVAL;
    if (type == C_NEWTIME && shares_ns_state())
        return -L_EUSERS;
    if (!lx_cred_capable(CAP_SYS_ADMIN) || (type == C_NEWNS && !lx_cred_capable(CAP_SYS_CHROOT)))
        return -L_EPERM;
    if (type == C_NEWNS && !copied_fs && shares_ns_state())
        return -L_EINVAL;
    return 0;
}

static int64_t setns_in(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int fd = (int)(int32_t)a[0];
    uint32_t type = (uint32_t)a[1];
    lx_fd *file = lx_io_fd(fd);
    if (!file)
        return -L_EBADF;
    int32_t pid = lx_pidfd_pid(fd);
    if (pid > 0) {
        if (!type || (type & ~(uint32_t)C_NEW_ALL))
            return -L_EINVAL;
        if (!own_pid(pid))
            return -L_EPERM;
        static const uint32_t order[] = { C_NEWUSER, C_NEWNS, C_NEWUTS, C_NEWIPC, C_NEWPID, C_NEWCGROUP, C_NEWNET, C_NEWTIME };
        for (size_t i = 0; i < sizeof order / sizeof order[0]; ++i) {
            if (type & order[i]) {
                int64_t rc = install_ns(order[i], type != C_NEWNS);
                if (rc < 0)
                    return rc;
            }
        }
        return 0;
    }
    bool mount_object = file->object && file->object->type == LX_FD_MOUNT_NS;
    if (file->host < 0 && !mount_object)
        return -L_EINVAL;
    int64_t t = mount_object ? LX_NS_MOUNT : file->ns.type ? (int64_t)file->ns.type : hns_type(file->host);
    if (t < 0)
        return t;
    if (type && type != (uint64_t)t)
        return -L_EINVAL;
    if (t == C_NEWNS || t == C_NEWUTS) {
        int64_t rc = install_ns((uint32_t)t, false);
        if (rc || (!mount_object && !file->ns.type))
            return rc ? rc : -L_EPERM;
        uint64_t id = mount_object ? lx_mnt_query_id(file->object->data) : file->ns.id;
        if (id == lx_ns_current_id((uint32_t)t))
            return 0;
        rl_report_unknown(0x4c585345544e53ull, "linux", "setns cannot rejoin an older guest namespace");
        return -L_EPERM;
    }
    if (t == C_NEWTIME && shares_ns_state())
        return -L_EUSERS;
    return hns_own(file->host) ? install_ns((uint32_t)t, false) : -L_EPERM;
}

static int64_t sys_setns(rl_ctx *c, uint8_t *mem, const uint64_t a[6]) { return lx_io_call(setns_in, c, mem, a); }

/** @brief 0 when pid is the program or a process kcmp may look at, else -ESRCH or -EPERM. */
static int64_t probe(int32_t pid)
{
    if (pid <= 0)
        return -L_ESRCH;
    if (own_pid(pid))
        return 0;
    return hio_kill(pid, 0);
}

static int32_t order_key(int32_t pid) { return own_pid(pid) ? lx.pid : pid; }

static int64_t ordered(int64_t a, int64_t b) { return a == b ? 0 : a < b ? 1 : 2; }

static int64_t same_file(int i1, int i2)
{
    lx_fd *f1 = lx_io_fd(i1), *f2 = lx_io_fd(i2);
    if (!f1 || !f2)
        return -L_EBADF;
    if (i1 == i2)
        return 0;
    if (f1->host >= 0 && f2->host >= 0) {
        int64_t r = hns_same_file(f1->host, f2->host);
        if (r != -L_ENOSYS)
            return r;
        return ordered(f1->host, f2->host);
    }
    return ordered(i1, i2);
}

static int64_t epoll_target(int i1, uint64_t slot_at)
{
    lx_fd *f1 = lx_io_fd(i1);
    if (!f1)
        return -L_EBADF;
    uint32_t slot[3];
    if (!lx_get_u32s(slot_at, slot, 3))
        return -L_EFAULT;
    lx_fd *ep = lx_io_fd((int)slot[0]);
    if (!ep)
        return -L_EBADF;
    lx_fd *t = lx_io_fd((int)slot[1]);
    if (ep->host < 0 || f1->host < 0)
        return -L_EINVAL;
    if (!t || t->host < 0)
        return -L_ENOENT;
    int64_t r = hns_epoll_target(f1->host, ep->host, t->host, slot[2]);
    return r == -L_ENOSYS ? -L_EINVAL : r;
}

static int64_t kcmp_in(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int32_t p1 = (int32_t)a[0], p2 = (int32_t)a[1];
    int64_t e1 = probe(p1), e2 = probe(p2);
    if (e1 == -L_ESRCH || e2 == -L_ESRCH)
        return -L_ESRCH;
    if (e1 || e2)
        return -L_EPERM;
    uint32_t type = (uint32_t)a[2];
    if (type >= KCMP_TYPES)
        return -L_EINVAL;
    bool both_own = own_pid(p1) && own_pid(p2);
    if (type == KCMP_FILE) {
        if (both_own)
            return same_file((int)(int32_t)a[3], (int)(int32_t)a[4]);
        return -L_EBADF;
    }
    if (type == KCMP_EPOLL_TFD) {
        if (both_own)
            return epoll_target((int)(int32_t)a[3], a[4]);
        return -L_EBADF;
    }
    return ordered(order_key(p1), order_key(p2));
}

static int64_t sys_kcmp(rl_ctx *c, uint8_t *mem, const uint64_t a[6]) { return lx_io_call(kcmp_in, c, mem, a); }

static bool bpf_perm_first(int cmd)
{
    switch (cmd) {
    case 5:
    case 11:
    case 12:
    case 13:
    case 14:
    case 16:
    case 18:
    case 19:
    case 20:
    case 23:
    case 30:
    case 31:
    case 32: return true;
    default: return false;
    }
}

static int64_t sys_bpf(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int32_t cmd = (int32_t)a[0];
    uint32_t size = (uint32_t)a[2];
    if (size > L_PAGE)
        return -L_E2BIG;
    if (size > BPF_ATTR) {
        uint8_t tail[L_PAGE];
        if (!lx_get(tail, a[1] + BPF_ATTR, size - BPF_ATTR))
            return -L_EFAULT;
        for (uint32_t i = 0; i < size - BPF_ATTR; i++)
            if (tail[i])
                return -L_E2BIG;
        size = BPF_ATTR;
    }
    uint8_t attr[BPF_ATTR];
    memset(attr, 0, sizeof attr);
    if (size && !lx_get(attr, a[1], size))
        return -L_EFAULT;
    if (cmd < 0 || cmd >= BPF_CMDS)
        return -L_EINVAL;
    if (bpf_perm_first(cmd))
        return -L_EPERM;
    bool zero = true;
    for (int i = 0; i < BPF_ATTR && zero; i++)
        zero = attr[i] == 0;
    if (!zero)
        return -L_EPERM;
    return cmd == 7 ? -L_EFAULT : cmd == 9 ? -L_EBADF : -L_EINVAL;
}

lx_px_fn *lx_ns_call(uint32_t nr)
{
    /// coverage:region linux/syscalls-arm64
    switch (nr) {
    case NR_unshare: return sys_unshare;
    case NR_setns: return sys_setns;
    case NR_kcmp: return sys_kcmp;
    case NR_bpf: return sys_bpf;
    default: return NULL;
    }
    /// coverage:end
}
