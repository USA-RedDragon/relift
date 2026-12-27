/**
 * @file sys_fsmisc.c
 * @brief The last file system calls, for every architecture: fanotify_init
 * and fanotify_mark (the host's fanotify on Linux and Android, for
 * notification groups only), process_vm_readv and process_vm_writev (on the
 * calling process), and the calls relift cannot honor, which get the
 * kernel's own refusal for a matching configuration: userfaultfd and
 * memfd_secret as a kernel without them (ENOSYS), perf_event_open as one
 * with no counters to give (EACCES, ENOENT), io_uring as one with
 * kernel.io_uring_disabled=2, landlock as one that did not enable it at boot
 * (EOPNOTSUPP), and kexec_file_load as one that never lets a process load a
 * kernel (EPERM). None changes host state.
 */
#include "sys_fs.h"
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "hostfs2.h"
#include "hostfsat.h"
#include "linux_priv.h"
#include "sys_proc.h"

#include "gorder.h"

#include <stdlib.h>
#include <string.h>

enum {
    PATH_CAP = 4096,
    CAP_SYS_ADMIN = 21,
    CAP_PERFMON = 38,
    IOV_MAX_COUNT = 1024,
    FAN_CLASS_CONTENT = 0x4,
    FAN_CLASS_PRE_CONTENT = 0x8,
    FAN_UNLIMITED_QUEUE = 0x10,
    FAN_UNLIMITED_MARKS = 0x20,
    FAN_ENABLE_AUDIT = 0x40,
    FAN_REPORT_PIDFD = 0x80,
    FAN_REPORT_TID = 0x100,
    FAN_FID_BITS = 0x200 | 0x400 | 0x800 | 0x1000,
    FAN_ADMIN_INIT = FAN_CLASS_CONTENT | FAN_CLASS_PRE_CONTENT | FAN_UNLIMITED_QUEUE | FAN_UNLIMITED_MARKS | FAN_ENABLE_AUDIT | FAN_REPORT_PIDFD | FAN_REPORT_TID,
    FAN_CLOEXEC = 0x1,
    FAN_NONBLOCK = 0x2,
    FAN_MARK_DONT_FOLLOW = 0x4,
    FAN_MARK_MOUNT = 0x10,
    FAN_MARK_FILESYSTEM = 0x100,
    FAN_MARK_TYPES = FAN_MARK_MOUNT | FAN_MARK_FILESYSTEM,
    FAN_EVENT_META = 24,
    PERF_FLAG_ALL = 0xf,
    PERF_ATTR_SIZE0 = 64,
    PERF_ATTR_SIZE = 136,
    IORING_ENTER_FLAGS = 0xff,
    IORING_ENTER_REGISTERED_RING = 0x10,
    IORING_REGISTER_USE_REGISTERED_RING = 1u << 31,
    IORING_REGISTER_LAST = 37,
    IORING_REGISTER_SEND_MSG_RING = 31,
    IORING_OP_MSG_RING = 40,
    SQE_BYTES = 64,
    L_EBADFD_ = 77,
};

/** @brief The O_ flags fanotify_init's event_f_flags may hold (FANOTIFY_INIT_ALL_EVENT_F_BITS), with both guests' O_LARGEFILE. */
static const uint32_t EVENT_F_BITS = L_O_ACCMODE | L_O_APPEND | L_O_NONBLOCK | L_O_SYNC | L_O_DSYNC | L_O_CLOEXEC | L_O_LARGEFILE | 0100000 | L_O_NOATIME;

/** @brief fanotify_init(2): the guest's own privilege first, as the kernel checks it (a group without CAP_SYS_ADMIN reports file ids and nothing an administrator may ask for), then the host's call. A permission class or pidfds in events would let the guest hold up host processes or reach their descriptors, so they are refused (EPERM) for every caller. */
static int64_t sys_fanotify_init(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t flags = (uint32_t)a[0], ef = (uint32_t)a[1];
    bool admin = lx_cred_capable(CAP_SYS_ADMIN);
    if (!admin && ((flags & FAN_ADMIN_INIT) || !(flags & FAN_FID_BITS)))
        return -L_EPERM;
    if (flags & (FAN_CLASS_CONTENT | FAN_CLASS_PRE_CONTENT | FAN_REPORT_PIDFD))
        return -L_EPERM;
    if (ef & ~EVENT_F_BITS)
        return -L_EINVAL;
    uint32_t host_ef = ef & (L_O_ACCMODE | L_O_APPEND | L_O_NONBLOCK | L_O_SYNC | L_O_DSYNC | L_O_NOATIME);
    int64_t h = hfa_fanotify_init(flags & ~(uint32_t)FAN_CLOEXEC, host_ef | L_O_CLOEXEC);
    if (h < 0)
        return h;
    int64_t g = lx_fd_install((int)h, (flags & FAN_CLOEXEC) != 0);
    if (g >= 0) {
        lx_mutex_lock(&lx_big);
        lx.fds[g].records = admin ? LX_RECORDS_FANOTIFY : LX_RECORDS_FANOTIFY_UNPRIV;
        lx_mutex_unlock(&lx_big);
    }
    return g;
}

/**
 * @brief fanotify_mark(2): the host checks the flags, mask and group as the
 * kernel does; relift gives it the group's host descriptor (or a closed or
 * plain one, for the kernel's EBADF and EINVAL) and resolves the path under
 * the guest root. A mount or file system mark is EPERM on a group made
 * without privilege, as the kernel answers, and on any group when the guest
 * has its own root: such a mark would report files outside it.
 */
static int64_t sys_fanotify_mark(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int fd = (int32_t)a[0];
    uint32_t flags = (uint32_t)a[1];
    uint64_t mask = lx_arch_word == 4 ? (a[2] | (a[3] << 32)) : a[2];
    int64_t dirfd = lx_arch_word == 4 ? (int32_t)a[4] : (int32_t)a[3];
    uint64_t addr = lx_arch_word == 4 ? a[5] : a[4];
    int h = lx_host_fd(fd);
    lx_fd *f = h >= 0 ? lx_io_fd(fd) : NULL;
    uint8_t kind = f ? f->records : 0;
    if (kind != LX_RECORDS_FANOTIFY && kind != LX_RECORDS_FANOTIFY_UNPRIV) {
        int64_t rc = hfa_fanotify_mark(h, flags, mask, -1, NULL);
        return rc == -L_EBADF && (lx_virt_fd(fd) || lx_vdir_fd(fd)) ? -L_EINVAL : rc;
    }
    if ((flags & FAN_MARK_TYPES) && (kind == LX_RECORDS_FANOTIFY_UNPRIV || lx.root))
        return -L_EPERM;
    if (!addr) {
        if ((int32_t)dirfd == L_AT_FDCWD)
            return hfa_fanotify_mark(h, flags, mask, -1, NULL);
        int dh = lx_host_fd((int)dirfd);
        if (dh < 0)
            return -L_EBADF;
        return hfa_fanotify_mark(h, flags, mask, dh, NULL);
    }
    char path[PATH_CAP], hp[PATH_CAP];
    int64_t rc = lx_cstr(addr, path, sizeof path);
    if (rc < 0)
        return rc;
    int dir;
    if ((rc = lx_dir_arg(dirfd, path, &dir)) < 0)
        return rc;
    if ((rc = lx_host_path_at(path, hp, sizeof hp, !(flags & FAN_MARK_DONT_FOLLOW))) < 0)
        return rc;
    if (dir == HIO_CWD || hp[0] == '/')
        return hfa_fanotify_mark(h, flags, mask, -1, hp);
    return hfa_fanotify_mark(h, flags, mask, dir, hp);
}

void lx_fanotify_events(uint8_t *b, uint64_t n)
{
    for (uint64_t at = 0; at + FAN_EVENT_META <= n;) {
        uint32_t len;
        int32_t fd;
        memcpy(&len, b + at, 4);
        memcpy(&fd, b + at + 16, 4);
        if (len < FAN_EVENT_META || at + len > n)
            break;
        if (fd >= 0) {
            int64_t g = lx_fd_install(fd, true);
            int32_t gfd = g < 0 ? (int32_t)g : (int32_t)g;
            memcpy(b + at + 16, &gfd, 4);
        }
        at += len;
    }
}

/** @brief Copy between checked guest pages, stopping with a short count at the first inaccessible page on either side. */
static int64_t vm_copy(uint8_t *mem, uint64_t (*local)[2], uint64_t ln, uint64_t (*remote)[2], uint64_t rn, bool write)
{
    uint64_t done = 0, li = 0, loff = 0;
    for (uint64_t ri = 0; ri < rn && li < ln; ri++) {
        uint64_t raddr = lx_arch_untag(remote[ri][0]), rlen = remote[ri][1];
        while (rlen && li < ln) {
            uint64_t lleft = local[li][1] - loff;
            if (!lleft) {
                li++;
                loff = 0;
                continue;
            }
            uint64_t laddr = lx_arch_untag(local[li][0]) + loff;
            uint64_t k = rlen < lleft ? rlen : lleft;
            uint64_t rp = L_PAGE - (raddr & (L_PAGE - 1));
            uint64_t lp = L_PAGE - (laddr & (L_PAGE - 1));
            if (k > rp)
                k = rp;
            if (k > lp)
                k = lp;
            if (!lx_ok(raddr, k, write ? RL_VM_W : RL_VM_R) || !lx_ok(laddr, k, write ? RL_VM_R : RL_VM_W))
                return done ? (int64_t)done : -L_EFAULT;
            uint8_t *l = mem + laddr, *r = mem + raddr;
            memmove(write ? r : l, write ? l : r, k);
            done += k;
            loff += k;
            raddr += k;
            rlen -= k;
        }
    }
    return (int64_t)done;
}

static int64_t vm_iov_get(uint64_t addr, uint64_t count, uint64_t (*iov)[2], uint64_t *total)
{
    if (count > IOV_MAX_COUNT)
        return -L_EINVAL;
    *total = 0;
    for (uint64_t i = 0; i < count; i++) {
        if (!lx_get_iov(addr, i, iov[i]))
            return -L_EFAULT;
        if (iov[i][1] > 0x7ffff000u - *total)
            return -L_EINVAL;
        *total += iov[i][1];
    }
    return 0;
}

/** @brief process_vm_readv(2) and process_vm_writev(2): the flags, both iovec arrays, then the process. The calling process (any of its threads) is copied within; another process's memory lives in its own runtime, which this one cannot reach, so it is refused with EPERM, as the kernel does when ptrace access is not allowed (ESRCH when there is no such process). */
static int64_t process_vm(uint8_t *mem, const uint64_t a[6], bool write)
{
    if (a[5])
        return -L_EINVAL;
    static _Thread_local uint64_t local[IOV_MAX_COUNT][2], remote[IOV_MAX_COUNT][2];
    uint64_t ltotal, rtotal;
    int64_t rc = vm_iov_get(a[1], a[2], local, &ltotal);
    if (rc < 0)
        return rc;
    rc = vm_iov_get(a[3], a[4], remote, &rtotal);
    if (rc < 0)
        return rc;
    if (!ltotal)
        return 0;
    int32_t pid = (int32_t)a[0];
    bool self = pid == lx.pid;
    if (!self && pid > 0) {
        lx_mutex_lock(&lx_big);
        for (lx_thread *t = lx.threads; t && !self; t = t->next)
            self = t->tid == pid;
        lx_mutex_unlock(&lx_big);
    }
    if (!self) {
        if (pid <= 0)
            return -L_ESRCH;
        rc = hio_kill(pid, 0);
        return rc == -L_ESRCH ? -L_ESRCH : -L_EPERM;
    }
    return vm_copy(mem, local, a[2], remote, a[4], write);
}

static int64_t sys_process_vm_readv(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    return process_vm(mem, a, false);
}

static int64_t sys_process_vm_writev(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    return process_vm(mem, a, true);
}

/** @brief userfaultfd(2): relift cannot hand faults on guest memory to a guest handler, so it answers as a kernel built without CONFIG_USERFAULTFD. */
static int64_t sys_userfaultfd(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    (void)a;
    return -L_ENOSYS;
}

/** @brief memfd_secret(2): relift cannot take guest pages out of the host's direct map, so it answers as a kernel booted without secretmem, which checks that before the flags. */
static int64_t sys_memfd_secret(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    (void)a;
    return -L_ENOSYS;
}

/**
 * @brief perf_event_open(2): relift exposes no performance counters (the
 * host's would count the runtime, not the guest). It answers as a kernel
 * with kernel.perf_event_paranoid=3: the flags, then EACCES without
 * CAP_PERFMON; with it, the attributes are copied and checked as the kernel
 * copies them and the event is ENOENT, as for an event no PMU provides.
 */
static int64_t sys_perf_event_open(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if ((uint32_t)a[4] & ~(uint32_t)PERF_FLAG_ALL)
        return -L_EINVAL;
    if (!lx_cred_capable(CAP_PERFMON) && !lx_cred_capable(CAP_SYS_ADMIN))
        return -L_EACCES;
    uint32_t size;
    if (!lx_get_u32(a[0] + 4, &size))
        return -L_EFAULT;
    if (size > L_PAGE)
        return -L_E2BIG;
    if (!size)
        size = PERF_ATTR_SIZE0;
    if (size < PERF_ATTR_SIZE0)
        return -L_E2BIG;
    uint8_t attr[PERF_ATTR_SIZE];
    uint32_t n = size < sizeof attr ? size : (uint32_t)sizeof attr;
    if (!lx_get(attr, a[0], n))
        return -L_EFAULT;
    for (uint64_t i = sizeof attr; i < size; i++) {
        uint8_t b;
        if (!lx_get(&b, a[0] + i, 1))
            return -L_EFAULT;
        if (b)
            return -L_E2BIG;
    }
    if ((int32_t)a[1] == -1 && (int32_t)a[2] == -1)
        return -L_EINVAL;
    return -L_ENOENT;
}

/** @brief kexec_file_load(2): loading a kernel is the host's, never the guest's; the kernel checks the permission first. */
static int64_t sys_kexec_file_load(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    (void)a;
    return -L_EPERM;
}

/** @brief io_uring_setup(2), as a kernel with kernel.io_uring_disabled=2, which refuses every caller before the arguments. */
static int64_t sys_io_uring_setup(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    (void)a;
    return -L_EPERM;
}

/** @brief A descriptor io_uring_enter and io_uring_register take: no ring can exist, so an open one is EOPNOTSUPP and a closed one EBADF. */
static int64_t not_a_ring(int fd)
{
    if (lx_host_fd(fd) >= 0 || lx_virt_fd(fd) || lx_vdir_fd(fd))
        return -L_ENOTSUP;
    return -L_EBADF;
}

static int64_t sys_io_uring_enter(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t flags = (uint32_t)a[3];
    if (flags & ~(uint32_t)IORING_ENTER_FLAGS)
        return -L_EINVAL;
    if (flags & IORING_ENTER_REGISTERED_RING)
        return -L_EINVAL;
    return not_a_ring((int32_t)a[0]);
}

/** @brief io_uring_register(2): the opcode, then a blind message to another ring (fd -1, which must name one) or the ring itself. */
static int64_t sys_io_uring_register(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t op = (uint32_t)a[1];
    bool registered = (op & IORING_REGISTER_USE_REGISTERED_RING) != 0;
    op &= ~(uint32_t)IORING_REGISTER_USE_REGISTERED_RING;
    if (op >= IORING_REGISTER_LAST)
        return -L_EINVAL;
    if ((int32_t)a[0] == -1) {
        if (op != IORING_REGISTER_SEND_MSG_RING || !a[2] || (uint32_t)a[3] != 1)
            return -L_EINVAL;
        uint8_t sqe[SQE_BYTES];
        if (!lx_get(sqe, a[2], sizeof sqe))
            return -L_EFAULT;
        if (sqe[1] || sqe[0] != IORING_OP_MSG_RING)
            return -L_EINVAL;
        int32_t target;
        memcpy(&target, sqe + 4, 4);
        return not_a_ring(target) == -L_ENOTSUP ? -L_EBADFD_ : -L_EBADF;
    }
    if (registered)
        return -L_EINVAL;
    return not_a_ring((int32_t)a[0]);
}

/** @brief Landlock is disabled at boot in the guest. */
static int64_t sys_landlock_disabled(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    (void)a;
    return -L_ENOTSUP;
}

enum { LSM_ID_CAPABILITY = 100, LSM_FLAG_SINGLE = 1, LSM_CTX_HEADER = 32 };

static int64_t sys_lsm_list_modules(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if ((uint32_t)a[2])
        return -L_EINVAL;
    uint32_t size;
    if (!lx_get_u32(a[1], &size) || !lx_put_u32(a[1], 8))
        return -L_EFAULT;
    if (size < 8)
        return -L_E2BIG;
    return lx_put_u64(a[0], LSM_ID_CAPABILITY) ? 1 : -L_EFAULT;
}

static int64_t sys_lsm_get_self_attr(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t flags = (uint32_t)a[3];
    if (!(uint32_t)a[0] || !a[2] || (flags & ~(uint32_t)LSM_FLAG_SINGLE) || (flags && !a[1]))
        return -L_EINVAL;
    uint32_t size;
    if (!lx_get_u32(a[2], &size))
        return -L_EFAULT;
    uint64_t id;
    if (flags && !lx_get_u64(a[1], &id))
        return -L_EFAULT;
    return lx_put_u32(a[2], 0) ? -L_ENOTSUP : -L_EFAULT;
}

static int64_t sys_lsm_set_self_attr(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t size = (uint32_t)a[2];
    if ((uint32_t)a[3] || size < LSM_CTX_HEADER)
        return -L_EINVAL;
    if (size > L_PAGE)
        return -L_E2BIG;
    uint64_t len, ctx_len;
    if (!a[1] || !lx_ok(a[1], size, RL_VM_R) || !lx_get_u64(a[1] + 16, &len) || !lx_get_u64(a[1] + 24, &ctx_len))
        return -L_EFAULT;
    if (len < LSM_CTX_HEADER || len > size || ctx_len > len - LSM_CTX_HEADER)
        return -L_EINVAL;
    return -L_ENOTSUP;
}

lx_sys_fn *lx_sys_fsmisc_call(uint32_t nr)
{
    switch (nr) {
    case NR_fanotify_init: return sys_fanotify_init;
    case NR_fanotify_mark: return sys_fanotify_mark;
    case NR_process_vm_readv: return sys_process_vm_readv;
    case NR_process_vm_writev: return sys_process_vm_writev;
    case NR_userfaultfd: return sys_userfaultfd;
    case NR_memfd_secret: return sys_memfd_secret;
    case NR_perf_event_open: return sys_perf_event_open;
    case NR_kexec_file_load: return sys_kexec_file_load;
    case NR_io_uring_setup: return sys_io_uring_setup;
    case NR_io_uring_enter: return sys_io_uring_enter;
    case NR_io_uring_register: return sys_io_uring_register;
    case NR_landlock_create_ruleset:
    case NR_landlock_add_rule:
    case NR_landlock_restrict_self: return sys_landlock_disabled;
    case NR_lsm_get_self_attr: return sys_lsm_get_self_attr;
    case NR_lsm_set_self_attr: return sys_lsm_set_self_attr;
    case NR_lsm_list_modules: return sys_lsm_list_modules;
    default: return NULL;
    }
}
