#ifndef RL_LINUX_MIPS_FILES_H
#define RL_LINUX_MIPS_FILES_H

#include "compat.h"
#include "gorder.h"
#include "lxmisc.h"
#include "mips_open.h"
#include "sys_fs.h"
#include "sys_proc.h"
#include <string.h>

enum mips_args {
    MARG_AIO_GET, MARG_AIO_PGET, MARG_AIO_PGET64,
    MARG_SEND_FILE, MARG_SIX, MARG_SELECT, MARG_PSELECT, MARG_PSELECT64,
    MARG_MQ_OPEN, MARG_MQ_NOTIFY, MARG_MQ_ATTR, MARG_MQ_TIME, MARG_MQ_TIME64,
    MARG_DIRENT, MARG_STATFS, MARG_STATFS64, MARG_ALTSTACK, MARG_PIDFD, MARG_PIDFD_SIGNAL, MARG_SIGNAL_WAIT, MARG_SIGNAL_WAIT64,
    MARG_QUEUE_SIGNAL, MARG_SIGNAL_MASK, MARG_SIGNAL, MARG_IPC_REMOVE, MARG_SHMAT, MARG_TASK_NAME, MARG_CREAT, MARG_CHOWN, MARG_LCHOWN,
    MARG_PTIMER, MARG_TIMERFD, MARG_EVENT, MARG_EVENT2, MARG_EP_CREATE, MARG_EP_CREATE1, MARG_EP_WAIT, MARG_EP_MASK,
    MARG_IN_INIT, MARG_IN_INIT1, MARG_MEMFD,
    MARG_SOCKOPT, MARG_MSGHDR, MARG_SEND_BATCH, MARG_RECV_BATCH,
    MARG_SOCKET, MARG_ACCEPT, MARG_SHORT_MSG, MARG_MSG,
    MARG_OPEN_HOW, MARG_ADVISE, MARG_AHEAD,
    MARG_UMOUNT, MARG_FORK, MARG_WAITPID, MARG_WAIT4, MARG_WAITID,
    MARG_ALLOCATE, MARG_CLONE, MARG_FUTEX, MARG_FUTEX64,
    MARG_PIPE, MARG_PIPE2, MARG_POLL, MARG_POLL64, MARG_PAUSE, MARG_PGRP, MARG_LIMIT, MARG_PRLIMIT, MARG_TIME,
    MARG_DIRECT, MARG_AT, MARG_TWO_PATHS, MARG_UNLINK, MARG_RMDIR, MARG_SYMLINK,
    MARG_DUP2, MARG_LENGTH, MARG_PAIR, MARG_OFFSET, MARG_VECTOR, MARG_VECTOR2, MARG_FIVE, MARG_REMAP,
};

static inline uint64_t mips_pair(uint32_t a, uint32_t b)
{
    return lx_arch_big ? ((uint64_t)a << 32) | b : ((uint64_t)b << 32) | a;
}

static inline int mips_wait_signal(int sig)
{
    static const uint8_t numbers[] = {
        0, 1, 2, 3, 4, 5, 6, 10, 8, 9, 16, 11, 17, 13, 14, 15,
        7, 18, 25, 23, 24, 26, 27, 21, 30, 31, 28, 29, 20, 22, 19, 12,
    };
    return (unsigned)sig < sizeof numbers ? numbers[sig] : sig;
}

static inline int mips_signal_number(uint32_t guest)
{
    for (int sig = 0; sig <= L_NSIG; ++sig)
        if ((uint32_t)mips_wait_signal(sig) == guest)
            return sig;
    return -1;
}

static inline uint64_t mips_signal_set(uint64_t input, bool to_guest)
{
    uint64_t output = 0;
    for (int sig = 1; sig <= L_NSIG; sig++) {
        uint64_t canonical = UINT64_C(1) << (sig - 1);
        uint64_t guest = UINT64_C(1) << (mips_wait_signal(sig) - 1);
        if (input & (to_guest ? canonical : guest))
            output |= to_guest ? guest : canonical;
    }
    return output;
}

static inline void mips_store_word(uint8_t *out, unsigned offset, uint64_t value)
{
    if (lx_arch_word == 4)
        rl_st32(out, offset, lx_g32((uint32_t)value));
    else
        rl_st64(out, offset, lx_g64(value));
}

static inline uint64_t mips_load_mask(const uint8_t *in)
{
    uint64_t mask = lx_arch_word == 4 ? lx_g32(rl_ld32(in, 0)) | ((uint64_t)lx_g32(rl_ld32(in, 4)) << 32)
                                      : lx_g64(rl_ld64(in, 0));
    return mips_signal_set(mask, false);
}

static inline void mips_store_mask(uint8_t *out, uint64_t mask)
{
    uint64_t guest = mips_signal_set(mask, true);
    mips_store_word(out, 0, guest);
    if (lx_arch_word == 4)
        mips_store_word(out, 4, guest >> 32);
}

static inline int64_t mips_action(rl_ctx *c, uint32_t guest, uint64_t in, uint64_t out, uint64_t bytes)
{
    if (bytes != 16)
        return -L_EINVAL;
    enum { MIPS_SA_SIGINFO = 8, MIPS_SA_NOCLDWAIT = 0x10000 };
    const unsigned word = lx_arch_word;
    uint8_t buf[32];
    if (in && !lx_get(buf, in, 2 * word + 16))
        return -L_EFAULT;
    if (!guest || guest > 128)
        return -L_EINVAL;
    int sig = mips_signal_number(guest);
    if (sig < 0) {
        rl_guest_stop_at(c, "MIPS rt_sigaction", c->pc - 4, "unsupported MIPS signal %u", guest);
        return LX_PENDING;
    }
    lx_sigaction next = {0}, old;
    if (in) {
        uint32_t flags = lx_g32(rl_ld32(buf, 0));
        const uint32_t unsupported = L_SA_NOCLDSTOP | MIPS_SA_NOCLDWAIT | L_SA_EXPOSE_TAGBITS |
                                     L_SA_NODEFER | L_SA_RESETHAND;
        if ((flags & unsupported) || rl_ld64(buf, 2 * word + 8)) {
            rl_guest_stop_at(c, "MIPS rt_sigaction", c->pc - 4, "unsupported MIPS flags or signal mask");
            return LX_PENDING;
        }
        next.handler = word == 4 ? lx_g32(rl_ld32(buf, 4)) : lx_g64(rl_ld64(buf, 8));
        next.flags = (flags & (L_SA_ONSTACK | L_SA_RESTART)) | ((flags & MIPS_SA_SIGINFO) ? L_SA_SIGINFO : 0);
        next.mask = mips_load_mask(buf + 2 * word);
    }
    int64_t rc = lx_sigaction_swap(sig, in ? &next : NULL, out ? &old : NULL);
    if (rc || !out)
        return rc;
    memset(buf, 0, sizeof buf);
    uint32_t flags = (old.flags & (L_SA_ONSTACK | L_SA_RESTART)) | ((old.flags & L_SA_SIGINFO) ? MIPS_SA_SIGINFO : 0);
    rl_st32(buf, 0, lx_g32(flags));
    mips_store_word(buf, word, old.handler);
    mips_store_mask(buf + 2 * word, old.mask);
    return lx_put(out, buf, 2 * word + 16) ? 0 : -L_EFAULT;
}

static inline void mips_frame_info(uint8_t *info, uint8_t *uc, uint8_t *mask, int sig,
                                   const lx_pending_sig *p, uint64_t resume)
{
    lx_pending_siginfo(p, mips_wait_signal(sig), info);
    uint32_t error = rl_ld32(info, 4);
    rl_st32(info, 4, rl_ld32(info, 8));
    rl_st32(info, 8, error);
    if (sig == L_SIGFPE && p->code > 0)
        mips_store_word(info, lx_arch_word == 4 ? 12 : 16, resume);
    mips_store_word(uc, 2 * lx_arch_word, lx_cur()->altstack_sp);
    mips_store_word(uc, 3 * lx_arch_word, lx_cur()->altstack_size);
    rl_st32(uc, 4 * lx_arch_word, lx_g32(lx_cur()->altstack_size ? 0 : L_SS_DISABLE));
    mips_store_mask(mask, lx_cur()->blocked);
}

static inline int64_t mips_signal_mask(rl_ctx *c, bool pending, const uint64_t args[6])
{
    if (args[pending ? 1 : 3] != 16)
        return -L_EINVAL;
    uint64_t old = pending ? lx_signal_pending_set() : lx_cur()->blocked;
    if (!pending && args[1]) {
        uint64_t words[2];
        if (!lx_get_bitmap(args[1], words, sizeof words))
            return -L_EFAULT;
        if (words[1]) {
            rl_guest_stop_at(c, "MIPS signal mask", c->pc - 4, "unsupported MIPS signals above 64");
            return LX_PENDING;
        }
        uint64_t set = mips_signal_set(words[0], false);
        switch ((uint32_t)args[0]) {
        case 1: lx_signal_set_blocked(old | set); break;
        case 2: lx_signal_set_blocked(old & ~set); break;
        case 3: lx_signal_set_blocked(set); break;
        default: return -L_EINVAL;
        }
    }
    uint64_t addr = pending ? args[0] : args[2];
    uint64_t words[2] = {mips_signal_set(old, true), 0};
    return (pending || addr) && !lx_put_bitmap(addr, words, sizeof words) ? -L_EFAULT : 0;
}

static inline int64_t mips_queue_signal(rl_ctx *c, bool thread, const uint64_t args[6])
{
    unsigned index = thread ? 2 : 1;
    uint8_t info[L_SIGINFO_BYTES];
    if (!lx_get(info, args[index + 1], sizeof info))
        return -L_EFAULT;
    uint32_t head[3];
    memcpy(head, info, sizeof head);
    int sig = mips_signal_number((uint32_t)args[index]);
    if ((int32_t)args[0] != lx.pid || sig <= 0 || lx_g32(head[1]) != UINT32_MAX) {
        rl_guest_stop_at(c, "MIPS queued signal", c->pc - 4, "unsupported MIPS signal target, number or siginfo code");
        return LX_PENDING;
    }
    if (thread && (int32_t)args[1] <= 0)
        return -L_EINVAL;
    lx_thread *target = thread ? lx_signal_find_thread((int32_t)args[1]) : NULL;
    if (thread && !target)
        return -L_ESRCH;
    rl_st32(info, 0, lx_g32((uint32_t)sig));
    rl_st32(info, 4, head[2]);
    rl_st32(info, 8, head[1]);
    lx_signal_post_info(target, sig, info);
    return 0;
}

static inline int64_t mips_signal_wait(rl_ctx *c, const uint64_t args[6])
{
    if (args[3] != 16)
        return -L_EINVAL;
    uint64_t words[2];
    if (!lx_get_bitmap(args[0], words, sizeof words))
        return -L_EFAULT;
    if (words[1]) {
        rl_guest_stop_at(c, "MIPS signal wait", c->pc - 4, "unsupported MIPS signals above 64");
        return LX_PENDING;
    }
    uint64_t set = mips_signal_set(words[0], false);
    int64_t timeout = -1;
    if (args[2]) {
        l_timespec ts;
        if (!lx_get_timespec(args[2], &ts))
            return -L_EFAULT;
        if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000)
            return -L_EINVAL;
        timeout = ts.sec > INT64_MAX / 1000000000 - 1 ? INT64_MAX : ts.sec * 1000000000ll + ts.nsec;
    }
    for (;;) {
        uint8_t info[L_SIGINFO_BYTES];
        int sig = lx_signal_take_info(set, info);
        if (sig) {
            uint32_t guest = (uint32_t)mips_wait_signal(sig);
            if (args[1]) {
                uint32_t head[3];
                memcpy(head, info, sizeof head);
                rl_st32(info, 0, lx_g32(guest));
                rl_st32(info, 4, head[2]);
                rl_st32(info, 8, head[1]);
                if (!lx_put(args[1], info, sizeof info))
                    return -L_EFAULT;
            }
            return guest;
        }
        int64_t rc = lx_signal_wait_in(set, timeout);
        if (rc <= 0)
            return rc ? -L_EINTR : -L_EAGAIN;
    }
}

static inline int64_t mips_statfs(bool wide, bool large, bool fd, const uint64_t args[6])
{
    if (large && (uint32_t)args[1] != 96)
        return -L_EINVAL;
    l_statfs st;
    int64_t rc = fd ? lx_statfs_fd((int)args[0], &st) : lx_statfs_path(args[0], &st);
    if (rc < 0)
        return rc;
    uint64_t counts[5] = {st.f_blocks, st.f_bfree, st.f_files, st.f_ffree, st.f_bavail};
    if (wide) {
        uint64_t out[16] = {(uint64_t)st.f_type, (uint64_t)st.f_bsize, (uint64_t)st.f_frsize};
        memcpy(out + 3, counts, sizeof counts);
        memcpy(out + 8, st.f_fsid, sizeof st.f_fsid);
        out[9] = (uint64_t)st.f_namelen;
        out[10] = (uint64_t)st.f_flags;
        return lx_put_as(args[1], out, "8q2w7q") ? 0 : -L_EFAULT;
    }
    uint32_t out[24] = {(uint32_t)st.f_type, (uint32_t)st.f_bsize, (uint32_t)st.f_frsize};
    unsigned id = large ? 14 : 8;
    memcpy(out + id, st.f_fsid, sizeof st.f_fsid);
    out[id + 2] = (uint32_t)st.f_namelen;
    out[id + 3] = (uint32_t)st.f_flags;
    if (large) {
        memcpy(out + 4, counts, sizeof counts);
        return lx_put_as(args[2], out, "4w5q10w") ? 0 : -L_EFAULT;
    }
    for (unsigned i = 0; i < 5; ++i) {
        if (counts[i] > UINT32_MAX && !((i == 2 || i == 3) && counts[i] == UINT64_MAX))
            return -L_EOVERFLOW;
        out[3 + i] = (uint32_t)counts[i];
    }
    return lx_put_u32s(args[1], out, 17) ? 0 : -L_EFAULT;
}

static inline int64_t mips_altstack(bool wide, const uint64_t args[6])
{
    struct {
        uint64_t sp, size;
        int32_t flags;
        uint32_t pad;
    } record = {lx_cur()->altstack_sp, lx_cur()->altstack_size,
                lx_cur()->on_altstack ? L_SS_ONSTACK : (lx_cur()->altstack_size ? 0 : L_SS_DISABLE), 0};
    uint32_t words[3] = {(uint32_t)record.sp, (uint32_t)record.size, (uint32_t)record.flags};
    if (args[1] && !(wide ? lx_put_as(args[1], &record, "qqw4b") : lx_put_u32s(args[1], words, 3)))
        return -L_EFAULT;
    if (!args[0])
        return 0;
    if (wide) {
        if (!lx_get_as(&record, args[0], "qqw4b"))
            return -L_EFAULT;
    } else {
        if (!lx_get_u32s(args[0], words, 3))
            return -L_EFAULT;
        record.sp = words[0];
        record.size = words[1];
        record.flags = (int32_t)words[2];
    }
    return lx_signal_set_stack(record.sp, record.flags, record.size, 2048);
}

static inline uint32_t mips_how_flags(uint32_t guest)
{
    uint32_t flags;
    return lx_mips_open_decode(guest, &flags) ? flags : UINT32_MAX;
}

static inline bool mips_files(rl_ctx *c, uint8_t *mem, lx_mips_abi abi, uint32_t nr, const uint64_t a[6], int64_t *result)
{
    static const struct {
        uint16_t number[3];
        uint16_t call;
        enum mips_args shape;
    } calls[] = {
        {{4343, 6307, 5302}, NR_sendmmsg, MARG_SEND_BATCH},
        {{4335, 6298, 5294}, NR_recvmmsg, MARG_RECV_BATCH},
        {{4173, 6054, 5054}, NR_getsockopt, MARG_SOCKOPT},
        {{4181, 6053, 5053}, NR_setsockopt, MARG_SOCKOPT},
        {{4179, 6045, 5045}, NR_sendmsg, MARG_MSGHDR},
        {{4177, 6046, 5046}, NR_recvmsg, MARG_MSGHDR},
        {{4183, 6040, 5040}, NR_socket, MARG_SOCKET},
        {{4184, 6052, 5052}, NR_socketpair, MARG_SOCKET},
        {{4178, 0, 0}, NR_sendto, MARG_SHORT_MSG},
        {{4175, 0, 0}, NR_recvfrom, MARG_SHORT_MSG},
        {{4182, 6047, 5047}, NR_shutdown, MARG_DIRECT},
        {{4172, 6050, 5050}, NR_getsockname, MARG_DIRECT},
        {{4171, 6051, 5051}, NR_getpeername, MARG_DIRECT},
        {{4180, 6043, 5043}, NR_sendto, MARG_MSG},
        {{4176, 6044, 5044}, NR_recvfrom, MARG_MSG},
        {{4169, 6048, 5048}, NR_bind, MARG_DIRECT},
        {{4170, 6041, 5041}, NR_connect, MARG_DIRECT},
        {{4174, 6049, 5049}, NR_listen, MARG_DIRECT},
        {{4168, 6042, 5042}, NR_accept, MARG_DIRECT},
        {{4334, 6297, 5293}, NR_accept4, MARG_ACCEPT},
        {{4002, 6056, 5056}, NR_clone, MARG_FORK},
        {{4007, 0, 0}, NR_wait4, MARG_WAITPID},
        {{4114, 6059, 5059}, NR_wait4, MARG_WAIT4},
        {{4278, 6241, 5237}, NR_waitid, MARG_WAITID},
        {{4077, 6096, 5096}, NR_getrusage, MARG_DIRECT},
        {{4009, 6084, 5084}, NR_linkat, MARG_TWO_PATHS},
        {{4010, 6085, 5085}, NR_unlinkat, MARG_UNLINK},
        {{4012, 6078, 5078}, NR_chdir, MARG_DIRECT},
        {{4224, 6180, 5180}, NR_setxattr, MARG_FIVE},
        {{4227, 6183, 5183}, NR_getxattr, MARG_DIRECT},
        {{4230, 6186, 5186}, NR_listxattr, MARG_DIRECT},
        {{4233, 6189, 5189}, NR_removexattr, MARG_DIRECT},
        {{4225, 6181, 5181}, NR_lsetxattr, MARG_FIVE},
        {{4228, 6184, 5184}, NR_lgetxattr, MARG_DIRECT},
        {{4231, 6187, 5187}, NR_llistxattr, MARG_DIRECT},
        {{4234, 6190, 5190}, NR_lremovexattr, MARG_DIRECT},
        {{4226, 6182, 5182}, NR_fsetxattr, MARG_FIVE},
        {{4229, 6185, 5185}, NR_fgetxattr, MARG_DIRECT},
        {{4232, 6188, 5188}, NR_flistxattr, MARG_DIRECT},
        {{4235, 6191, 5191}, NR_fremovexattr, MARG_DIRECT},
        {{4030, 6130, 5130}, NR_lx_utime, MARG_DIRECT},
        {{4267, 6230, 5226}, NR_lx_utimes, MARG_DIRECT},
        {{4292, 6255, 5251}, NR_lx_futimesat, MARG_DIRECT},
        {{4202, 6090, 5090}, NR_fchownat, MARG_CHOWN},
        {{4095, 6091, 5091}, NR_fchown, MARG_DIRECT},
        {{4016, 6092, 5092}, NR_fchownat, MARG_LCHOWN},
        {{4291, 6254, 5250}, NR_fchownat, MARG_FIVE},
        {{4366, 6330, 5326}, NR_statx, MARG_FIVE},
        {{4008, 6083, 5083}, NR_openat, MARG_CREAT},
        {{4015, 6088, 5088}, NR_fchmodat, MARG_AT},
        {{4033, 6020, 5020}, NR_faccessat, MARG_AT},
        {{4038, 6080, 5080}, NR_renameat, MARG_TWO_PATHS},
        {{4039, 6081, 5081}, NR_mkdirat, MARG_AT},
        {{4040, 6082, 5082}, NR_unlinkat, MARG_RMDIR},
        {{4041, 6031, 5031}, NR_dup, MARG_DIRECT},
        {{4063, 6032, 5032}, NR_dup3, MARG_DUP2},
        {{4083, 6086, 5086}, NR_symlinkat, MARG_SYMLINK},
        {{4085, 6087, 5087}, NR_readlinkat, MARG_AT},
        {{4092, 6074, 5074}, NR_truncate, MARG_LENGTH},
        {{4093, 6075, 5075}, NR_ftruncate, MARG_LENGTH},
        {{4094, 6089, 5089}, NR_fchmod, MARG_DIRECT},
        {{4118, 6072, 5072}, NR_fsync, MARG_DIRECT},
        {{4133, 6079, 5079}, NR_fchdir, MARG_DIRECT},
        {{4143, 6071, 5071}, NR_flock, MARG_DIRECT},
        {{4021, 6160, 5160}, NR_mount, MARG_FIVE},
        {{4022, 0, 0}, NR_umount2, MARG_UMOUNT},
        {{4052, 6161, 5161}, NR_umount2, MARG_DIRECT},
        {{4216, 6151, 5151}, NR_pivot_root, MARG_DIRECT},
        {{4087, 6162, 5162}, NR_swapon, MARG_DIRECT},
        {{4115, 6163, 5163}, NR_swapoff, MARG_DIRECT},
        {{4430, 6430, 5430}, NR_fsopen, MARG_DIRECT},
        {{4433, 6433, 5433}, NR_fspick, MARG_DIRECT},
        {{4431, 6431, 5431}, NR_fsconfig, MARG_FIVE},
        {{4432, 6432, 5432}, NR_fsmount, MARG_DIRECT},
        {{4429, 6429, 5429}, NR_move_mount, MARG_FIVE},
        {{4442, 6442, 5442}, NR_mount_setattr, MARG_FIVE},
        {{4131, 6172, 5172}, NR_quotactl, MARG_DIRECT},
        {{4443, 6443, 5443}, NR_quotactl_fd, MARG_DIRECT},
        {{4099, 6134, 5134}, NR_statfs, MARG_STATFS},
        {{4100, 6135, 5135}, NR_fstatfs, MARG_STATFS},
        {{4255, 6217, 0}, NR_statfs, MARG_STATFS64},
        {{4256, 6218, 0}, NR_fstatfs, MARG_STATFS64},
        {{4305, 6268, 5264}, NR_sync_file_range, MARG_ADVISE},
        {{4314, 6277, 5273}, NR_ioprio_set, MARG_DIRECT},
        {{4315, 6278, 5274}, NR_ioprio_get, MARG_DIRECT},
        {{4437, 6437, 5437}, NR_openat2, MARG_OPEN_HOW},
        {{4254, 6216, 5215}, NR_fadvise64, MARG_ADVISE},
        {{4223, 6179, 5179}, NR_readahead, MARG_AHEAD},
        {{4156, 6148, 5148}, NR_mlockall, MARG_DIRECT},
        {{4157, 6149, 5149}, NR_munlockall, MARG_DIRECT},
        {{4358, 6322, 5318}, NR_membarrier, MARG_DIRECT},
        {{4359, 6323, 5319}, NR_mlock2, MARG_DIRECT},
        {{4144, 6025, 5025}, NR_msync, MARG_DIRECT},
        {{4152, 6073, 5073}, NR_fdatasync, MARG_DIRECT},
        {{4154, 6146, 5146}, NR_mlock, MARG_DIRECT},
        {{4155, 6147, 5147}, NR_munlock, MARG_DIRECT},
        {{4167, 6024, 5024}, NR_mremap, MARG_REMAP},
        {{4200, 6016, 5016}, NR_pread64, MARG_OFFSET},
        {{4201, 6017, 5017}, NR_pwrite64, MARG_OFFSET},
        {{4203, 6077, 5077}, NR_getcwd, MARG_DIRECT},
        {{4211, 0, 0}, NR_truncate, MARG_PAIR},
        {{4212, 0, 0}, NR_ftruncate, MARG_PAIR},
        {{4217, 6026, 5026}, NR_mincore, MARG_DIRECT},
        {{4218, 6027, 5027}, NR_madvise, MARG_DIRECT},
        {{4141, 6076, 5076}, NR_getdents64, MARG_DIRENT},
        {{4219, 6299, 5308}, NR_getdents64, MARG_DIRECT},
        {{4289, 6252, 5248}, NR_mkdirat, MARG_DIRECT},
        {{4294, 6257, 5253}, NR_unlinkat, MARG_DIRECT},
        {{4295, 6258, 5254}, NR_renameat, MARG_DIRECT},
        {{4296, 6259, 5255}, NR_linkat, MARG_FIVE},
        {{4297, 6260, 5256}, NR_symlinkat, MARG_DIRECT},
        {{4298, 6261, 5257}, NR_readlinkat, MARG_DIRECT},
        {{4299, 6262, 5258}, NR_fchmodat, MARG_DIRECT},
        {{4300, 6263, 5259}, NR_faccessat, MARG_DIRECT},
        {{4327, 6290, 5286}, NR_dup3, MARG_DIRECT},
        {{4361, 6325, 5321}, NR_preadv2, MARG_VECTOR2},
        {{4362, 6326, 5322}, NR_pwritev2, MARG_VECTOR2},
        {{4330, 6293, 5289}, NR_preadv, MARG_VECTOR},
        {{4331, 6294, 5290}, NR_pwritev, MARG_VECTOR},
        {{4351, 6315, 5311}, NR_renameat2, MARG_FIVE},
        {{4439, 6439, 5439}, NR_faccessat2, MARG_DIRECT},
        {{4307, 6270, 5266}, NR_vmsplice, MARG_DIRECT},
        {{4306, 6269, 5265}, NR_tee, MARG_DIRECT},
        {{4304, 6267, 5263}, NR_splice, MARG_SIX},
        {{4207, 6039, 5039}, NR_sendfile, MARG_SEND_FILE},
        {{4237, 6219, 0}, NR_sendfile, MARG_DIRECT},
        {{4360, 6324, 5320}, NR_copy_file_range, MARG_SIX},
        {{4142, 6022, 5022}, NR_pselect6, MARG_SELECT},
        {{4241, 6200, 5200}, NR_io_setup, MARG_DIRECT},
        {{4242, 6201, 5201}, NR_io_destroy, MARG_DIRECT},
        {{4243, 6202, 5202}, NR_io_getevents, MARG_AIO_GET},
        {{4244, 6203, 5203}, NR_io_submit, MARG_DIRECT},
        {{4245, 6204, 5204}, NR_io_cancel, MARG_DIRECT},
        {{4368, 6332, 5328}, NR_io_pgetevents, MARG_AIO_PGET},
        {{4416, 6416, 0}, NR_io_pgetevents, MARG_AIO_PGET64},
        {{4301, 6264, 5260}, NR_pselect6, MARG_PSELECT},
        {{4413, 6413, 0}, NR_pselect6, MARG_PSELECT64},
        {{4188, 6007, 5007}, NR_poll_ms, MARG_DIRECT},
        {{4029, 6033, 5033}, NR_ppoll, MARG_PAUSE},
        {{4302, 6265, 5261}, NR_ppoll, MARG_POLL},
        {{4414, 6414, 0}, NR_ppoll, MARG_POLL64},
        {{4257, 6220, 5216}, NR_timer_create, MARG_PTIMER},
        {{4258, 6221, 5217}, NR_timer_settime, MARG_TIME},
        {{4259, 6222, 5218}, NR_timer_gettime, MARG_TIME},
        {{4260, 6223, 5219}, NR_timer_getoverrun, MARG_DIRECT},
        {{4261, 6224, 5220}, NR_timer_delete, MARG_DIRECT},
        {{4408, 6408, 0}, NR_timer_gettime, MARG_DIRECT},
        {{4409, 6409, 0}, NR_timer_settime, MARG_DIRECT},
        {{4321, 6284, 5280}, NR_timerfd_create, MARG_TIMERFD},
        {{4322, 6285, 5281}, NR_timerfd_gettime, MARG_TIME},
        {{4323, 6286, 5282}, NR_timerfd_settime, MARG_TIME},
        {{4410, 6410, 0}, NR_timerfd_gettime, MARG_DIRECT},
        {{4411, 6411, 0}, NR_timerfd_settime, MARG_DIRECT},
        {{4105, 6035, 5035}, NR_getitimer, MARG_DIRECT},
        {{4104, 6036, 5036}, NR_setitimer, MARG_DIRECT},
        {{4027, 6037, 5037}, NR_lx_alarm, MARG_DIRECT},
        {{4013, 0, 0}, NR_lx_time, MARG_DIRECT},
        {{4319, 6282, 5278}, NR_eventfd2, MARG_EVENT},
        {{4325, 6288, 5284}, NR_eventfd2, MARG_EVENT2},
        {{4248, 6207, 5207}, NR_epoll_create1, MARG_EP_CREATE},
        {{4326, 6289, 5285}, NR_epoll_create1, MARG_EP_CREATE1},
        {{4249, 6208, 5208}, NR_epoll_ctl, MARG_DIRECT},
        {{4250, 6209, 5209}, NR_epoll_pwait, MARG_EP_WAIT},
        {{4313, 6276, 5272}, NR_epoll_pwait, MARG_EP_MASK},
        {{4441, 6441, 5441}, NR_epoll_pwait2, MARG_EP_MASK},
        {{4284, 6247, 5243}, NR_inotify_init1, MARG_IN_INIT},
        {{4329, 6292, 5288}, NR_inotify_init1, MARG_IN_INIT1},
        {{4285, 6248, 5244}, NR_inotify_add_watch, MARG_DIRECT},
        {{4286, 6249, 5245}, NR_inotify_rm_watch, MARG_DIRECT},
        {{4354, 6318, 5314}, NR_memfd_create, MARG_MEMFD},
        {{4042, 6021, 5021}, NR_pipe2, MARG_PIPE},
        {{4328, 6291, 5287}, NR_pipe2, MARG_PIPE2},
        {{4186, 6116, 5116}, NR_getresuid, MARG_DIRECT},
        {{4191, 6118, 5118}, NR_getresgid, MARG_DIRECT},
        {{4080, 6113, 5113}, NR_getgroups, MARG_DIRECT},
        {{4161, 6142, 5142}, NR_sched_getscheduler, MARG_DIRECT},
        {{4159, 6140, 5140}, NR_sched_getparam, MARG_DIRECT},
        {{4164, 6144, 5144}, NR_sched_get_priority_min, MARG_DIRECT},
        {{4163, 6143, 5143}, NR_sched_get_priority_max, MARG_DIRECT},
        {{4239, 6195, 5195}, NR_sched_setaffinity, MARG_DIRECT},
        {{4349, 6313, 5309}, NR_sched_setattr, MARG_DIRECT},
        {{4097, 6138, 5138}, NR_setpriority, MARG_DIRECT},
        {{4075, 6155, 5155}, NR_setrlimit, MARG_LIMIT},
        {{4240, 6196, 5196}, NR_sched_getaffinity, MARG_DIRECT},
        {{4312, 6275, 5271}, NR_getcpu, MARG_DIRECT},
        {{4096, 6137, 5137}, NR_getpriority, MARG_DIRECT},
        {{4165, 6145, 5145}, NR_sched_rr_get_interval, MARG_TIME},
        {{4423, 6423, 0}, NR_sched_rr_get_interval, MARG_DIRECT},
        {{4350, 6314, 5310}, NR_sched_getattr, MARG_DIRECT},
        {{4158, 6139, 5139}, NR_sched_setparam, MARG_DIRECT},
        {{4160, 6141, 5141}, NR_sched_setscheduler, MARG_DIRECT},
        {{4271, 6234, 5230}, NR_mq_open, MARG_MQ_OPEN},
        {{4272, 6235, 5231}, NR_mq_unlink, MARG_DIRECT},
        {{4273, 6236, 5232}, NR_mq_timedsend, MARG_MQ_TIME},
        {{4274, 6237, 5233}, NR_mq_timedreceive, MARG_MQ_TIME},
        {{4275, 6238, 5234}, NR_mq_notify, MARG_MQ_NOTIFY},
        {{4276, 6239, 5235}, NR_mq_getsetattr, MARG_MQ_ATTR},
        {{4418, 6418, 0}, NR_mq_timedsend, MARG_MQ_TIME64},
        {{4419, 6419, 0}, NR_mq_timedreceive, MARG_MQ_TIME64},
        {{4399, 6066, 5066}, NR_msgget, MARG_DIRECT},
        {{4400, 6067, 5067}, NR_msgsnd, MARG_DIRECT},
        {{4401, 6068, 5068}, NR_msgrcv, MARG_FIVE},
        {{4402, 6069, 5069}, NR_msgctl, MARG_IPC_REMOVE},
        {{4395, 6028, 5028}, NR_shmget, MARG_DIRECT},
        {{4397, 6029, 5029}, NR_shmat, MARG_SHMAT},
        {{4398, 6065, 5065}, NR_shmdt, MARG_DIRECT},
        {{4396, 6030, 5030}, NR_shmctl, MARG_IPC_REMOVE},
        {{4393, 6062, 5062}, NR_semget, MARG_DIRECT},
        {{4394, 6064, 5064}, NR_semctl, MARG_IPC_REMOVE},
        {{0, 6063, 5063}, NR_semop, MARG_DIRECT},
        {{0, 6215, 5214}, NR_semtimedop, MARG_TIME},
        {{4420, 6420, 0}, NR_semtimedop, MARG_DIRECT},
        {{4064, 6108, 5108}, NR_getppid, MARG_DIRECT},
        {{4081, 6114, 5114}, NR_setgroups, MARG_DIRECT},
        {{4074, 6165, 5165}, NR_sethostname, MARG_DIRECT},
        {{4121, 6166, 5166}, NR_setdomainname, MARG_DIRECT},
        {{4051, 6158, 5158}, NR_acct, MARG_DIRECT},
        {{4088, 6164, 5164}, NR_reboot, MARG_DIRECT},
        {{4103, 6101, 5101}, NR_syslog, MARG_DIRECT},
        {{4111, 6150, 5150}, NR_vhangup, MARG_DIRECT},
        {{4303, 6266, 5262}, NR_unshare, MARG_DIRECT},
        {{4344, 6308, 5303}, NR_setns, MARG_DIRECT},
        {{4128, 6168, 5168}, NR_init_module, MARG_DIRECT},
        {{4348, 6312, 5307}, NR_finit_module, MARG_DIRECT},
        {{4129, 6169, 5169}, NR_delete_module, MARG_DIRECT},
        {{4311, 6274, 5270}, NR_kexec_load, MARG_DIRECT},
        {{4355, 6319, 5315}, NR_bpf, MARG_DIRECT},
        {{4136, 6132, 5132}, NR_personality, MARG_DIRECT},
        {{4204, 6123, 5123}, NR_capget, MARG_DIRECT},
        {{4205, 6124, 5124}, NR_capset, MARG_DIRECT},
        {{4198, 6127, 5127}, NR_rt_sigqueueinfo, MARG_QUEUE_SIGNAL},
        {{4332, 6295, 5291}, NR_rt_tgsigqueueinfo, MARG_QUEUE_SIGNAL},
        {{4197, 6126, 5126}, NR_rt_sigtimedwait, MARG_SIGNAL_WAIT},
        {{4421, 6421, 0}, NR_rt_sigtimedwait, MARG_SIGNAL_WAIT64},
        {{4195, 6014, 5014}, NR_rt_sigprocmask, MARG_SIGNAL_MASK},
        {{4196, 6125, 5125}, NR_rt_sigpending, MARG_SIGNAL_MASK},
        {{4345, 6309, 5304}, NR_process_vm_readv, MARG_SIX},
        {{4346, 6310, 5305}, NR_process_vm_writev, MARG_SIX},
        {{4206, 6129, 5129}, NR_sigaltstack, MARG_ALTSTACK},
        {{4309, 6272, 5268}, NR_set_robust_list, MARG_DIRECT},
        {{4310, 6273, 5269}, NR_get_robust_list, MARG_DIRECT},
        {{4434, 6434, 5434}, NR_pidfd_open, MARG_PIDFD},
        {{4438, 6438, 5438}, NR_pidfd_getfd, MARG_DIRECT},
        {{4424, 6424, 5424}, NR_pidfd_send_signal, MARG_PIDFD_SIGNAL},
        {{4037, 6060, 5060}, NR_kill, MARG_SIGNAL},
        {{4266, 6229, 5225}, NR_tgkill, MARG_SIGNAL},
        {{4192, 6153, 5153}, NR_prctl, MARG_TASK_NAME},
        {{4023, 6103, 5103}, NR_setuid, MARG_DIRECT},
        {{4046, 6104, 5104}, NR_setgid, MARG_DIRECT},
        {{4070, 6111, 5111}, NR_setreuid, MARG_DIRECT},
        {{4071, 6112, 5112}, NR_setregid, MARG_DIRECT},
        {{4185, 6115, 5115}, NR_setresuid, MARG_DIRECT},
        {{4190, 6117, 5117}, NR_setresgid, MARG_DIRECT},
        {{4138, 6120, 5120}, NR_setfsuid, MARG_DIRECT},
        {{4139, 6121, 5121}, NR_setfsgid, MARG_DIRECT},
        {{4024, 6100, 5100}, NR_getuid, MARG_DIRECT},
        {{4049, 6105, 5105}, NR_geteuid, MARG_DIRECT},
        {{4047, 6102, 5102}, NR_getgid, MARG_DIRECT},
        {{4050, 6106, 5106}, NR_getegid, MARG_DIRECT},
        {{4057, 6107, 5107}, NR_setpgid, MARG_DIRECT},
        {{4066, 6110, 5110}, NR_setsid, MARG_DIRECT},
        {{4132, 6119, 5119}, NR_getpgid, MARG_DIRECT},
        {{4065, 6109, 5109}, NR_getpgid, MARG_PGRP},
        {{4151, 6122, 5122}, NR_getsid, MARG_DIRECT},
        {{4162, 6023, 5023}, NR_sched_yield, MARG_DIRECT},
        {{4060, 6093, 5093}, NR_umask, MARG_DIRECT},
        {{4353, 6317, 5313}, NR_getrandom, MARG_DIRECT},
        {{4076, 6095, 5095}, NR_getrlimit, MARG_LIMIT},
        {{4338, 6302, 5297}, NR_prlimit64, MARG_PRLIMIT},
        {{4116, 6097, 5097}, NR_sysinfo, MARG_DIRECT},
        {{4043, 6098, 5098}, NR_times, MARG_DIRECT},
        {{4078, 6094, 5094}, NR_gettimeofday, MARG_DIRECT},
        {{4124, 6154, 5154}, NR_adjtimex, MARG_TIME},
        {{4341, 6305, 5300}, NR_clock_adjtime, MARG_TIME},
        {{4405, 6405, 0}, NR_clock_adjtime, MARG_DIRECT},
        {{4264, 6227, 5223}, NR_clock_getres, MARG_TIME},
        {{4406, 6406, 0}, NR_clock_getres, MARG_DIRECT},
        {{4166, 6034, 5034}, NR_nanosleep, MARG_TIME},
        {{4265, 6228, 5224}, NR_clock_nanosleep, MARG_TIME},
        {{4407, 6407, 0}, NR_clock_nanosleep, MARG_DIRECT},
        {{4252, 6213, 5212}, NR_set_tid_address, MARG_DIRECT},
        {{4120, 6055, 5055}, NR_clone, MARG_CLONE},
        {{4238, 6194, 5194}, NR_futex, MARG_FUTEX},
        {{4422, 6422, 0}, NR_futex, MARG_FUTEX64},
        {{4449, 6449, 5449}, NR_futex_waitv, MARG_FIVE},
        {{4454, 6454, 5454}, NR_futex_wake, MARG_DIRECT},
        {{4455, 6455, 5455}, NR_futex_wait, MARG_SIX},
        {{4456, 6456, 5456}, NR_futex_requeue, MARG_DIRECT},
        {{4459, 6459, 5459}, NR_lsm_get_self_attr, MARG_DIRECT},
        {{4460, 6460, 5460}, NR_lsm_set_self_attr, MARG_DIRECT},
        {{4461, 6461, 5461}, NR_lsm_list_modules, MARG_DIRECT},
        {{4014, 6131, 5131}, NR_mknodat, MARG_AT},
        {{4290, 6253, 5249}, NR_mknodat, MARG_DIRECT},
        {{4320, 6283, 5279}, NR_fallocate, MARG_ALLOCATE},
        {{4316, 6279, 5275}, NR_utimensat, MARG_TIME},
        {{4412, 6412, 0}, NR_utimensat, MARG_DIRECT},
        {{4436, 6436, 5436}, NR_close_range, MARG_DIRECT},
        {{4342, 6306, 5301}, NR_syncfs, MARG_DIRECT},
    };
    bool packed = abi == LX_MIPS_O32 && nr == 4102;
    uint32_t words[6] = {0};
    if (packed) {
        static const struct {
            uint16_t nr;
            uint8_t count;
        } sub[] = {
            {0, 0}, {4183, 3}, {4169, 3}, {4170, 3}, {4174, 2}, {4168, 3}, {4172, 3},
            {4171, 3}, {4184, 4}, {4178, 4}, {4175, 4}, {4180, 6}, {4176, 6}, {4182, 2},
            {4181, 5}, {4173, 5}, {4179, 3}, {4177, 3}, {4334, 4}, {4335, 5}, {4343, 4},
        };
        if (!a[0] || a[0] >= sizeof sub / sizeof *sub) {
            rl_guest_stop_at(c, "MIPS socketcall", c->pc - 4, "unsupported MIPS socketcall %llu", (unsigned long long)a[0]);
            *result = LX_PENDING;
            return true;
        }
        if (!lx_get_u32s(a[1], words, sub[a[0]].count)) {
            *result = -L_EFAULT;
            return true;
        }
        nr = sub[a[0]].nr;
    }
    if (!nr)
        return false;
    unsigned i = 0;
    while (i < sizeof calls / sizeof *calls && calls[i].number[abi] != nr)
        ++i;
    if (i == sizeof calls / sizeof *calls)
        return false;
    const uint64_t cwd = (uint64_t)(int64_t)L_AT_FDCWD;
    uint64_t args[6];
    for (unsigned j = 0; j < 6; ++j)
        args[j] = packed ? words[j] : abi == LX_MIPS_N64 ? a[j] : (uint32_t)a[j];
    enum mips_args shape = calls[i].shape;
    bool six = shape == MARG_AIO_PGET || shape == MARG_AIO_PGET64 ||
        shape == MARG_PSELECT || shape == MARG_PSELECT64 || shape == MARG_SIX || shape == MARG_VECTOR2;
    if (!packed && abi == LX_MIPS_O32 && (six || shape == MARG_AIO_GET || shape == MARG_SELECT || shape == MARG_SOCKOPT || shape == MARG_RECV_BATCH || shape == MARG_WAITID ||
        shape == MARG_ALLOCATE || shape == MARG_OFFSET || shape == MARG_VECTOR || shape == MARG_FIVE ||
        shape == MARG_MQ_TIME || shape == MARG_MQ_TIME64 ||
        (shape == MARG_REMAP && (args[3] & L_MREMAP_FIXED)))) {
        uint32_t stack[2] = {0};
        if (!lx_get_u32s(lx_arch_sp(c) + 16, stack, (six || shape == MARG_OFFSET || shape == MARG_ALLOCATE) ? 2 : 1)) {
            *result = -L_EFAULT;
            return true;
        }
        args[4] = stack[0];
        args[5] = stack[1];
    }
    switch (shape) {
    case MARG_SOCKOPT: {
        bool type = args[2] == 0x1008 && calls[i].call == NR_getsockopt;
        if (args[1] != 0xffff || (!type && args[2] != 4)) {
            rl_guest_stop_at(c, "MIPS socket option", c->pc - 4, "unsupported MIPS socket option 0x%llx:0x%llx",
                             (unsigned long long)args[1], (unsigned long long)args[2]);
            *result = LX_PENDING;
            return true;
        }
        args[1] = 1;
        args[2] = type ? 3 : 2;
        if (!type)
            break;
        uint32_t size;
        if (!lx_get_u32(args[4], &size)) {
            *result = -L_EFAULT;
            return true;
        }
        if (size < 4) {
            rl_guest_stop_at(c, "MIPS socket option", c->pc - 4, "unsupported short MIPS SO_TYPE length %u", size);
            *result = LX_PENDING;
            return true;
        }
        *result = lx_mips_file_result(c, lx_arch_name, lx_dispatch(c, mem, NR_getsockopt, args));
        if (*result == 0) {
            uint32_t kind;
            if (!lx_get_u32(args[3], &kind) || ((kind == 1 || kind == 2) && !lx_put_u32(args[3], 3 - kind)))
                *result = -L_EFAULT;
        }
        return true;
    }
    case MARG_SEND_BATCH:
    case MARG_RECV_BATCH: {
        uint64_t mask = shape == MARG_RECV_BATCH ? 0x14147 : 0x4147;
        if (args[3] & ~mask) {
            rl_guest_stop_at(c, "MIPS mmsghdr", c->pc - 4, "unsupported MIPS message flags 0x%llx", (unsigned long long)args[3]);
            *result = LX_PENDING;
            return true;
        }
        uint64_t stride = abi == LX_MIPS_N64 ? 64 : 32;
        for (uint32_t j = 0; j < (uint32_t)args[2] && j < 1024; ++j) {
            l_msghdr h;
            if (!lx_get_msghdr(args[1] + stride * j, &h))
                break;
            if (h.controllen) {
                rl_guest_stop_at(c, "MIPS mmsghdr", c->pc - 4, "unsupported MIPS control length %llu", (unsigned long long)h.controllen);
                *result = LX_PENDING;
                return true;
            }
        }
        lx_ts32 = shape == MARG_RECV_BATCH && abi != LX_MIPS_N64;
        break;
    }
    case MARG_MSGHDR: {
        l_msghdr h;
        if (!lx_get_msghdr(args[1], &h)) {
            *result = -L_EFAULT;
            return true;
        }
        if (h.controllen || (args[2] & ~UINT64_C(0x4147))) {
            rl_guest_stop_at(c, "MIPS msghdr", c->pc - 4, "unsupported MIPS control length %llu or message flags 0x%llx",
                             (unsigned long long)h.controllen, (unsigned long long)args[2]);
            *result = LX_PENDING;
            return true;
        }
        break;
    }
    case MARG_SOCKET:
    case MARG_ACCEPT: {
        unsigned slot = shape == MARG_SOCKET ? 1 : 3;
        uint64_t type = shape == MARG_SOCKET ? args[slot] & 15 : 0;
        uint64_t flags = args[slot] ^ type;
        if ((flags & ~UINT64_C(0x80080)) || (shape == MARG_SOCKET &&
            ((args[0] != 1 && args[0] != 2 && args[0] != 10) || (type != 1 && type != 2)))) {
            rl_guest_stop_at(c, "MIPS socket", c->pc - 4, "unsupported MIPS socket arguments 0x%llx, 0x%llx",
                             (unsigned long long)args[0], (unsigned long long)args[slot]);
            *result = LX_PENDING;
            return true;
        }
        args[slot] = (type ? 3 - type : 0) | ((flags & 0x80) ? L_O_NONBLOCK : 0) |
                     ((flags & 0x80000) ? L_O_CLOEXEC : 0);
        break;
    }
    case MARG_SHORT_MSG:
    case MARG_MSG:
        if (args[3] & ~UINT64_C(0x4147)) {
            rl_guest_stop_at(c, "MIPS socket", c->pc - 4, "unsupported MIPS message flags 0x%llx", (unsigned long long)args[3]);
            *result = LX_PENDING;
            return true;
        }
        if (shape == MARG_SHORT_MSG) {
            args[4] = 0;
            args[5] = 0;
        } else if (!packed && abi == LX_MIPS_O32) {
            uint32_t tail[2];
            if (!lx_get_u32s(lx_arch_sp(c) + 16, tail, 2)) {
                *result = -L_EFAULT;
                return true;
            }
            args[4] = tail[0];
            args[5] = tail[1];
        }
        break;
    case MARG_DIRENT:
        *result = lx_mips_file_result(c, lx_arch_name, lx_fs_getdents(c, mem, args));
        return true;
    case MARG_STATFS:
    case MARG_STATFS64:
        *result = lx_mips_file_result(c, lx_arch_name, mips_statfs(abi == LX_MIPS_N64,
                                      shape == MARG_STATFS64, calls[i].call == NR_fstatfs, args));
        return true;
    case MARG_OPEN_HOW: {
        uint64_t how[3];
        uint32_t flags;
        if (args[3] >= 24 && args[3] <= L_PAGE && lx_get_u64s(args[2], how, 3) &&
            (!lx_mips_open_decode(how[0], &flags) || (how[2] & ~UINT64_C(0x3f)))) {
            rl_guest_stop_at(c, "MIPS openat2", c->pc - 4, "unsupported MIPS open flags %#llx resolve %#llx",
                             (unsigned long long)how[0], (unsigned long long)how[2]);
            *result = LX_PENDING;
            return true;
        }
        *result = lx_mips_file_result(c, lx_arch_name, lx_openat2(c, mem, args, mips_how_flags));
        return true;
    }
    case MARG_ADVISE:
    case MARG_AHEAD:
        if (abi == LX_MIPS_O32) {
            uint32_t tail[3];
            if (!lx_get_u32s(lx_arch_sp(c) + 16, tail, shape == MARG_AHEAD ? 1 : 3)) {
                *result = -L_EFAULT;
                return true;
            }
            args[1] = mips_pair((uint32_t)a[2], (uint32_t)a[3]);
            args[2] = shape == MARG_AHEAD ? tail[0] : mips_pair(tail[0], tail[1]);
            if (shape == MARG_ADVISE)
                args[3] = tail[2];
        } else {
            args[1] = a[1];
            if (shape == MARG_ADVISE)
                args[2] = a[2];
        }
        break;
    case MARG_UMOUNT:
        args[1] = 0;
        break;
    case MARG_FORK:
        memset(args, 0, sizeof args);
        args[0] = L_SIGCHLD;
        break;
    case MARG_WAITPID:
    case MARG_WAIT4:
    case MARG_WAITID:
        if (shape == MARG_WAITPID)
            args[3] = 0;
        *result = lx_mips_file_result(c, lx_arch_name, lx_wait_swapped(calls[i].call, args, mips_wait_signal));
        return true;
    case MARG_CLONE: {
        uint64_t allowed = L_CLONE_THREAD_SET | L_CLONE_SETTLS | L_CLONE_PARENT_SETTID |
                           L_CLONE_CHILD_SETTID | L_CLONE_CHILD_CLEARTID | L_CLONE_DETACHED;
        if ((args[0] & L_CLONE_THREAD_SET) != L_CLONE_THREAD_SET || (args[0] & ~allowed)) {
            rl_guest_stop_at(c, "MIPS clone", c->pc - 4, "unsupported MIPS clone flags 0x%llx", (unsigned long long)args[0]);
            *result = LX_PENDING;
            return true;
        }
        if (abi == LX_MIPS_O32 && (args[0] & (L_CLONE_CHILD_SETTID | L_CLONE_CHILD_CLEARTID))) {
            uint32_t ctid;
            if (!lx_get_u32(lx_arch_sp(c) + 16, &ctid)) {
                *result = -L_EFAULT;
                return true;
            }
            args[4] = ctid;
        }
        break;
    }
    case MARG_FUTEX:
    case MARG_FUTEX64: {
        lx_ts32 = shape == MARG_FUTEX && abi != LX_MIPS_N64;
        uint32_t cmd = (uint32_t)args[1] & (uint32_t)L_FUTEX_CMD_MASK;
        if (abi == LX_MIPS_O32 && cmd != L_FUTEX_WAIT && cmd != L_FUTEX_WAKE) {
            uint32_t stack[2];
            if (!lx_get_u32s(lx_arch_sp(c) + 16, stack, 2)) {
                *result = -L_EFAULT;
                return true;
            }
            args[4] = stack[0];
            args[5] = stack[1];
        }
        break;
    }
    case MARG_EVENT:
        args[1] = 0;
        break;
    case MARG_IN_INIT:
        args[0] = 0;
        break;
    case MARG_EP_CREATE:
        if ((int32_t)args[0] <= 0) {
            *result = -L_EINVAL;
            return true;
        }
        args[0] = 0;
        break;
    case MARG_EP_WAIT:
        args[4] = 0;
        args[5] = 0;
        break;
    case MARG_EP_MASK:
        if (abi == LX_MIPS_O32) {
            uint32_t ptr;
            if (!lx_get_u32(lx_arch_sp(c) + 16, &ptr)) {
                *result = -L_EFAULT;
                return true;
            }
            args[4] = ptr;
        }
        if (args[4]) {
            rl_guest_stop_at(c, "MIPS epoll", c->pc - 4, "unsupported MIPS epoll signal mask");
            *result = LX_PENDING;
            return true;
        }
        break;
    case MARG_PTIMER:
        if (args[1]) {
            rl_guest_stop_at(c, "MIPS timer_create", c->pc - 4, "unsupported MIPS timer notification event");
            *result = LX_PENDING;
            return true;
        }
        break;
    case MARG_TIMERFD:
    case MARG_EVENT2:
    case MARG_EP_CREATE1:
    case MARG_IN_INIT1:
    case MARG_MEMFD: {
        unsigned slot = shape == MARG_EP_CREATE1 || shape == MARG_IN_INIT1 ? 0 : 1;
        uint64_t flags = args[slot];
        uint64_t allowed = shape == MARG_MEMFD ? 3 : shape == MARG_EP_CREATE1 ? 0x80000 : shape == MARG_EVENT2 ? 0x80081 : 0x80080;
        if (flags & ~allowed) {
            rl_guest_stop_at(c, "MIPS descriptor flags", c->pc - 4, "unsupported MIPS syscall %u flags 0x%llx", nr, (unsigned long long)flags);
            *result = LX_PENDING;
            return true;
        }
        if (flags & 0x80)
            args[slot] = (flags & ~UINT64_C(0x80)) | L_O_NONBLOCK;
        break;
    }
    case MARG_PIPE: {
        uint32_t pair[2];
        lx_mutex_lock(&lx_big);
        int64_t rc = lx_pipe_pair(0, pair);
        lx_mutex_unlock(&lx_big);
        if (rc < 0) {
            *result = lx_mips_file_result(c, lx_arch_name, rc);
        } else {
            c->r[3] = pair[1];
            *result = pair[0];
        }
        return true;
    }
    case MARG_PIPE2:
        if (args[1] & ~UINT64_C(0x80080)) {
            rl_guest_stop_at(c, "MIPS pipe2", c->pc - 4, "unsupported MIPS pipe2 flags 0x%llx", (unsigned long long)args[1]);
            *result = LX_PENDING;
            return true;
        }
        args[1] = ((args[1] & 0x80) ? L_O_NONBLOCK : 0) | ((args[1] & 0x80000) ? L_O_CLOEXEC : 0);
        break;
    case MARG_POLL:
    case MARG_POLL64:
        if (args[3]) {
            rl_guest_stop_at(c, "MIPS ppoll", c->pc - 4, "unsupported MIPS ppoll signal mask");
            *result = LX_PENDING;
            return true;
        }
        lx_ts32 = shape == MARG_POLL && abi != LX_MIPS_N64;
        break;
    case MARG_SEND_FILE:
        if (abi != LX_MIPS_N64) {
            *result = lx_mips_file_result(c, lx_arch_name, lx_io_call(lx_fs_sendfile32, c, mem, args));
            return true;
        }
        break;
    case MARG_SELECT:
        *result = lx_mips_file_result(c, lx_arch_name, lx_io_call(lx_fs_select, c, mem, args));
        return true;
    case MARG_AIO_GET:
    case MARG_AIO_PGET:
    case MARG_AIO_PGET64:
        if (shape != MARG_AIO_GET && args[5]) {
            rl_guest_stop_at(c, "MIPS io_pgetevents", c->pc - 4, "unsupported MIPS io_pgetevents signal mask");
            *result = LX_PENDING;
            return true;
        }
        lx_ts32 = shape != MARG_AIO_PGET64 && abi != LX_MIPS_N64;
        break;
    case MARG_PSELECT:
    case MARG_PSELECT64:
        if (args[5]) {
            rl_guest_stop_at(c, "MIPS pselect6", c->pc - 4, "unsupported MIPS pselect6 signal mask");
            *result = LX_PENDING;
            return true;
        }
        lx_ts32 = shape == MARG_PSELECT && abi != LX_MIPS_N64;
        break;
    case MARG_TIME:
        lx_ts32 = abi != LX_MIPS_N64;
        break;
    case MARG_LIMIT:
    case MARG_PRLIMIT: {
        static const unsigned resource[] = {L_RLIMIT_NOFILE, L_RLIMIT_AS, L_RLIMIT_RSS, L_RLIMIT_NPROC, L_RLIMIT_MEMLOCK};
        unsigned index = shape == MARG_PRLIMIT;
        uint32_t id = (uint32_t)args[index];
        if (id >= 5 && id <= 9)
            args[index] = resource[id - 5];
        lx_rlim32 = shape == MARG_LIMIT && abi != LX_MIPS_N64;
        break;
    }
    case MARG_PAUSE:
        args[0] = args[1] = args[2] = args[3] = 0;
        args[4] = L_SIGSET_BYTES;
        break;
    case MARG_PGRP:
        args[0] = 0;
        break;
    case MARG_SHMAT:
        if (args[2]) {
            rl_guest_stop_at(c, "MIPS shmat", c->pc - 4, "unsupported MIPS shmat flags 0x%llx", (unsigned long long)args[2]);
            *result = LX_PENDING;
            return true;
        }
        break;
    case MARG_MQ_OPEN: {
        uint32_t flags;
        if ((args[1] & ~UINT64_C(0x80583)) || !lx_mips_open_decode(args[1], &flags)) {
            rl_guest_stop_at(c, "MIPS mq_open", c->pc - 4, "unsupported MIPS message queue flags %#x", (unsigned)args[1]);
            *result = LX_PENDING;
            return true;
        }
        args[1] = flags;
        break;
    }
    case MARG_MQ_NOTIFY:
        if (args[1]) {
            rl_guest_stop_at(c, "MIPS mq_notify", c->pc - 4, "unsupported MIPS message queue notification event");
            *result = LX_PENDING;
            return true;
        }
        break;
    case MARG_MQ_ATTR:
        *result = lx_mips_file_result(c, lx_arch_name, lx_mq_getsetattr(args, 0x80));
        return true;
    case MARG_MQ_TIME:
    case MARG_MQ_TIME64:
        lx_ts32 = shape == MARG_MQ_TIME && abi != LX_MIPS_N64;
        break;
    case MARG_IPC_REMOVE: {
        uint32_t cmd = (uint32_t)args[calls[i].call == NR_semctl ? 2 : 1];
        if (cmd) {
            rl_guest_stop_at(c, "MIPS IPC", c->pc - 4, "unsupported MIPS syscall %u control command %u", nr, cmd);
            *result = LX_PENDING;
            return true;
        }
        break;
    }
    case MARG_QUEUE_SIGNAL:
        *result = mips_queue_signal(c, calls[i].call == NR_rt_tgsigqueueinfo, args);
        return true;
    case MARG_SIGNAL_WAIT:
    case MARG_SIGNAL_WAIT64:
        lx_ts32 = shape == MARG_SIGNAL_WAIT && abi != LX_MIPS_N64;
        *result = mips_signal_wait(c, args);
        return true;
    case MARG_SIGNAL_MASK:
        *result = mips_signal_mask(c, calls[i].call == NR_rt_sigpending, args);
        return true;
    case MARG_ALTSTACK:
        *result = mips_altstack(abi == LX_MIPS_N64, args);
        return true;
    case MARG_PIDFD:
        if (args[1] & ~UINT64_C(0x480)) {
            rl_guest_stop_at(c, "MIPS pidfd_open", c->pc - 4, "unsupported MIPS pidfd flags %#x", (unsigned)args[1]);
            *result = LX_PENDING;
            return true;
        }
        args[1] = (args[1] & 0x80 ? L_O_NONBLOCK : 0) | (args[1] & 0x400 ? L_O_EXCL : 0);
        break;
    case MARG_PIDFD_SIGNAL: {
        int sig = mips_signal_number((uint32_t)args[1]);
        if (sig < 0 || args[2] || args[3] || (sig && lx_pidfd_pid((int)args[0]) != lx.pid)) {
            rl_guest_stop_at(c, "MIPS pidfd_send_signal", c->pc - 4, "unsupported MIPS pidfd signal, siginfo or flags");
            *result = LX_PENDING;
            return true;
        }
        args[1] = (uint64_t)sig;
        break;
    }
    case MARG_SIGNAL: {
        unsigned index = calls[i].call == NR_tgkill ? 2 : 1;
        int sig = mips_signal_number((uint32_t)args[index]);
        if (sig < 0 || (index == 1 && (int32_t)args[0] != lx.pid)) {
            rl_guest_stop_at(c, "MIPS signal", c->pc - 4, "unsupported MIPS syscall %u pid %d signal %u", nr, (int32_t)args[0], (uint32_t)args[index]);
            *result = LX_PENDING;
            return true;
        }
        args[index] = (uint64_t)sig;
        break;
    }
    case MARG_TASK_NAME:
        if (args[0] != 15 && args[0] != 16) {
            rl_guest_stop_at(c, "MIPS prctl", c->pc - 4, "unsupported MIPS prctl operation %llu", (unsigned long long)args[0]);
            *result = LX_PENDING;
            return true;
        }
        break;
    case MARG_CREAT:
        args[3] = args[1];
        args[2] = L_O_CREAT | L_O_TRUNC | L_O_WRONLY;
        args[1] = args[0];
        args[0] = cwd;
        break;
    case MARG_CHOWN:
    case MARG_LCHOWN:
        args[4] = shape == MARG_LCHOWN ? 0x100 : 0;
        args[3] = args[2];
        args[2] = args[1];
        args[1] = args[0];
        args[0] = cwd;
        break;
    case MARG_AT:
        args[3] = args[2];
        args[2] = args[1];
        args[1] = args[0];
        args[0] = cwd;
        break;
    case MARG_TWO_PATHS:
        args[3] = args[1];
        args[2] = cwd;
        args[1] = args[0];
        args[0] = cwd;
        args[4] = 0;
        break;
    case MARG_UNLINK:
    case MARG_RMDIR:
        args[2] = shape == MARG_RMDIR ? L_AT_REMOVEDIR : 0;
        args[1] = args[0];
        args[0] = cwd;
        break;
    case MARG_SYMLINK:
        args[2] = args[1];
        args[1] = cwd;
        break;
    case MARG_DUP2:
        if ((int)args[0] == (int)args[1]) {
            args[1] = L_F_GETFD;
            int64_t r = lx_dispatch(c, mem, NR_fcntl, args);
            *result = r < 0 ? r : (int)args[0];
            return true;
        }
        args[2] = 0;
        break;
    case MARG_LENGTH:
        args[1] = abi == LX_MIPS_O32 ? (uint64_t)(int64_t)(int32_t)a[1] : a[1];
        break;
    case MARG_PAIR:
        args[1] = mips_pair((uint32_t)a[2], (uint32_t)a[3]);
        break;
    case MARG_ALLOCATE:
        args[2] = abi == LX_MIPS_O32 ? mips_pair((uint32_t)a[2], (uint32_t)a[3]) : a[2];
        args[3] = abi == LX_MIPS_O32 ? mips_pair((uint32_t)args[4], (uint32_t)args[5]) : a[3];
        break;
    case MARG_OFFSET:
        args[3] = abi == LX_MIPS_O32 ? mips_pair((uint32_t)args[4], (uint32_t)args[5]) : a[3];
        break;
    case MARG_VECTOR2:
    case MARG_VECTOR:
        if (abi != LX_MIPS_N64)
            args[3] |= args[4] << 32;
        break;
    case MARG_DIRECT:
    case MARG_SIX:
    case MARG_FIVE:
    case MARG_REMAP:
        break;
    }
    *result = lx_mips_file_result(c, lx_arch_name, lx_dispatch(c, mem, calls[i].call, args));
    return true;
}

#endif
