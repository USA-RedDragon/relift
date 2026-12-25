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
    I386_linkat = 303,
    I386_symlinkat = 304,
    I386_eventfd = 323,
    I386_inotify_init1 = 332,
    I386_memfd_create = 356,
    I386_close_range = 436,
    I386_fchmodat2 = 452,
};

/** @brief The handler of a file system call of sys_fs.c by its neutral id, or NULL. */
lx_sys_fn *lx_sys_fs_call(uint32_t nr);


#endif
