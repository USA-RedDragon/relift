/**
 * @file sys_fs.h
 * @brief The Linux layer's file system calls of sys_fs.c: their neutral ids
 * that abi.h does not list, their x86-64 and i386 numbers that abi_x64.h and
 * abi_i386.h do not list, and the table of their handlers.
 */
#ifndef RL_LINUX_SYS_FS_H
#define RL_LINUX_SYS_FS_H

#include "linux_priv.h"

#include <stdint.h>

/** @brief Neutral ids (asm-generic/unistd.h) of the calls sys_fs.c adds. */
enum rl_linux_nr_fs {
    NR_truncate = 45,
    NR_fallocate = 47,
    NR_fchdir = 50,
    NR_chroot = 51,
    NR_sync = 81,
    NR_sync_file_range = 84,
    NR_syncfs = 267,
    NR_renameat2 = 276,
    NR_faccessat2 = 439,
    NR_setfsuid = 151,
    NR_preadv = 69,
    NR_fanotify_init = 262,
    NR_fanotify_mark = 263,
    NR_process_vm_readv = 270,
    NR_process_vm_writev = 271,
    NR_userfaultfd = 282,
    NR_memfd_secret = 447,
    NR_perf_event_open = 241,
    NR_kexec_file_load = 294,
    NR_io_uring_setup = 425,
    NR_io_uring_enter = 426,
    NR_io_uring_register = 427,
    NR_landlock_create_ruleset = 444,
    NR_landlock_add_rule = 445,
    NR_landlock_restrict_self = 446,
    NR_lsm_get_self_attr = 459,
    NR_lsm_set_self_attr = 460,
    NR_lsm_list_modules = 461,
    NR_name_to_handle_at = 264,
    NR_open_by_handle_at = 265,
    NR_open_tree = 428,
    NR_statmount = 457,
    NR_listmount = 458,
    NR_setxattrat = 463,
    NR_getxattrat = 464,
    NR_listxattrat = 465,
    NR_removexattrat = 466,
    NR_open_tree_attr = 467,
    NR_file_getattr = 468,
    NR_file_setattr = 469,
    NR_umount2 = 39,
    NR_mount = 40,
    NR_pivot_root = 41,
    NR_swapon = 224,
    NR_swapoff = 225,
    NR_move_mount = 429,
    NR_fsopen = 430,
    NR_fsconfig = 431,
    NR_fsmount = 432,
    NR_fspick = 433,
    NR_mount_setattr = 442,
    NR_quotactl = 60,
    NR_quotactl_fd = 443,
    NR_pidfd_open = 434,
    NR_pidfd_getfd = 438,
    NR_signalfd4 = 74,
    NR_io_setup = 0,
    NR_io_destroy = 1,
    NR_io_submit = 2,
    NR_io_cancel = 3,
    NR_io_getevents = 4,
    NR_ioprio_set = 30,
    NR_ioprio_get = 31,
    NR_io_pgetevents = 292,
    NR_epoll_pwait2 = 441,
    NR_vmsplice = 75,
    NR_splice = 76,
    NR_tee = 77,
    NR_copy_file_range = 285,
    NR_pwritev = 70,
    NR_preadv2 = 286,
    NR_pwritev2 = 287,
    NR_openat2 = 437,
    NR_setfsgid = 152,
};

/** @brief x86-64 numbers of the file system calls (asm/unistd_64.h). */
enum rl_x64_nr_fs {
    X64_truncate = 76,
    X64_fchdir = 81,
    X64_chroot = 161,
    X64_sync = 162,
    X64_sync_file_range = 277,
    X64_fallocate = 285,
    X64_syncfs = 306,
    X64_renameat2 = 316,
    X64_faccessat2 = 439,
    X64_select = 23,
    X64_preadv = 295,
    X64_fanotify_init = 300,
    X64_fanotify_mark = 301,
    X64_process_vm_readv = 310,
    X64_process_vm_writev = 311,
    X64_userfaultfd = 323,
    X64_memfd_secret = 447,
    X64_perf_event_open = 298,
    X64_kexec_file_load = 320,
    X64_io_uring_setup = 425,
    X64_io_uring_enter = 426,
    X64_io_uring_register = 427,
    X64_landlock_create_ruleset = 444,
    X64_landlock_add_rule = 445,
    X64_landlock_restrict_self = 446,
    X64_lsm_get_self_attr = 459,
    X64_lsm_set_self_attr = 460,
    X64_lsm_list_modules = 461,
    X64_name_to_handle_at = 303,
    X64_open_by_handle_at = 304,
    X64_open_tree = 428,
    X64_statmount = 457,
    X64_listmount = 458,
    X64_setxattrat = 463,
    X64_getxattrat = 464,
    X64_listxattrat = 465,
    X64_removexattrat = 466,
    X64_open_tree_attr = 467,
    X64_file_getattr = 468,
    X64_file_setattr = 469,
    X64_sysfs = 139,
    X64_pivot_root = 155,
    X64_mount = 165,
    X64_umount2 = 166,
    X64_swapon = 167,
    X64_swapoff = 168,
    X64_move_mount = 429,
    X64_fsopen = 430,
    X64_fsconfig = 431,
    X64_fsmount = 432,
    X64_fspick = 433,
    X64_mount_setattr = 442,
    X64_quotactl = 179,
    X64_quotactl_fd = 443,
    X64_pidfd_open = 434,
    X64_pidfd_getfd = 438,
    X64_signalfd = 282,
    X64_signalfd4 = 289,
    X64_io_setup = 206,
    X64_io_destroy = 207,
    X64_io_getevents = 208,
    X64_io_submit = 209,
    X64_io_cancel = 210,
    X64_ioprio_set = 251,
    X64_ioprio_get = 252,
    X64_io_pgetevents = 333,
    X64_epoll_pwait2 = 441,
    X64_splice = 275,
    X64_tee = 276,
    X64_vmsplice = 278,
    X64_copy_file_range = 326,
    X64_pwritev = 296,
    X64_preadv2 = 327,
    X64_pwritev2 = 328,
    X64_openat2 = 437,
    X64_getdents = 78,
    X64_setfsuid = 122,
    X64_setfsgid = 123,
    X64_ustat = 136,
    X64_sendfile = 40,
    X64_creat = 85,
    X64_link = 86,
    X64_symlink = 88,
    X64_fchmod = 91,
    X64_chown = 92,
    X64_fchown = 93,
    X64_lchown = 94,
    X64_mknod = 133,
    X64_statfs = 137,
    X64_fstatfs = 138,
    X64_setxattr = 188,
    X64_lsetxattr = 189,
    X64_fsetxattr = 190,
    X64_getxattr = 191,
    X64_lgetxattr = 192,
    X64_fgetxattr = 193,
    X64_listxattr = 194,
    X64_llistxattr = 195,
    X64_flistxattr = 196,
    X64_removexattr = 197,
    X64_lremovexattr = 198,
    X64_fremovexattr = 199,
    X64_epoll_create = 213,
    X64_inotify_init = 253,
    X64_mknodat = 259,
    X64_fchownat = 260,
    X64_futimesat = 261,
    X64_linkat = 265,
    X64_symlinkat = 266,
    X64_eventfd = 284,
    X64_memfd_create = 319,
    X64_close_range = 436,
    X64_fchmodat2 = 452,
};

/** @brief i386 numbers of the file system calls (asm/unistd_32.h). */
enum rl_i386_nr_fs {
    I386_sync = 36,
    I386_chroot = 61,
    I386_truncate = 92,
    I386_ftruncate = 93,
    I386_fchdir = 133,
    I386_truncate64 = 193,
    I386_sync_file_range = 314,
    I386_fallocate = 324,
    I386_syncfs = 344,
    I386_renameat2 = 353,
    I386_faccessat2 = 439,
    I386_oldstat = 18,
    I386_preadv = 333,
    I386_fanotify_init = 338,
    I386_fanotify_mark = 339,
    I386_process_vm_readv = 347,
    I386_process_vm_writev = 348,
    I386_userfaultfd = 374,
    I386_memfd_secret = 447,
    I386_perf_event_open = 336,
    I386_io_uring_setup = 425,
    I386_io_uring_enter = 426,
    I386_io_uring_register = 427,
    I386_landlock_create_ruleset = 444,
    I386_landlock_add_rule = 445,
    I386_landlock_restrict_self = 446,
    I386_lsm_get_self_attr = 459,
    I386_lsm_set_self_attr = 460,
    I386_lsm_list_modules = 461,
    I386_name_to_handle_at = 341,
    I386_open_by_handle_at = 342,
    I386_open_tree = 428,
    I386_statmount = 457,
    I386_listmount = 458,
    I386_setxattrat = 463,
    I386_getxattrat = 464,
    I386_listxattrat = 465,
    I386_removexattrat = 466,
    I386_open_tree_attr = 467,
    I386_file_getattr = 468,
    I386_file_setattr = 469,
    I386_mount = 21,
    I386_umount = 22,
    I386_umount2 = 52,
    I386_swapon = 87,
    I386_statfs = 99,
    I386_fstatfs = 100,
    I386_swapoff = 115,
    I386_sysfs = 135,
    I386_pivot_root = 217,
    I386_move_mount = 429,
    I386_fsopen = 430,
    I386_fsconfig = 431,
    I386_fsmount = 432,
    I386_fspick = 433,
    I386_mount_setattr = 442,
    I386_quotactl = 131,
    I386_quotactl_fd = 443,
    I386_pidfd_open = 434,
    I386_pidfd_getfd = 438,
    I386_signalfd = 321,
    I386_signalfd4 = 327,
    I386_io_setup = 245,
    I386_io_destroy = 246,
    I386_io_getevents = 247,
    I386_io_submit = 248,
    I386_io_cancel = 249,
    I386_ioprio_set = 289,
    I386_ioprio_get = 290,
    I386_io_pgetevents = 385,
    I386_io_pgetevents_time64 = 416,
    I386_epoll_pwait2 = 441,
    I386_splice = 313,
    I386_tee = 315,
    I386_vmsplice = 316,
    I386_copy_file_range = 377,
    I386_pwritev = 334,
    I386_preadv2 = 378,
    I386_pwritev2 = 379,
    I386_openat2 = 437,
    I386_oldfstat = 28,
    I386_ustat = 62,
    I386_select = 82,
    I386_oldlstat = 84,
    I386_uselib = 86,
    I386_readdir = 89,
    I386_stat = 106,
    I386_lstat = 107,
    I386_fstat = 108,
    I386_setfsuid = 138,
    I386_setfsgid = 139,
    I386_getdents = 141,
    I386__newselect = 142,
    I386_sendfile = 187,
    I386_setfsuid32 = 215,
    I386_setfsgid32 = 216,
    I386_statfs64 = 268,
    I386_fstatfs64 = 269,
    I386_creat = 8,
    I386_link = 9,
    I386_mknod = 14,
    I386_lchown = 16,
    I386_symlink = 83,
    I386_fchown = 95,
    I386_chown = 182,
    I386_lchown32 = 198,
    I386_fchown32 = 207,
    I386_chown32 = 212,
    I386_setxattr = 226,
    I386_lsetxattr = 227,
    I386_fsetxattr = 228,
    I386_getxattr = 229,
    I386_lgetxattr = 230,
    I386_fgetxattr = 231,
    I386_listxattr = 232,
    I386_llistxattr = 233,
    I386_flistxattr = 234,
    I386_removexattr = 235,
    I386_lremovexattr = 236,
    I386_fremovexattr = 237,
    I386_sendfile64 = 239,
    I386_epoll_create = 254,
    I386_inotify_init = 291,
    I386_inotify_add_watch = 292,
    I386_inotify_rm_watch = 293,
    I386_mknodat = 297,
    I386_fchownat = 298,
    I386_futimesat = 299,
    I386_linkat = 303,
    I386_symlinkat = 304,
    I386_eventfd = 323,
    I386_inotify_init1 = 332,
    I386_memfd_create = 356,
    I386_close_range = 436,
    I386_fchmodat2 = 452,
};

/** @brief Directory record layouts lx_getdents writes: struct linux_dirent64, struct linux_dirent with the guest's long, and one struct old_linux_dirent. */
enum { LX_DIRENT64, LX_DIRENT_OLD, LX_DIRENT_READDIR };

/** @brief Reads directory entries of guest descriptor fd into cap bytes at buf in layout kind: bytes written (for LX_DIRENT_READDIR 1 or 0 at the end) or -errno. */
int64_t lx_getdents(int fd, uint64_t buf, uint64_t cap, int kind);

/** @brief The status of the guest path at path_addr under dirfd with AT_ flags, as newfstatat finds it: 0 or -errno. */
int64_t lx_stat_at(int64_t dirfd, uint64_t path_addr, uint64_t flags, l_stat *st);

/** @brief The file system of the guest path at addr, as statfs finds it: 0 or -errno. */
int64_t lx_statfs_path(uint64_t addr, l_statfs *st);

/** @brief The file system of guest descriptor fd, as fstatfs finds it: 0 or -errno. */
int64_t lx_statfs_fd(int fd, l_statfs *st);

/** @brief The status of guest descriptor fd, as fstat finds it: 0 or -errno. */
int64_t lx_stat_fd(int fd, l_stat *st);

/** @brief select(2) over the guest's fd_sets at sets (0 for none), each an array of the guest's long read and written whole (4 bytes on i386), n clamped to the descriptor table with a timeout in nanoseconds (negative for none); left gets what remains of it: ready count or -errno. */
int64_t lx_select(int n, const uint64_t sets[3], int64_t timeout_ns, int64_t *left);

/** @brief sendfile(2) from guest descriptor in_fd to out_fd, from *offp (updated) or the input's position when offp is NULL: bytes or -errno. */
int64_t lx_sendfile_run(int out_fd, int in_fd, int64_t *offp, uint64_t count, int64_t limit);

/** @brief Handlers of the file system calls only x86-64 and i386 have, with their arguments as those take them; arch_x64.c and arch_i386.c run them through lx_io_call, but lx_fs_getdents and lx_fs_readdir directly, since they take lx_big themselves. */
lx_sys_fn lx_fs_select, lx_fs_old_select, lx_fs_getdents, lx_fs_readdir, lx_fs_ustat, lx_fs_oldstat, lx_fs_oldlstat, lx_fs_oldfstat;
lx_sys_fn lx_fs_stat32, lx_fs_lstat32, lx_fs_fstat32, lx_fs_statfs64, lx_fs_fstatfs64, lx_fs_sendfile32, lx_fs_uselib;
lx_sys_fn lx_fs_statfs64_aligned, lx_fs_fstatfs64_aligned;

/** @brief openat2(2); flags_in turns the architecture's O_ values in open_how into the generic ones (NULL for none). */
int64_t lx_openat2(rl_ctx *c, uint8_t *mem, const uint64_t a[6], uint32_t (*flags_in)(uint32_t));

/** @brief openat(2) of a path already in host memory, run as openat runs (under lx_big, outside any I/O scope), so it may be called from a handler lx_io_call runs: the descriptor or -errno. */
int64_t lx_open_str(rl_ctx *c, int64_t dirfd, const char *path, uint32_t flags, uint32_t mode);
int64_t lx_reopen_path(rl_ctx *c, const char *path, uint32_t flags, uint64_t dev, uint64_t ino);

/** @brief Notes that the guest made a pipe with host read end r and write end w (fs.c's pipe2 calls it). */
void lx_pipe_made(int r, int w);

/** @brief Allocate both guest pipe descriptors while the caller holds lx_big. */
int64_t lx_pipe_pair(uint64_t flags, uint32_t fds[2]);

/**
 * @brief epoll_pwait's wait, a[] as epoll_pwait takes it, with timeout in
 * nanoseconds (negative: none). With a signal mask (a[4], of a[5] bytes),
 * the mask is the thread's while it waits and a signal it lets through is
 * delivered before -EINTR returns, as rt_sigsuspend does it.
 */
int64_t lx_epoll_wait_masked(rl_ctx *c, uint8_t *mem, const uint64_t a[6], int64_t timeout);

/** @brief The handler of a call of sys_fsmisc.c (fanotify, process_vm, userfaultfd, memfd_secret, perf_event_open, kexec_file_load, io_uring, landlock) by its neutral id, or NULL. */
lx_sys_fn *lx_sys_fsmisc_call(uint32_t nr);

/** @brief Turns the host event descriptors in n bytes of fanotify events at b into guest descriptors, in place. */
void lx_fanotify_events(uint8_t *b, uint64_t n);

/** @brief The handler of a newer *at file call of sys_fsat.c by its neutral id, or NULL. */
lx_sys_fn *lx_sys_fsat_call(uint32_t nr);

/** @brief The handler of a mount family call of sys_mount.c by its neutral id, or NULL. */
lx_sys_fn *lx_sys_mount_call(uint32_t nr);

/** @brief i386's umount(2): umount2 without flags. */
int64_t lx_fs_umount(rl_ctx *c, uint8_t *mem, const uint64_t a[6]);

/** @brief sysfs(2), the x86 file system type index calls, over the host's registered file systems. */
int64_t lx_fs_sysfs(rl_ctx *c, uint8_t *mem, const uint64_t a[6]);

/** @brief i386's statfs(2) on its 32-bit struct statfs. */
int64_t lx_fs_statfs32(rl_ctx *c, uint8_t *mem, const uint64_t a[6]);

/** @brief i386's fstatfs(2) on its 32-bit struct statfs. */
int64_t lx_fs_fstatfs32(rl_ctx *c, uint8_t *mem, const uint64_t a[6]);

/** @brief The handler of pidfd_open or pidfd_getfd (sys_pidfd.c) by its neutral id, or NULL. */
lx_sys_fn *lx_sys_pidfd_call(uint32_t nr);

/** @brief Host descriptor to of a guest descriptor duplicated from pidfd host descriptor from refers to the same process. */
void lx_pidfd_dup(int from, int to);

/** @brief Duplicates guest descriptor fd to the lowest free one with close-on-exec set, keeping its kind, as pidfd_getfd installs it; callable from a handler lx_io_call runs: the new descriptor or -errno. */
int64_t lx_dup_cloexec(int fd);

/** @brief Forgets pidfd host descriptor h before it closes. */
void lx_pidfd_drop(int h);

/** @brief The handler of signalfd4 (sys_signalfd.c) by its neutral id, or NULL. */
lx_sys_fn *lx_sys_signalfd_call(uint32_t nr);

/** @brief Whether the process has a signalfd: waits that may cover one then look again every millisecond. */
bool lx_signalfd_active(void);

/** @brief Brings every signalfd's readiness up to date for the calling thread; waits call it before each look. */
void lx_signalfd_sync(void);
/**
 * @brief The O_NONBLOCK a signalfd keeps itself where the host pipe cannot
 * take it (Windows): 1 or 0 for such a signalfd's read end h, -1 for any
 * other descriptor. set 0 or 1 changes it (F_SETFL), -1 only reads it.
 */
int lx_signalfd_nonblock(int h, int set);
/** @brief Host descriptor to is a dup of signalfd read end from (dup, dup3, F_DUPFD): it reads the same signalfd. */
void lx_signalfd_dup(int from, int to);

/** @brief Before host descriptor h of a guest descriptor closes (under lx_big): frees its signalfd when no other guest descriptor holds that pipe. */
void lx_signalfd_drop(int h);

/** @brief read(2) of signalfd guest descriptor fd (host h): struct signalfd_siginfo records for the pending signals in its mask, waiting when there is none and the descriptor blocks. */
int64_t lx_signalfd_read(int fd, int h, uint64_t buf, uint64_t n);

/** @brief The handler of an AIO or I/O priority call of sys_aio.c by its neutral id, or NULL. */
lx_sys_fn *lx_sys_aio_call(uint32_t nr);

/** @brief The handler of a file system call of sys_fs.c by its neutral id, or NULL. */
lx_sys_fn *lx_sys_fs_call(uint32_t nr);


#endif
