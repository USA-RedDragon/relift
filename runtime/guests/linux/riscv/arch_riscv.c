#include "abi_riscv.h"
#include "arch.h"
#include "gorder.h"
#include "linux_priv.h"
#include "lxmisc.h"
#include "sys_fs.h"
#include "sys_keys.h"
#include "sys_proc.h"

#ifdef RL_LINUX_RV32
#define RISCV_NAME "riscv32"
#define RISCV_XLEN 32
#define RISCV_ADDRESS_BITS 32
#else
#define RISCV_NAME "riscv64"
#define RISCV_XLEN 64
#define RISCV_ADDRESS_BITS 36
#endif

const char lx_arch_name[] = RISCV_NAME;
const char lx_arch_platform[] = RISCV_NAME;
const unsigned lx_arch_word = RISCV_XLEN / 8;
const bool lx_arch_big = false;

#define RISCV_VM_SIZE (UINT64_C(1) << RISCV_ADDRESS_BITS)
/** @brief Internal signal return target; no guest vDSO is advertised. */
#define RISCV_SIGRETURN (RISCV_XLEN == 32 ? RISCV_VM_SIZE - L_PAGE : RISCV_VM_SIZE)

enum {
    FRAME_UC = 128,
    RISCV_WORD = RISCV_XLEN / 8,
    UC_STACK = 2 * RISCV_WORD,
    UC_MASK = 5 * RISCV_WORD,
    UC_GPRS = RISCV_XLEN == 32 ? 160 : 176,
    UC_FP = UC_GPRS + 32 * RISCV_WORD,
    FRAME_BYTES = FRAME_UC + UC_FP + 528,
};

static bool trampoline;
static const rl_guest_desc linux_guest = {
    .name = "linux",
    .page_size = L_PAGE,
    .address_bits = RISCV_ADDRESS_BITS,
    .tick_hz = 1000000000,
};
static const rl_cpu_desc cpu = {
    .name = RISCV_NAME,
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = offsetof(rl_ctx, pend),
    .code_shift = 2,
};

void rl_riscv_set_trampoline(void) { trampoline = true; }
bool lx_arch_trampoline(void) { return trampoline; }
int lx_arch_core_init(void) { return rl_core_init(&linux_guest, &cpu); }
int lx_arch_vm_init(rl_vm *vm) { return rl_vm_init_size(vm, RISCV_VM_SIZE, 0); }
void lx_arch_install_hooks(void) {}

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem)
{
    rl_miss_info m = rl_core_miss_classify(c, c->pc, RL_HOST_RETURN_ADDRESS());
    rl_fn f = rl_core_miss_load(c, &m, 0);
    if (f)
        RL_MUSTTAIL return f(c, mem);
    return rl_core_miss_at(c, mem, &m);
}

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    bool call = c->pend.code == RL_CALL_MARK;
    rl_miss_info m = { c->pc, c->pend.pc, call ? RL_MISS_CALL : RL_MISS_JUMP, 0 };
    c->pend.code = 0;
    c->pend.pc = 0;
    if (!call && c->pc == RISCV_SIGRETURN && lx_cur()->handlers)
        return RISCV_SIGRETURN;
    rl_fn f = rl_core_miss_load(c, &m, 0);
    if (f)
        RL_MUSTTAIL return f(c, mem);
    return rl_core_miss_at(c, mem, &m);
}

uint64_t rl_rtcode_enter(rl_ctx *c, uint8_t *mem) { return rl_dispatch_miss(c, mem); }

uint64_t rl_riscv_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc)
{
    if (to != RL_PENDING || c->pend.kind == RL_PEND_NONE) {
        c->pc = pc;
        c->pend = (rl_pending){ .pc = to, .sp = RL_SP_NONE, .kind = RL_PEND_REDIRECT };
    }
    return RL_PENDING;
}

int rl_riscv_fault(rl_ctx *c, uint8_t *mem, uint32_t cause, uint64_t pc, uint64_t insn)
{
    (void)mem;
    return rl_guest_stop_at(c, "RISC-V trap", pc, "RISC-V exception %u (word 0x%08llx)", cause, (unsigned long long)insn);
}

int rl_riscv_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn)
{
    return rl_riscv_fault(c, mem, 2, pc, insn);
}

int rl_riscv_trap(rl_ctx *c, uint8_t *mem, uint32_t cause)
{
    if (cause != 8)
        return rl_riscv_fault(c, mem, cause, c->pc, 0);
    return lx_syscall_entry(c, mem);
}

void lx_arch_sys_args(const rl_ctx *c, uint32_t *nr, uint64_t a[6])
{
    *nr = (uint32_t)c->x[17];
    memcpy(a, c->x + 10, 6 * sizeof *a);
}

void lx_arch_sys_result(rl_ctx *c, int64_t r) { c->x[10] = RISCV_XLEN == 32 ? (uint32_t)r : (uint64_t)r; }
void lx_arch_sys_restart(rl_ctx *c, uint32_t nr, const uint64_t a[6])
{
    c->x[17] = nr;
    memcpy(c->x + 10, a, 6 * sizeof *a);
}
void lx_arch_sys_begin(rl_ctx *c) { (void)c; }

/** @brief RV32 has two 32-bit offset words; RV64 passes the full offset in one register. */
static int64_t positional_vector(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[6])
{
    uint32_t id = nr == 69 ? NR_preadv : nr == 70 ? NR_pwritev : nr == 286 ? NR_preadv2 : NR_pwritev2;
    if (RISCV_XLEN == 64)
        return lx_dispatch(c, mem, id, a);
    uint64_t b[6];
    memcpy(b, a, sizeof b);
    b[3] = ((uint64_t)(uint32_t)a[4] << 32) | (uint32_t)a[3];
    return lx_dispatch(c, mem, id, b);
}

int64_t lx_arch_syscall(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[6])
{
    switch (nr) {
    case 0: return lx_dispatch(c, mem, NR_io_setup, a);
    case 1: return lx_dispatch(c, mem, NR_io_destroy, a);
    case 2: return lx_dispatch(c, mem, NR_io_submit, a);
    case 3: return lx_dispatch(c, mem, NR_io_cancel, a);
    case 5: return lx_dispatch(c, mem, NR_setxattr, a);
    case 6: return lx_dispatch(c, mem, NR_lsetxattr, a);
    case 7: return lx_dispatch(c, mem, NR_fsetxattr, a);
    case 8: return lx_dispatch(c, mem, NR_getxattr, a);
    case 9: return lx_dispatch(c, mem, NR_lgetxattr, a);
    case 10: return lx_dispatch(c, mem, NR_fgetxattr, a);
    case 11: return lx_dispatch(c, mem, NR_listxattr, a);
    case 12: return lx_dispatch(c, mem, NR_llistxattr, a);
    case 13: return lx_dispatch(c, mem, NR_flistxattr, a);
    case 14: return lx_dispatch(c, mem, NR_removexattr, a);
    case 15: return lx_dispatch(c, mem, NR_lremovexattr, a);
    case 16: return lx_dispatch(c, mem, NR_fremovexattr, a);
    case 17: return lx_dispatch(c, mem, NR_getcwd, a);
    case 19: return lx_dispatch(c, mem, NR_eventfd2, a);
    case 20: return lx_dispatch(c, mem, NR_epoll_create1, a);
    case 21: return lx_dispatch(c, mem, NR_epoll_ctl, a);
    case 22: return lx_dispatch(c, mem, NR_epoll_pwait, a);
    case 23: return lx_dispatch(c, mem, NR_dup, a);
    case 24: return lx_dispatch(c, mem, NR_dup3, a);
    case 25: return lx_dispatch(c, mem, NR_fcntl, a);
    case 26: return lx_dispatch(c, mem, NR_inotify_init1, a);
    case 27: return lx_dispatch(c, mem, NR_inotify_add_watch, a);
    case 28: return lx_dispatch(c, mem, NR_inotify_rm_watch, a);
    case 29: return lx_dispatch(c, mem, NR_ioctl, a);
    case 30: return lx_dispatch(c, mem, NR_ioprio_set, a);
    case 31: return lx_dispatch(c, mem, NR_ioprio_get, a);
    case 33: return lx_dispatch(c, mem, NR_mknodat, a);
    case 34: return lx_dispatch(c, mem, NR_mkdirat, a);
    case 35: return lx_dispatch(c, mem, NR_unlinkat, a);
    case 36: return lx_dispatch(c, mem, NR_symlinkat, a);
    case 37: return lx_dispatch(c, mem, NR_linkat, a);
    case 39: return lx_dispatch(c, mem, NR_umount2, a);
    case 40: return lx_dispatch(c, mem, NR_mount, a);
    case 43:
        return RISCV_XLEN == 32 ? lx_io_call(lx_fs_statfs64_aligned, c, mem, a) : lx_dispatch(c, mem, NR_statfs, a);
    case 44:
        return RISCV_XLEN == 32 ? lx_io_call(lx_fs_fstatfs64_aligned, c, mem, a) : lx_dispatch(c, mem, NR_fstatfs, a);
    case 45: {
        if (RISCV_XLEN == 64)
            return lx_dispatch(c, mem, NR_truncate, a);
        uint64_t b[6] = { a[0], ((uint64_t)(uint32_t)a[2] << 32) | (uint32_t)a[1] };
        return lx_dispatch(c, mem, NR_truncate, b);
    }
    case 46: {
        if (RISCV_XLEN == 64)
            return lx_dispatch(c, mem, NR_ftruncate, a);
        uint64_t b[6] = { a[0], ((uint64_t)(uint32_t)a[2] << 32) | (uint32_t)a[1] };
        return lx_dispatch(c, mem, NR_ftruncate, b);
    }
    case 47: {
        if (RISCV_XLEN == 64)
            return lx_dispatch(c, mem, NR_fallocate, a);
        uint64_t b[6] = { a[0], a[1], ((uint64_t)(uint32_t)a[3] << 32) | (uint32_t)a[2],
                         ((uint64_t)(uint32_t)a[5] << 32) | (uint32_t)a[4] };
        return lx_dispatch(c, mem, NR_fallocate, b);
    }
    case 48: return lx_dispatch(c, mem, NR_faccessat, a);
    case 49: return lx_dispatch(c, mem, NR_chdir, a);
    case 50: return lx_dispatch(c, mem, NR_fchdir, a);
    case 52: return lx_dispatch(c, mem, NR_fchmod, a);
    case 53: return lx_dispatch(c, mem, NR_fchmodat, a);
    case 54: return lx_dispatch(c, mem, NR_fchownat, a);
    case 55: return lx_dispatch(c, mem, NR_fchown, a);
    case 56: return lx_dispatch(c, mem, NR_openat, a);
    case 57: return lx_dispatch(c, mem, NR_close, a);
    case 59: return lx_dispatch(c, mem, NR_pipe2, a);
    case 61: return lx_dispatch(c, mem, NR_getdents64, a);
    case 62: {
        if (RISCV_XLEN == 64)
            return lx_dispatch(c, mem, NR_lseek, a);
        uint64_t b[6] = { a[0], ((uint64_t)(uint32_t)a[1] << 32) | (uint32_t)a[2], a[4] };
        int64_t off = lx_dispatch(c, mem, NR_lseek, b);
        if (off < 0)
            return off;
        return lx_put_u64(a[3], (uint64_t)off) ? 0 : -L_EFAULT;
    }
    case 63: return lx_dispatch(c, mem, NR_read, a);
    case 64: return lx_dispatch(c, mem, NR_write, a);
    case 65: return lx_dispatch(c, mem, NR_readv, a);
    case 66: return lx_dispatch(c, mem, NR_writev, a);
    case 67:
    case 68: {
        uint32_t id = nr == 67 ? NR_pread64 : NR_pwrite64;
        if (RISCV_XLEN == 64)
            return lx_dispatch(c, mem, id, a);
        uint64_t b[6] = { a[0], a[1], a[2], ((uint64_t)(uint32_t)a[4] << 32) | (uint32_t)a[3] };
        return lx_dispatch(c, mem, id, b);
    }
    case 69:
    case 70: return positional_vector(c, mem, nr, a);
    case 71: return lx_dispatch(c, mem, NR_sendfile, a);
    case 75: return lx_dispatch(c, mem, NR_vmsplice, a);
    case 76: return lx_dispatch(c, mem, NR_splice, a);
    case 77: return lx_dispatch(c, mem, NR_tee, a);
    case 78: return lx_dispatch(c, mem, NR_readlinkat, a);
    case 81: return lx_dispatch(c, mem, NR_sync, a);
    case 82: return lx_dispatch(c, mem, NR_fsync, a);
    case 83: return lx_dispatch(c, mem, NR_fdatasync, a);
    case 84: {
        if (RISCV_XLEN == 64)
            return lx_dispatch(c, mem, NR_sync_file_range, a);
        uint64_t b[6] = { a[0], ((uint64_t)(uint32_t)a[2] << 32) | (uint32_t)a[1],
                         ((uint64_t)(uint32_t)a[4] << 32) | (uint32_t)a[3], a[5] };
        return lx_dispatch(c, mem, NR_sync_file_range, b);
    }
    case NR_timerfd_create: return lx_dispatch(c, mem, nr, a);
    case 93: return lx_dispatch(c, mem, NR_exit, a);
    case 94: return lx_dispatch(c, mem, NR_exit_group, a);
    case NR_futex: return RISCV_XLEN == 64 ? lx_dispatch(c, mem, nr, a) : -L_ENOSYS;
    case 422: return RISCV_XLEN == 32 ? lx_dispatch(c, mem, NR_futex, a) : -L_ENOSYS;
    case NR_set_robust_list:
    case NR_get_robust_list:
    case NR_futex_waitv:
    case NR_futex_wake:
    case NR_futex_wait:
    case NR_futex_requeue: return lx_dispatch(c, mem, nr, a);
    case NR_sched_rr_get_interval: return RISCV_XLEN == 64 ? lx_dispatch(c, mem, nr, a) : -L_ENOSYS;
    case 423: return RISCV_XLEN == 32 ? lx_dispatch(c, mem, NR_sched_rr_get_interval, a) : -L_ENOSYS;
    case NR_setitimer:
    case NR_timer_create:
    case NR_timer_getoverrun:
    case NR_timer_delete:
    case NR_times: return lx_dispatch(c, mem, nr, a);
    case NR_gettimeofday:
    case NR_nanosleep:
    case NR_clock_gettime:
    case NR_clock_getres:
    case NR_clock_nanosleep: return RISCV_XLEN == 64 ? lx_dispatch(c, mem, nr, a) : -L_ENOSYS;
    case 403: return RISCV_XLEN == 32 ? lx_dispatch(c, mem, NR_clock_gettime, a) : -L_ENOSYS;
    case 406: return RISCV_XLEN == 32 ? lx_dispatch(c, mem, NR_clock_getres, a) : -L_ENOSYS;
    case 407: return RISCV_XLEN == 32 ? lx_dispatch(c, mem, NR_clock_nanosleep, a) : -L_ENOSYS;
    case NR_sched_setparam:
    case NR_sched_setscheduler:
    case NR_sched_getparam:
    case NR_sched_getaffinity:
    case NR_getpriority:
    case NR_setpriority:
    case NR_sched_setattr:
    case NR_sched_getattr:
    case NR_sched_getscheduler:
    case NR_sched_yield:
    case NR_sched_get_priority_max:
    case NR_sched_get_priority_min: return lx_dispatch(c, mem, nr, a);
    case 129: return lx_dispatch(c, mem, NR_kill, a);
    case NR_tkill:
    case NR_rt_sigqueueinfo:
    case NR_rt_tgsigqueueinfo:
    case NR_rt_sigsuspend:
    case NR_tgkill:
    case NR_rt_sigprocmask:
    case NR_rt_sigpending: return lx_dispatch(c, mem, nr, a);
    case 134: return lx_dispatch(c, mem, NR_rt_sigaction, a);
    case 137: return RISCV_XLEN == 64 ? lx_dispatch(c, mem, NR_rt_sigtimedwait, a) : -L_ENOSYS;
    case 139: return lx_dispatch(c, mem, NR_rt_sigreturn, a);
    case 421: return RISCV_XLEN == 32 ? lx_dispatch(c, mem, NR_rt_sigtimedwait, a) : -L_ENOSYS;
    case NR_setpgid:
    case NR_getpgid:
    case NR_getsid:
    case NR_setsid:
    case NR_prctl:
    case NR_seccomp: return lx_dispatch(c, mem, nr, a);
    case 166: return lx_dispatch(c, mem, NR_umask, a);
    case NR_adjtimex:
    case NR_clock_adjtime: return RISCV_XLEN == 64 ? lx_dispatch(c, mem, nr, a) : -L_ENOSYS;
    case 405: return RISCV_XLEN == 32 ? lx_dispatch(c, mem, NR_clock_adjtime, a) : -L_ENOSYS;
    case 172: return lx_dispatch(c, mem, NR_getpid, a);
    case 417: return RISCV_XLEN == 32 ? lx_dispatch(c, mem, NR_recvmmsg, a) : -L_ENOSYS;
    case NR_mq_timedsend:
    case NR_mq_timedreceive: return RISCV_XLEN == 64 ? lx_dispatch(c, mem, nr, a) : -L_ENOSYS;
    case 418: return RISCV_XLEN == 32 ? lx_dispatch(c, mem, NR_mq_timedsend, a) : -L_ENOSYS;
    case 419: return RISCV_XLEN == 32 ? lx_dispatch(c, mem, NR_mq_timedreceive, a) : -L_ENOSYS;
    case NR_mq_open:
    case NR_mq_unlink:
    case NR_mq_notify:
    case NR_mq_getsetattr:
    case NR_msgget:
    case NR_msgctl:
    case NR_msgrcv:
    case NR_msgsnd:
    case NR_semget:
    case NR_semctl:
    case NR_semop:
    case NR_shmget:
    case NR_shmctl:
    case NR_shmat:
    case NR_shmdt: return lx_dispatch(c, mem, nr, a);
    case NR_semtimedop: return RISCV_XLEN == 64 ? lx_dispatch(c, mem, nr, a) : -L_ENOSYS;
    case 420: return RISCV_XLEN == 32 ? lx_dispatch(c, mem, NR_semtimedop, a) : -L_ENOSYS;
    case 198: return lx_dispatch(c, mem, NR_socket, a);
    case 199: return lx_dispatch(c, mem, NR_socketpair, a);
    case 200: return lx_dispatch(c, mem, NR_bind, a);
    case 201: return lx_dispatch(c, mem, NR_listen, a);
    case 202: return lx_dispatch(c, mem, NR_accept, a);
    case 203: return lx_dispatch(c, mem, NR_connect, a);
    case 204: return lx_dispatch(c, mem, NR_getsockname, a);
    case 205: return lx_dispatch(c, mem, NR_getpeername, a);
    case 206: return lx_dispatch(c, mem, NR_sendto, a);
    case 207: return lx_dispatch(c, mem, NR_recvfrom, a);
    case 208: return lx_dispatch(c, mem, NR_setsockopt, a);
    case 209: return lx_dispatch(c, mem, NR_getsockopt, a);
    case 210: return lx_dispatch(c, mem, NR_shutdown, a);
    case 211: return lx_dispatch(c, mem, NR_sendmsg, a);
    case 212: return lx_dispatch(c, mem, NR_recvmsg, a);
    case 213: {
        if (RISCV_XLEN == 64)
            return lx_dispatch(c, mem, NR_readahead, a);
        uint64_t b[6] = { a[0], ((uint64_t)(uint32_t)a[2] << 32) | (uint32_t)a[1], a[3] };
        return lx_dispatch(c, mem, NR_readahead, b);
    }
    case 214: return lx_dispatch(c, mem, NR_brk, a);
    case 215: return lx_dispatch(c, mem, NR_munmap, a);
    case 216: return lx_dispatch(c, mem, NR_mremap, a);
    case 217: return lx_dispatch(c, mem, NR_add_key, a);
    case 218: return lx_dispatch(c, mem, NR_request_key, a);
    case 219: return lx_dispatch(c, mem, NR_keyctl, a);
    case NR_setuid:
    case NR_setgid:
    case NR_setreuid:
    case NR_setregid:
    case NR_setresuid:
    case NR_setresgid:
    case NR_getresuid:
    case NR_getresgid:
    case NR_setgroups:
    case NR_setfsuid:
    case NR_setfsgid:
    case NR_capget:
    case NR_capset:
    case NR_getgroups:
    case NR_getppid:
    case NR_getuid:
    case NR_geteuid:
    case NR_getgid:
    case NR_getegid:
    case NR_gettid: return lx_dispatch(c, mem, nr, a);
    case 220:
        if (a[0] & ~(UINT64_C(0xff) | L_CLONE_SETTLS))
            return -L_ENOSYS;
        return lx_dispatch(c, mem, NR_clone, a);
    case 222: {
        if (RISCV_XLEN == 64)
            return lx_dispatch(c, mem, NR_mmap, a);
        uint64_t b[6];
        memcpy(b, a, sizeof b);
        b[5] = (uint64_t)(uint32_t)b[5] * L_PAGE;
        return lx_dispatch(c, mem, NR_mmap, b);
    }
    case 223: {
        if (RISCV_XLEN == 64)
            return lx_dispatch(c, mem, NR_fadvise64, a);
        uint64_t b[6] = { a[0], ((uint64_t)(uint32_t)a[2] << 32) | (uint32_t)a[1],
                         ((uint64_t)(uint32_t)a[4] << 32) | (uint32_t)a[3], a[5] };
        return lx_dispatch(c, mem, NR_fadvise64, b);
    }
    case 226: return lx_dispatch(c, mem, NR_mprotect, a);
    case 227: return lx_dispatch(c, mem, NR_msync, a);
    case 228: return lx_dispatch(c, mem, NR_mlock, a);
    case 229: return lx_dispatch(c, mem, NR_munlock, a);
    case 230: return lx_dispatch(c, mem, NR_mlockall, a);
    case 231: return lx_dispatch(c, mem, NR_munlockall, a);
    case 232: return lx_dispatch(c, mem, NR_mincore, a);
    case 233: return lx_dispatch(c, mem, NR_madvise, a);
    case 234: return lx_dispatch(c, mem, NR_remap_file_pages, a);
    case 235: return lx_dispatch(c, mem, NR_mbind, a);
    case 236: return lx_dispatch(c, mem, NR_get_mempolicy, a);
    case 237: return lx_dispatch(c, mem, NR_set_mempolicy, a);
    case 238: return lx_dispatch(c, mem, NR_migrate_pages, a);
    case 239: return lx_dispatch(c, mem, NR_move_pages, a);
    case 242: return lx_dispatch(c, mem, NR_accept4, a);
    case 243: return RISCV_XLEN == 64 ? lx_dispatch(c, mem, NR_recvmmsg, a) : -L_ENOSYS;
    case 264: return lx_dispatch(c, mem, NR_name_to_handle_at, a);
    case 265: return lx_dispatch(c, mem, NR_open_by_handle_at, a);
    case 267: return lx_dispatch(c, mem, NR_syncfs, a);
    case 269: return lx_dispatch(c, mem, NR_sendmmsg, a);
    case 276: return lx_dispatch(c, mem, NR_renameat2, a);
    case 279: return lx_dispatch(c, mem, NR_memfd_create, a);
    case 283: return lx_dispatch(c, mem, NR_membarrier, a);
    case 284: return lx_dispatch(c, mem, NR_mlock2, a);
    case 285: return lx_dispatch(c, mem, NR_copy_file_range, a);
    case 286:
    case 287: return positional_vector(c, mem, nr, a);
    case 291: return lx_dispatch(c, mem, NR_statx, a);
    case 428: return lx_dispatch(c, mem, NR_open_tree, a);
    case 429: return lx_dispatch(c, mem, NR_move_mount, a);
    case 430: return lx_dispatch(c, mem, NR_fsopen, a);
    case 431: return lx_dispatch(c, mem, NR_fsconfig, a);
    case 432: return lx_dispatch(c, mem, NR_fsmount, a);
    case 433: return lx_dispatch(c, mem, NR_fspick, a);
    case 436: return lx_dispatch(c, mem, NR_close_range, a);
    case 437: return lx_dispatch(c, mem, NR_openat2, a);
    case 439: return lx_dispatch(c, mem, NR_faccessat2, a);
    case 441: return lx_dispatch(c, mem, NR_epoll_pwait2, a);
    case 442: return lx_dispatch(c, mem, NR_mount_setattr, a);
    case 450: return lx_dispatch(c, mem, NR_set_mempolicy_home_node, a);
    case 451: return lx_dispatch(c, mem, NR_cachestat, a);
    case 452: return lx_dispatch(c, mem, NR_fchmodat2, a);
    case 457: return lx_dispatch(c, mem, NR_statmount, a);
    case 458: return lx_dispatch(c, mem, NR_listmount, a);
    case NR_lsm_get_self_attr:
    case NR_lsm_set_self_attr:
    case NR_lsm_list_modules: return lx_dispatch(c, mem, nr, a);
    case 463: return lx_dispatch(c, mem, NR_setxattrat, a);
    case 464: return lx_dispatch(c, mem, NR_getxattrat, a);
    case 465: return lx_dispatch(c, mem, NR_listxattrat, a);
    case 466: return lx_dispatch(c, mem, NR_removexattrat, a);
    case 467: return lx_dispatch(c, mem, NR_open_tree_attr, a);
    case 468: return lx_dispatch(c, mem, NR_file_getattr, a);
    case 469: return lx_dispatch(c, mem, NR_file_setattr, a);
    default: break;
    }
    if (RISCV_XLEN == 32) {
        switch (nr) {
        case 95: return a[4] ? -L_ENOSYS : lx_dispatch(c, mem, NR_waitid, a);
        case 408: return lx_dispatch(c, mem, NR_timer_gettime, a);
        case 409: return lx_dispatch(c, mem, NR_timer_settime, a);
        case 410: return lx_dispatch(c, mem, NR_timerfd_gettime, a);
        case 411: return lx_dispatch(c, mem, NR_timerfd_settime, a);
        case 413: return lx_dispatch(c, mem, NR_pselect6, a);
        case 414: return lx_dispatch(c, mem, NR_ppoll, a);
        case 416: return lx_dispatch(c, mem, NR_io_pgetevents, a);
        default: return -L_ENOSYS;
        }
    }
    switch (nr) {
    case 4: return lx_dispatch(c, mem, NR_io_getevents, a);
    case 72: return lx_dispatch(c, mem, NR_pselect6, a);
    case 73: return lx_dispatch(c, mem, NR_ppoll, a);
    case 79: return lx_dispatch(c, mem, NR_newfstatat, a);
    case 80: return lx_dispatch(c, mem, NR_fstat, a);
    case NR_timer_gettime:
    case NR_timer_settime:
    case NR_timerfd_settime:
    case NR_timerfd_gettime: return lx_dispatch(c, mem, nr, a);
    case 260:
        if (a[3])
            return -L_ENOSYS;
        return lx_dispatch(c, mem, NR_wait4, a);
    case 292: return lx_dispatch(c, mem, NR_io_pgetevents, a);
    case 462: return lx_dispatch(c, mem, NR_mseal, a);
    default: return -L_ENOSYS;
    }
}

bool lx_arch_traces_path(uint32_t nr) { (void)nr; return false; }
uint64_t lx_arch_trap_bias(void) { return 0; }
uint64_t lx_arch_sp(const rl_ctx *c) { return c->x[2]; }
void lx_arch_set_sp(rl_ctx *c, uint64_t sp) { c->x[2] = sp; }
uint64_t lx_arch_pc(const rl_ctx *c) { return c->pc; }
void lx_arch_set_pc(rl_ctx *c, uint64_t pc) { c->pc = pc; }
uint64_t lx_arch_after_trap(const rl_ctx *c) { return c->pc; }

size_t lx_arch_aux_extra(const rl_linux_program *p, uint64_t (*out)[2])
{
    out[0][0] = L_AT_HWCAP;
    out[0][1] = p->hwcap;
    return 1;
}

int lx_arch_map_extra(void) { return 0; }
uint64_t lx_arch_space_top(const rl_vm *vm) { return vm->size < RISCV_SIGRETURN ? vm->size : RISCV_SIGRETURN; }

static void frame_put_word(uint8_t *uc, unsigned offset, uint64_t value)
{
    if (RISCV_XLEN == 32)
        rl_st32(uc, offset, (uint32_t)value);
    else
        rl_st64(uc, offset, value);
}

static uint64_t frame_word(const uint8_t *uc, unsigned offset)
{
    return RISCV_XLEN == 32 ? rl_ld32(uc, offset) : rl_ld64(uc, offset);
}
uint64_t lx_arch_frame_bytes(void) { return FRAME_BYTES; }
uint64_t lx_arch_frame_place(uint64_t sp) { return (sp - FRAME_BYTES) & ~UINT64_C(15); }

int lx_arch_frame_build(rl_ctx *c, uint8_t *mem, uint64_t frame, int sig, const lx_pending_sig *p, const lx_sigaction *act, uint64_t resume)
{
    (void)act;
    uint8_t *uc = mem + frame + FRAME_UC;
    memset(mem + frame, 0, FRAME_BYTES);
    lx_pending_siginfo(p, sig, mem + frame);
    uint32_t stack_flags = lx_cur()->on_altstack ? L_SS_ONSTACK : (lx_cur()->altstack_size ? 0 : L_SS_DISABLE);
    frame_put_word(uc, UC_STACK, lx_cur()->altstack_sp);
    rl_st32(uc, UC_STACK + RISCV_WORD, stack_flags);
    frame_put_word(uc, UC_STACK + 2 * RISCV_WORD, lx_cur()->altstack_size);
    rl_st64(uc, UC_MASK, lx_cur()->blocked);
    frame_put_word(uc, UC_GPRS, resume);
    for (unsigned i = 1; i < 32; ++i)
        frame_put_word(uc, UC_GPRS + RISCV_WORD * i, c->x[i]);
    c->x[1] = RISCV_SIGRETURN;
    c->x[2] = frame;
    c->x[10] = (uint64_t)sig;
    c->x[11] = frame;
    c->x[12] = frame + FRAME_UC;
    return 0;
}

uint64_t lx_arch_frame_restore(rl_ctx *c, uint8_t *mem, uint64_t frame, uint64_t *mask)
{
    const uint8_t *uc = mem + frame + FRAME_UC;
    *mask = rl_ld64(uc, UC_MASK);
    for (unsigned i = 1; i < 32; ++i)
        c->x[i] = frame_word(uc, UC_GPRS + RISCV_WORD * i);
    return frame_word(uc, UC_GPRS);
}
void lx_arch_redirect(rl_ctx *c, uint64_t resume) { c->pc = resume; }
int lx_arch_clone_regs(rl_ctx *n, const rl_ctx *c, uint64_t flags, const uint64_t a[6])
{
    (void)n; (void)c; (void)flags; (void)a;
    return -L_ENOSYS;
}
unsigned lx_arch_clone_ctid_arg(void) { return 4; }
int lx_arch_fork_regs(rl_ctx *c, uint64_t flags, const uint64_t a[6])
{
    if (flags & L_CLONE_SETTLS)
        c->x[4] = a[3];
    if (a[1])
        c->x[2] = a[1];
    return 0;
}
bool lx_arch_has_guarded_pages(const rl_linux_program *p) { (void)p; return false; }
void lx_arch_set_guarded(uint64_t addr, uint64_t size, bool on) { (void)addr; (void)size; (void)on; }
void lx_arch_copy_guarded(uint64_t dst, uint64_t src, uint64_t size) { (void)dst; (void)src; (void)size; }
void lx_arch_start_regs(rl_ctx *c, uint64_t sp, uint64_t entry) { c->x[2] = sp; c->pc = entry; }

static int run(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t ret)
{
    while (pc != ret) {
        pc = rl_indirect(c, pc)(c, mem);
        if (pc != RL_PENDING || c->pend.kind == RL_PEND_NONE)
            continue;
        if (c->pend.kind != RL_PEND_REDIRECT)
            return RL_PENDING;
        pc = c->pend.pc;
        c->pend.kind = RL_PEND_NONE;
    }
    return RL_OK;
}

int lx_arch_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry)
{
    int rc = run(c, mem, entry, c->x[1] & ~UINT64_C(1));
    if (rc == RL_PENDING && c->pend.kind == RL_PEND_RETURN) {
        c->pend.kind = RL_PEND_NONE;
        return RL_OK;
    }
    return rc;
}
int lx_arch_start_guest(rl_ctx *c, uint8_t *mem, uint64_t entry) { return run(c, mem, entry, UINT64_MAX); }
const struct rl_gdb_cpu *lx_arch_gdb(void) { return NULL; }
int64_t lx_arch_prctl(uint32_t option, const uint64_t a[6]) { (void)option; (void)a; return -L_EINVAL; }
uint64_t lx_arch_untag(uint64_t a) { return a; }
void lx_arch_untag_as(const lx_px *px) { (void)px; }
void lx_arch_untag_args(uint32_t nr, uint64_t a[6]) { (void)nr; (void)a; }
