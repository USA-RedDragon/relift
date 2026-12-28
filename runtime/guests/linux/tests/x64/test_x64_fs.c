/**
 * @file test_x64_fs.c
 * @brief The Linux layer's file system calls as an x86-64 guest reaches them:
 * the x86-64 numbers of the path calls without a directory argument (creat,
 * link, symlink, chown, lchown, mknod), the descriptor calls, the extended
 * attribute calls and the old forms of epoll_create, inotify_init and
 * eventfd. Each result is the one the Linux kernel gives in the same
 * situation (recorded with a native program on a Linux host).
 */
#include "abi_x64.h"
#include "arch.h"
#include "linux_priv.h"
#include "sys_fs.h"
#include "sys_proc.h"
#include "runner.h"
#include "x64.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(_WIN32)
#include "hostio.h"
#define getuid() hio_uid()
#define getgid() hio_gid()
#define lstat stat
#define S_ISLNK(m) 0
#endif

enum { IMG = 0x400000, VDSO = 0x404000, M = 0x401000 };

static const rl_linux_segment segments[] = {
    { IMG, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { IMG + L_PAGE, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static uint8_t image[2 * L_PAGE];
static const uint8_t image_id[32] = { 0 };
static const rl_linux_module modules[] = {
    {
        .name = "prog",
        .role = RL_LINUX_MAIN,
        .file = image,
        .file_size = sizeof image,
        .segments = segments,
        .segment_count = 2,
        .base = IMG,
        .span = 3 * L_PAGE,
        .entry = IMG + 0x100,
        .phdr = IMG + 0x40,
        .phent = 56,
        .phnum = 3,
    },
};
static rl_linux_program prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = modules,
    .module_count = 1,
    .code_lo = IMG,
    .code_hi = VDSO + 3 * L_PAGE,
    .stack_size = 0x800000,
    .hwcap = 0x178bfbff,
    .image_id = image_id,
    .vdso_base = VDSO,
};

static char *g_args[] = { "prog" };

/** @brief Starts the program with the host's working directory in a fresh scratch directory. */
static rl_ctx *boot(t_scoped_dir *dir)
{
    if (!t_scoped_dir_make(dir, "relift-x64fs-XXXXXX") || chdir(dir->path) != 0)
        return NULL;
    rl_x64_set_trampoline(1);
    memset(image, 0, sizeof image);
    rl_ctx *c = NULL;
    if (lx_start(&prog, 1, g_args, &c) != 0)
        return NULL;
    return c;
}

static uint8_t *at(uint64_t a) { return rl_mem_base() + a; }

static uint64_t rd64(uint64_t a)
{
    uint64_t v;
    memcpy(&v, at(a), 8);
    return v;
}

static uint64_t str(uint64_t a, const char *s)
{
    memcpy(at(a), s, strlen(s) + 1);
    return a;
}

static int64_t sys(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    rl_x64_regs r;
    rl_x64_regs_get(c, &r);
    r.r[RL_X64_RAX] = nr;
    r.r[RL_X64_RDI] = a0;
    r.r[RL_X64_RSI] = a1;
    r.r[RL_X64_RDX] = a2;
    r.r[RL_X64_R10] = a3;
    r.r[RL_X64_R8] = a4;
    r.r[RL_X64_R9] = a5;
    r.rip = IMG + 0x150;
    r.rflags = 0x246;
    rl_x64_regs_set(c, &r);
    int rc = rl_syscall(c, rl_mem_base());
    rl_x64_regs_get(c, &r);
    return rc == RL_PENDING ? INT64_MIN : (int64_t)r.r[RL_X64_RAX];
}

#define S0(c, nr) sys(c, nr, 0, 0, 0, 0, 0, 0)
#define S1(c, nr, a) sys(c, nr, (uint64_t)(a), 0, 0, 0, 0, 0)
#define S2(c, nr, a, b) sys(c, nr, (uint64_t)(a), (uint64_t)(b), 0, 0, 0, 0)
#define S3(c, nr, a, b, d) sys(c, nr, (uint64_t)(a), (uint64_t)(b), (uint64_t)(d), 0, 0, 0)
#define S4(c, nr, a, b, d, e) sys(c, nr, (uint64_t)(a), (uint64_t)(b), (uint64_t)(d), (uint64_t)(e), 0, 0)
#define S5(c, nr, a, b, d, e, f) sys(c, nr, (uint64_t)(a), (uint64_t)(b), (uint64_t)(d), (uint64_t)(e), (uint64_t)(f), 0)

static const uint64_t CWD = (uint64_t)(int64_t)L_AT_FDCWD;
static const uint64_t NONE = (uint64_t)-1;

TEST(x64_creat_link_and_symlink_resolve_against_the_working_directory)
{
#if defined(_WIN32)
    t_skip("relift makes no symbolic links on a Windows host (hio_symlink is EPERM there)");
    return;
#endif
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t fd = S2(c, X64_creat, str(M, "f"), 0644);
    CHECK(fd >= 3);
    CHECK_EQ(S3(c, X64_write, fd, str(M + 0x100, "abcdef"), 6), 6);
    CHECK_EQ(S3(c, X64_read, fd, M + 0x200, 6), -L_EBADF);
    CHECK_EQ(S2(c, X64_creat, str(M, "."), 0644), -L_EISDIR);
    CHECK_EQ(S2(c, X64_creat, str(M, "no/f"), 0644), -L_ENOENT);
    CHECK_EQ(S2(c, X64_link, str(M, "f"), str(M + 0x40, "g")), 0);
    CHECK_EQ(S2(c, X64_link, M, M + 0x40), -L_EEXIST);
    CHECK_EQ(S2(c, X64_link, str(M, "nofile"), str(M + 0x40, "h")), -L_ENOENT);
    CHECK_EQ(mkdir("dd", 0755), 0);
    CHECK_EQ(S2(c, X64_link, str(M, "dd"), str(M + 0x40, "h")), -L_EPERM);
    CHECK_EQ(S2(c, X64_symlink, str(M, "f"), str(M + 0x40, "s")), 0);
    CHECK_EQ(S2(c, X64_symlink, M, M + 0x40), -L_EEXIST);
    struct stat hs;
    CHECK_EQ(lstat("s", &hs), 0);
    CHECK(S_ISLNK(hs.st_mode));
    CHECK_EQ(stat("g", &hs), 0);
    CHECK_EQ(hs.st_size, 6);
    CHECK_EQ(hs.st_nlink, 2);
    CHECK_EQ(S5(c, X64_linkat, CWD, str(M, "f"), CWD, str(M + 0x40, "k"), 1), -L_EINVAL);
    CHECK_EQ(S5(c, X64_linkat, CWD, str(M, "f"), CWD, str(M + 0x40, "k"), 0), 0);
    CHECK_EQ(S3(c, X64_symlinkat, str(M, "f"), CWD, str(M + 0x40, "no/s")), -L_ENOENT);
    CHECK_EQ(S3(c, X64_symlinkat, str(M, "f"), CWD, str(M + 0x40, "s2")), 0);
}

TEST(x64_ownership_and_mode_calls_follow_the_kernel)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t fd = S2(c, X64_creat, str(M, "f"), 0600);
    CHECK(fd >= 3);
#if defined(_WIN32)
    CHECK_EQ(S2(c, X64_symlink, M, str(M + 0x40, "s")), -L_EPERM);
    CHECK_EQ(S2(c, X64_link, M, M + 0x40), 0);
#else
    CHECK_EQ(S2(c, X64_symlink, M, str(M + 0x40, "s")), 0);
#endif
    CHECK_EQ(S2(c, X64_fchmod, 999, 0600), -L_EBADF);
    CHECK_EQ(S2(c, X64_fchmod, fd, 0640), 0);
    struct stat hs;
    CHECK_EQ(stat("f", &hs), 0);
#if defined(_WIN32)
    CHECK(hs.st_mode & 0200);
    CHECK_EQ(S2(c, X64_fchmod, fd, 0440), 0);
    CHECK_EQ(stat("f", &hs), 0);
    CHECK(!(hs.st_mode & 0200));
    CHECK_EQ(S2(c, X64_fchmod, fd, 0640), 0);
#else
    CHECK_EQ(hs.st_mode & 0777, 0640);
#endif
    CHECK_EQ(S3(c, X64_chown, str(M + 0x80, "nofile"), NONE, NONE), -L_ENOENT);
    CHECK_EQ(S3(c, X64_chown, M, NONE, NONE), 0);
    CHECK_EQ(S3(c, X64_lchown, M + 0x40, NONE, NONE), 0);
    CHECK_EQ(S3(c, X64_fchown, 999, NONE, NONE), -L_EBADF);
    CHECK_EQ(S3(c, X64_fchown, fd, NONE, NONE), 0);
    CHECK_EQ(S5(c, X64_fchownat, CWD, M, NONE, NONE, 1), -L_EINVAL);
    CHECK_EQ(S5(c, X64_fchownat, CWD, M, NONE, NONE, 0), 0);
    CHECK_EQ(S4(c, X64_fchmodat2, CWD, M, 0600, 1), -L_EINVAL);
    CHECK_EQ(S4(c, X64_fchmodat2, CWD, M, 0600, 0), 0);
}

TEST(x64_mknod_makes_fifos_and_files_and_refuses_devices_and_unknown_types)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
#if defined(_WIN32)
    CHECK_EQ(S3(c, X64_mknod, str(M, "p"), L_S_IFIFO | 0600, 0), -L_EPERM);
    CHECK_EQ(S3(c, X64_mknod, str(M, "r"), 0600, 0), 0);
    CHECK_EQ(S3(c, X64_mknod, M, L_S_IFIFO | 0600, 0), -L_EEXIST);
    CHECK_EQ(S3(c, X64_mknod, str(M, "c"), L_S_IFCHR | 0600, 0x103), -L_EPERM);
    CHECK_EQ(S3(c, X64_mknod, str(M, "b2"), 0170000 | 0600, 0), -L_EINVAL);
    CHECK_EQ(S4(c, X64_mknodat, CWD, str(M, "p2"), L_S_IFIFO | 0600, 0), -L_EPERM);
    struct stat ws;
    CHECK_EQ(stat("r", &ws), 0);
    CHECK(S_ISREG(ws.st_mode));
    CHECK(stat("p", &ws) != 0);
    return;
#endif
    CHECK_EQ(S3(c, X64_mknod, str(M, "p"), L_S_IFIFO | 0600, 0), 0);
    CHECK_EQ(S3(c, X64_mknod, M, L_S_IFIFO | 0600, 0), -L_EEXIST);
    CHECK_EQ(S3(c, X64_mknod, str(M, "c"), L_S_IFCHR | 0600, 0x103), -L_EPERM);
    CHECK_EQ(S3(c, X64_mknod, str(M, "dir"), L_S_IFDIR | 0700, 0), -L_EPERM);
    CHECK_EQ(S3(c, X64_mknod, str(M, "b2"), 0170000 | 0600, 0), -L_EINVAL);
    CHECK_EQ(S3(c, X64_mknod, str(M, "r"), 0600, 0), 0);
    CHECK_EQ(S4(c, X64_mknodat, CWD, str(M, "p2"), L_S_IFIFO | 0600, 0), 0);
    struct stat hs;
    CHECK_EQ(stat("p", &hs), 0);
    CHECK(S_ISFIFO(hs.st_mode));
    CHECK_EQ(stat("r", &hs), 0);
    CHECK(S_ISREG(hs.st_mode));
    CHECK_EQ(stat("p2", &hs), 0);
    CHECK(S_ISFIFO(hs.st_mode));
}

TEST(x64_statfs_fstatfs_and_sendfile)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    CHECK_EQ(S2(c, X64_statfs, str(M, "nofile"), M + 0x100), -L_ENOENT);
    memset(at(M + 0x100), 0xee, 120);
    CHECK_EQ(S2(c, X64_statfs, str(M, "."), M + 0x100), 0);
    CHECK(rd64(M + 0x108) > 0);
    CHECK_EQ(S2(c, X64_fstatfs, 999, M + 0x200), -L_EBADF);
    int64_t fd = sys(c, X64_open, str(M, "f"), L_O_CREAT | L_O_RDWR, 0600, 0, 0, 0);
    CHECK(fd >= 3);
    CHECK_EQ(S2(c, X64_fstatfs, fd, M + 0x200), 0);
    CHECK_EQ(rd64(M + 0x200), rd64(M + 0x100));
    CHECK_EQ(S3(c, X64_write, fd, str(M + 0x300, "abcdef"), 6), 6);
    CHECK_EQ(S1(c, X64_pipe, M + 0x400), 0);
    int32_t pp[2];
    memcpy(pp, at(M + 0x400), 8);
    uint64_t off = 2;
    memcpy(at(M + 0x410), &off, 8);
    CHECK_EQ(S4(c, X64_sendfile, pp[1], fd, M + 0x410, 10), 4);
    CHECK_EQ(rd64(M + 0x410), 6);
    CHECK_EQ(S4(c, X64_sendfile, pp[1], 999, M + 0x410, 10), -L_EBADF);
    off = (uint64_t)-1;
    memcpy(at(M + 0x410), &off, 8);
    CHECK_EQ(S4(c, X64_sendfile, pp[1], fd, M + 0x410, 10), -L_EINVAL);
    CHECK_EQ(S3(c, X64_read, pp[0], M + 0x500, 16), 4);
    CHECK(memcmp(at(M + 0x500), "cdef", 4) == 0);
}

TEST(x64_extended_attribute_calls_reach_the_shared_handlers)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t fd = S2(c, X64_creat, str(M, "f"), 0600);
    CHECK(fd >= 3);
    str(M + 0x40, "user.relift");
    str(M + 0x80, "nofile");
    CHECK_EQ(S4(c, X64_getxattr, M + 0x80, M + 0x40, M + 0x100, 10), -L_ENOENT);
    CHECK_EQ(S4(c, X64_lgetxattr, M + 0x80, M + 0x40, M + 0x100, 10), -L_ENOENT);
    CHECK_EQ(S4(c, X64_fgetxattr, 999, M + 0x40, M + 0x100, 10), -L_EBADF);
    CHECK_EQ(S3(c, X64_listxattr, M + 0x80, M + 0x100, 10), -L_ENOENT);
    CHECK_EQ(S3(c, X64_llistxattr, M + 0x80, M + 0x100, 10), -L_ENOENT);
    CHECK_EQ(S3(c, X64_flistxattr, 999, M + 0x100, 10), -L_EBADF);
    CHECK_EQ(S2(c, X64_removexattr, M + 0x80, M + 0x40), -L_ENOENT);
    CHECK_EQ(S2(c, X64_lremovexattr, M + 0x80, M + 0x40), -L_ENOENT);
    CHECK_EQ(S2(c, X64_fremovexattr, 999, M + 0x40), -L_EBADF);
    CHECK_EQ(S5(c, X64_setxattr, M + 0x80, M + 0x40, str(M + 0xc0, "v"), 1, 0), -L_ENOENT);
    CHECK_EQ(S5(c, X64_lsetxattr, M + 0x80, M + 0x40, M + 0xc0, 1, 0), -L_ENOENT);
    CHECK_EQ(S5(c, X64_fsetxattr, 999, M + 0x40, M + 0xc0, 1, 0), -L_EBADF);
    int64_t sr = S5(c, X64_fsetxattr, fd, M + 0x40, M + 0xc0, 1, 0);
    if (sr == -L_ENOTSUP) {
        t_note("the scratch file system has no user extended attributes");
        return;
    }
    CHECK_EQ(sr, 0);
    CHECK_EQ(S4(c, X64_getxattr, M, M + 0x40, M + 0x100, 10), 1);
    CHECK_EQ(S4(c, X64_fgetxattr, fd, M + 0x40, 0, 0), 1);
    CHECK_EQ(S4(c, X64_lgetxattr, M, str(M + 0x180, "user.none"), M + 0x100, 10), -L_ENODATA);
    CHECK(S3(c, X64_flistxattr, fd, M + 0x200, 256) >= 12);
    CHECK_EQ(S2(c, X64_fremovexattr, fd, M + 0x40), 0);
    CHECK_EQ(S5(c, X64_lsetxattr, M, M + 0x40, M + 0xc0, 1, 0), 0);
    CHECK_EQ(S5(c, X64_setxattr, M, M + 0x40, M + 0xc0, 1, 1), -L_EEXIST);
    CHECK_EQ(S2(c, X64_removexattr, M, M + 0x40), 0);
    CHECK_EQ(S2(c, X64_lremovexattr, M, M + 0x40), -L_ENODATA);
}

TEST(x64_old_forms_of_epoll_create_inotify_init_and_eventfd)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    CHECK_EQ(S1(c, X64_epoll_create, 0), -L_EINVAL);
    CHECK_EQ(S1(c, X64_epoll_create, -1), -L_EINVAL);
    int64_t ep = S1(c, X64_epoll_create, 1);
    CHECK(ep >= 3);
    CHECK_EQ(S3(c, X64_fcntl, ep, L_F_GETFD, 0), 0);
    int64_t e = S1(c, X64_eventfd, 3);
    int64_t in = S0(c, X64_inotify_init);
#if defined(__linux__)
    CHECK(e >= 3);
    CHECK_EQ(S3(c, X64_fcntl, e, L_F_GETFL, 0) & (L_O_ACCMODE | L_O_NONBLOCK), 2);
    CHECK_EQ(S3(c, X64_read, e, M, 8), 8);
    CHECK_EQ(rd64(M), 3);
    CHECK(in >= 3);
    CHECK_EQ(S3(c, X64_fcntl, in, L_F_GETFD, 0), 0);
#else
    CHECK_EQ(e, -L_ENOSYS);
    CHECK_EQ(in, -L_ENOSYS);
#endif
    int64_t mf = S2(c, X64_memfd_create, str(M, "m"), 0);
    CHECK(mf >= 3);
    CHECK_EQ(S2(c, X64_memfd_create, M, 0x100000), -L_EINVAL);
    CHECK_EQ(S3(c, X64_close_range, 5, 4, 0), -L_EINVAL);
    CHECK_EQ(S3(c, X64_close_range, 5, 6, 1u << 9), -L_EINVAL);
    CHECK_EQ(S3(c, X64_close_range, mf, mf, 0), 0);
    CHECK_EQ(S1(c, X64_close, mf), -L_EBADF);
}

TEST(x64_futimesat_sets_times_relative_to_a_directory_and_checks_its_timevals)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    CHECK_EQ(mkdir("dd", 0755), 0);
    close(open("dd/f", O_CREAT | O_WRONLY, 0644));
    int64_t dd = sys(c, X64_open, str(M, "dd"), L_O_RDONLY | L_O_DIRECTORY, 0, 0, 0, 0);
    CHECK(dd >= 3);
    int64_t tv[4] = { 1000000000, 250000, 1100000000, 500000 };
    memcpy(at(M + 0x100), tv, sizeof tv);
    CHECK_EQ(S3(c, X64_futimesat, dd, str(M + 0x40, "f"), M + 0x100), 0);
    struct stat hs;
    CHECK_EQ(stat("dd/f", &hs), 0);
    CHECK_EQ((int64_t)hs.st_mtime, 1100000000);
    CHECK_EQ((int64_t)hs.st_atime, 1000000000);
    CHECK_EQ(S3(c, X64_futimesat, CWD, str(M + 0x40, "dd/f"), 0), 0);
    CHECK_EQ(stat("dd/f", &hs), 0);
    CHECK((int64_t)hs.st_mtime > 1100000000);
    tv[1] = 1000000;
    memcpy(at(M + 0x100), tv, sizeof tv);
    CHECK_EQ(S3(c, X64_futimesat, dd, M + 0x40, M + 0x100), -L_EINVAL);
    tv[1] = -1;
    memcpy(at(M + 0x100), tv, sizeof tv);
    CHECK_EQ(S3(c, X64_futimesat, dd, M + 0x40, M + 0x100), -L_EINVAL);
    CHECK_EQ(S3(c, X64_futimesat, dd, M + 0x40, 8), -L_EFAULT);
    CHECK_EQ(S3(c, X64_futimesat, 999, M + 0x40, 0), -L_EBADF);
    CHECK_EQ(S3(c, X64_futimesat, dd, str(M + 0x80, "none"), 0), -L_ENOENT);
    int64_t f = sys(c, X64_open, str(M + 0xc0, "dd/f"), L_O_RDWR, 0, 0, 0, 0);
    CHECK(f >= 3);
    tv[0] = 1200000000;
    tv[1] = 0;
    tv[2] = 1300000000;
    tv[3] = 0;
    memcpy(at(M + 0x100), tv, sizeof tv);
    CHECK_EQ(S3(c, X64_futimesat, f, 0, M + 0x100), 0);
    CHECK_EQ(stat("dd/f", &hs), 0);
    CHECK_EQ((int64_t)hs.st_mtime, 1300000000);
    CHECK_EQ(S3(c, X64_futimesat, 999, 0, 0), -L_EBADF);
    CHECK_EQ(S3(c, X64_futimesat, 999, M + 0x40, 8), -L_EFAULT);
    int64_t ts[4] = { 1400000000, 0, 1500000000, 0 };
    memcpy(at(M + 0x200), ts, sizeof ts);
    CHECK_EQ(S4(c, X64_utimensat, f, 0, M + 0x200, 0), 0);
    CHECK_EQ(stat("dd/f", &hs), 0);
    CHECK_EQ((int64_t)hs.st_mtime, 1500000000);
}

TEST(x64_truncate_sync_fallocate_renameat2_and_faccessat2_reach_the_shared_handlers)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t fd = S2(c, X64_creat, str(M, "f"), 0644);
    CHECK(fd >= 3);
    struct stat hs;
    CHECK_EQ(S2(c, X64_truncate, M, 7), 0);
    CHECK_EQ(stat("f", &hs), 0);
    CHECK_EQ(hs.st_size, 7);
    CHECK_EQ(S2(c, X64_truncate, M, -1), -L_EINVAL);
    CHECK_EQ(S4(c, X64_sync_file_range, fd, 0, 10, 8), -L_EINVAL);
    CHECK_EQ(S4(c, X64_sync_file_range, fd, 0, 10, 2), 0);
    CHECK_EQ(S4(c, X64_fallocate, fd, 0, 0, 50), 0);
    CHECK_EQ(stat("f", &hs), 0);
    CHECK_EQ(hs.st_size, 50);
    CHECK_EQ(S0(c, X64_sync), 0);
    CHECK_EQ(S1(c, X64_syncfs, fd), 0);
    CHECK_EQ(S1(c, X64_fchdir, fd), -L_ENOTDIR);
    CHECK_EQ(S1(c, X64_chroot, M), -L_ENOTDIR);
    CHECK_EQ(S5(c, X64_renameat2, CWD, M, CWD, str(M + 0x40, "g"), 1), 0);
    CHECK_EQ(S4(c, X64_faccessat2, CWD, M + 0x40, 4, 0x200), 0);
    CHECK_EQ(S4(c, X64_faccessat2, CWD, M, 4, 0), -L_ENOENT);
}

TEST(x64_getdents_select_ustat_and_setfsuid)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    CHECK_EQ(mkdir("dd", 0755), 0);
    close(open("dd/a", O_CREAT | O_WRONLY, 0644));
    int64_t f = S2(c, X64_creat, str(M, "f"), 0644);
    int64_t dd = sys(c, X64_open, str(M, "dd"), L_O_RDONLY | L_O_DIRECTORY, 0, 0, 0, 0);
    CHECK(f >= 3 && dd >= 3);
    CHECK_EQ(S3(c, X64_getdents, f, M + 0x100, 512), -L_ENOTDIR);
    CHECK_EQ(S3(c, X64_getdents, 999, M + 0x100, 512), -L_EBADF);
    CHECK_EQ(S3(c, X64_getdents, dd, M + 0x100, 8), -L_EINVAL);
    int64_t n = S3(c, X64_getdents, dd, M + 0x100, 512);
    CHECK_EQ(n, 72);
    int names = 0;
    for (int64_t p = 0; p < n;) {
        uint16_t rl;
        memcpy(&rl, at(M + 0x100 + (uint64_t)p + 16), 2);
        const char *name = (const char *)at(M + 0x100 + (uint64_t)p + 18);
        uint8_t type = *at(M + 0x100 + (uint64_t)p + rl - 1);
        CHECK_EQ(rl, 24);
        if (rl == 0)
            break;
        if (strcmp(name, "a") == 0) {
            CHECK_EQ(type, 8);
            names++;
        } else {
            CHECK_EQ(type, 4);
        }
        p += rl;
    }
    CHECK_EQ(names, 1);
    CHECK_EQ(S3(c, X64_getdents, dd, M + 0x100, 512), 0);
    CHECK_EQ(S3(c, X64_lseek, dd, 0, 0), 0);
    CHECK_EQ(S3(c, X64_getdents64, dd, M + 0x100, 512), 72);
    CHECK_EQ(S1(c, X64_pipe, M + 0x400), 0);
    int32_t pp[2];
    memcpy(pp, at(M + 0x400), 8);
    uint64_t rs = 1ull << pp[0];
    int64_t tv[2] = { 0, 0 };
    memcpy(at(M + 0x410), &rs, 8);
    memcpy(at(M + 0x420), tv, 16);
    CHECK_EQ(S5(c, X64_select, pp[0] + 1, M + 0x410, 0, 0, M + 0x420), 0);
    CHECK_EQ(rd64(M + 0x410), 0);
    CHECK_EQ(S3(c, X64_write, pp[1], str(M + 0x500, "x"), 1), 1);
    memcpy(at(M + 0x410), &rs, 8);
    CHECK_EQ(S5(c, X64_select, pp[0] + 1, M + 0x410, 0, 0, M + 0x420), 1);
    CHECK_EQ(rd64(M + 0x410), rs);
    CHECK_EQ(S5(c, X64_select, -1, 0, 0, 0, M + 0x420), -L_EINVAL);
    tv[1] = 10000;
    memcpy(at(M + 0x420), tv, 16);
    CHECK_EQ(S5(c, X64_select, 0, 0, 0, 0, M + 0x420), 0);
    CHECK_EQ(rd64(M + 0x420), 0);
    CHECK_EQ(rd64(M + 0x428), 0);
    tv[1] = -1;
    memcpy(at(M + 0x420), tv, 16);
    CHECK_EQ(S5(c, X64_select, 0, 0, 0, 0, M + 0x420), -L_EINVAL);
    CHECK_EQ(S1(c, X64_setfsuid, -1), (int64_t)getuid());
    CHECK_EQ(S1(c, X64_setfsgid, -1), (int64_t)getgid());
    CHECK_EQ(S1(c, X64_setfsuid, getuid()), (int64_t)getuid());
    CHECK_EQ(S2(c, X64_ustat, 0, M + 0x600), -L_EINVAL);
#if defined(__linux__) || defined(__APPLE__)
#if defined(__linux__)
    struct stat proc_stat;
    CHECK_EQ(stat("/proc", &proc_stat), 0);
    uint32_t dev = (uint32_t)proc_stat.st_dev;
#else
    CHECK_EQ(sys(c, X64_stat, str(M, "f"), M + 0x700, 0, 0, 0, 0), 0);
    uint32_t dev = (uint32_t)rd64(M + 0x700);
#endif
    memset(at(M + 0x600), 0xee, 32);
    CHECK_EQ(S2(c, X64_ustat, dev, M + 0x600), 0);
    CHECK_EQ(*at(M + 0x610), 0);
#endif
}

TEST(x64_preadv_family_and_openat2_take_the_x86_open_flags)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t f = S2(c, X64_creat, str(M, "f"), 0644);
    CHECK_EQ(S3(c, X64_write, f, str(M + 0x40, "0123456789"), 10), 10);
    uint64_t v[4] = { M + 0x100, 3, M + 0x200, 4 };
    memcpy(at(M + 0x80), v, sizeof v);
    int64_t r = sys(c, X64_open, M, L_O_RDONLY, 0, 0, 0, 0);
    CHECK_EQ(sys(c, X64_preadv, r, M + 0x80, 2, 2, 0, 0), 7);
    CHECK(memcmp(at(M + 0x200), "5678", 4) == 0);
    CHECK_EQ(sys(c, X64_preadv2, r, M + 0x80, 2, (uint64_t)-1, (uint64_t)-1, 0), 7);
    CHECK_EQ(sys(c, X64_preadv2, r, M + 0x80, 2, 0, 0, 0x200), -L_ENOTSUP);
    CHECK_EQ(sys(c, X64_pwritev, r, M + 0x80, 1, 0, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, X64_pwritev2, f, M + 0x80, 1, 0, 0, 0), 3);
    CHECK_EQ(mkdir("dd", 0755), 0);
    uint64_t how[3] = { X64_O_DIRECTORY, 0, 0 };
    memcpy(at(M + 0x300), how, sizeof how);
    CHECK(S4(c, X64_openat2, CWD, str(M + 0x400, "dd"), M + 0x300, 24) >= 3);
    CHECK_EQ(S4(c, X64_openat2, CWD, str(M + 0x400, "f"), M + 0x300, 24), -L_ENOTDIR);
}

TEST(x64_splice_tee_vmsplice_and_copy_file_range_reach_the_shared_handlers)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t f = S2(c, X64_creat, str(M, "f"), 0644);
    CHECK_EQ(S3(c, X64_write, f, str(M + 0x40, "0123456789"), 10), 10);
    int64_t r = sys(c, X64_open, M, L_O_RDONLY, 0, 0, 0, 0);
    CHECK_EQ(S1(c, X64_pipe, M + 0x80), 0);
    CHECK_EQ(S1(c, X64_pipe, M + 0x88), 0);
    int32_t p[4];
    memcpy(p, at(M + 0x80), 16);
    CHECK_EQ(sys(c, X64_splice, r, 0, p[1], 0, 4, 0), 4);
    CHECK_EQ(S4(c, X64_tee, p[0], p[3], 2, 0), 2);
    CHECK_EQ(S3(c, X64_read, p[2], M + 0x100, 8), 2);
    CHECK_EQ(S3(c, X64_read, p[0], M + 0x100, 8), 4);
    uint64_t v[2] = { M + 0x40, 3 };
    memcpy(at(M + 0x200), v, 16);
    CHECK_EQ(S4(c, X64_vmsplice, p[1], M + 0x200, 1, 0), 3);
    int64_t g = S2(c, X64_creat, str(M + 0x300, "g"), 0644);
    CHECK_EQ(sys(c, X64_copy_file_range, r, 0, g, 0, 100, 0), 6);
    CHECK_EQ(sys(c, X64_copy_file_range, r, 0, g, 0, 4, 1), -L_EINVAL);
}

TEST(x64_epoll_pwait2_reads_packed_events_with_a_timespec)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t ep = S1(c, X64_epoll_create1, 0);
    CHECK(ep >= 3);
    CHECK_EQ(S1(c, X64_pipe, M), 0);
    int32_t p[2];
    memcpy(p, at(M), 8);
    uint8_t ev[12] = { 1, 0, 0, 0, 55, 0, 0, 0, 0, 0, 0, 0 };
    memcpy(at(M + 0x40), ev, 12);
    CHECK_EQ(S4(c, X64_epoll_ctl, ep, 1, p[0], M + 0x40), 0);
    CHECK_EQ(S3(c, X64_write, p[1], str(M + 0x80, "x"), 1), 1);
    int64_t ts[2] = { 1, 0 };
    memcpy(at(M + 0xc0), ts, 16);
    CHECK_EQ(sys(c, X64_epoll_pwait2, ep, M + 0x100, 4, M + 0xc0, 0, 8), 1);
    CHECK_EQ(rd64(M + 0x104), 55);
}

TEST(x64_aio_and_ioprio_reach_the_shared_handlers)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    memset(at(M), 0, 8);
    CHECK_EQ(S2(c, X64_io_setup, 2, M), 0);
    uint64_t ctx = rd64(M);
    CHECK(ctx != 0);
    CHECK_EQ(S3(c, X64_io_submit, ctx, 0, M + 0x40), 0);
    CHECK_EQ(sys(c, X64_io_getevents, ctx, 0, 1, M + 0x80, 0, 0), 0);
    CHECK_EQ(S3(c, X64_io_cancel, ctx, M + 0x40, M + 0x80), -L_EINVAL);
    CHECK_EQ(S1(c, X64_io_destroy, ctx), 0);
    CHECK_EQ(sys(c, X64_io_pgetevents, ctx, 0, 1, M + 0x80, 0, 0), -L_EINVAL);
    CHECK_EQ(S3(c, X64_ioprio_set, 1, 0, (2 << 13) | 3), 0);
    CHECK_EQ(S2(c, X64_ioprio_get, 1, 0), (2 << 13) | 3);
}

TEST(x64_signalfd_and_signalfd4_make_a_signalfd)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    uint64_t usr1 = 1ull << 9;
    memcpy(at(M), &usr1, 8);
    CHECK_EQ(S4(c, X64_rt_sigprocmask, 0, M, 0, 8), 0);
    int64_t s = S3(c, X64_signalfd, (uint64_t)-1, M, 8);
    CHECK(s >= 3);
    int64_t s4 = S4(c, X64_signalfd4, (uint64_t)-1, M, 8, L_O_NONBLOCK);
    CHECK(s4 >= 3);
    CHECK_EQ(S3(c, X64_read, s4, M + 0x100, 128), -L_EAGAIN);
    lx_signal_raise(10, 0);
    CHECK_EQ(S3(c, X64_read, s, M + 0x100, 128), 128);
    uint32_t signo;
    memcpy(&signo, at(M + 0x100), 4);
    CHECK_EQ(signo, 10);
}

TEST(x64_pidfd_open_and_getfd_reach_the_shared_handlers)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t me = S0(c, X64_getpid);
    int64_t pf = S2(c, X64_pidfd_open, me, 0);
    CHECK(pf >= 3);
    CHECK_EQ(lx_pidfd_pid((int)pf), me);
    CHECK_EQ(S3(c, X64_pidfd_getfd, pf, 1, 1), -L_EINVAL);
    CHECK(S3(c, X64_pidfd_getfd, pf, 1, 0) >= 3);
}

TEST(x64_mount_family_and_sysfs_reach_the_shared_handlers)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    CHECK_EQ(S2(c, X64_umount2, str(M, "nodir"), 0), -L_ENOENT);
    CHECK_EQ(S2(c, X64_umount2, str(M, "nodir"), 0x100), -L_EINVAL);
    CHECK_EQ(sys(c, X64_mount, str(M + 0x40, "none"), str(M, "nodir"), str(M + 0x60, "tmpfs"), 0, 0, 0), -L_ENOENT);
    CHECK_EQ(S2(c, X64_pivot_root, 8, 8), -L_EFAULT);
    CHECK_EQ(S2(c, X64_swapon, str(M, "x"), 0x40000000), -L_EINVAL);
    CHECK_EQ(S3(c, X64_fsmount, 0, 4, 0), -L_EINVAL);
    CHECK_EQ(sys(c, X64_fsconfig, (uint64_t)-1, 6, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, X64_mount_setattr, (uint64_t)-100, str(M, "."), 1, M + 0x100, 32, 0), -L_EINVAL);
    CHECK(S3(c, X64_sysfs, 3, 0, 0) >= 3);
    CHECK_EQ(S3(c, X64_sysfs, 9, 0, 0), -L_EINVAL);
}

TEST(x64_newer_at_calls_reach_the_shared_handlers)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    CHECK_EQ(sys(c, X64_setxattrat, (uint64_t)-100, str(M, "f"), 2, str(M + 0x20, "user.a"), M + 0x100, 16), -L_EINVAL);
    CHECK_EQ(sys(c, X64_getxattrat, (uint64_t)-100, str(M, "f"), 0, str(M + 0x20, "user.a"), M + 0x100, 8), -L_EINVAL);
    CHECK_EQ(sys(c, X64_listxattrat, (uint64_t)-100, str(M, "f"), 2, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(S4(c, X64_removexattrat, (uint64_t)-100, str(M, "f"), 2, str(M + 0x20, "user.a")), -L_EINVAL);
    CHECK_EQ(sys(c, X64_file_getattr, (uint64_t)-100, str(M, "f"), M + 0x100, 8, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, X64_file_setattr, (uint64_t)-100, str(M, "f"), M + 0x100, 8192, 0, 0), -L_E2BIG);
    CHECK_EQ(sys(c, X64_name_to_handle_at, (uint64_t)-100, str(M, "f"), M + 0x100, M + 0x200, 4, 0), -L_EINVAL);
    CHECK_EQ(S3(c, X64_open_by_handle_at, 999, M + 0x100, 0), -L_EBADF);
    CHECK_EQ(S3(c, X64_open_tree, (uint64_t)-100, str(M, "nofile"), 0), -L_ENOENT);
    CHECK_EQ(sys(c, X64_open_tree_attr, (uint64_t)-100, str(M, "f"), 4, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(S4(c, X64_statmount, M + 0x300, M + 0x400, 0x1000, 1), -L_EINVAL);
    CHECK_EQ(S4(c, X64_listmount, M + 0x300, M + 0x400, 8, 4), -L_EINVAL);
}

TEST(x64_file_handle_header_bytes_are_unchanged)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint64_t path = str(M, "handle"), h = M + 0x100, mnt = M + 0x200;
    int64_t fd = S4(c, X64_openat, CWD, path, L_O_CREAT | L_O_RDWR, 0600);
    CHECK(fd >= 0);
    memset(at(h), 0x5a, 25);
    memset(at(h), 0, 4);
    CHECK_EQ(S5(c, X64_name_to_handle_at, CWD, path, h, mnt, 0), -L_EOVERFLOW);
    const uint8_t small[] = { 16, 0, 0, 0, 0x5a, 0x5a, 0x5a, 0x5a };
    CHECK(memcmp(at(h), small, sizeof small) == 0);
    CHECK_EQ(S5(c, X64_name_to_handle_at, CWD, path, h, mnt, 0), 0);
    const uint8_t full[] = { 16, 0, 0, 0, 0x72, 0, 0, 0 };
    CHECK(memcmp(at(h), full, sizeof full) == 0);
    CHECK_EQ(at(h + 24)[0], 0x5a);
    CHECK_EQ(S1(c, X64_close, fd), 0);
}

static int64_t reopen_fixture(rl_ctx *c, const char *path)
{
    const uint32_t bytes = 128, ids[3] = { 0, 0, 0 };
    lx_cred_seed(ids, ids, NULL, 0, true);
    memcpy(at(M + 0x100), &bytes, sizeof bytes);
    return S5(c, X64_name_to_handle_at, CWD, str(M, path), M + 0x100, M + 0x200, 0);
}

static bool make_handle_file(const char *path, char value)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0)
        return false;
    bool ok = write(fd, &value, 1) == 1;
    return close(fd) == 0 && ok;
}

TEST(x64_file_handle_read_only_truncation_preserves_access_mode)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    CHECK(make_handle_file("named", 'a'));
    CHECK_EQ(reopen_fixture(c, "named"), 0);
    int64_t fd = S3(c, X64_open_by_handle_at, CWD, M + 0x100, L_O_RDONLY | L_O_TRUNC);
    CHECK(fd >= 0);
    CHECK_EQ(S3(c, X64_read, fd, M + 0x300, 1), 0);
    CHECK_EQ(S3(c, X64_write, fd, M + 0x300, 1), -L_EBADF);
    CHECK_EQ(S1(c, X64_close, fd), 0);
}

#if defined(__linux__)
TEST(x64_file_handle_truncation_matches_native_write_access)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const char *names[] = { "read", "both", "denied-read", "denied-both" };
    for (unsigned i = 0; i < 4; ++i) {
        const char *name = names[i];
        CHECK(make_handle_file(name, 'x'));
        CHECK_EQ(reopen_fixture(c, name), 0);
        if (i >= 2)
            CHECK_EQ(chmod(name, 0400), 0);
        int native = open(name, O_TRUNC | (i & 1 ? O_RDWR : O_RDONLY));
        if (native >= 0) {
            CHECK_EQ(close(native), 0);
            int writer = open(name, O_WRONLY);
            CHECK(writer >= 0);
            CHECK_EQ(write(writer, "x", 1), 1);
            CHECK_EQ(close(writer), 0);
        } else {
            CHECK_EQ(errno, EACCES);
        }
        int64_t fd = S3(c, X64_open_by_handle_at, CWD, M + 0x100, L_O_TRUNC | (i & 1 ? L_O_RDWR : L_O_RDONLY));
        if (native < 0) {
            CHECK_EQ(fd, -L_EACCES);
            fd = S3(c, X64_open_by_handle_at, CWD, M + 0x100, L_O_RDONLY);
        }
        CHECK(fd >= 0);
        CHECK_EQ(S3(c, X64_read, fd, M + 0x300, 1), native < 0 ? 1 : 0);
        CHECK_EQ(S1(c, X64_close, fd), 0);
    }
}
#endif

TEST(x64_file_handle_reopen_rejects_replacement_and_rename)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    CHECK(make_handle_file("named", 'a'));
    CHECK_EQ(reopen_fixture(c, "named"), 0);
    int64_t fd = S3(c, X64_open_by_handle_at, CWD, M + 0x100, L_O_RDONLY);
    CHECK(fd >= 0);
    CHECK_EQ(S1(c, X64_close, fd), 0);
    CHECK_EQ(rename("named", "renamed"), 0);
    CHECK_EQ(S3(c, X64_open_by_handle_at, CWD, M + 0x100, L_O_RDONLY), -116);
    CHECK(make_handle_file("named", 'b'));
    CHECK_EQ(S3(c, X64_open_by_handle_at, CWD, M + 0x100, L_O_WRONLY | L_O_TRUNC), -116);
    CHECK_EQ(S3(c, X64_open_by_handle_at, CWD, M + 0x100, L_O_RDONLY | L_O_TRUNC), -116);
    fd = S4(c, X64_openat, CWD, str(M, "named"), L_O_RDONLY, 0);
    CHECK(fd >= 0);
    CHECK_EQ(S3(c, X64_read, fd, M + 0x300, 1), 1);
    CHECK_EQ(*at(M + 0x300), 'b');
    CHECK_EQ(S1(c, X64_close, fd), 0);
}

#if !defined(_WIN32)
TEST(x64_file_handle_reopen_uses_the_current_guest_root)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    CHECK_EQ(mkdir("root-a", 0700), 0);
    CHECK_EQ(mkdir("root-b", 0700), 0);
    CHECK(make_handle_file("root-a/named", 'a'));
    CHECK(make_handle_file("root-b/named", 'b'));
    char first[4096], second[4096];
    CHECK((size_t)snprintf(first, sizeof first, "%s/root-a", d.path) < sizeof first);
    CHECK((size_t)snprintf(second, sizeof second, "%s/root-b", d.path) < sizeof second);
    char *saved = lx.root;
    size_t saved_len = lx.root_len;
    lx.root = first;
    lx.root_len = strlen(first);
    int64_t made = reopen_fixture(c, "/named");
    lx.root = second;
    lx.root_len = strlen(second);
    int64_t opened = S3(c, X64_open_by_handle_at, CWD, M + 0x100, L_O_RDONLY);
    lx.root = saved;
    lx.root_len = saved_len;
    if (opened >= 0)
        CHECK_EQ(S1(c, X64_close, opened), 0);
    CHECK_EQ(made, 0);
    CHECK_EQ(opened, -116);
}
#endif

TEST(x64_last_file_system_calls_reach_the_shared_handlers)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    CHECK_EQ(S1(c, X64_userfaultfd, 0), -L_ENOSYS);
    CHECK_EQ(S1(c, X64_memfd_secret, 0), -L_ENOSYS);
    CHECK_EQ(S2(c, X64_io_uring_setup, 4, M), -L_ENOSYS);
    CHECK_EQ(sys(c, X64_io_uring_enter, 999, 0, 0, 0, 0, 0), -L_ENOSYS);
    CHECK_EQ(S4(c, X64_io_uring_register, 999, 0, 0, 0), -L_ENOSYS);
    CHECK_EQ(S3(c, X64_landlock_create_ruleset, 0, 0, 1), -L_ENOTSUP);
    CHECK_EQ(sys(c, X64_kexec_file_load, (uint64_t)-1, (uint64_t)-1, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, X64_perf_event_open, M, 0, (uint64_t)-1, (uint64_t)-1, 0x100, 0), -L_EINVAL);
    CHECK_EQ(sys(c, X64_process_vm_readv, S0(c, X64_getpid), M, 1, M, 1, 1), -L_EINVAL);
    CHECK_EQ(sys(c, X64_process_vm_writev, 999999, M, 0, M, 0, 0), 0);
    CHECK_EQ(S2(c, X64_fanotify_init, 0x4 | 0x200, 0), -L_EPERM);
    CHECK_EQ(sys(c, X64_fanotify_mark, 999, 0x80000000u, 0x100, (uint64_t)-100, str(M, "."), 0) < 0, 1);
}
