/**
 * @file test_linux_fs.c
 * @brief The file system calls of sys_fs.c as an arm64 guest reaches them
 * through `svc #0`: truncate, fchdir, chroot, sync, syncfs,
 * sync_file_range, fallocate, renameat2 and faccessat2, each with the
 * results and errors the Linux kernel gives in the same situation
 * (recorded with a native program on a Linux host).
 */
#include "arch.h"
#include "arm64.h"
#include "compat.h"
#include "gorder.h"
#include "hostio.h"
#include "linux_priv.h"
#include "runner.h"
#include "sys_fs.h"
#include "sys_proc.h"
#include "mnt.h"

#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <pthread.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#if !defined(_WIN32)
#include <sched.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#if defined(__linux__)
#include <dirent.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#endif
#include <sys/resource.h>
#include <sys/wait.h>
#endif

#if defined(_WIN32)
#define getuid() hio_uid()
#define getgid() hio_gid()
#define O_CLOEXEC 0
#define symlink(target, path) ((int)hio_symlink((target), HIO_CWD, (path)))
#endif

/** @brief Whether the host can make the symbolic links the fixture holds: Windows, where relift has no symbolic links, skips a test that needs them. */
static bool need_links(void)
{
#if defined(_WIN32)
    t_skip("relift makes no symbolic links on a Windows host (hio_symlink is EPERM there)");
    return false;
#else
    return true;
#endif
}

enum { IMG = 0x400000, M = 0x401000 };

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
    .code_hi = IMG + 3 * L_PAGE,
    .stack_size = 0x800000,
    .hwcap = 0xfb,
    .image_id = image_id,
};

static char *g_args[] = { "prog" };

static rl_ctx *boot(t_scoped_dir *dir)
{
    if (!t_scoped_dir_make(dir, "relift-fs-XXXXXX") || chdir(dir->path) != 0)
        return NULL;
    memset(image, 0, sizeof image);
    rl_ctx *c = NULL;
    if (lx_start(&prog, 1, g_args, &c) != 0)
        return NULL;
    return c;
}

static uint8_t *at(uint64_t a) { return rl_mem_base() + a; }

static uint64_t str(uint64_t a, const char *s)
{
    memcpy(at(a), s, strlen(s) + 1);
    return a;
}

static int64_t sys(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    c->x[0] = a0;
    c->x[1] = a1;
    c->x[2] = a2;
    c->x[3] = a3;
    c->x[4] = a4;
    c->x[5] = 0;
    c->x[8] = nr;
    int rc = rl_svc(c, rl_mem_base(), 0);
    return rc == RL_PENDING ? INT64_MIN : (int64_t)c->x[0];
}

#define S0(c, nr) sys(c, nr, 0, 0, 0, 0, 0)
#define S1(c, nr, a) sys(c, nr, (uint64_t)(a), 0, 0, 0, 0)
#define S2(c, nr, a, b) sys(c, nr, (uint64_t)(a), (uint64_t)(b), 0, 0, 0)
#define S4(c, nr, a, b, d, e) sys(c, nr, (uint64_t)(a), (uint64_t)(b), (uint64_t)(d), (uint64_t)(e), 0)
#define S5(c, nr, a, b, d, e, f) sys(c, nr, (uint64_t)(a), (uint64_t)(b), (uint64_t)(d), (uint64_t)(e), (uint64_t)(f))

static const uint64_t CWD = (uint64_t)(int64_t)L_AT_FDCWD;

static int64_t fsize(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 ? (int64_t)st.st_size : -1;
}

static int64_t gopen(rl_ctx *c, const char *path, uint32_t flags)
{
    return S4(c, NR_openat, CWD, str(M + 0xf00, path), flags, 0644);
}

static void fixture(void)
{
    int f = open("f", O_CREAT | O_RDWR, 0644);
    if (f >= 0) {
        if (write(f, "0123456789", 10) != 10)
            abort();
        close(f);
    }
    mkdir("dd", 0755);
#if !defined(_WIN32)
    if (symlink("f", "s") != 0 || symlink("nofile", "dangle") != 0)
        abort();
#endif
}

#if defined(_WIN32) || defined(__wasi__)
TEST(flock_reports_an_unsupported_host_instead_of_claiming_a_lock)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t fd = gopen(c, "no-lock", L_O_CREAT | L_O_RDWR);
    CHECK(fd >= 0);
    CHECK_EQ(S2(c, NR_flock, fd, 2 | 4), -L_ENOSYS);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    CHECK_EQ(S2(c, NR_flock, fd, 2 | 4), -L_EBADF);
}
#endif

TEST(truncate_follows_links_and_refuses_directories_and_negative_sizes)
{
    if (!need_links())
        return;
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    CHECK_EQ(S2(c, NR_truncate, str(M, "f"), 4), 0);
    CHECK_EQ(fsize("f"), 4);
    CHECK_EQ(S2(c, NR_truncate, str(M, "s"), 20), 0);
    CHECK_EQ(fsize("f"), 20);
    CHECK_EQ(S2(c, NR_truncate, str(M, "f"), -1), -L_EINVAL);
    CHECK_EQ(S2(c, NR_truncate, str(M, "dd"), 0), -L_EISDIR);
    CHECK_EQ(S2(c, NR_truncate, str(M, "nofile"), 0), -L_ENOENT);
    CHECK_EQ(S2(c, NR_truncate, str(M, "dangle"), 0), -L_ENOENT);
    CHECK_EQ(S2(c, NR_truncate, str(M, "f/x"), 0), -L_ENOTDIR);
    int64_t ro = gopen(c, "f", L_O_RDONLY);
    CHECK_EQ(S2(c, NR_ftruncate, ro, 0), -L_EINVAL);
}

TEST(fchdir_takes_directories_and_chroot_needs_a_privilege_the_guest_lacks)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    int64_t f = gopen(c, "f", L_O_RDWR);
    int64_t dd = gopen(c, "dd", L_O_RDONLY | L_O_DIRECTORY);
    CHECK(f >= 3 && dd >= 3);
    CHECK_EQ(S1(c, NR_fchdir, 999), -L_EBADF);
    CHECK_EQ(S1(c, NR_fchdir, f), -L_ENOTDIR);
    CHECK_EQ(S1(c, NR_fchdir, dd), 0);
    char cwd[PATH_MAX];
    CHECK(getcwd(cwd, sizeof cwd) != NULL);
    for (char *s = cwd; *s; s++)
        if (*s == '\\')
            *s = '/';
    CHECK(strrchr(cwd, '/') && strcmp(strrchr(cwd, '/'), "/dd") == 0);
    CHECK_EQ(chdir(".."), 0);
    CHECK_EQ(S1(c, NR_chroot, str(M, "nofile")), -L_ENOENT);
    CHECK_EQ(S1(c, NR_chroot, str(M, "f")), -L_ENOTDIR);
    if (getuid() != 0)
        CHECK_EQ(S1(c, NR_chroot, str(M, "dd")), -L_EPERM);
}

#if defined(__linux__) && defined(SYS_fcntl) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ && __SIZEOF_LONG__ == 8
static int count_pipe_fds(void)
{
    DIR *dir = opendir("/proc/self/fd");
    if (!dir)
        return -1;
    int n = 0;
    int err;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            err = errno;
            break;
        }
        if (entry->d_name[0] == '.')
            continue;
        char target[64];
        ssize_t size = readlinkat(dirfd(dir), entry->d_name, target, sizeof target);
        if (size >= 6 && memcmp(target, "pipe:[", 6) == 0)
            n++;
    }
    return closedir(dir) || err ? -1 : n;
}

static int pipe_nonblock_failure(int end)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    if (!c)
        return 6;
    int before = count_pipe_fds();
    if (before < 0)
        return 1;
    struct sock_filter filter[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_fcntl, 0, 6),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[1])),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, F_SETFL, 0, 4),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[2])),
        BPF_STMT(BPF_ALU | BPF_AND | BPF_K, O_ACCMODE),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (unsigned)(end ? O_WRONLY : O_RDONLY), 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EACCES),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    struct sock_fprog prog_filter = { sizeof filter / sizeof *filter, filter };
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog_filter))
        return 2;
    uint64_t sentinel = UINT64_MAX;
    memcpy(at(M), &sentinel, sizeof sentinel);
    if (S2(c, NR_pipe2, M, L_O_NONBLOCK) != -L_EACCES)
        return 3;
    if (memcmp(at(M), &sentinel, sizeof sentinel))
        return 4;
    int after = count_pipe_fds();
    if (after != before) {
        fprintf(stderr, "pipe2 end %d: pipe descriptors before=%d after=%d\n", end, before, after);
        return 5;
    }
    return 0;
}

TEST(pipe2_nonblock_failure_on_either_end_closes_both_without_publishing)
{
    for (int end = 0; end < 2; end++) {
        pid_t pid = fork();
        CHECK(pid >= 0);
        if (!pid)
            _exit(pipe_nonblock_failure(end));
        int status;
        CHECK_EQ(waitpid(pid, &status, 0), pid);
        CHECK(WIFEXITED(status));
        CHECK_EQ(WEXITSTATUS(status), 0);
    }
}
#endif

TEST(close_range_unshare_must_not_modify_the_shared_table)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t fd = S4(c, NR_openat, L_AT_FDCWD, str(M, "unshare"), L_O_CREAT | L_O_RDWR, 0600);
    CHECK(fd >= 0);
    CHECK_EQ(S4(c, NR_close_range, fd, fd, 6, 0), -L_EINVAL);
    CHECK_EQ(S4(c, NR_fcntl, fd, L_F_GETFD, 0, 0), 0);
    CHECK_EQ(S4(c, NR_close_range, fd, fd, 2, 0), -L_EINVAL);
    CHECK_EQ(S4(c, NR_fcntl, fd, L_F_GETFD, 0, 0), 0);
    CHECK_EQ(S4(c, NR_close_range, fd, fd, 4, 0), 0);
    CHECK_EQ(S4(c, NR_fcntl, fd, L_F_GETFD, 0, 0), 1);
    CHECK_EQ(S1(c, NR_close, fd), 0);
}

TEST(sync_syncfs_and_sync_file_range_check_their_arguments)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    int64_t f = gopen(c, "f", L_O_RDWR), ro = gopen(c, "f", L_O_RDONLY);
    int64_t dd = gopen(c, "dd", L_O_RDONLY | L_O_DIRECTORY);
    CHECK_EQ(S0(c, NR_sync), 0);
    CHECK_EQ(S1(c, NR_syncfs, f), 0);
    CHECK_EQ(S1(c, NR_syncfs, 999), -L_EBADF);
    CHECK_EQ(S2(c, NR_pipe2, M, 0), 0);
    int32_t pp[2];
    memcpy(pp, at(M), 8);
    CHECK_EQ(S1(c, NR_syncfs, pp[0]), 0);
    CHECK_EQ(S4(c, NR_sync_file_range, f, 0, 10, 7), 0);
    CHECK_EQ(S4(c, NR_sync_file_range, f, 0, 10, 8), -L_EINVAL);
    CHECK_EQ(S4(c, NR_sync_file_range, f, -1, 10, 1), -L_EINVAL);
    CHECK_EQ(S4(c, NR_sync_file_range, f, 0, -1, 1), -L_EINVAL);
    CHECK_EQ(S4(c, NR_sync_file_range, f, INT64_MAX, 10, 1), -L_EINVAL);
    CHECK_EQ(S4(c, NR_sync_file_range, pp[0], 0, 10, 1), -L_ESPIPE);
    CHECK_EQ(S4(c, NR_sync_file_range, dd, 0, 10, 1), 0);
    CHECK_EQ(S4(c, NR_sync_file_range, 999, 0, 10, 1), -L_EBADF);
    CHECK_EQ(S4(c, NR_sync_file_range, ro, 0, 10, 1), 0);
    CHECK_EQ(S4(c, NR_sync_file_range, f, 0, 0, 0), 0);
}

TEST(fallocate_allocates_punches_and_zeroes_with_the_kernels_errors)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    int64_t f = gopen(c, "f", L_O_RDWR), ro = gopen(c, "f", L_O_RDONLY);
    int64_t dd = gopen(c, "dd", L_O_RDONLY | L_O_DIRECTORY);
    CHECK_EQ(S2(c, NR_pipe2, M, 0), 0);
    int32_t pp[2];
    memcpy(pp, at(M), 8);
    CHECK_EQ(S4(c, NR_fallocate, f, 0, 0, 100), 0);
    CHECK_EQ(fsize("f"), 100);
    CHECK_EQ(S4(c, NR_fallocate, f, 1, 0, 200), 0);
    CHECK_EQ(fsize("f"), 100);
    CHECK_EQ(S4(c, NR_fallocate, f, 0, -1, 10), -L_EINVAL);
    CHECK_EQ(S4(c, NR_fallocate, f, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(S4(c, NR_fallocate, f, 0x100, 0, 10), -L_ENOTSUP);
    CHECK_EQ(S4(c, NR_fallocate, f, 2, 0, 10), -L_ENOTSUP);
    CHECK_EQ(S4(c, NR_fallocate, ro, 0, 0, 10), -L_EBADF);
    CHECK_EQ(S4(c, NR_fallocate, pp[1], 0, 0, 10), -L_ESPIPE);
    CHECK_EQ(S4(c, NR_fallocate, dd, 0, 0, 10), -L_EBADF);
#if !defined(_WIN32)
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    int64_t gs = lx_fd_install(s, false);
    CHECK_EQ(S4(c, NR_fallocate, gs, 0, 0, 10), -L_ENODEV);
#endif
    CHECK_EQ(S4(c, NR_fallocate, f, 0, 0x7ffffffffffff000ll, 0x2000), -L_EFBIG);
    CHECK_EQ(S4(c, NR_fallocate, 999, 0, 0, 10), -L_EBADF);
    CHECK_EQ(S4(c, NR_fallocate, f, 9, 0, 4096), -L_ENOTSUP);
    CHECK_EQ(S4(c, NR_fallocate, f, 0x13, 0, 10), -L_ENOTSUP);
    CHECK_EQ(S4(c, NR_fallocate, f, 0x80 | 1, 0, 10), -L_ENOTSUP);
    CHECK_EQ(sys(c, NR_pwrite64, f, str(M + 0x100, "ABCDEFGHIJ"), 10, 0, 0), 10);
    CHECK_EQ(S4(c, NR_fallocate, f, 3, 2, 3), 0);
    CHECK_EQ(sys(c, NR_pread64, f, M + 0x200, 10, 0, 0), 10);
    CHECK(memcmp(at(M + 0x200), "AB\0\0\0FGHIJ", 10) == 0);
    CHECK_EQ(fsize("f"), 100);
    int64_t zr = S4(c, NR_fallocate, f, 0x10, 90, 20);
    if (zr == -L_ENOTSUP) {
        t_note("the scratch file system has no zero range; the host kernel's EOPNOTSUPP passes through");
    } else {
        CHECK_EQ(zr, 0);
        CHECK_EQ(fsize("f"), 110);
        CHECK_EQ(S4(c, NR_fallocate, f, 0x11, 200, 20), 0);
        CHECK_EQ(fsize("f"), 110);
    }
    int64_t un = S4(c, NR_fallocate, f, 0x40, 0, 10);
    CHECK(un == 0 || un == -L_ENOTSUP);
}

TEST(renameat2_honors_noreplace_exchange_and_whiteout)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    str(M, "f");
    str(M + 0x40, "g");
    str(M + 0x80, "h");
    CHECK_EQ(S5(c, NR_renameat2, CWD, M, CWD, M + 0x40, 8), -L_EINVAL);
    CHECK_EQ(S5(c, NR_renameat2, CWD, M, CWD, M + 0x40, 3), -L_EINVAL);
    CHECK_EQ(S5(c, NR_renameat2, CWD, M, CWD, M + 0x40, 6), -L_EINVAL);
    close(open("g", O_CREAT | O_WRONLY, 0644));
    CHECK_EQ(S5(c, NR_renameat2, CWD, M, CWD, M + 0x40, 1), -L_EEXIST);
    CHECK_EQ(S5(c, NR_renameat2, CWD, M + 0x40, CWD, M + 0x80, 1), 0);
    CHECK_EQ(fsize("g"), -1);
    CHECK_EQ(S5(c, NR_renameat2, CWD, M, CWD, M + 0x80, 2), 0);
    CHECK_EQ(fsize("f"), 0);
    CHECK_EQ(fsize("h"), 10);
    CHECK_EQ(S5(c, NR_renameat2, CWD, M, CWD, str(M + 0xc0, "nofile"), 2), -L_ENOENT);
    CHECK_EQ(S5(c, NR_renameat2, CWD, M, CWD, str(M + 0xc0, "dd"), 2), 0);
    struct stat st;
    CHECK_EQ(stat("f", &st), 0);
    CHECK(S_ISDIR(st.st_mode));
    CHECK_EQ(S5(c, NR_renameat2, CWD, M, CWD, M + 0xc0, 2), 0);
    CHECK_EQ(S5(c, NR_renameat2, CWD, str(M + 0x100, "nofile"), CWD, M + 0x40, 0), -L_ENOENT);
    CHECK_EQ(S5(c, NR_renameat2, 999, M + 0x80, CWD, M + 0x40, 0), -L_EBADF);
    CHECK_EQ(S5(c, NR_renameat2, CWD, M + 0x80, CWD, M + 0x40, 0), 0);
    CHECK_EQ(fsize("g"), 10);
#if defined(__linux__)
    if (getuid() != 0) {
        int64_t r = S5(c, NR_renameat2, CWD, M + 0x40, CWD, str(M + 0x140, "w"), 4);
        if (r == 0) {
            CHECK_EQ(lstat("g", &st), 0);
            CHECK(S_ISCHR(st.st_mode) && st.st_rdev == 0);
            CHECK_EQ(fsize("w"), 10);
        } else {
            CHECK(r == -L_EPERM || r == -L_EINVAL);
        }
    }
#else
    CHECK_EQ(S5(c, NR_renameat2, CWD, M + 0x40, CWD, str(M + 0x140, "w"), 4), -L_EINVAL);
#endif
}

TEST(faccessat2_takes_eaccess_nofollow_and_empty_path)
{
    if (!need_links())
        return;
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    str(M, "f");
    str(M + 0x40, "dangle");
    CHECK_EQ(S4(c, NR_faccessat2, CWD, M, 0, 1), -L_EINVAL);
    CHECK_EQ(S4(c, NR_faccessat2, CWD, M, 8, 0), -L_EINVAL);
    CHECK_EQ(S4(c, NR_faccessat2, CWD, M, 6, 0), 0);
    CHECK_EQ(S4(c, NR_faccessat2, CWD, M, 6, 0x200), 0);
    CHECK_EQ(S4(c, NR_faccessat2, CWD, M + 0x40, 0, 0), -L_ENOENT);
    CHECK_EQ(S4(c, NR_faccessat2, CWD, M + 0x40, 0, 0x100), 0);
    CHECK_EQ(chmod("f", 0400), 0);
    if (getuid() != 0)
        CHECK_EQ(S4(c, NR_faccessat2, CWD, M, 2, 0), -L_EACCES);
    CHECK_EQ(S4(c, NR_faccessat2, CWD, M, 1, 0), -L_EACCES);
    int64_t wf = gopen(c, "f", L_O_RDONLY);
    int64_t dd = gopen(c, "dd", L_O_RDONLY | L_O_DIRECTORY);
    str(M + 0x80, "");
    CHECK_EQ(S4(c, NR_faccessat2, wf, M + 0x80, 4, 0x1000), 0);
    if (getuid() != 0)
        CHECK_EQ(S4(c, NR_faccessat2, wf, M + 0x80, 2, 0x1000), -L_EACCES);
    CHECK_EQ(S4(c, NR_faccessat2, wf, M + 0x80, 4, 0), -L_ENOENT);
    CHECK_EQ(S4(c, NR_faccessat2, 999, M + 0x80, 4, 0x1000), -L_EBADF);
    CHECK_EQ(S4(c, NR_faccessat2, dd, str(M + 0xc0, "nofile"), 0, 0), -L_ENOENT);
    CHECK_EQ(S4(c, NR_faccessat2, wf, str(M + 0xc0, "x"), 0, 0), -L_ENOTDIR);
}
TEST(setfsuid_reads_the_file_system_ids_and_pselect6_writes_back_the_time_left)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    CHECK_EQ(S1(c, NR_setfsuid, -1), (int64_t)getuid());
    CHECK_EQ(S1(c, NR_setfsgid, -1), (int64_t)getgid());
    CHECK_EQ(S1(c, NR_setfsuid, getuid()), (int64_t)getuid());
    if (getuid() != 0) {
        CHECK_EQ(S1(c, NR_setfsuid, 0), (int64_t)getuid());
        CHECK_EQ(S1(c, NR_setfsuid, -1), (int64_t)getuid());
    }
    int64_t ts[2] = { 0, 20000000 };
    memcpy(at(M), ts, 16);
    CHECK_EQ(sys(c, NR_pselect6, 0, 0, 0, 0, M), 0);
    memcpy(ts, at(M), 16);
    CHECK_EQ(ts[0], 0);
    CHECK_EQ(ts[1], 0);
    ts[1] = -1;
    memcpy(at(M), ts, 16);
    CHECK_EQ(sys(c, NR_pselect6, 0, 0, 0, 0, M), -L_EINVAL);
    CHECK_EQ(sys(c, NR_pselect6, -1, 0, 0, 0, 0), -L_EINVAL);
}

TEST(lseek_rewinds_a_directory_and_getdents64_reads_it_again)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    int a = open("dd/a", O_CREAT | O_WRONLY, 0644);
    CHECK(a >= 0);
    close(a);
    int b = open("dd/b", O_CREAT | O_WRONLY, 0644);
    CHECK(b >= 0);
    close(b);
    int64_t dd = gopen(c, "dd", L_O_RDONLY | L_O_DIRECTORY);
    CHECK(dd >= 3);
    int64_t all = sys(c, NR_getdents64, dd, M, 1024, 0, 0);
    CHECK_EQ(all, 96);
    CHECK_EQ(sys(c, NR_getdents64, dd, M, 1024, 0, 0), 0);
    CHECK_EQ(sys(c, NR_lseek, dd, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_getdents64, dd, M + 0x400, 1024, 0, 0), 96);
    CHECK(memcmp(at(M), at(M + 0x400), 96) == 0);
    uint64_t second;
    memcpy(&second, at(M + 8), 8);
    CHECK_EQ(sys(c, NR_lseek, dd, second, 0, 0, 0), (int64_t)second);
    CHECK_EQ(sys(c, NR_getdents64, dd, M + 0x800, 1024, 0, 0), 72);
    CHECK(memcmp(at(M + 24), at(M + 0x800), 72) == 0);
    CHECK_EQ(sys(c, NR_lseek, dd, 0, 1, 0, 0), 4);
    CHECK_EQ(sys(c, NR_lseek, dd, -1, 0, 0, 0), -L_EINVAL);
}
static void put_iov(uint64_t where, uint64_t base0, uint64_t len0, uint64_t base1, uint64_t len1)
{
    uint64_t v[4] = { base0, len0, base1, len1 };
    memcpy(at(where), v, sizeof v);
}

TEST(iovec_import_caps_aggregate_lengths_before_checking_guest_pages)
{
    enum { CHUNK = 0x200000, COUNT = 1024, CAP = 0x7ffff000 };
    t_scoped_dir dir;
    rl_ctx *c = boot(&dir);
    CHECK(c != NULL);
    c->x[5] = 0;
    const int64_t mapped = sys(c, NR_mmap, 0, CHUNK + L_PAGE, L_PROT_READ | L_PROT_WRITE,
                               L_MAP_PRIVATE | L_MAP_ANONYMOUS, UINT64_MAX);
    CHECK(mapped > 0);
    const uint64_t address = (uint64_t)mapped;
    CHECK_EQ(sys(c, NR_mprotect, address + CHUNK, L_PAGE, 0, 0, 0), 0);
    CHECK(!lx_ok(address + CHUNK, 1, RL_VM_W));
    const uint64_t guest_iov = address + L_PAGE;
    for (unsigned i = 0; i < COUNT; ++i) {
        const uint64_t item[] = { address + (i == COUNT - 1 ? L_PAGE : 0), CHUNK };
        CHECK(lx_put_u64s(guest_iov + sizeof item * i, item, 2));
    }
#if defined(__linux__)
    const long page = sysconf(_SC_PAGESIZE);
    CHECK(page > 0);
    const int64_t host_cap = INT32_MAX & -(int64_t)page;
    const int sink = open("/dev/null", O_WRONLY | O_CLOEXEC);
    CHECK(sink >= 0);
    void *const bytes = mmap(NULL, CHUNK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(bytes != MAP_FAILED);
    struct iovec native[COUNT];
    for (unsigned i = 0; i < COUNT; ++i) {
        native[i].iov_base = (uint8_t *)bytes + (i == COUNT - 1 ? L_PAGE : 0);
        native[i].iov_len = CHUNK;
    }
    CHECK_EQ(writev(sink, native, COUNT), host_cap);
    native[COUNT - 1].iov_len = SIZE_MAX;
    CHECK_EQ(writev(sink, native, COUNT), -1);
    CHECK_EQ(errno, EINVAL);
    int pair[2];
    CHECK_EQ(pipe(pair), 0);
    CHECK_EQ(write(pair[1], "x", 1), 1);
    CHECK_EQ(mprotect(bytes, CHUNK, PROT_NONE), 0);
    const struct iovec fault = { bytes, (size_t)host_cap + (size_t)page };
    CHECK_EQ(readv(pair[0], &fault, 1), -1);
    CHECK_EQ(errno, EFAULT);
    CHECK_EQ(close(pair[0]), 0);
    CHECK_EQ(close(pair[1]), 0);
    CHECK_EQ(munmap(bytes, CHUNK), 0);
    CHECK_EQ(close(sink), 0);
#endif
    uint64_t v[COUNT][2], total = 0;
    CHECK_EQ(lx_iov_get(guest_iov, COUNT, v, &total, RL_VM_W), 0);
    CHECK_EQ(total, CAP);
    CHECK_EQ(v[COUNT - 1][1], CHUNK - L_PAGE);
    CHECK_EQ(sys(c, NR_pipe2, M, 0, 0, 0, 0), 0);
    uint32_t fds[2];
    CHECK(lx_get_u32s(M, fds, 2));
    CHECK_EQ(sys(c, NR_write, fds[1], str(M + 16, "x"), 1, 0, 0), 1);
    CHECK_EQ(sys(c, NR_readv, fds[0], guest_iov, COUNT, 0, 0), 1);
    CHECK_EQ(*at(address), 'x');
    CHECK(lx_put_u64(guest_iov + 8, UINT64_MAX));
    CHECK_EQ(lx_iov_get(guest_iov, 1, v, &total, RL_VM_W), -L_EINVAL);
    CHECK(lx_put_u64(guest_iov + 8, CAP + L_PAGE));
    CHECK_EQ(lx_iov_get(guest_iov, 1, v, &total, RL_VM_W), -L_EFAULT);
}

TEST(preadv_pwritev_and_their_v2_forms_with_flags)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    int64_t f = gopen(c, "f", L_O_RDWR), ro = gopen(c, "f", L_O_RDONLY);
    CHECK(f >= 3 && ro >= 3);
    put_iov(M, M + 0x100, 3, M + 0x200, 4);
    CHECK_EQ(sys(c, NR_preadv, f, M, 2, 2, 0), 7);
    CHECK(memcmp(at(M + 0x100), "234", 3) == 0);
    CHECK(memcmp(at(M + 0x200), "5678", 4) == 0);
    CHECK_EQ(sys(c, NR_lseek, f, 0, 1, 0, 0), 0);
    CHECK_EQ(sys(c, NR_preadv, f, M, 2, -1, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_preadv, 999, M, 2, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_preadv, f, M, 1025, 0, 0), -L_EINVAL);
    CHECK_EQ(S2(c, NR_pipe2, M + 0x300, 0), 0);
    int32_t pp[2];
    memcpy(pp, at(M + 0x300), 8);
    CHECK_EQ(sys(c, NR_preadv, pp[0], M, 2, 0, 0), -L_ESPIPE);
    c->x[5] = 0;
    CHECK_EQ(sys(c, NR_preadv2, f, M, 2, -1, 0), 7);
    CHECK_EQ(sys(c, NR_lseek, f, 0, 1, 0, 0), 7);
    CHECK_EQ(sys(c, NR_preadv2, f, M, 2, -2, 0), -L_EINVAL);
    put_iov(M, M + 0x100, 1, 0, 0);
    CHECK_EQ(S4(c, NR_write, pp[1], str(M + 0x600, "z"), 1, 0), 1);
    CHECK_EQ(sys(c, NR_preadv2, pp[0], M, 1, -1, 0), 1);
    CHECK_EQ(*at(M + 0x100), 'z');
    put_iov(M, M + 0x100, 3, M + 0x200, 4);
    put_iov(M + 0x40, M + 0x400, 2, M + 0x410, 2);
    str(M + 0x400, "AB");
    str(M + 0x410, "CD");
    CHECK_EQ(sys(c, NR_pwritev, f, M + 0x40, 2, 4, 0), 4);
    CHECK_EQ(sys(c, NR_pread64, f, M + 0x500, 8, 2, 0), 8);
    CHECK(memcmp(at(M + 0x500), "23ABCD89", 8) == 0);
    CHECK_EQ(sys(c, NR_pwritev, ro, M + 0x40, 1, 0, 0), -L_EBADF);
    CHECK_EQ(fsize("f"), 10);
}

static int64_t sys6(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    c->x[0] = a0;
    c->x[1] = a1;
    c->x[2] = a2;
    c->x[3] = a3;
    c->x[4] = a4;
    c->x[5] = a5;
    c->x[8] = nr;
    int rc = rl_svc(c, rl_mem_base(), 0);
    return rc == RL_PENDING ? INT64_MIN : (int64_t)c->x[0];
}

TEST(rwf_flags_follow_the_kernel)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    int64_t f = gopen(c, "f", L_O_RDWR);
    CHECK(f >= 3);
    put_iov(M, M + 0x100, 3, M + 0x200, 4);
    CHECK_EQ(sys6(c, NR_preadv2, f, M, 2, 0, 0, 0x200), -L_ENOTSUP);
    CHECK_EQ(sys6(c, NR_preadv2, f, M, 2, 0, 0, 0x40), -L_ENOTSUP);
    CHECK_EQ(sys6(c, NR_preadv2, f, M, 2, 0, 0, 1), 7);
    int64_t nowait = 7;
#if defined(__linux__)
    {
        char hb[8];
        struct iovec hv = { hb, sizeof hb };
        int hf = open("f", O_RDONLY);
        long hr = syscall(SYS_preadv2, hf, &hv, 1, 0L, 0L, 8);
        nowait = hr >= 0 ? 7 : -(int64_t)lx_errno(errno);
        close(hf);
    }
#endif
    CHECK_EQ(sys6(c, NR_preadv2, f, M, 2, 0, 0, 8), nowait);
    CHECK_EQ(sys6(c, NR_preadv2, f, M, 2, 0, 0, 0x10), 7);
    CHECK_EQ(S2(c, NR_pipe2, M + 0x300, 0), 0);
    int32_t pp[2];
    memcpy(pp, at(M + 0x300), 8);
    put_iov(M, M + 0x100, 1, 0, 0);
    CHECK_EQ(sys6(c, NR_preadv2, pp[0], M, 1, -1, 0, 8), -L_EAGAIN);
    put_iov(M + 0x40, M + 0x400, 2, 0, 0);
    str(M + 0x400, "AB");
    CHECK_EQ(sys6(c, NR_pwritev2, f, M + 0x40, 1, 0, 0, 0x10), 2);
    CHECK_EQ(fsize("f"), 12);
    CHECK_EQ(sys6(c, NR_pwritev2, f, M + 0x40, 1, 0, 0, 0x200), -L_ENOTSUP);
    CHECK_EQ(sys6(c, NR_pwritev2, f, M + 0x40, 1, 0, 0, 2), 2);
    CHECK_EQ(sys6(c, NR_pwritev2, pp[1], M + 0x40, 1, -1, 0, 8), 2);
    int64_t ap = gopen(c, "f", L_O_WRONLY | L_O_APPEND);
    CHECK_EQ(sys6(c, NR_pwritev2, ap, M + 0x40, 1, 0, 0, 0x20), 2);
    CHECK_EQ(fsize("f"), 12);
    CHECK_EQ(sys(c, NR_pread64, f, M + 0x500, 2, 0, 0), 2);
    CHECK(memcmp(at(M + 0x500), "AB", 2) == 0);
}

static void put_how(uint64_t where, uint64_t flags, uint64_t mode, uint64_t resolve)
{
    uint64_t h[3] = { flags, mode, resolve };
    memcpy(at(where), h, sizeof h);
}

#if defined(__linux__)
TEST(opath_open_holds_the_object_without_allowing_file_io)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    const uint64_t H = M + 0x800, B = M + 0x900;
    CHECK_EQ(chmod("f", 0), 0);
    int64_t dir = gopen(c, ".", L_O_PATH | L_O_DIRECTORY);
    CHECK(dir >= 0);
    CHECK_EQ(S4(c, NR_fcntl, dir, L_F_GETFL, 0, 0), L_O_PATH | L_O_DIRECTORY);
    int64_t fd = S4(c, NR_openat, dir, str(M, "f"), L_O_PATH | L_O_WRONLY | L_O_TRUNC | L_O_CLOEXEC, 0);
    CHECK(fd >= 0);
    CHECK_EQ(S4(c, NR_fcntl, fd, L_F_GETFL, 0, 0), L_O_PATH);
    CHECK_EQ(S4(c, NR_fcntl, fd, L_F_GETFD, 0, 0), 1);
    CHECK_EQ(S2(c, NR_fstat, fd, B), 0);
    l_stat st;
    memcpy(&st, at(B), sizeof st);
    CHECK(st.st_size > 0);
    CHECK_EQ(st.st_mode & 0777, 0);
    CHECK_EQ(S4(c, NR_read, fd, B, 1, 0), -L_EBADF);
    CHECK_EQ(S4(c, NR_write, fd, B, 1, 0), -L_EBADF);
    CHECK_EQ(S2(c, NR_fchmod, fd, 0600), -L_EBADF);
    CHECK_EQ(S4(c, NR_fcntl, fd, L_F_SETFL, L_O_NONBLOCK, 0), -L_EBADF);
    CHECK_EQ(S4(c, NR_lseek, fd, 0, 0, 0), -L_EBADF);
    int64_t copy = S1(c, NR_dup, fd);
    CHECK(copy >= 0);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    CHECK_EQ(S4(c, NR_read, copy, B, 1, 0), -L_EBADF);
    CHECK_EQ(S1(c, NR_fchdir, copy), -L_ENOTDIR);
    CHECK_EQ(S1(c, NR_fchdir, dir), 0);
    CHECK_EQ(gopen(c, "f", L_O_PATH | L_O_DIRECTORY), -L_ENOTDIR);
    put_how(H, L_O_PATH | L_O_TRUNC, 0, 0);
    CHECK_EQ(S4(c, NR_openat2, dir, str(M, "f"), H, 24), -L_EINVAL);
    put_how(H, L_O_PATH | L_O_CLOEXEC, 0, 0);
    CHECK(S4(c, NR_openat2, dir, str(M, "f"), H, 24) >= 0);
}
#endif

TEST(openat2_checks_open_how_and_resolves_with_its_flags)
{
    if (!need_links())
        return;
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    close(open("dd/x", O_CREAT | O_WRONLY, 0644));
    CHECK_EQ(symlink("dd/x", "ln"), 0);
    CHECK_EQ(symlink("../escape", "dd/up"), 0);
    const uint64_t H = M + 0x800, P = M + 0x900;
    put_how(H, L_O_RDONLY, 0, 0);
    CHECK(S4(c, NR_openat2, CWD, str(P, "f"), H, 24) >= 3);
    CHECK_EQ(S4(c, NR_openat2, CWD, P, H, 8), -L_EINVAL);
    memset(at(H + 24), 0, 8);
    CHECK(S4(c, NR_openat2, CWD, P, H, 32) >= 3);
    at(H + 24)[0] = 1;
    CHECK_EQ(S4(c, NR_openat2, CWD, P, H, 32), -L_E2BIG);
    CHECK_EQ(S4(c, NR_openat2, CWD, P, H, 8192), -L_E2BIG);
    put_how(H, 1ull << 40, 0, 0);
    CHECK_EQ(S4(c, NR_openat2, CWD, P, H, 24), -L_EINVAL);
    put_how(H, L_O_RDONLY, 0644, 0);
    CHECK_EQ(S4(c, NR_openat2, CWD, P, H, 24), -L_EINVAL);
    put_how(H, L_O_CREAT | L_O_WRONLY, 010000, 0);
    CHECK_EQ(S4(c, NR_openat2, CWD, str(P, "n"), H, 24), -L_EINVAL);
    put_how(H, L_O_CREAT | L_O_WRONLY, 0600, 0);
    CHECK(S4(c, NR_openat2, CWD, P, H, 24) >= 3);
    put_how(H, L_O_PATH | L_O_RDWR, 0, 0);
    CHECK_EQ(S4(c, NR_openat2, CWD, str(P, "f"), H, 24), -L_EINVAL);
    put_how(H, L_O_RDONLY, 0, 0x40);
    CHECK_EQ(S4(c, NR_openat2, CWD, P, H, 24), -L_EINVAL);
    put_how(H, L_O_RDONLY, 0, 4);
    CHECK_EQ(S4(c, NR_openat2, CWD, str(P, "ln"), H, 24), -L_ELOOP);
    CHECK(S4(c, NR_openat2, CWD, str(P, "f"), H, 24) >= 3);
    put_how(H, L_O_RDONLY, 0, 2);
    CHECK(S4(c, NR_openat2, CWD, str(P, "ln"), H, 24) >= 3);
#if defined(__linux__)
    CHECK_EQ(S4(c, NR_openat2, CWD, str(P, "/proc/self/exe"), H, 24), -L_ELOOP);
#endif
    int64_t dd = gopen(c, "dd", L_O_RDONLY | L_O_DIRECTORY);
    put_how(H, L_O_RDONLY, 0, 8);
    CHECK(S4(c, NR_openat2, dd, str(P, "x"), H, 24) >= 3);
    CHECK_EQ(S4(c, NR_openat2, dd, str(P, "../f"), H, 24), -L_EXDEV);
    CHECK_EQ(S4(c, NR_openat2, dd, str(P, "/etc/passwd"), H, 24), -L_EXDEV);
    CHECK_EQ(S4(c, NR_openat2, dd, str(P, "up"), H, 24), -L_EXDEV);
    CHECK_EQ(S4(c, NR_openat2, dd, str(P, "x/../x"), H, 24), -L_ENOTDIR);
    CHECK(S4(c, NR_openat2, CWD, str(P, "dd/../f"), H, 24) >= 3);
    put_how(H, L_O_RDONLY, 0, 0x10);
    CHECK(S4(c, NR_openat2, dd, str(P, "/x"), H, 24) >= 3);
    CHECK(S4(c, NR_openat2, dd, str(P, "../../x"), H, 24) >= 3);
    CHECK_EQ(S4(c, NR_openat2, dd, str(P, "up"), H, 24), -L_ENOENT);
    put_how(H, L_O_RDONLY, 0, 0x18);
    CHECK_EQ(S4(c, NR_openat2, dd, str(P, "x"), H, 24), -L_EINVAL);
    put_how(H, L_O_RDONLY, 0, 1);
    CHECK(S4(c, NR_openat2, CWD, str(P, "f"), H, 24) >= 3);
#if defined(__linux__)
    CHECK_EQ(S4(c, NR_openat2, CWD, str(P, "/proc/self/status"), H, 24), -L_EXDEV);
#endif
    put_how(H, L_O_RDONLY, 0, 0x20);
    CHECK(S4(c, NR_openat2, CWD, str(P, "f"), H, 24) >= 3);
    put_how(H, L_O_CREAT | L_O_WRONLY, 0600, 0x20);
    CHECK_EQ(S4(c, NR_openat2, CWD, P, H, 24), -L_EAGAIN);
    put_how(H, L_O_RDONLY, 0, 0);
    CHECK_EQ(S4(c, NR_openat2, CWD, str(P, "nofile"), H, 24), -L_ENOENT);
    CHECK_EQ(S4(c, NR_openat2, 999, str(P, "f"), H, 24), -L_EBADF);
}
static void two_pipes(rl_ctx *c, int32_t p[2], int32_t q[2])
{
    CHECK_EQ(S2(c, NR_pipe2, M + 0xe00, 0), 0);
    CHECK_EQ(S2(c, NR_pipe2, M + 0xe08, 0), 0);
    memcpy(p, at(M + 0xe00), 8);
    memcpy(q, at(M + 0xe08), 8);
}

TEST(splice_moves_bytes_between_a_pipe_and_a_file_with_the_kernels_checks)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    int64_t f = gopen(c, "f", L_O_RDWR), ro = gopen(c, "f", L_O_RDONLY);
    int64_t g = gopen(c, "g", L_O_RDWR | L_O_CREAT);
    int32_t p[2], q[2];
    two_pipes(c, p, q);
    uint64_t off = 2;
    memcpy(at(M), &off, 8);
    CHECK_EQ(sys6(c, NR_splice, f, M, p[1], 0, 4, 0), 4);
    memcpy(&off, at(M), 8);
    CHECK_EQ(off, 6);
    CHECK_EQ(sys(c, NR_lseek, f, 0, 1, 0, 0), 0);
    off = 0;
    memcpy(at(M + 8), &off, 8);
    CHECK_EQ(sys6(c, NR_splice, p[0], 0, g, M + 8, 10, 0), 4);
    memcpy(&off, at(M + 8), 8);
    CHECK_EQ(off, 4);
    CHECK_EQ(sys(c, NR_pread64, g, M + 0x100, 8, 0, 0), 4);
    CHECK(memcmp(at(M + 0x100), "2345", 4) == 0);
    CHECK_EQ(sys6(c, NR_splice, f, 0, g, 0, 4, 0), -L_EINVAL);
    CHECK_EQ(sys6(c, NR_splice, p[0], M, g, 0, 4, 0), -L_ESPIPE);
    CHECK_EQ(sys6(c, NR_splice, f, 0, p[1], 0, 4, 0x100), -L_EINVAL);
    CHECK_EQ(sys6(c, NR_splice, 999, 0, p[1], 0, 4, 0), -L_EBADF);
    CHECK_EQ(sys6(c, NR_splice, p[0], 0, ro, 0, 4, 0), -L_EBADF);
    off = (uint64_t)-1;
    memcpy(at(M), &off, 8);
    CHECK_EQ(sys6(c, NR_splice, f, M, p[1], 0, 4, 0), -L_EINVAL);
    CHECK_EQ(sys6(c, NR_splice, f, 0, p[1], 0, 0, 0), 0);
    CHECK_EQ(sys6(c, NR_splice, p[0], 0, g, 0, 4, 2), -L_EAGAIN);
    CHECK_EQ(sys6(c, NR_splice, p[0], 0, p[1], 0, 4, 0), -L_EINVAL);
    CHECK_EQ(sys6(c, NR_splice, f, 0, p[1], 0, 5, 0), 5);
    CHECK_EQ(sys6(c, NR_splice, p[0], 0, q[1], 0, 5, 0), 5);
    CHECK_EQ(sys(c, NR_read, q[0], M + 0x200, 64, 0, 0), 5);
    CHECK(memcmp(at(M + 0x200), "01234", 5) == 0);
}

TEST(tee_copies_a_pipe_without_taking_its_bytes_and_vmsplice_copies_buffers)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    int64_t f = gopen(c, "f", L_O_RDWR);
    int32_t p[2], q[2];
    two_pipes(c, p, q);
    CHECK_EQ(sys(c, NR_write, p[1], str(M + 0x100, "01234"), 5, 0, 0), 5);
    CHECK_EQ(S4(c, NR_tee, p[0], q[1], 3, 0), 3);
    CHECK_EQ(sys(c, NR_read, q[0], M + 0x200, 64, 0, 0), 3);
    CHECK(memcmp(at(M + 0x200), "012", 3) == 0);
    CHECK_EQ(sys(c, NR_read, p[0], M + 0x200, 64, 0, 0), 5);
    CHECK(memcmp(at(M + 0x200), "01234", 5) == 0);
    CHECK_EQ(S4(c, NR_tee, f, q[1], 3, 0), -L_EINVAL);
    CHECK_EQ(S4(c, NR_tee, p[0], p[1], 3, 0), -L_EINVAL);
    CHECK_EQ(S4(c, NR_tee, p[0], q[1], 3, 0x100), -L_EINVAL);
    CHECK_EQ(S4(c, NR_tee, p[0], q[1], 3, 2), -L_EAGAIN);
    CHECK_EQ(S4(c, NR_tee, p[0], q[1], 0, 0), 0);
    str(M + 0x300, "ab");
    str(M + 0x310, "cde");
    put_iov(M + 0x400, M + 0x300, 2, M + 0x310, 3);
    CHECK_EQ(S4(c, NR_vmsplice, p[1], M + 0x400, 2, 0), 5);
    CHECK_EQ(sys(c, NR_read, p[0], M + 0x500, 64, 0, 0), 5);
    CHECK(memcmp(at(M + 0x500), "abcde", 5) == 0);
    CHECK_EQ(sys(c, NR_write, p[1], str(M + 0x600, "XYZ"), 3, 0, 0), 3);
    put_iov(M + 0x440, M + 0x700, 1, M + 0x710, 3);
    CHECK_EQ(S4(c, NR_vmsplice, p[0], M + 0x440, 2, 0), 3);
    CHECK_EQ(*at(M + 0x700), 'X');
    CHECK(memcmp(at(M + 0x710), "YZ", 2) == 0);
    CHECK_EQ(S4(c, NR_vmsplice, f, M + 0x400, 2, 0), -L_EBADF);
    CHECK_EQ(S4(c, NR_vmsplice, p[1], M + 0x400, 2, 0x100), -L_EINVAL);
    CHECK_EQ(S4(c, NR_vmsplice, p[1], M + 0x400, 1025, 0), -L_EINVAL);
    CHECK_EQ(S4(c, NR_vmsplice, p[1], M + 0x400, 0, 0), 0);
    CHECK_EQ(S4(c, NR_vmsplice, 999, M + 0x400, 2, 0), -L_EBADF);
    CHECK_EQ(S4(c, NR_vmsplice, p[0], M + 0x440, 1, 2), -L_EAGAIN);
}

TEST(copy_file_range_copies_between_offsets_and_positions)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    int64_t f = gopen(c, "f", L_O_RDWR), ro = gopen(c, "f", L_O_RDONLY), wo = gopen(c, "f", L_O_WRONLY);
    int64_t h = gopen(c, "h", L_O_RDWR | L_O_CREAT);
    int64_t dd = gopen(c, "dd", L_O_RDONLY | L_O_DIRECTORY);
    uint64_t in = 1, out = 3;
    memcpy(at(M), &in, 8);
    memcpy(at(M + 8), &out, 8);
    CHECK_EQ(sys6(c, NR_copy_file_range, f, M, h, M + 8, 4, 0), 4);
    memcpy(&in, at(M), 8);
    memcpy(&out, at(M + 8), 8);
    CHECK_EQ(in, 5);
    CHECK_EQ(out, 7);
    CHECK_EQ(sys(c, NR_pread64, h, M + 0x100, 8, 0, 0), 7);
    CHECK(memcmp(at(M + 0x100), "\0\0\0" "1234", 7) == 0);
    CHECK_EQ(sys(c, NR_lseek, f, 6, 0, 0, 0), 6);
    CHECK_EQ(sys6(c, NR_copy_file_range, f, 0, h, 0, 100, 0), 4);
    CHECK_EQ(sys(c, NR_lseek, f, 0, 1, 0, 0), 10);
    CHECK_EQ(sys(c, NR_lseek, h, 0, 1, 0, 0), 4);
    CHECK_EQ(sys6(c, NR_copy_file_range, f, 0, h, 0, 100, 0), 0);
    CHECK_EQ(sys6(c, NR_copy_file_range, f, 0, h, 0, 4, 1), -L_EINVAL);
    int32_t p[2], q[2];
    two_pipes(c, p, q);
    CHECK_EQ(sys6(c, NR_copy_file_range, p[0], 0, h, 0, 4, 0), -L_EINVAL);
    CHECK_EQ(sys6(c, NR_copy_file_range, f, 0, ro, 0, 4, 0), -L_EBADF);
    CHECK_EQ(sys6(c, NR_copy_file_range, wo, 0, h, 0, 4, 0), -L_EBADF);
    CHECK_EQ(sys6(c, NR_copy_file_range, dd, 0, h, 0, 4, 0), -L_EISDIR);
    in = 0;
    out = 2;
    memcpy(at(M), &in, 8);
    memcpy(at(M + 8), &out, 8);
    CHECK_EQ(sys6(c, NR_copy_file_range, f, M, f, M + 8, 4, 0), -L_EINVAL);
    out = 20;
    memcpy(at(M + 8), &out, 8);
    CHECK_EQ(sys6(c, NR_copy_file_range, f, M, f, M + 8, 4, 0), 4);
    in = (uint64_t)-1;
    memcpy(at(M), &in, 8);
    CHECK_EQ(sys6(c, NR_copy_file_range, f, M, h, 0, 4, 0), -L_EOVERFLOW);
    CHECK_EQ(sys6(c, NR_copy_file_range, f, 0, h, 0, 0, 0), 0);
    CHECK_EQ(sys6(c, NR_copy_file_range, 999, 0, h, 0, 4, 0), -L_EBADF);
    int64_t ap = gopen(c, "h", L_O_WRONLY | L_O_APPEND);
    CHECK_EQ(sys6(c, NR_copy_file_range, f, 0, ap, 0, 4, 0), -L_EBADF);
}
TEST(epoll_pwait2_takes_a_timespec_and_both_waits_apply_their_signal_mask)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t ep = S1(c, NR_epoll_create1, 0);
    CHECK(ep >= 0);
    if (ep < 0)
        return;
    int32_t p[2], q[2];
    two_pipes(c, p, q);
    uint32_t ev[4] = { 1, 0, 77, 0 };
    memcpy(at(M), ev, 16);
    CHECK_EQ(S4(c, NR_epoll_ctl, ep, 1, p[0], M), 0);
    int64_t ts[2] = { 0, 10000000 };
    memcpy(at(M + 0x40), ts, 16);
    CHECK_EQ(sys6(c, NR_epoll_pwait2, ep, M + 0x100, 4, M + 0x40, 0, 8), 0);
    CHECK_EQ(sys(c, NR_write, p[1], str(M + 0x80, "x"), 1, 0, 0), 1);
    CHECK_EQ(sys6(c, NR_epoll_pwait2, ep, M + 0x100, 4, 0, 0, 8), 1);
    uint64_t data;
    memcpy(&data, at(M + 0x100 + 8), 8);
    CHECK_EQ(data, 77);
    ts[1] = -1;
    memcpy(at(M + 0x40), ts, 16);
    CHECK_EQ(sys6(c, NR_epoll_pwait2, ep, M + 0x100, 4, M + 0x40, 0, 8), -L_EINVAL);
    ts[1] = 0;
    memcpy(at(M + 0x40), ts, 16);
    CHECK_EQ(sys6(c, NR_epoll_pwait2, ep, M + 0x100, 0, M + 0x40, 0, 8), -L_EINVAL);
    CHECK_EQ(sys6(c, NR_epoll_pwait2, 999, M + 0x100, 4, M + 0x40, 0, 8), -L_EBADF);
    uint64_t none = 0;
    memcpy(at(M + 0x60), &none, 8);
    CHECK_EQ(sys6(c, NR_epoll_pwait2, ep, M + 0x100, 4, M + 0x40, M + 0x60, 4), -L_EINVAL);
    CHECK_EQ(sys6(c, NR_epoll_pwait, ep, M + 0x100, 4, 0, M + 0x60, 4), -L_EINVAL);
    CHECK_EQ(sys6(c, NR_epoll_pwait2, ep, M + 0x100, 4, 8, 0, 8), -L_EFAULT);
    CHECK_EQ(sys(c, NR_read, p[0], M + 0x80, 1, 0, 0), 1);
    uint64_t usr1 = 1ull << 9;
    memcpy(at(M + 0x68), &usr1, 8);
    CHECK_EQ(S4(c, NR_rt_sigprocmask, 0, M + 0x68, 0, 8), 0);
    lx_signal_raise(10, 0);
    ts[1] = 10000000;
    memcpy(at(M + 0x40), ts, 16);
    CHECK_EQ(sys6(c, NR_epoll_pwait2, ep, M + 0x100, 4, M + 0x40, 0, 8), 0);
    uint64_t still;
    CHECK_EQ(S2(c, NR_rt_sigpending, M + 0x70, 8), 0);
    memcpy(&still, at(M + 0x70), 8);
    CHECK(still & usr1);
}
/** @brief Writes one byte to the host descriptor *arg after 50 ms, from a thread of its own. */
static void *write_later(void *arg)
{
    usleep(50000);
    hio_write(*(int *)arg, "w", 1);
    return NULL;
}

TEST(epoll_wakes_on_a_write_from_another_thread_and_reports_each_edge)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t ep = S1(c, NR_epoll_create1, 0);
    CHECK(ep >= 3);
    int32_t p[2], q[2];
    two_pipes(c, p, q);
    uint32_t et[4] = { 1u | (1u << 31), 0, 5, 0 }, lt[4] = { 1, 0, 6, 0 };
    memcpy(at(M), et, 16);
    memcpy(at(M + 0x10), lt, 16);
    CHECK_EQ(S4(c, NR_epoll_ctl, ep, 1, p[0], M), 0);
    CHECK_EQ(S4(c, NR_epoll_ctl, ep, 1, q[0], M + 0x10), 0);
    CHECK_EQ(sys6(c, NR_epoll_pwait, ep, M + 0x100, 4, 0, 0, 8), 0);
    CHECK_EQ(sys(c, NR_write, p[1], str(M + 0x80, "a"), 1, 0, 0), 1);
    CHECK_EQ(sys6(c, NR_epoll_pwait, ep, M + 0x100, 4, 0, 0, 8), 1);
    CHECK_EQ(*(uint64_t *)at(M + 0x108), 5);
    CHECK_EQ(sys6(c, NR_epoll_pwait, ep, M + 0x100, 4, 0, 0, 8), 0);
    CHECK_EQ(sys(c, NR_write, p[1], M + 0x80, 1, 0, 0), 1);
    CHECK_EQ(sys6(c, NR_epoll_pwait, ep, M + 0x100, 4, 0, 0, 8), 1);
    CHECK_EQ(sys(c, NR_read, p[0], M + 0x200, 8, 0, 0), 2);
    int qw = lx_host_fd(q[1]);
    pthread_t th;
    uint64_t t0 = rl_clock_ns();
    CHECK_EQ(pthread_create(&th, NULL, write_later, &qw), 0);
    CHECK_EQ(sys6(c, NR_epoll_pwait, ep, M + 0x100, 4, (uint64_t)-1, 0, 8), 1);
    uint64_t took = rl_clock_ns() - t0;
    pthread_join(th, NULL);
    CHECK_EQ(*(uint64_t *)at(M + 0x108), 6);
    CHECK(took >= 40000000ull && took < 2000000000ull);
    CHECK_EQ(sys(c, NR_read, q[0], M + 0x200, 8, 0, 0), 1);
    CHECK_EQ(sys6(c, NR_epoll_pwait, ep, M + 0x100, 4, 0, 0, 8), 0);
    int64_t sp = S4(c, NR_socketpair, 1, 1, 0, M + 0x300);
    if (sp == -L_EAFNOSUPPORT) {
        t_note("the host makes no socket pairs");
        return;
    }
    CHECK_EQ(sp, 0);
    int32_t sv[2];
    memcpy(sv, at(M + 0x300), 8);
    uint32_t sk[4] = { 1, 0, 7, 0 };
    memcpy(at(M + 0x20), sk, 16);
    CHECK_EQ(S4(c, NR_epoll_ctl, ep, 1, sv[0], M + 0x20), 0);
    CHECK_EQ(sys6(c, NR_epoll_pwait, ep, M + 0x100, 4, 0, 0, 8), 0);
    CHECK_EQ(sys(c, NR_write, sv[1], M + 0x80, 1, 0, 0), 1);
    CHECK_EQ(sys6(c, NR_epoll_pwait, ep, M + 0x100, 4, 1000, 0, 8), 1);
    CHECK_EQ(*(uint64_t *)at(M + 0x108), 7);
    CHECK_EQ(S4(c, NR_epoll_ctl, ep, 2, sv[0], 0), 0);
    CHECK_EQ(sys6(c, NR_epoll_pwait, ep, M + 0x100, 4, 0, 0, 8), 0);
}

static void put_iocb(uint64_t where, uint64_t data, uint16_t op, uint32_t fd, uint64_t buf, uint64_t n, int64_t off, uint32_t flags, uint32_t resfd)
{
    uint8_t b[64];
    memset(b, 0, sizeof b);
    memcpy(b, &data, 8);
    memcpy(b + 16, &op, 2);
    memcpy(b + 20, &fd, 4);
    memcpy(b + 24, &buf, 8);
    memcpy(b + 32, &n, 8);
    memcpy(b + 40, &off, 8);
    memcpy(b + 56, &flags, 4);
    memcpy(b + 60, &resfd, 4);
    memcpy(at(where), b, 64);
}

TEST(aio_contexts_run_reads_writes_and_flushes_with_the_kernels_errors)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    int64_t f = gopen(c, "f", L_O_RDWR), wo = gopen(c, "f", L_O_WRONLY);
    const uint64_t CTX = M, CB = M + 0x40, LIST = M + 0xc0, EV = M + 0x100, BUF = M + 0x300, TS = M + 0x380;
    uint64_t zero = 0;
    memcpy(at(CTX), &zero, 8);
    CHECK_EQ(S2(c, NR_io_setup, 0, CTX), -L_EINVAL);
    uint64_t five = 5;
    memcpy(at(CTX), &five, 8);
    CHECK_EQ(S2(c, NR_io_setup, 4, CTX), -L_EINVAL);
    memcpy(at(CTX), &zero, 8);
    CHECK_EQ(S2(c, NR_io_setup, 4, CTX), 0);
    uint64_t ctx;
    memcpy(&ctx, at(CTX), 8);
    CHECK(ctx != 0);
    uint32_t magic;
    memcpy(&magic, at(ctx + 16), 4);
    CHECK_EQ(magic, 0xa10a10a1u);
    put_iocb(CB, 42, 0, (uint32_t)f, BUF, 4, 3, 0, 0);
    memcpy(at(LIST), &(uint64_t){ CB }, 8);
    CHECK_EQ(S4(c, NR_io_submit, ctx, 1, LIST, 0), 1);
    int64_t ts[2] = { 1, 0 };
    memcpy(at(TS), ts, 16);
    CHECK_EQ(sys(c, NR_io_getevents, ctx, 1, 4, EV, TS), 1);
    uint64_t ev[4];
    memcpy(ev, at(EV), 32);
    CHECK_EQ(ev[0], 42);
    CHECK_EQ(ev[1], CB);
    CHECK_EQ(ev[2], 4);
    CHECK(memcmp(at(BUF), "3456", 4) == 0);
    ts[0] = 0;
    ts[1] = 1000000;
    memcpy(at(TS), ts, 16);
    CHECK_EQ(sys(c, NR_io_getevents, ctx, 1, 4, EV, TS), 0);
    CHECK_EQ(sys(c, NR_io_getevents, ctx, 5, 4, EV, TS), -L_EINVAL);
    CHECK_EQ(sys(c, NR_io_getevents, ctx, (uint64_t)-1, 4, EV, TS), -L_EINVAL);
    CHECK_EQ(sys(c, NR_io_getevents, 12345, 1, 4, EV, TS), -L_EINVAL);
    put_iocb(CB, 1, 99, (uint32_t)f, BUF, 4, 0, 0, 0);
    CHECK_EQ(S4(c, NR_io_submit, ctx, 1, LIST, 0), -L_EINVAL);
    put_iocb(CB, 1, 0, 999, BUF, 4, 0, 0, 0);
    CHECK_EQ(S4(c, NR_io_submit, ctx, 1, LIST, 0), -L_EBADF);
    put_iocb(CB, 1, 0, (uint32_t)f, BUF, 4, 0, 0, 0);
    at(CB + 48)[0] = 1;
    CHECK_EQ(S4(c, NR_io_submit, ctx, 1, LIST, 0), -L_EINVAL);
    CHECK_EQ(S4(c, NR_io_submit, ctx, 0, LIST, 0), 0);
    CHECK_EQ(S4(c, NR_io_submit, ctx, (uint64_t)-1, LIST, 0), -L_EINVAL);
    CHECK_EQ(S4(c, NR_io_submit, 12345, 1, LIST, 0), -L_EINVAL);
    put_iocb(CB, 3, 2, (uint32_t)f, 0, 0, 0, 0, 0);
    CHECK_EQ(S4(c, NR_io_submit, ctx, 1, LIST, 0), 1);
    CHECK_EQ(sys(c, NR_io_getevents, ctx, 1, 4, EV, 0), 1);
    memcpy(ev, at(EV), 32);
    CHECK_EQ(ev[2], 0);
    put_iocb(CB, 4, 0, (uint32_t)f, BUF, 4, 100, 0, 0);
    CHECK_EQ(S4(c, NR_io_submit, ctx, 1, LIST, 0), 1);
    CHECK_EQ(sys(c, NR_io_getevents, ctx, 1, 4, EV, 0), 1);
    memcpy(ev, at(EV), 32);
    CHECK_EQ(ev[2], 0);
    put_iocb(CB, 5, 0, (uint32_t)wo, BUF, 4, 0, 0, 0);
    CHECK_EQ(S4(c, NR_io_submit, ctx, 1, LIST, 0), -L_EBADF);
    CHECK_EQ(S4(c, NR_io_cancel, ctx, CB, EV, 0), -L_EINVAL);
    put_iov(M + 0x400, BUF, 2, BUF + 8, 2);
    put_iocb(CB, 6, 7, (uint32_t)f, M + 0x400, 2, 0, 0, 0);
    CHECK_EQ(S4(c, NR_io_submit, ctx, 1, LIST, 0), 1);
    CHECK_EQ(sys(c, NR_io_getevents, ctx, 1, 4, EV, 0), 1);
    memcpy(ev, at(EV), 32);
    CHECK_EQ(ev[2], 4);
    put_iocb(CB, 7, 6, (uint32_t)f, 0, 0, 0, 0, 0);
    CHECK_EQ(S4(c, NR_io_submit, ctx, 1, LIST, 0), -L_EINVAL);
    for (int i = 0; i < 5; i++) {
        put_iocb(M + 0x500 + 64 * (uint64_t)i, 10 + (uint64_t)i, 0, (uint32_t)f, BUF, 1, 0, 0, 0);
        uint64_t p = M + 0x500 + 64 * (uint64_t)i;
        memcpy(at(LIST + 8 * (uint64_t)i), &p, 8);
    }
    CHECK_EQ(S4(c, NR_io_submit, ctx, 5, LIST, 0), 5);
    CHECK_EQ(sys(c, NR_io_getevents, ctx, 0, 8, EV, 0), 5);
    CHECK_EQ(S1(c, NR_io_destroy, ctx), 0);
    CHECK_EQ(S1(c, NR_io_destroy, ctx), -L_EINVAL);
    CHECK_EQ(sys6(c, NR_io_pgetevents, ctx, 1, 4, EV, TS, 0), -L_EINVAL);
}

TEST(aio_resfd_poll_requests_and_cancel)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    int64_t f = gopen(c, "f", L_O_RDWR);
    const uint64_t CTX = M, CB = M + 0x40, LIST = M + 0xc0, EV = M + 0x100, TS = M + 0x380;
    memcpy(at(CTX), &(uint64_t){ 0 }, 8);
    CHECK_EQ(S2(c, NR_io_setup, 4, CTX), 0);
    uint64_t ctx;
    memcpy(&ctx, at(CTX), 8);
    memcpy(at(LIST), &(uint64_t){ CB }, 8);
    int64_t efd = S2(c, NR_eventfd2, 0, 0);
#if defined(__linux__)
    CHECK(efd >= 3);
    put_iocb(CB, 8, 1, (uint32_t)f, str(M + 0x600, "AB"), 2, 8, 1, (uint32_t)efd);
    CHECK_EQ(S4(c, NR_io_submit, ctx, 1, LIST, 0), 1);
    CHECK_EQ(sys(c, NR_read, efd, M + 0x700, 8, 0, 0), 8);
    CHECK_EQ(at(M + 0x700)[0], 1);
    CHECK_EQ(sys(c, NR_io_getevents, ctx, 1, 4, EV, 0), 1);
    uint64_t ev[4];
    memcpy(ev, at(EV), 32);
    CHECK_EQ(ev[2], 2);
#else
    CHECK_EQ(efd, -L_ENOSYS);
#endif
    put_iocb(CB, 9, 1, (uint32_t)f, M + 0x600, 2, 0, 1, (uint32_t)f);
    CHECK_EQ(S4(c, NR_io_submit, ctx, 1, LIST, 0), -L_EINVAL);
    int32_t p[2], q[2];
    two_pipes(c, p, q);
    put_iocb(CB, 7, 5, (uint32_t)p[0], 1, 0, 0, 0, 0);
    CHECK_EQ(S4(c, NR_io_submit, ctx, 1, LIST, 0), 1);
    int64_t ts[2] = { 0, 1000000 };
    memcpy(at(TS), ts, 16);
    CHECK_EQ(sys(c, NR_io_getevents, ctx, 1, 4, EV, TS), 0);
    CHECK_EQ(sys(c, NR_write, p[1], str(M + 0x600, "z"), 1, 0, 0), 1);
    CHECK_EQ(sys(c, NR_io_getevents, ctx, 1, 4, EV, TS), 1);
    uint64_t pe[4];
    memcpy(pe, at(EV), 32);
    CHECK_EQ(pe[0], 7);
    CHECK_EQ(pe[2], 65);
    CHECK_EQ(sys(c, NR_read, p[0], M + 0x700, 1, 0, 0), 1);
    CHECK_EQ(S4(c, NR_io_submit, ctx, 1, LIST, 0), 1);
    CHECK_EQ(S4(c, NR_io_cancel, ctx, CB, EV, 0), -L_EINPROGRESS);
    CHECK_EQ(sys(c, NR_io_getevents, ctx, 1, 4, EV, TS), 1);
    memcpy(pe, at(EV), 32);
    CHECK_EQ(pe[0], 7);
    CHECK_EQ(pe[2], 0);
    put_iocb(CB, 7, 5, (uint32_t)p[0], 1, 0, 1, 0, 0);
    CHECK_EQ(S4(c, NR_io_submit, ctx, 1, LIST, 0), -L_EINVAL);
    CHECK_EQ(S1(c, NR_io_destroy, ctx), 0);
}

TEST(ioprio_get_and_set_follow_the_kernel)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    CHECK_EQ(S2(c, NR_ioprio_get, 9, 0), -L_EINVAL);
    CHECK_EQ(S2(c, NR_ioprio_get, 1, 999999), -L_ESRCH);
    CHECK_EQ(S4(c, NR_ioprio_set, 1, 0, (2 << 13) | 4, 0), 0);
    CHECK_EQ(S2(c, NR_ioprio_get, 1, 0), (2 << 13) | 4);
    if (getuid() != 0)
        CHECK_EQ(S4(c, NR_ioprio_set, 1, 0, 1 << 13, 0), -L_EPERM);
    CHECK_EQ(S4(c, NR_ioprio_set, 1, 0, 5 << 13, 0), -L_EINVAL);
    CHECK_EQ(S4(c, NR_ioprio_set, 1, 0, 3 << 13, 0), 0);
    CHECK_EQ(S2(c, NR_ioprio_get, 1, 0), 3 << 13);
    CHECK_EQ(S4(c, NR_ioprio_set, 1, 0, 0, 0), 0);
    CHECK_EQ(S2(c, NR_ioprio_get, 1, 0), 0);
    CHECK_EQ(S4(c, NR_ioprio_set, 1, 0, 3, 0), -L_EINVAL);
}
static uint32_t ssi32(uint64_t where, unsigned i)
{
    uint32_t v;
    memcpy(&v, at(where + 4 * i), 4);
    return v;
}

TEST(signalfd_preserves_kernel_poll_and_syscall_payloads)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    uint64_t mask = (1ull << 28) | (1ull << 30);
    memcpy(at(M), &mask, 8);
    CHECK_EQ(S4(c, NR_rt_sigprocmask, 0, M, 0, 8), 0);
    int64_t s = S4(c, NR_signalfd4, (uint64_t)-1, M, 8, L_O_NONBLOCK);
    CHECK(s >= 0);
    const uint64_t B = M + 0x400;
    uint8_t info[L_SIGINFO_BYTES] = { 0 };
    uint32_t u = lx_siginfo_union_offset();
    CHECK_EQ(lx_arch_word, 8);
    const uint64_t band = 0x1234, call = 0x123456789ull;
    const uint32_t fd = 123, nr = 424, audit = 0xc000003e;
    const int32_t codes[] = { 1, -5 };
    for (size_t i = 0; i < sizeof codes / sizeof *codes; ++i) {
        memcpy(info, (uint32_t[]){ 29, 0, (uint32_t)codes[i] }, 12);
        memcpy(info + u, &band, 8);
        memcpy(info + u + 8, &fd, 4);
        lx_signal_post_info(NULL, 29, info);
        CHECK_EQ(S4(c, NR_read, s, B, 128, 0), 128);
        CHECK_EQ(ssi32(B, 0), 29);
        CHECK_EQ(ssi32(B, 2), (uint32_t)codes[i]);
        CHECK_EQ(ssi32(B, 5), fd);
        CHECK_EQ(ssi32(B, 7), band);
        CHECK_EQ(ssi32(B, 3), 0);
    }
    memcpy(info, (uint32_t[]){ 31, 0, 1 }, 12);
    memcpy(info + u, &call, 8);
    memcpy(info + u + 8, &nr, 4);
    memcpy(info + u + 12, &audit, 4);
    lx_signal_post_info(NULL, 31, info);
    CHECK_EQ(S4(c, NR_read, s, B, 128, 0), 128);
    CHECK_EQ(ssi32(B, 0), 31);
    CHECK_EQ(ssi32(B, 21), nr);
    uint64_t actual;
    memcpy(&actual, at(B + 88), 8);
    CHECK_EQ(actual, call);
    CHECK_EQ(ssi32(B, 24), audit);
    CHECK_EQ(ssi32(B, 3), 0);
    memcpy(info, (uint32_t[]){ 31, 0, (uint32_t)-1 }, 12);
    memcpy(info + u, (uint32_t[]){ 10, 1000 }, 8);
    memcpy(info + u + 8, (uint64_t[]){ 0x98765 }, 8);
    lx_signal_post_info(NULL, 31, info);
    CHECK_EQ(S4(c, NR_read, s, B, 128, 0), 128);
    CHECK_EQ(ssi32(B, 3), 10);
    CHECK_EQ(ssi32(B, 4), 1000);
    memcpy(&actual, at(B + 48), 8);
    CHECK_EQ(actual, 0x98765);
    CHECK_EQ(ssi32(B, 21), 0);
    CHECK_EQ(ssi32(B, 24), 0);
    CHECK_EQ(S1(c, NR_close, s), 0);
}

TEST(signalfd_reads_pending_signals_as_signalfd_siginfo)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    uint64_t usr1 = 1ull << 9, both = usr1 | (1ull << 11);
    memcpy(at(M), &usr1, 8);
    memcpy(at(M + 8), &both, 8);
    CHECK_EQ(S4(c, NR_rt_sigprocmask, 0, M + 8, 0, 8), 0);
    CHECK_EQ(S4(c, NR_signalfd4, (uint64_t)-1, M, 8, 1), -L_EINVAL);
    CHECK_EQ(S4(c, NR_signalfd4, (uint64_t)-1, M, 4, 0), -L_EINVAL);
    CHECK_EQ(S4(c, NR_signalfd4, (uint64_t)-1, M, 16, 0), -L_EINVAL);
    int64_t f = gopen(c, "/dev/null", L_O_RDONLY);
    CHECK_EQ(S4(c, NR_signalfd4, f, M, 8, 0), -L_EINVAL);
    CHECK_EQ(S4(c, NR_signalfd4, 999, M, 8, 0), -L_EBADF);
    CHECK_EQ(S4(c, NR_signalfd4, (uint64_t)-1, 8, 8, 0), -L_EFAULT);
    int64_t s = S4(c, NR_signalfd4, (uint64_t)-1, M, 8, L_O_NONBLOCK | L_O_CLOEXEC);
    CHECK(s >= 3);
    CHECK_EQ(S4(c, NR_fcntl, s, L_F_GETFD, 0, 0), 1);
    CHECK(S4(c, NR_fcntl, s, L_F_GETFL, 0, 0) & L_O_NONBLOCK);
    const uint64_t B = M + 0x400;
    CHECK_EQ(sys(c, NR_read, s, B, 128, 0, 0), -L_EAGAIN);
    CHECK_EQ(sys(c, NR_read, s, B, 64, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_write, s, B, 128, 0, 0), -L_EINVAL);
    int32_t pfd[2] = { (int32_t)s, 1 };
    memcpy(at(M + 0x40), pfd, 8);
    CHECK_EQ(S4(c, NR_ppoll, M + 0x40, 1, M + 0x60, 0), 0);
    lx_signal_raise(10, 0);
    CHECK_EQ(S4(c, NR_ppoll, M + 0x40, 1, M + 0x60, 0), 1);
    CHECK_EQ(sys(c, NR_read, s, B, 256, 0, 0), 128);
    CHECK_EQ(ssi32(B, 0), 10);
    CHECK_EQ(sys(c, NR_read, s, B, 128, 0, 0), -L_EAGAIN);
    CHECK_EQ(S4(c, NR_ppoll, M + 0x40, 1, M + 0x60, 0), 0);
    lx_signal_raise(12, 0);
    CHECK_EQ(sys(c, NR_read, s, B, 128, 0, 0), -L_EAGAIN);
    CHECK_EQ(S4(c, NR_signalfd4, s, M + 8, 8, 0), s);
    CHECK_EQ(sys(c, NR_read, s, B, 128, 0, 0), 128);
    CHECK_EQ(ssi32(B, 0), 12);
    int64_t ep = S1(c, NR_epoll_create1, 0);
    if (ep >= 0) {
        uint32_t ev[4] = { 1, 0, 9, 0 };
        memcpy(at(M + 0x80), ev, 16);
        CHECK_EQ(S4(c, NR_epoll_ctl, ep, 1, s, M + 0x80), 0);
        CHECK_EQ(sys6(c, NR_epoll_pwait, ep, M + 0x100, 2, 0, 0, 8), 0);
        lx_signal_raise(10, 0);
        CHECK_EQ(sys6(c, NR_epoll_pwait, ep, M + 0x100, 2, 0, 0, 8), 1);
        lx_signal_raise(12, 0);
        CHECK_EQ(sys(c, NR_read, s, B, 512, 0, 0), 256);
    }
    int64_t s2 = S1(c, NR_dup, s);
    CHECK(s2 >= 0);
    lx_signal_raise(10, 0);
    CHECK_EQ(sys(c, NR_read, s2, B, 128, 0, 0), 128);
    CHECK_EQ(S1(c, NR_close, s), 0);
    CHECK_EQ(sys(c, NR_read, s2, B, 128, 0, 0), -L_EAGAIN);
    CHECK_EQ(S1(c, NR_close, s2), 0);
    uint64_t kill_stop = (1ull << 8) | (1ull << 18);
    memcpy(at(M + 0x10), &kill_stop, 8);
    int64_t k = S4(c, NR_signalfd4, (uint64_t)-1, M + 0x10, 8, L_O_NONBLOCK);
    CHECK(k >= 0);
    CHECK_EQ(sys(c, NR_read, k, B, 128, 0, 0), -L_EAGAIN);
}
TEST(pidfd_open_and_pidfd_getfd_follow_the_kernel)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t me = S0(c, NR_getpid);
    int64_t pf = S2(c, NR_pidfd_open, me, 0);
    CHECK(pf >= 3);
    CHECK_EQ(lx_pidfd_pid((int)pf), me);
    CHECK(!lx_pidfd_is_thread((int)pf));
    CHECK_EQ(S4(c, NR_fcntl, pf, L_F_GETFD, 0, 0), 1);
    CHECK_EQ(S2(c, NR_pidfd_open, me, 1), -L_EINVAL);
    CHECK_EQ(S2(c, NR_pidfd_open, (uint64_t)-1, 0), -L_EINVAL);
    CHECK_EQ(S2(c, NR_pidfd_open, 0, 0), -L_EINVAL);
    CHECK_EQ(S2(c, NR_pidfd_open, 999999, 0), -L_ESRCH);
    int64_t nb = S2(c, NR_pidfd_open, me, L_O_NONBLOCK);
    CHECK(nb >= 3);
    CHECK(S4(c, NR_fcntl, nb, L_F_GETFL, 0, 0) & L_O_NONBLOCK);
    CHECK_EQ(sys(c, NR_read, pf, M, 4, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_write, pf, M, 4, 0, 0), -L_EINVAL);
    int32_t pfd[2] = { (int32_t)pf, 1 };
    memcpy(at(M + 0x40), pfd, 8);
    int64_t zero[2] = { 0, 0 };
    memcpy(at(M + 0x60), zero, 16);
    CHECK_EQ(S4(c, NR_ppoll, M + 0x40, 1, M + 0x60, 0), 0);
    int64_t dn = gopen(c, "/dev/null", L_O_RDONLY);
    int64_t g = S4(c, NR_pidfd_getfd, pf, dn, 0, 0);
    CHECK(g >= 3);
    CHECK_EQ(S4(c, NR_fcntl, g, L_F_GETFD, 0, 0), 1);
    CHECK_EQ(S4(c, NR_pidfd_getfd, pf, dn, 1, 0), -L_EINVAL);
    CHECK_EQ(S4(c, NR_pidfd_getfd, pf, 999, 0, 0), -L_EBADF);
    CHECK_EQ(S4(c, NR_pidfd_getfd, dn, dn, 0, 0), -L_EBADF);
    CHECK_EQ(S4(c, NR_pidfd_getfd, 998, dn, 0, 0), -L_EBADF);
    CHECK_EQ(lx_pidfd_pid((int)dn), -L_EBADF);
    CHECK_EQ(lx_pidfd_pid(998), -L_EBADF);
    uint32_t fl = 7;
    CHECK(lx_pidfd_lookup != NULL);
    CHECK_EQ(lx_pidfd_lookup((int)pf, &fl), me);
    CHECK_EQ(fl, 0);
    CHECK_EQ(lx_pidfd_lookup((int)dn, &fl), -L_EBADF);
    CHECK_EQ(S4(c, NR_pidfd_send_signal, pf, 0, 0, 0), 0);
    CHECK_EQ(S4(c, NR_pidfd_send_signal, dn, 0, 0, 0), -L_EBADF);
    int64_t pd = S1(c, NR_dup, pf);
    CHECK(pd >= 3);
    CHECK_EQ(lx_pidfd_pid((int)pd), me);
    CHECK_EQ(S1(c, NR_close, pf), 0);
    CHECK_EQ(lx_pidfd_pid((int)pd), me);
    CHECK_EQ(S4(c, NR_dup3, pd, 50, 0, 0), 50);
    CHECK_EQ(lx_pidfd_pid(50), me);
#if !defined(_WIN32)
    int64_t child = sys(c, NR_clone, 17, 0, 0, 0, 0);
    if (child == 0)
        _exit(3);
    CHECK(child > 0);
    int64_t cf = S2(c, NR_pidfd_open, child, 0);
    CHECK(cf >= 3);
    CHECK_EQ(lx_pidfd_pid((int)cf), child);
    pfd[0] = (int32_t)cf;
    memcpy(at(M + 0x40), pfd, 8);
    int64_t two[2] = { 2, 0 };
    memcpy(at(M + 0x60), two, 16);
    CHECK_EQ(S4(c, NR_ppoll, M + 0x40, 1, M + 0x60, 0), 1);
    CHECK_EQ(S4(c, NR_pidfd_getfd, cf, 0, 0, 0), -L_ESRCH);
    CHECK(S2(c, NR_pidfd_open, child, 0) >= 3);
    CHECK_EQ(sys(c, NR_wait4, child, 0, 0, 0, 0), child);
    CHECK_EQ(S2(c, NR_pidfd_open, child, 0), -L_ESRCH);
#endif
}
static void drop_caps(rl_ctx *c)
{
    uint32_t hdr[2] = { 0x20080522u, 0 };
    uint32_t data[6] = { 0, 0, 0, 0, 0, 0 };
    memcpy(at(M + 0xf00), hdr, 8);
    memcpy(at(M + 0xf10), data, 24);
    CHECK_EQ(S2(c, NR_capset, M + 0xf00, M + 0xf10), 0);
}

TEST(mount_setattr_changes_basic_flags_of_a_named_guest_mount)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint32_t root[3] = { 0, 0, 0 };
    lx_cred_seed(root, root, NULL, 0, true);
    fixture();
    uint64_t point = str(M, "dd");
    CHECK_EQ(sys(c, NR_mount, str(M + 0x80, "none"), point, str(M + 0x100, "tmpfs"), 0, 0), 0);
    const uint64_t A = M + 0x200, B = M + 0x400;
    uint64_t attr[5] = { 1 | 2 | 4 | 8, 0, 0, 0, 0 };
    memcpy(at(A), attr, sizeof(attr));
    CHECK_EQ(sys(c, NR_mount_setattr, CWD, point, 0, A, 32), 0);
    CHECK_EQ(gopen(c, "dd/blocked", L_O_CREAT | L_O_WRONLY), -L_EROFS);
    CHECK_EQ(S2(c, NR_statfs, point, B), 0);
    l_statfs st;
    memcpy(&st, at(B), sizeof st);
    CHECK_EQ(st.f_flags & 15, 15);
    attr[0] = 0;
    attr[1] = 15;
    attr[4] = 1;
    memcpy(at(A), attr, sizeof(attr));
    CHECK_EQ(sys(c, NR_mount_setattr, CWD, point, 0, A, 40), -L_E2BIG);
    CHECK_EQ(gopen(c, "dd/blocked", L_O_CREAT | L_O_WRONLY), -L_EROFS);
    attr[4] = 0;
    memcpy(at(A), attr, sizeof(attr));
    CHECK_EQ(sys(c, NR_mount_setattr, CWD, point, 0, A, 40), 0);
    int64_t f = gopen(c, "dd/allowed", L_O_CREAT | L_O_WRONLY);
    CHECK(f >= 0);
    CHECK_EQ(S1(c, NR_close, f), 0);
    CHECK_EQ(S2(c, NR_statfs, point, B), 0);
    memcpy(&st, at(B), sizeof st);
    CHECK_EQ(st.f_flags & 15, 0);
    CHECK_EQ(S2(c, NR_umount2, point, 2), 0);
}

TEST(move_mount_relocates_an_attached_guest_mount)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint32_t root[3] = { 0, 0, 0 };
    lx_cred_seed(root, root, NULL, 0, true);
    fixture();
    uint64_t from = str(M, "dd"), dest = str(M + 0x80, "dest");
    CHECK_EQ(S4(c, NR_mkdirat, CWD, dest, 0755, 0), 0);
    CHECK_EQ(sys(c, NR_mount, str(M + 0x100, "none"), from, str(M + 0x180, "tmpfs"), 0, 0), 0);
    int64_t fd = gopen(c, "dd/probe", L_O_CREAT | L_O_WRONLY);
    CHECK(fd >= 0);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    int64_t base = gopen(c, ".", L_O_RDONLY | L_O_DIRECTORY);
    CHECK(base >= 0);
    CHECK_EQ(sys(c, NR_move_mount, base, from, base, dest, 0x1000), -L_EINVAL);
    CHECK_EQ(sys(c, NR_move_mount, base, 0, base, dest, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_move_mount, base, from, base, dest, 0), 0);
    CHECK_EQ(gopen(c, "dd/probe", L_O_RDONLY), -L_ENOENT);
    fd = gopen(c, "dest/probe", L_O_RDONLY);
    CHECK(fd >= 0);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    CHECK_EQ(S1(c, NR_close, base), 0);
    CHECK_EQ(S2(c, NR_umount2, dest, 2), 0);
    CHECK_EQ(gopen(c, "dest/probe", L_O_RDONLY), -L_ENOENT);
}

#if defined(__linux__)
TEST(exec_keeps_mount_objects_and_their_aliases)
{
    bool resumed = getenv("RELIFT_LINUX_EXEC") != NULL;
    T_SCOPED_DIR(d);
    rl_linux_program self = prog;
    self.exec_path = ".";
    if (!resumed) {
        CHECK(t_scoped_dir_make(&d, "relift-fs-XXXXXX"));
        CHECK_EQ(chdir(d.path), 0);
    }
    rl_ctx *c = NULL;
    CHECK_EQ(lx_start(&self, 1, g_args, &c), 0);
    CHECK(c != NULL);
    const uint32_t ids[3] = { 0, 0, 0 };
    lx_cred_seed(ids, ids, NULL, 0, true);
    uint64_t src = str(M + 512, "src"), dir = str(M + 576, "dst"), clone = str(M + 640, "clone");
    if (resumed) {
        CHECK_EQ(S2(c, NR_fcntl, 32, L_F_GETFD), 0);
        CHECK_EQ(S2(c, NR_fcntl, 3, L_F_GETFD), -L_EBADF);
        CHECK_EQ(S2(c, NR_fcntl, 4, L_F_GETFD), -L_EBADF);
        CHECK_EQ(S2(c, NR_fcntl, 5, L_F_GETFD), -L_EBADF);
        CHECK_EQ(S2(c, NR_fcntl, 9, L_F_GETFD), -L_EBADF);
        CHECK(lx.fds[32].object && lx.fds[32].object == lx.fds[33].object);
        CHECK(lx.fds[34].object && lx.fds[34].object == lx.fds[35].object);
        CHECK(lx.fds[8].mount_id != 0);
        CHECK_EQ(S2(c, NR_umount2, src, 0), -L_EBUSY);
        CHECK_EQ(sys(c, NR_fsconfig, 32, 6, 0, 0, 0), 0);
        CHECK_EQ(S1(c, NR_close, 32), 0);
        CHECK(S2(c, NR_fsmount, 33, 0) >= 0);
        uint64_t empty = str(M + 64, "");
        CHECK_EQ(sys(c, NR_move_mount, 34, empty, CWD, dir, 4), 0);
        CHECK_EQ(sys(c, NR_move_mount, 35, empty, CWD, dir, 4), -L_EINVAL);
        CHECK_EQ(sys(c, NR_move_mount, 7, empty, CWD, clone, 4), 0);
        CHECK_EQ(sys(c, NR_fsconfig, 6, 7, 0, 0, 0), 0);
        CHECK_EQ(gopen(c, "clone/file", L_O_WRONLY), -L_EROFS);
        CHECK_EQ(S4(c, NR_close_range, 3, 35, 0, 0), 0);
        lx_mnt_exit();
        return;
    }
    uint64_t fs = str(M, "tmpfs");
    CHECK_EQ(S2(c, NR_fsopen, fs, 1), 3);
    CHECK_EQ(S2(c, NR_fsopen, fs, 1), 4);
    CHECK_EQ(sys(c, NR_fsconfig, 4, 6, 0, 0, 0), 0);
    CHECK_EQ(S2(c, NR_fsmount, 4, 1), 5);
    CHECK_EQ(S4(c, NR_mkdirat, CWD, src, 0755, 0), 0);
    CHECK_EQ(S4(c, NR_mkdirat, CWD, dir, 0755, 0), 0);
    CHECK_EQ(S4(c, NR_mkdirat, CWD, clone, 0755, 0), 0);
    CHECK_EQ(sys(c, NR_mount, 0, src, fs, 0, 0), 0);
    CHECK_EQ(S1(c, NR_close, gopen(c, "src/file", L_O_CREAT | L_O_WRONLY)), 0);
    CHECK_EQ(S4(c, NR_fspick, CWD, src, 0, 0), 6);
    CHECK_EQ(sys(c, NR_fsconfig, 6, 0, str(M + 64, "ro"), 0, 0), 0);
    CHECK_EQ(S4(c, NR_open_tree, CWD, src, 1, 0), 7);
    CHECK_EQ(gopen(c, "src/file", L_O_RDONLY), 8);
    CHECK_EQ(S4(c, NR_open_tree, CWD, src, 1 | L_O_CLOEXEC, 0), 9);
    for (int i = 32; i < 36; i++)
        CHECK_EQ(S4(c, NR_dup3, i < 34 ? 3 : 5, i, 0, 0), i);
    int64_t pid = S1(c, NR_clone, L_SIGCHLD);
    CHECK(pid >= 0);
    if (!pid) {
        uint64_t args[] = { str(M, "linux_tests"), 0, str(M + 64, "RELIFT_TEST_ONE=exec_keeps_mount_objects_and_their_aliases"), 0 };
        if (!lx_put_u64s(M + 256, args, 4))
            _exit(98);
        S4(c, NR_execve, str(M + 160, "/proc/self/exe"), M + 256, M + 272, 0);
        _exit(99);
    }
    int status;
    CHECK_EQ(waitpid((pid_t)pid, &status, 0), pid);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
    CHECK_EQ(S2(c, NR_fsmount, 3, 0), -L_EBUSY);
    CHECK_EQ(S4(c, NR_close_range, 3, 35, 0, 0), 0);
    CHECK_EQ(gopen(c, "src/file", L_O_WRONLY), -L_EROFS);
    CHECK_EQ(S2(c, NR_umount2, clone, 0), 0);
    CHECK_EQ(S2(c, NR_umount2, dir, 0), 0);
    CHECK_EQ(S2(c, NR_umount2, src, 0), 0);
}

TEST(event_descriptors_do_not_replace_a_live_filesystem_context)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint32_t ids[3] = { 0, 0, 0 };
    lx_cred_seed(ids, ids, NULL, 0, true);
    int64_t ctx = S2(c, NR_fsopen, str(M, "tmpfs"), 0);
    CHECK(ctx >= 0);
    int64_t event = S2(c, NR_eventfd2, 0, 0);
    CHECK(event >= 0 && event != ctx);
    CHECK_EQ(S1(c, NR_close, event), 0);
    CHECK_EQ(sys(c, NR_fsconfig, ctx, 6, 0, 0, 0), 0);
    CHECK_EQ(S1(c, NR_close, ctx), 0);
}
#endif

TEST(tmpfs_context_is_shared_by_its_duplicated_descriptors)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint32_t ids[3] = { 0, 0, 0 };
    lx_cred_seed(ids, ids, NULL, 0, true);
    const uint64_t fs = str(M, "tmpfs"), key = str(M + 0x40, "mode"), value = str(M + 0x80, "0700");
    CHECK_EQ(S2(c, NR_fsopen, fs, 2), -L_EINVAL);
    CHECK_EQ(S2(c, NR_fsopen, 8, 0), -L_EFAULT);
    int64_t ctx = S2(c, NR_fsopen, fs, 1);
    CHECK(ctx >= 0);
    CHECK_EQ(S2(c, NR_fcntl, ctx, L_F_GETFD), L_FD_CLOEXEC);
    int64_t alias = S1(c, NR_dup, ctx);
    CHECK(alias >= 0 && alias != ctx);
    CHECK_EQ(S2(c, NR_fcntl, alias, L_F_GETFD), 0);
    CHECK_EQ(S1(c, NR_close, ctx), 0);
    CHECK_EQ(sys(c, NR_fsconfig, ctx, 1, key, value, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_fsconfig, alias, 1, key, value, 0), 0);
    CHECK_EQ(sys(c, NR_fsconfig, alias, 6, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_fsconfig, alias, 1, key, value, 0), -L_EBUSY);
    int64_t copy = S4(c, NR_fcntl, alias, L_F_DUPFD_CLOEXEC, 10, 0);
    CHECK(copy >= 10);
    CHECK_EQ(S2(c, NR_fcntl, copy, L_F_GETFD), L_FD_CLOEXEC);
    CHECK_EQ(S4(c, NR_dup3, copy, copy + 1, 0, 0), copy + 1);
    CHECK_EQ(S1(c, NR_close, alias), 0);
    CHECK_EQ(S4(c, NR_close_range, copy, copy + 1, 0, 0), 0);
    CHECK_EQ(sys(c, NR_fsconfig, copy + 1, 1, key, value, 0), -L_EBADF);
}

TEST(mount_family_answers_an_unprivileged_caller_as_the_kernel_does)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    drop_caps(c);
    const uint64_t BAD = 8, DIR = str(M, "dir"), F = str(M + 0x20, "f"), NODIR = str(M + 0x40, "nodir"), NONE = str(M + 0x60, "none"), TMPFS = str(M + 0x80, "tmpfs"), EMPTY = str(M + 0xa0, "");
    S4(c, NR_mkdirat, (uint64_t)-100, DIR, 0755, 0);
    CHECK_EQ(sys(c, NR_mount, NONE, DIR, TMPFS, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_mount, NONE, NODIR, TMPFS, 0, 0), -L_ENOENT);
    CHECK_EQ(sys(c, NR_mount, NONE, F, TMPFS, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_mount, BAD, DIR, TMPFS, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_mount, NONE, DIR, BAD, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_mount, NONE, BAD, TMPFS, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_mount, NONE, DIR, TMPFS, 0, BAD), -L_EFAULT);
    CHECK_EQ(sys(c, NR_mount, NONE, DIR, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_mount, 0, DIR, 0, 0x20, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_mount, NONE, DIR, TMPFS, 0x80000000u, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_mount, NONE, NODIR, TMPFS, 0x80000000u, 0), -L_ENOENT);
    CHECK_EQ(sys(c, NR_mount, NONE, DIR, TMPFS, 0xC0ED0000u, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_mount, NONE, EMPTY, TMPFS, 0, 0), -L_ENOENT);
    CHECK_EQ(sys(c, NR_mount, NONE, str(M + 0xc0, "f/x"), TMPFS, 0, 0), -L_ENOTDIR);
    CHECK_EQ(S2(c, NR_umount2, DIR, 0), -L_EPERM);
    CHECK_EQ(S2(c, NR_umount2, NODIR, 0), -L_ENOENT);
    CHECK_EQ(S2(c, NR_umount2, DIR, 0x100), -L_EINVAL);
    CHECK_EQ(S2(c, NR_umount2, NODIR, 0x100), -L_EINVAL);
    CHECK_EQ(S2(c, NR_umount2, DIR, 5), -L_EPERM);
    CHECK_EQ(S2(c, NR_umount2, BAD, 0), -L_EFAULT);
    CHECK_EQ(S2(c, NR_umount2, EMPTY, 0), -L_ENOENT);
    CHECK_EQ(S2(c, NR_pivot_root, str(M + 0xe0, "."), DIR), -L_EPERM);
    CHECK_EQ(S2(c, NR_pivot_root, BAD, BAD), -L_EFAULT);
    CHECK_EQ(S2(c, NR_pivot_root, NODIR, NODIR), -L_ENOENT);
    CHECK_EQ(S2(c, NR_pivot_root, F, DIR), -L_ENOTDIR);
    CHECK_EQ(S2(c, NR_pivot_root, DIR, F), -L_ENOTDIR);
    CHECK_EQ(S2(c, NR_pivot_root, NODIR, BAD), -L_ENOENT);
    CHECK_EQ(S2(c, NR_swapon, F, 0), -L_EPERM);
    CHECK_EQ(S2(c, NR_swapon, F, 0x40000000), -L_EINVAL);
    CHECK_EQ(S2(c, NR_swapon, BAD, 0), -L_EPERM);
    CHECK_EQ(S1(c, NR_swapoff, F), -L_EPERM);
    CHECK_EQ(S1(c, NR_swapoff, BAD), -L_EPERM);
    CHECK_EQ(S2(c, NR_fsopen, TMPFS, 0), -L_EPERM);
    CHECK_EQ(S2(c, NR_fsopen, TMPFS, 2), -L_EPERM);
    CHECK_EQ(S2(c, NR_fsopen, BAD, 0), -L_EPERM);
    int64_t ff = gopen(c, "f", L_O_RDONLY);
    CHECK_EQ(sys(c, NR_fsconfig, (uint64_t)-1, 6, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_fsconfig, 999, 6, 0, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_fsconfig, ff, 6, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_fsconfig, ff, 99, 0, 0, 0), -L_ENOTSUP);
    CHECK_EQ(sys(c, NR_fsconfig, ff, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_fsconfig, ff, 1, F, F, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_fsmount, ff, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_fsmount, ff, 4, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_fsmount, ff, 4, 0x10000000, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_fsmount, ff, 0, 0x10000000, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_fspick, (uint64_t)-100, str(M + 0xe0, "."), 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_fspick, (uint64_t)-100, str(M + 0xe0, "."), 0x100, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_move_mount, (uint64_t)-100, DIR, (uint64_t)-100, DIR, 0), -L_EPERM);
    CHECK_EQ(sys(c, NR_move_mount, (uint64_t)-100, DIR, (uint64_t)-100, DIR, 0x1000), -L_EPERM);
    uint64_t attr[4] = { 1, 0, 0, 0 };
    memcpy(at(M + 0x200), attr, 32);
    CHECK_EQ(sys(c, NR_mount_setattr, (uint64_t)-100, str(M + 0xe0, "."), 0, M + 0x200, 32), -L_EPERM);
    CHECK_EQ(sys(c, NR_mount_setattr, (uint64_t)-100, str(M + 0xe0, "."), 1, M + 0x200, 32), -L_EINVAL);
    CHECK_EQ(sys(c, NR_mount_setattr, (uint64_t)-100, str(M + 0xe0, "."), 0, M + 0x200, 8), -L_EINVAL);
    CHECK_EQ(sys(c, NR_mount_setattr, (uint64_t)-100, str(M + 0xe0, "."), 0, M + 0x200, 8192), -L_E2BIG);
    CHECK_EQ(sys(c, NR_mount_setattr, (uint64_t)-100, NODIR, 0, M + 0x200, 32), -L_EPERM);
    CHECK_EQ(sys(c, NR_mount_setattr, (uint64_t)-100, str(M + 0xe0, "."), 0, BAD, 32), -L_EPERM);
    const uint32_t GETFMT = 0x800004u << 8, SYNC = 0x800001u << 8, GETQUOTA = 0x800007u << 8, QUOTAON = 0x800002u << 8;
    CHECK_EQ(S4(c, NR_quotactl, SYNC, 0, 0, 0), 0);
    CHECK_EQ(S4(c, NR_quotactl, SYNC | 5, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(S4(c, NR_quotactl, GETFMT, NODIR, 0, M + 0x300), -L_ENOENT);
    CHECK_EQ(S4(c, NR_quotactl, GETFMT, F, 0, M + 0x300), -15);
    CHECK_EQ(S4(c, NR_quotactl, GETFMT, DIR, 0, M + 0x300), -15);
    CHECK_EQ(S4(c, NR_quotactl, GETFMT | 7, F, 0, M + 0x300), -L_EINVAL);
    CHECK_EQ(S4(c, NR_quotactl, GETFMT, BAD, 0, M + 0x300), -L_EFAULT);
    CHECK_EQ(S4(c, NR_quotactl, GETFMT, 0, 0, M + 0x300), -L_ENODEV);
    int64_t dfd = gopen(c, ".", L_O_RDONLY | L_O_DIRECTORY);
    CHECK_EQ(S4(c, NR_quotactl_fd, 999, GETFMT, 0, M + 0x300), -L_EBADF);
    CHECK_EQ(S4(c, NR_quotactl_fd, dfd, GETFMT | 7, 0, M + 0x300), -L_EINVAL);
    CHECK_EQ(S4(c, NR_quotactl_fd, dfd, QUOTAON, 2, 0), -L_EPERM);
    CHECK_EQ(S4(c, NR_quotactl_fd, dfd, 0x800099u << 8, 0, M + 0x300), -L_EPERM);
    if (lx_cred_cur()->euid != 0)
        CHECK_EQ(S4(c, NR_quotactl_fd, dfd, GETQUOTA, 0, M + 0x300), -L_EPERM);
    int64_t fmt = S4(c, NR_quotactl_fd, dfd, GETFMT, 0, M + 0x300);
#if defined(__linux__)
    CHECK(fmt == 0 || fmt == -L_ESRCH || fmt == -L_ENOSYS || fmt == -L_ENOTSUP);
#else
    CHECK_EQ(fmt, -L_ESRCH);
#endif
}

#if defined(__linux__)
/** @brief The whole of a host file into buf (NUL-ended): its length, or -1. */
static long slurp(const char *path, char *buf, size_t cap)
{
    int f = open(path, O_RDONLY | O_CLOEXEC);
    if (f < 0)
        return -1;
    size_t n = 0;
    ssize_t r;
    while (n + 1 < cap && (r = read(f, buf + n, cap - 1 - n)) > 0)
        n += (size_t)r;
    int saved = errno;
    close(f);
    if (n + 1 < cap && r < 0) {
        errno = saved;
        return -1;
    }
    buf[n] = 0;
    return (long)n;
}

/** @brief Makes this (single-threaded, just forked) process root of a new user namespace with its own mount namespace: true, or false when the host allows no user namespaces. */
static bool become_ns_root(void)
{
    uid_t uid = getuid();
    gid_t gid = getgid();
    if (unshare(CLONE_NEWUSER | CLONE_NEWNS) < 0)
        return false;
    char m[64];
    int f = open("/proc/self/setgroups", O_WRONLY);
    if (f >= 0) {
        (void)!write(f, "deny", 4);
        close(f);
    }
    snprintf(m, sizeof m, "0 %u 1", (unsigned)uid);
    f = open("/proc/self/uid_map", O_WRONLY);
    if (f < 0 || write(f, m, strlen(m)) < 0)
        return false;
    close(f);
    snprintf(m, sizeof m, "0 %u 1", (unsigned)gid);
    f = open("/proc/self/gid_map", O_WRONLY);
    if (f < 0 || write(f, m, strlen(m)) < 0)
        return false;
    close(f);
    return geteuid() == 0;
}

/** @brief Counts a failed check of privileged_child, naming it on stderr: 1 when cond is true, else 0. */
static int failed(bool cond, const char *what, int line)
{
    if (cond)
        fprintf(stderr, "  privileged check failed: %s (line %d)\n", what, line);
    return cond;
}

/** @brief In a child where relift itself is privileged: a guest with every capability runs the mount, swap and quota-set calls, and none changes the host. The exit status is the count of failed checks, 77 when user namespaces are off. */
static int privileged_child(t_scoped_dir *d)
{
    if (!become_ns_root())
        return 77;
    static char before[1 << 16], after[1 << 16], swaps0[4096], swaps1[4096];
    if (slurp("/proc/self/mountinfo", before, sizeof before) < 0)
        return 90;
    slurp("/proc/swaps", swaps0, sizeof swaps0);
    rl_ctx *c = boot(d);
    if (!c)
        return 91;
    const uint32_t ids[3] = { 0, 0, 0 };
    lx_cred_seed(ids, ids, NULL, 0, true);
    int bad = !lx_cred_capable(21);
    fixture();
    S4(c, NR_mkdirat, (uint64_t)-100, str(M, "dir"), 0755, 0);
    const uint64_t DIR = str(M, "dir"), ROOT = str(M + 0x20, "/"), TMPFS = str(M + 0x40, "tmpfs"), NONE = str(M + 0x60, "none"), F = str(M + 0x80, "f");
    bad += failed(sys(c, NR_mount, NONE, DIR, TMPFS, 0, 0) != 0, "sys(c, NR_mount, NONE, DIR, TMPFS, 0, 0) != 0", __LINE__);
    bad += failed(sys(c, NR_mount, DIR, DIR, 0, 0x1000, 0) != 0, "sys(c, NR_mount, DIR, DIR, 0, 0x1000, 0) != 0", __LINE__);
    bad += failed(sys(c, NR_mount, 0, ROOT, 0, 0x21, 0) != -L_EPERM, "sys(c, NR_mount, 0, ROOT, 0, 0x21, 0) != -L_EPERM", __LINE__);
    bad += failed(S2(c, NR_umount2, ROOT, 2) != -L_EINVAL, "S2(c, NR_umount2, ROOT, 2) != -L_EINVAL", __LINE__);
    bad += failed(S2(c, NR_umount2, DIR, 2) != 0, "S2(c, NR_umount2, DIR, 2) != 0", __LINE__);
    bad += failed(S2(c, NR_pivot_root, DIR, DIR) != 0, "S2(c, NR_pivot_root, DIR, DIR) != 0", __LINE__);
    bad += failed(S2(c, NR_swapon, F, 0) != -L_EPERM, "S2(c, NR_swapon, F, 0) != -L_EPERM", __LINE__);
    bad += failed(S1(c, NR_swapoff, F) != -L_EPERM, "S1(c, NR_swapoff, F) != -L_EPERM", __LINE__);
    int64_t context = S2(c, NR_fsopen, TMPFS, 0);
    bad += failed(context < 0, "guest tmpfs context did not open", __LINE__);
    if (context >= 0)
        S1(c, NR_close, context);
    bad += failed(sys(c, NR_fspick, (uint64_t)-100, ROOT, 0x80, 0, 0) != -L_EINVAL, "fspick accepted an unknown flag", __LINE__);
    bad += failed(sys(c, NR_fsmount, 9999, 0, 0, 0, 0) != -L_EBADF, "fsmount accepted an unopened context", __LINE__);
    bad += failed(sys(c, NR_move_mount, (uint64_t)-100, DIR, (uint64_t)-100, ROOT, 4) != -L_EPERM, "move_mount with F_EMPTY_PATH is not supported", __LINE__);
    uint64_t attr[4] = { 1, 0, 0, 0 };
    memcpy(at(M + 0x200), attr, 32);
    bad += failed(sys(c, NR_mount_setattr, (uint64_t)-100, ROOT, 0x8000, M + 0x200, 32) != -L_EPERM, "sys(c, NR_mount_setattr, (uint64_t)-100, ROOT, 0x8000, M + 0x200, 32) != -L_EPERM", __LINE__);
    int64_t dfd = gopen(c, ".", L_O_RDONLY | L_O_DIRECTORY);
    bad += failed(S4(c, NR_quotactl_fd, dfd, 0x800002u << 8, 2, 0) != -L_EPERM, "S4(c, NR_quotactl_fd, dfd, 0x800002u << 8, 2, 0) != -L_EPERM", __LINE__);
    bad += failed(S4(c, NR_quotactl_fd, dfd, 0x800003u << 8, 0, 0) != -L_EPERM, "S4(c, NR_quotactl_fd, dfd, 0x800003u << 8, 0, 0) != -L_EPERM", __LINE__);
    bad += failed(S4(c, NR_quotactl_fd, dfd, 0x800008u << 8, 0, M + 0x300) != -L_EPERM, "S4(c, NR_quotactl_fd, dfd, 0x800008u << 8, 0, M + 0x300) != -L_EPERM", __LINE__);
    bad += failed(S4(c, NR_quotactl_fd, dfd, 0x800006u << 8, 0, M + 0x300) != -L_EPERM, "S4(c, NR_quotactl_fd, dfd, 0x800006u << 8, 0, M + 0x300) != -L_EPERM", __LINE__);
    bad += failed(S4(c, NR_quotactl_fd, dfd, 0x800099u << 8, 0, M + 0x300) != -L_EINVAL, "S4(c, NR_quotactl_fd, dfd, 0x800099u << 8, 0, M + 0x300) != -L_EINVAL", __LINE__);
    if (slurp("/proc/self/mountinfo", after, sizeof after) < 0)
        return 92;
    slurp("/proc/swaps", swaps1, sizeof swaps1);
    bad += failed(strcmp(before, after) != 0, "strcmp(before, after) != 0", __LINE__);
    bad += failed(strcmp(swaps0, swaps1) != 0, "strcmp(swaps0, swaps1) != 0", __LINE__);
    return bad;
}
#endif

TEST(mount_swap_and_quota_sets_never_reach_the_host_even_when_relift_is_root)
{
    T_SCOPED_DIR(d);
#if defined(__linux__)
    fflush(NULL);
    pid_t p = fork();
    if (p == 0)
        _exit(privileged_child(&d));
    CHECK(p > 0);
    int st = 0;
    CHECK_EQ(waitpid(p, &st, 0), p);
    CHECK(WIFEXITED(st));
    if (WIFEXITED(st) && WEXITSTATUS(st) == 77)
        fprintf(stderr, "  user namespaces are off on this host: checked the unprivileged paths only\n");
    else
        CHECK_EQ(WEXITSTATUS(st), 0);
#else
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint32_t ids[3] = { 0, 0, 0 };
    lx_cred_seed(ids, ids, NULL, 0, true);
    fixture();
    CHECK_EQ(sys(c, NR_mount, str(M + 0x60, "none"), str(M, "."), str(M + 0x40, "tmpfs"), 0, 0), 0);
    CHECK_EQ(S2(c, NR_umount2, str(M, "."), 2), 0);
    CHECK_EQ(S2(c, NR_swapon, str(M + 0x80, "f"), 0), -L_EPERM);
#endif
}

TEST(sysfs_lists_the_registered_file_systems)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    uint64_t a3[6] = { 3, 0, 0, 0, 0, 0 };
    int64_t n = lx_fs_sysfs(c, NULL, a3);
    CHECK(n >= 3);
    uint64_t a2[6] = { 2, 0, M, 0, 0, 0 };
    CHECK_EQ(lx_fs_sysfs(c, NULL, a2), 0);
    char name[64];
    memcpy(name, at(M), sizeof name);
    name[63] = 0;
    uint64_t a1[6] = { 1, str(M + 0x100, name), 0, 0, 0, 0 };
    CHECK_EQ(lx_fs_sysfs(c, NULL, a1), 0);
    uint64_t bad[6] = { 1, str(M + 0x100, "nosuchfs"), 0, 0, 0, 0 };
    CHECK_EQ(lx_fs_sysfs(c, NULL, bad), -L_EINVAL);
    uint64_t past[6] = { 2, (uint64_t)n, M, 0, 0, 0 };
    CHECK_EQ(lx_fs_sysfs(c, NULL, past), -L_EINVAL);
    uint64_t opt[6] = { 9, 0, 0, 0, 0, 0 };
    CHECK_EQ(lx_fs_sysfs(c, NULL, opt), -L_EINVAL);
    uint64_t fault[6] = { 2, 0, 8, 0, 0, 0 };
    CHECK_EQ(lx_fs_sysfs(c, NULL, fault), -L_EFAULT);
}
TEST(xattrat_calls_take_a_dirfd_at_flags_and_struct_xattr_args)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    int64_t dfd = gopen(c, ".", L_O_RDONLY | L_O_DIRECTORY);
    int64_t ff = gopen(c, "f", L_O_RDONLY);
    const uint64_t F = str(M, "f"), NAME = str(M + 0x20, "user.a"), XA = M + 0x100, VAL = str(M + 0x40, "val"), BUF = M + 0x400;
    uint64_t xa[3] = { VAL, 3, 0 };
    memcpy(at(XA), xa, 24);
    int64_t first = sys6(c, NR_setxattrat, dfd, F, 0, NAME, XA, 16);
    if (first == -L_ENOTSUP) {
        CHECK_EQ(sys6(c, NR_setxattrat, dfd, F, 2, NAME, XA, 16), -L_EINVAL);
        return;
    }
    CHECK_EQ(first, 0);
    CHECK_EQ(sys6(c, NR_setxattrat, dfd, F, 2, NAME, XA, 16), -L_EINVAL);
    CHECK_EQ(sys6(c, NR_setxattrat, dfd, F, 0, NAME, XA, 8), -L_EINVAL);
    CHECK_EQ(sys6(c, NR_setxattrat, dfd, F, 0, NAME, XA, 24), 0);
    xa[2] = 1;
    memcpy(at(XA), xa, 24);
    CHECK_EQ(sys6(c, NR_setxattrat, dfd, F, 0, NAME, XA, 24), -L_E2BIG);
    CHECK_EQ(sys6(c, NR_setxattrat, dfd, F, 0, NAME, XA, 8192), -L_E2BIG);
    CHECK_EQ(sys6(c, NR_setxattrat, dfd, F, 0, NAME, 8, 16), -L_EFAULT);
    CHECK_EQ(sys6(c, NR_setxattrat, dfd, F, 0, NAME, 0, 16), -L_EFAULT);
    xa[1] = 3 | (4ull << 32);
    xa[2] = 0;
    memcpy(at(XA), xa, 24);
    CHECK_EQ(sys6(c, NR_setxattrat, dfd, F, 0, NAME, XA, 16), -L_EINVAL);
    xa[1] = 3 | (1ull << 32);
    memcpy(at(XA), xa, 24);
    CHECK_EQ(sys6(c, NR_setxattrat, dfd, F, 0, NAME, XA, 16), -L_EEXIST);
    xa[1] = 3;
    memcpy(at(XA), xa, 24);
    CHECK_EQ(sys6(c, NR_setxattrat, dfd, str(M + 0x60, "nofile"), 0, NAME, XA, 16), -L_ENOENT);
    CHECK_EQ(sys6(c, NR_setxattrat, 999, F, 0, NAME, XA, 16), -L_EBADF);
    CHECK_EQ(sys6(c, NR_setxattrat, ff, str(M + 0x80, ""), 0x1000, str(M + 0xa0, "user.c"), XA, 16), 0);
    CHECK_EQ(sys6(c, NR_setxattrat, ff, str(M + 0x80, ""), 0, str(M + 0xa0, "user.c"), XA, 16), -L_ENOENT);
    CHECK_EQ(sys6(c, NR_setxattrat, ff, 0, 0x1000, str(M + 0xc0, "user.d"), XA, 16), 0);
    CHECK_EQ(sys6(c, NR_setxattrat, ff, 0, 0, str(M + 0xc0, "user.d"), XA, 16), -L_EFAULT);
    CHECK_EQ(sys6(c, NR_setxattrat, dfd, F, 0, 8, XA, 16), -L_EFAULT);
    CHECK_EQ(sys6(c, NR_setxattrat, dfd, F, 0, str(M + 0xe0, ""), XA, 16), -L_ERANGE);
    xa[1] = 70000;
    memcpy(at(XA), xa, 24);
    CHECK_EQ(sys6(c, NR_setxattrat, dfd, F, 0, NAME, XA, 16), -L_E2BIG);
    xa[0] = 8;
    xa[1] = 3;
    memcpy(at(XA), xa, 24);
    CHECK_EQ(sys6(c, NR_setxattrat, dfd, F, 0, NAME, XA, 16), -L_EFAULT);
    uint64_t ga[2] = { BUF, 256 };
    memcpy(at(XA), ga, 16);
    CHECK_EQ(sys6(c, NR_getxattrat, dfd, F, 0, NAME, XA, 16), 3);
    CHECK(memcmp(at(BUF), "val", 3) == 0);
    ga[1] = 0;
    memcpy(at(XA), ga, 16);
    CHECK_EQ(sys6(c, NR_getxattrat, dfd, F, 0, NAME, XA, 16), 3);
    ga[1] = 1;
    memcpy(at(XA), ga, 16);
    CHECK_EQ(sys6(c, NR_getxattrat, dfd, F, 0, NAME, XA, 16), -L_ERANGE);
    ga[1] = 256 | (1ull << 32);
    memcpy(at(XA), ga, 16);
    CHECK_EQ(sys6(c, NR_getxattrat, dfd, F, 0, NAME, XA, 16), -L_EINVAL);
    ga[1] = 256;
    memcpy(at(XA), ga, 16);
    CHECK_EQ(sys6(c, NR_getxattrat, dfd, F, 0, str(M + 0xe0, "user.zz"), XA, 16), -L_ENODATA);
    CHECK_EQ(sys6(c, NR_getxattrat, dfd, F, 0, NAME, XA, 8), -L_EINVAL);
    CHECK_EQ(sys6(c, NR_getxattrat, ff, str(M + 0x80, ""), 0x1000, NAME, XA, 16), 3);
    int64_t n = sys(c, NR_listxattrat, dfd, F, 0, BUF, 256);
    CHECK(n >= 21);
    CHECK_EQ(sys(c, NR_listxattrat, dfd, F, 0, 0, 0), n);
    CHECK_EQ(sys(c, NR_listxattrat, dfd, F, 0, BUF, 2), -L_ERANGE);
    CHECK_EQ(sys(c, NR_listxattrat, dfd, F, 2, BUF, 256), -L_EINVAL);
    CHECK_EQ(sys(c, NR_listxattrat, dfd, F, 0, 8, 256), -L_EFAULT);
    CHECK_EQ(sys(c, NR_listxattrat, ff, str(M + 0x80, ""), 0x1000, BUF, 256), n);
    CHECK_EQ(S4(c, NR_removexattrat, dfd, F, 0, NAME), 0);
    CHECK_EQ(S4(c, NR_removexattrat, dfd, F, 0, NAME), -L_ENODATA);
    CHECK_EQ(S4(c, NR_removexattrat, dfd, F, 2, str(M + 0xa0, "user.c")), -L_EINVAL);
    CHECK_EQ(S4(c, NR_removexattrat, ff, str(M + 0x80, ""), 0x1000, str(M + 0xa0, "user.c")), 0);
}

TEST(file_getattr_and_file_setattr_follow_the_kernel)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    drop_caps(c);
    int64_t dfd = gopen(c, ".", L_O_RDONLY | L_O_DIRECTORY);
    const uint64_t F = str(M, "f"), FA = M + 0x100;
    memset(at(FA), 0xee, 32);
    int64_t g = sys(c, NR_file_getattr, dfd, F, FA, 24, 0);
    CHECK(g == 0 || g == -L_ENOTSUP);
    CHECK_EQ(sys(c, NR_file_getattr, dfd, F, FA, 8, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_file_getattr, dfd, F, FA, 8192, 0), -L_E2BIG);
    CHECK_EQ(sys(c, NR_file_getattr, dfd, F, FA, 24, 2), -L_EINVAL);
    CHECK_EQ(sys(c, NR_file_getattr, dfd, str(M + 0x20, "nofile"), FA, 24, 0), -L_ENOENT);
    CHECK_EQ(sys(c, NR_file_setattr, dfd, F, FA, 8, 0), -L_EINVAL);
    uint64_t fa[3] = { 1ull << 40, 0, 0 };
    memcpy(at(FA), fa, 24);
    CHECK_EQ(sys(c, NR_file_setattr, dfd, F, FA, 24, 0), -L_EINVAL);
    if (g < 0)
        return;
    CHECK_EQ(sys(c, NR_file_getattr, dfd, F, 8, 24, 0), -L_EFAULT);
    memset(at(FA), 0xee, 32);
    CHECK_EQ(sys(c, NR_file_getattr, dfd, F, FA, 32, 0), 0);
    uint64_t tail;
    memcpy(&tail, at(FA + 24), 8);
    CHECK_EQ(tail, 0);
    fa[0] = 0x8;
    memcpy(at(FA), fa, 24);
    CHECK_EQ(sys(c, NR_file_setattr, dfd, F, FA, 24, 0), -L_EPERM);
    fa[0] = 0x80;
    memcpy(at(FA), fa, 24);
    int64_t s = sys(c, NR_file_setattr, dfd, F, FA, 24, 0);
    CHECK(s == 0 || s == -L_ENOTSUP);
    if (s == 0) {
        CHECK_EQ(sys(c, NR_file_getattr, dfd, F, FA, 24, 0), 0);
        uint64_t x;
        memcpy(&x, at(FA), 8);
        CHECK(x & 0x80);
    }
}

TEST(file_handles_open_the_same_file_and_need_cap_dac_read_search)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    const uint32_t ids[3] = { 0, 0, 0 };
    lx_cred_seed(ids, ids, NULL, 0, true);
    int64_t w = gopen(c, "f", L_O_WRONLY);
    CHECK_EQ(sys(c, NR_write, w, str(M + 0x600, "hello"), 5, 0, 0), 5);
    const uint64_t F = str(M, "f"), FH = M + 0x100, MID = M + 0x200;
    uint32_t sz = 128;
    memcpy(at(FH), &sz, 4);
    CHECK_EQ(sys(c, NR_name_to_handle_at, (uint64_t)-100, F, FH, MID, 0), 0);
    uint32_t head[2];
    memcpy(head, at(FH), 8);
    CHECK_EQ(head[0], 16);
    CHECK(head[1] > 0);
    uint8_t saved[24];
    memcpy(saved, at(FH), 24);
    sz = 0;
    memcpy(at(FH + 0x80), &sz, 4);
    CHECK_EQ(sys(c, NR_name_to_handle_at, (uint64_t)-100, F, FH + 0x80, MID, 0), -L_EOVERFLOW);
    memcpy(&sz, at(FH + 0x80), 4);
    CHECK_EQ(sz, 16);
    sz = 129;
    memcpy(at(FH + 0x80), &sz, 4);
    CHECK_EQ(sys(c, NR_name_to_handle_at, (uint64_t)-100, F, FH + 0x80, MID, 0), -L_EINVAL);
    sz = 128;
    memcpy(at(FH + 0x80), &sz, 4);
    CHECK_EQ(sys(c, NR_name_to_handle_at, (uint64_t)-100, F, FH + 0x80, MID, 0x4), -L_EINVAL);
    CHECK_EQ(sys(c, NR_name_to_handle_at, (uint64_t)-100, F, FH + 0x80, MID, 0x202), -L_EINVAL);
    CHECK_EQ(sys(c, NR_name_to_handle_at, (uint64_t)-100, str(M + 0x20, "nofile"), FH + 0x80, MID, 0), -L_ENOENT);
    CHECK_EQ(sys(c, NR_name_to_handle_at, (uint64_t)-100, F, 8, MID, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_name_to_handle_at, (uint64_t)-100, F, FH + 0x80, 8, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_name_to_handle_at, 999, F, FH + 0x80, MID, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_name_to_handle_at, (uint64_t)-100, F, FH + 0x80, MID, 0x1), 0);
    int64_t mfd = gopen(c, ".", L_O_RDONLY | L_O_DIRECTORY);
    int64_t r = S4(c, NR_open_by_handle_at, mfd, FH, L_O_RDONLY, 0);
    CHECK(r >= 3);
    CHECK_EQ(sys(c, NR_read, r, M + 0x700, 16, 0, 0), 10);
    CHECK(memcmp(at(M + 0x700), "hello", 5) == 0);
    CHECK_EQ(S4(c, NR_open_by_handle_at, 999, FH, L_O_RDONLY, 0), -L_EBADF);
    CHECK_EQ(S4(c, NR_open_by_handle_at, mfd, 8, L_O_RDONLY, 0), -L_EFAULT);
    uint32_t z[2] = { 0, 0 };
    memcpy(at(M + 0x300), z, 8);
    CHECK_EQ(S4(c, NR_open_by_handle_at, mfd, M + 0x300, L_O_RDONLY, 0), -L_EINVAL);
    z[0] = 129;
    memcpy(at(M + 0x300), z, 8);
    CHECK_EQ(S4(c, NR_open_by_handle_at, mfd, M + 0x300, L_O_RDONLY, 0), -L_EINVAL);
    z[0] = 8;
    memcpy(at(M + 0x300), z, 8);
    memset(at(M + 0x308), 0, 8);
    CHECK_EQ(S4(c, NR_open_by_handle_at, mfd, M + 0x300, L_O_RDONLY, 0), -116);
    int64_t p = S4(c, NR_open_by_handle_at, mfd, FH, L_O_PATH, 0);
    CHECK(p >= 3);
    CHECK_EQ(S4(c, NR_fcntl, p, L_F_GETFL, 0, 0), L_O_PATH);
    CHECK_EQ(S4(c, NR_renameat, (uint64_t)-100, F, (uint64_t)-100, str(M + 0x40, "g")), 0);
    CHECK_EQ(S4(c, NR_open_by_handle_at, mfd, FH, L_O_RDONLY, 0), -116);
    drop_caps(c);
    memcpy(at(FH), saved, 24);
    CHECK_EQ(S4(c, NR_open_by_handle_at, mfd, FH, L_O_RDONLY, 0), -L_EPERM);
}

TEST(statx_rejects_invalid_request_bits_before_resolving_the_path)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    uint64_t dot = str(M, "."), missing = str(M + 16, "missing-statx-fixture"), out = M + 0x100;
    CHECK_EQ(sys(c, NR_statx, CWD, dot, 0, 0x80000000u, out), -L_EINVAL);
    CHECK_EQ(sys(c, NR_statx, CWD, missing, 0, 0x80000000u, out), -L_EINVAL);
    CHECK_EQ(sys(c, NR_statx, CWD, missing, 0x6000, 0, out), -L_EINVAL);
    CHECK_EQ(sys(c, NR_statx, CWD, missing, 0x40000000u, 0, out), -L_EINVAL);
    CHECK_EQ(sys(c, NR_statx, CWD, missing, 0x4000, 0, out), -L_ENOENT);
    CHECK_EQ(sys(c, NR_statx, CWD, dot, 0x2000, 0, out), 0);
}

TEST(open_tree_gives_a_path_descriptor_and_never_clones_a_mount)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    S4(c, NR_mkdirat, (uint64_t)-100, str(M + 0x40, "dir"), 0755, 0);
    const uint64_t F = str(M, "f"), DIR = str(M + 0x40, "dir");
    int64_t t = S4(c, NR_open_tree, (uint64_t)-100, F, 0, 0);
    CHECK(t >= 3);
    CHECK_EQ(S4(c, NR_fcntl, t, L_F_GETFL, 0, 0), L_O_PATH);
    CHECK_EQ(S4(c, NR_fcntl, t, L_F_GETFD, 0, 0), 0);
    CHECK_EQ(sys(c, NR_read, t, M + 0x700, 1, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_write, t, M + 0x700, 1, 0, 0), -L_EBADF);
    CHECK_EQ(S2(c, NR_fstat, t, M + 0x800), 0);
    int64_t td = S4(c, NR_open_tree, (uint64_t)-100, DIR, L_O_CLOEXEC, 0);
    CHECK(td >= 3);
    CHECK_EQ(S4(c, NR_fcntl, td, L_F_GETFD, 0, 0), 1);
    CHECK_EQ(S4(c, NR_open_tree, (uint64_t)-100, DIR, 1, 0), -L_EPERM);
    CHECK_EQ(S4(c, NR_open_tree, (uint64_t)-100, DIR, 1 | 0x8000, 0), -L_EPERM);
    CHECK_EQ(S4(c, NR_open_tree, (uint64_t)-100, DIR, 0x8000, 0), -L_EINVAL);
    CHECK_EQ(S4(c, NR_open_tree, (uint64_t)-100, DIR, 0x2, 0), -L_EPERM);
    CHECK_EQ(S4(c, NR_open_tree, (uint64_t)-100, DIR, 0x4, 0), -L_EINVAL);
    CHECK_EQ(S4(c, NR_open_tree, (uint64_t)-100, str(M + 0x80, "nofile"), 0, 0), -L_ENOENT);
    CHECK_EQ(S4(c, NR_open_tree, (uint64_t)-100, 8, 0, 0), -L_EFAULT);
    CHECK_EQ(S4(c, NR_open_tree, (uint64_t)-100, str(M + 0xa0, ""), 0, 0), -L_ENOENT);
    int64_t ff = gopen(c, "f", L_O_RDONLY);
    CHECK(S4(c, NR_open_tree, ff, str(M + 0xa0, ""), 0x1000, 0) >= 3);
    CHECK_EQ(S4(c, NR_open_tree, 999, F, 0, 0), -L_EBADF);
    CHECK(sys(c, NR_open_tree_attr, (uint64_t)-100, F, 0, 0, 0) >= 3);
    CHECK_EQ(sys(c, NR_open_tree_attr, (uint64_t)-100, F, 0, 0, 32), -L_EINVAL);
    uint64_t attr[5] = { 0, 0, 0, 0, 0 };
    memcpy(at(M + 0x200), attr, 40);
    const uint32_t root[3] = { 0, 0, 0 };
    lx_cred_seed(root, root, NULL, 0, true);
    CHECK(sys(c, NR_open_tree_attr, (uint64_t)-100, F, 0, M + 0x200, 32) >= 3);
    attr[0] = 1;
    memcpy(at(M + 0x200), attr, 40);
    CHECK_EQ(sys(c, NR_open_tree_attr, (uint64_t)-100, F, 0, M + 0x200, 32), -L_EPERM);
    CHECK_EQ(sys(c, NR_open_tree_attr, (uint64_t)-100, F, 1, M + 0x200, 32), -L_EPERM);
    CHECK_EQ(sys(c, NR_open_tree_attr, (uint64_t)-100, F, 0, M + 0x200, 8), -L_EINVAL);
    CHECK_EQ(sys(c, NR_open_tree_attr, (uint64_t)-100, F, 0, M + 0x200, 8192), -L_E2BIG);
    CHECK_EQ(sys(c, NR_open_tree_attr, (uint64_t)-100, str(M + 0x80, "nofile"), 0, M + 0x200, 32), -L_EPERM);
    CHECK_EQ(sys(c, NR_open_tree_attr, (uint64_t)-100, F, 0x4, 0, 0), -L_EINVAL);
}

TEST(listmount_walks_the_active_guest_mount_table)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint32_t root[3] = { 0, 0, 0 };
    lx_cred_seed(root, root, NULL, 0, true);
    fixture();
    CHECK_EQ(S4(c, NR_mkdirat, CWD, str(M, "dd/sub"), 0755, 0), 0);
    uint64_t parent_path = str(M, "dd"), child_path = str(M + 0x80, "dd/sub");
    CHECK_EQ(sys(c, NR_mount, parent_path, parent_path, 0, 0x1000, 0), 0);
    CHECK_EQ(sys(c, NR_mount, child_path, child_path, 0, 0x1000, 0), 0);
    const uint64_t B = M + 0x400, R = M + 0x300;
    uint64_t parent, child;
    CHECK_EQ(sys(c, NR_statx, CWD, parent_path, 0, 0x4000, B), 0);
    memcpy(&parent, at(B + 144), 8);
    CHECK_EQ(sys(c, NR_statx, CWD, child_path, 0, 0x4000, B), 0);
    memcpy(&child, at(B + 144), 8);
    CHECK(child > parent);
    uint64_t req[4] = { 24, parent, 0, 0 };
    memcpy(at(R), req, sizeof(req));
    CHECK_EQ(S4(c, NR_listmount, R, B, 64, 0), 1);
    uint64_t found;
    memcpy(&found, at(B), 8);
    CHECK_EQ(found, child);
    req[2] = child;
    memcpy(at(R), req, sizeof(req));
    CHECK_EQ(S4(c, NR_listmount, R, B, 64, 0), 0);
    req[1] = UINT64_MAX;
    req[2] = 0;
    memcpy(at(R), req, sizeof(req));
    int64_t count = S4(c, NR_listmount, R, B, 64, 1);
    CHECK(count > 2 && count <= 64);
    uint64_t ids[64];
    memcpy(ids, at(B), (size_t)count * 8);
    bool see_parent = false, see_child = false;
    for (int64_t i = 0; i < count; ++i) {
        if (i)
            CHECK(ids[i] < ids[i - 1]);
        see_parent |= ids[i] == parent;
        see_child |= ids[i] == child;
    }
    CHECK(see_parent && see_child);
    CHECK_EQ(S2(c, NR_umount2, child_path, 2), 0);
    req[1] = parent;
    memcpy(at(R), req, sizeof(req));
    CHECK_EQ(S4(c, NR_listmount, R, B, 64, 0), 0);
    req[1] = child;
    memcpy(at(R), req, sizeof(req));
    CHECK_EQ(S4(c, NR_listmount, R, B, 64, 0), -L_ENOENT);
    CHECK_EQ(S2(c, NR_umount2, parent_path, 2), 0);
}

TEST(statmount_reports_the_active_guest_mount_metadata)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint32_t root[3] = { 0, 0, 0 };
    lx_cred_seed(root, root, NULL, 0, true);
    fixture();
    const uint64_t point = str(M, "dd"), source = str(M + 0x80, "none"), type = str(M + 0x100, "tmpfs");
    CHECK_EQ(sys(c, NR_mount, source, point, type, 1 | 8, 0), 0);
    const uint64_t R = M + 0x300, B = M + 0x400;
    uint64_t id, parent;
    CHECK_EQ(sys(c, NR_statx, CWD, point, 0, 0x4000, B), 0);
    memcpy(&id, at(B + 144), 8);
    CHECK_EQ(sys(c, NR_statx, CWD, str(M + 0x180, "."), 0, 0x4000, B), 0);
    memcpy(&parent, at(B + 144), 8);
    CHECK(id != parent);
    uint64_t mask = 1 | 2 | 8 | 16 | 32 | 128 | 512;
    uint64_t req[4] = { 24, id, mask, 0 };
    memcpy(at(R), req, sizeof(req));
    at(B)[0] = 0x5a;
    CHECK_EQ(S4(c, NR_statmount, R, B, 512, 0), -L_EOVERFLOW);
    CHECK_EQ(at(B)[0], 0x5a);
    CHECK_EQ(S4(c, NR_statmount, R, B, 0x1000, 0), 0);
    uint64_t actual_mask, magic, ids[2], attr;
    uint32_t size;
    memcpy(&size, at(B), 4);
    CHECK(size > 512 && size <= 0x1000);
    memcpy(&actual_mask, at(B + 8), 8);
    CHECK_EQ(actual_mask, mask);
    uint64_t dev;
    memcpy(&dev, at(B + 16), 8);
    CHECK_EQ(dev, 0);
    memcpy(&magic, at(B + 24), 8);
    CHECK_EQ(magic, 0x01021994);
    memcpy(ids, at(B + 40), 16);
    CHECK_EQ(ids[0], id);
    CHECK_EQ(ids[1], parent);
    memcpy(&attr, at(B + 64), 8);
    CHECK_EQ(attr & (1 | 8), 1 | 8);
    const uint32_t offsets[] = { 4, 36, 104, 108, 124 };
    const char *values[5];
    for (size_t i = 0; i < sizeof offsets / sizeof *offsets; ++i) {
        uint32_t s;
        memcpy(&s, at(B + offsets[i]), 4);
        CHECK(s < size - 512);
        values[i] = (const char *)at(B + 512 + s);
        CHECK(memchr(values[i], 0, size - 512 - s) != NULL);
    }
    CHECK(strncmp(values[0], "ro", 2) == 0);
    CHECK(strstr(values[0], "noexec") != NULL);
    CHECK(strcmp(values[1], "tmpfs") == 0);
    CHECK(strcmp(values[2], "/") == 0);
    size_t point_len = strlen(values[3]);
    CHECK(point_len >= 3 && strcmp(values[3] + point_len - 3, "/dd") == 0);
    CHECK(strcmp(values[4], "none") == 0);
    CHECK_EQ(S2(c, NR_umount2, point, 2), 0);
    CHECK_EQ(S4(c, NR_statmount, R, B, 0x1000, 0), -L_ENOENT);
}

TEST(mount_queries_accept_the_current_guest_namespace_id)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint32_t root[3] = { 0, 0, 0 };
    lx_cred_seed(root, root, NULL, 0, true);
    uint64_t path = str(M + 0x40, "target"), type = str(M + 0x80, "tmpfs"), out = M + 0x100;
    CHECK_EQ(S4(c, NR_mkdirat, CWD, path, 0700, 0), 0);
    CHECK_EQ(sys(c, NR_mount, 0, path, type, 0, 0), 0);
    CHECK_EQ(sys(c, NR_statx, CWD, path, 0, 0x4000, out), 0);
    uint64_t id;
    memcpy(&id, at(out + 144), sizeof id);
    CHECK(id >= UINT64_C(0x80000000));
    uint64_t req[4] = { 32, id, 2 | 0x40, 0 };
    memcpy(at(M), req, sizeof req);
    CHECK_EQ(S4(c, NR_statmount, M, out, 512, 0), 0);
    uint64_t mask, ns;
    memcpy(&mask, at(out + 8), sizeof mask);
    memcpy(&ns, at(out + 112), sizeof ns);
    CHECK_EQ(mask, 2 | 0x40);
    CHECK(ns != 0);
    req[3] = ns;
    memcpy(at(M), req, sizeof req);
    CHECK_EQ(S4(c, NR_statmount, M, out, 512, 0), 0);
    CHECK_EQ(*(uint64_t *)at(out + 40), id);
    CHECK_EQ(*(uint64_t *)at(out + 112), ns);
    req[1] = UINT64_MAX;
    req[2] = 0;
    memcpy(at(M), req, sizeof req);
    int64_t count = S4(c, NR_listmount, M, out, 64, 0);
    CHECK(count > 0 && count <= 64);
    bool found = false;
    for (int64_t i = 0; i < count; ++i)
        found |= *(uint64_t *)at(out + 8 * i) == id;
    CHECK(found);
    req[3] = UINT64_MAX;
    memcpy(at(M), req, sizeof req);
    CHECK_EQ(S4(c, NR_listmount, M, out, 64, 0), -L_ENOENT);
    CHECK_EQ(S2(c, NR_umount2, path, 0), 0);
}

TEST(listmount_and_statmount_read_the_mounts)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    uint64_t req[4] = { 24, ~0ull, 0, 0 };
    memcpy(at(M), req, 32);
    int64_t n = S4(c, NR_listmount, M, M + 0x100, 64, 0);
    CHECK_EQ(n, 1);
    uint64_t first;
    memcpy(&first, at(M + 0x100), 8);
    CHECK_EQ(first, 0x80000001u);
    CHECK_EQ(S4(c, NR_listmount, M, M + 0x100, 64, 4), -L_EINVAL);
    CHECK_EQ(S4(c, NR_listmount, M, M + 0x100, 0, 0), 0);
    CHECK_EQ(S4(c, NR_listmount, 8, M + 0x100, 64, 0), -L_EFAULT);
    CHECK_EQ(S4(c, NR_listmount, M, 8, 64, 0), -L_EFAULT);
    CHECK(S4(c, NR_listmount, M, M + 0x100, 64, 1) >= 1);
    req[0] = 16;
    memcpy(at(M), req, 32);
    CHECK_EQ(S4(c, NR_listmount, M, M + 0x100, 64, 0), -L_EINVAL);
    req[0] = 24;
    req[1] = 12345;
    memcpy(at(M), req, 32);
    CHECK_EQ(S4(c, NR_listmount, M, M + 0x100, 64, 0), -L_EINVAL);
    req[1] = 0x80000000u;
    memcpy(at(M), req, 32);
    CHECK_EQ(S4(c, NR_listmount, M, M + 0x100, 64, 0), -L_EINVAL);
    CHECK_EQ(S4(c, NR_statmount, M, M + 0x800, 0x700, 0), -L_EINVAL);
    req[0] = 32;
    req[1] = first;
    req[3] = UINT64_MAX;
    memcpy(at(M), req, 32);
    CHECK_EQ(S4(c, NR_listmount, M, M + 0x100, 64, 0), -L_ENOENT);
    CHECK_EQ(S4(c, NR_statmount, M, M + 0x800, 0x700, 0), -L_ENOENT);
    req[3] = 0;
    req[2] = 0x20 | 0x2 | 1;
    memcpy(at(M), req, 32);
    CHECK_EQ(S4(c, NR_statmount, M, M + 0x800, 0x700, 0), 0);
    uint32_t size;
    uint64_t mask;
    memcpy(&size, at(M + 0x800), 4);
    memcpy(&mask, at(M + 0x808), 8);
    CHECK(size > 512);
    CHECK_EQ(mask, 0x23);
    uint64_t dev, magic;
    uint32_t name;
    memcpy(&dev, at(M + 0x810), 8);
    memcpy(&magic, at(M + 0x818), 8);
    memcpy(&name, at(M + 0x824), 4);
    CHECK_EQ(dev, 0);
    CHECK_EQ(magic, 0);
    CHECK(name + sizeof "relift" <= size - 512);
    CHECK_EQ(memcmp(at(M + 0xa00 + name), "relift", sizeof "relift"), 0);
    uint64_t id;
    memcpy(&id, at(M + 0x800 + 40), 8);
    CHECK_EQ(id, first);
    CHECK_EQ(S4(c, NR_statmount, M, M + 0x800, 16, 0), -L_EOVERFLOW);
    CHECK_EQ(S4(c, NR_statmount, M, M + 0x800, 0x700, 1), -L_EINVAL);
    req[1] = 12345;
    memcpy(at(M), req, 32);
    CHECK_EQ(S4(c, NR_statmount, M, M + 0x800, 0x700, 0), -L_EINVAL);
    req[1] = ~0ull;
    memcpy(at(M), req, 32);
    CHECK_EQ(S4(c, NR_statmount, M, M + 0x800, 0x700, 0), -L_ENOENT);
    req[0] = 16;
    memcpy(at(M), req, 32);
    CHECK_EQ(S4(c, NR_statmount, M, M + 0x800, 0x700, 0), -L_EINVAL);
}
TEST(fanotify_groups_and_marks_follow_the_host_kernel)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    drop_caps(c);
    const uint32_t NOTIF = 0, FID_NAME = 0x200 | 0x400 | 0x800, NB = 0x2, CX = 0x1;
    CHECK_EQ(S2(c, NR_fanotify_init, NOTIF, 0), -L_EPERM);
    CHECK_EQ(S2(c, NR_fanotify_init, 0x4 | FID_NAME, 0), -L_EPERM);
    CHECK_EQ(S2(c, NR_fanotify_init, 0x10 | FID_NAME, 0), -L_EPERM);
    int64_t host = -L_ENOSYS;
#if defined(__linux__)
    long hr = syscall(SYS_fanotify_init, FID_NAME | NB | CX, O_RDONLY);
    host = hr >= 0 ? 0 : -(int64_t)lx_errno(errno);
    if (hr >= 0)
        close((int)hr);
#endif
    int64_t g = S2(c, NR_fanotify_init, FID_NAME | NB | CX, 0);
    if (host < 0) {
        CHECK_EQ(g, host);
        CHECK_EQ(S2(c, NR_fanotify_init, FID_NAME, 0x40000000), -L_EINVAL);
        return;
    }
    CHECK(g >= 3);
    CHECK_EQ(S4(c, NR_fcntl, g, L_F_GETFD, 0, 0), 1);
    CHECK(S4(c, NR_fcntl, g, L_F_GETFL, 0, 0) & L_O_NONBLOCK);
    CHECK_EQ(S2(c, NR_fanotify_init, FID_NAME, 0x40000000), -L_EINVAL);
    const uint64_t DOT = str(M, "."), NOFILE = str(M + 0x20, "nofile"), F = str(M + 0x40, "f");
    const uint64_t CREATE = 0x100, ONDIR = 0x40000000;
    CHECK_EQ(sys(c, NR_fanotify_mark, g, 1, CREATE | ONDIR, (uint64_t)-100, DOT), 0);
    CHECK_EQ(sys(c, NR_fanotify_mark, g, 1 | 0x10, CREATE, (uint64_t)-100, DOT), -L_EPERM);
    CHECK_EQ(sys(c, NR_fanotify_mark, g, 1 | 0x100, CREATE, (uint64_t)-100, DOT), -L_EPERM);
    CHECK_EQ(sys(c, NR_fanotify_mark, g, 0x80000000u, CREATE, (uint64_t)-100, DOT), -L_EINVAL);
    CHECK_EQ(sys(c, NR_fanotify_mark, g, 1, CREATE, (uint64_t)-100, NOFILE), -L_ENOENT);
    int64_t f = gopen(c, "f", L_O_RDONLY);
    CHECK_EQ(sys(c, NR_fanotify_mark, f, 1, CREATE, (uint64_t)-100, DOT), -L_EINVAL);
    CHECK_EQ(sys(c, NR_fanotify_mark, 999, 1, CREATE, (uint64_t)-100, DOT), -L_EBADF);
    CHECK_EQ(sys(c, NR_fanotify_mark, g, 1, 0, (uint64_t)-100, DOT), -L_EINVAL);
    CHECK_EQ(sys(c, NR_fanotify_mark, g, 1 | 2, CREATE, (uint64_t)-100, DOT), -L_EINVAL);
    CHECK_EQ(sys(c, NR_fanotify_mark, g, 2, CREATE, (uint64_t)-100, F), -L_ENOENT);
    CHECK_EQ(sys(c, NR_read, g, M + 0x400, 4096, 0, 0), -L_EAGAIN);
    CHECK(gopen(c, "g", L_O_CREAT | L_O_RDWR) >= 3);
    int64_t n = sys(c, NR_read, g, M + 0x400, 4096, 0, 0);
    CHECK(n >= 24);
    uint32_t len;
    uint64_t mask;
    int32_t efd;
    memcpy(&len, at(M + 0x400), 4);
    memcpy(&mask, at(M + 0x408), 8);
    memcpy(&efd, at(M + 0x410), 4);
    CHECK_EQ(len, n);
    CHECK_EQ(mask, CREATE);
    CHECK_EQ(efd, -1);
    CHECK_EQ(sys(c, NR_write, g, M + 0x400, 8, 0, 0), -L_EINVAL);
}

TEST(process_vm_calls_copy_within_the_process_and_refuse_others)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t me = S0(c, NR_getpid);
    memcpy(at(M), "0123456789abcdef", 16);
    memset(at(M + 0x40), 0, 16);
    put_iov(M + 0x100, M + 0x40, 8, 0, 0);
    put_iov(M + 0x120, M + 2, 8, 0, 0);
    CHECK_EQ(sys6(c, NR_process_vm_readv, me, M + 0x100, 1, M + 0x120, 1, 0), 8);
    CHECK(memcmp(at(M + 0x40), "23456789", 8) == 0);
    put_iov(M + 0x140, M + 0x40, 16, 0, 0);
    put_iov(M + 0x160, M, 4, 8, 4);
    CHECK_EQ(sys6(c, NR_process_vm_readv, me, M + 0x140, 1, M + 0x160, 2, 0), 4);
    put_iov(M + 0x180, 8, 4, 0, 0);
    CHECK_EQ(sys6(c, NR_process_vm_readv, me, M + 0x140, 1, M + 0x180, 1, 0), -L_EFAULT);
    CHECK_EQ(sys6(c, NR_process_vm_readv, me, M + 0x180, 1, M + 0x120, 1, 0), -L_EFAULT);
    CHECK_EQ(sys6(c, NR_process_vm_readv, me, M + 0x100, 1, M + 0x120, 1, 1), -L_EINVAL);
    CHECK_EQ(sys6(c, NR_process_vm_readv, 999999, M + 0x100, 1, M + 0x120, 1, 0), -L_ESRCH);
    CHECK_EQ(sys6(c, NR_process_vm_readv, me, M + 0x100, 1025, M + 0x120, 1, 0), -L_EINVAL);
    CHECK_EQ(sys6(c, NR_process_vm_readv, me, M + 0x100, 0, M + 0x120, 1, 0), 0);
    CHECK_EQ(sys6(c, NR_process_vm_readv, me, 8, 1, M + 0x120, 1, 0), -L_EFAULT);
#if !defined(_WIN32)
    int64_t other = sys6(c, NR_process_vm_readv, getppid(), M + 0x100, 1, M + 0x120, 1, 0);
    CHECK_EQ(other, -L_EPERM);
#endif
    memcpy(at(M + 0x200), "WXYZ", 4);
    put_iov(M + 0x1a0, M + 0x200, 4, 0, 0);
    put_iov(M + 0x1c0, M + 0x40, 4, 0, 0);
    CHECK_EQ(sys6(c, NR_process_vm_writev, me, M + 0x1a0, 1, M + 0x1c0, 1, 0), 4);
    CHECK(memcmp(at(M + 0x40), "WXYZ", 4) == 0);
}

TEST(process_vm_copies_a_prefix_before_a_local_page_fault)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t me = S0(c, NR_getpid);
    int64_t map = sys6(c, NR_mmap, 0, 2 * L_PAGE, L_PROT_READ | L_PROT_WRITE,
                       L_MAP_PRIVATE | L_MAP_ANONYMOUS, (uint64_t)-1, 0);
    CHECK(map > 0);
    uint64_t split = (uint64_t)map + L_PAGE;
    CHECK_EQ(sys(c, NR_mprotect, split, L_PAGE, 0, 0, 0), 0);
    memcpy(at(M), "abcdefg", 8);
    put_iov(M + 0x100, split - 4, 8, 0, 0);
    put_iov(M + 0x120, M, 8, 0, 0);
    CHECK_EQ(sys6(c, NR_process_vm_readv, me, M + 0x100, 1, M + 0x120, 1, 0), 4);
    CHECK(memcmp(at(split - 4), "abcd", 4) == 0);
    memcpy(at(split - 4), "WXYZ", 4);
    CHECK_EQ(sys6(c, NR_process_vm_writev, me, M + 0x100, 1, M + 0x120, 1, 0), 4);
    CHECK(memcmp(at(M), "WXYZefg", 8) == 0);
    put_iov(M + 0x100, split, 8, 0, 0);
    CHECK_EQ(sys6(c, NR_process_vm_readv, me, M + 0x100, 1, M + 0x120, 1, 0), -L_EFAULT);
    CHECK_EQ(sys6(c, NR_process_vm_readv, me, M + 0x100, 1, M + 0x120, 0, 0), 0);
    CHECK_EQ(S2(c, NR_munmap, map, 2 * L_PAGE), 0);
}

TEST(calls_relift_cannot_honor_get_the_kernels_own_refusal)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    fixture();
    CHECK_EQ(S1(c, NR_userfaultfd, 0), -L_ENOSYS);
    CHECK_EQ(S1(c, NR_userfaultfd, 1), -L_ENOSYS);
    CHECK_EQ(S1(c, NR_memfd_secret, 0), -L_ENOSYS);
    CHECK_EQ(S1(c, NR_memfd_secret, 1), -L_ENOSYS);
    CHECK_EQ(sys(c, NR_kexec_file_load, (uint64_t)-1, (uint64_t)-1, 0, 0, 0), -L_EPERM);
    CHECK_EQ(S2(c, NR_io_uring_setup, 4, M), -L_ENOSYS);
    CHECK_EQ(S2(c, NR_io_uring_setup, 0, 8), -L_ENOSYS);
    CHECK_EQ(sys6(c, NR_io_uring_enter, (uint64_t)-1, 0, 0, 0x100, 0, 0), -L_ENOSYS);
    CHECK_EQ(S4(c, NR_io_uring_register, (uint64_t)-1, 99, 0, 0), -L_ENOSYS);
    CHECK_EQ(S4(c, NR_landlock_create_ruleset, 0, 0, 1, 0), -L_ENOTSUP);
    CHECK_EQ(S4(c, NR_landlock_create_ruleset, M, 24, 0, 0), -L_ENOTSUP);
    uint8_t attr[136];
    memset(attr, 0, sizeof attr);
    uint32_t type = 1, size = sizeof attr;
    memcpy(attr, &type, 4);
    memcpy(attr + 4, &size, 4);
    memcpy(at(M + 0x100), attr, sizeof attr);
    CHECK_EQ(sys(c, NR_perf_event_open, M + 0x100, 0, (uint64_t)-1, (uint64_t)-1, 0x100), -L_EINVAL);
    const uint32_t ids[3] = { 0, 0, 0 };
    lx_cred_seed(ids, ids, NULL, 0, true);
    CHECK_EQ(sys(c, NR_perf_event_open, M + 0x100, 0, (uint64_t)-1, (uint64_t)-1, 0), -L_ENOENT);
    CHECK_EQ(sys(c, NR_perf_event_open, M + 0x100, (uint64_t)-1, (uint64_t)-1, (uint64_t)-1, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_perf_event_open, 8, 0, (uint64_t)-1, (uint64_t)-1, 0), -L_EFAULT);
    size = 1;
    memcpy(at(M + 0x104), &size, 4);
    CHECK_EQ(sys(c, NR_perf_event_open, M + 0x100, 0, (uint64_t)-1, (uint64_t)-1, 0), -L_E2BIG);
    drop_caps(c);
    CHECK_EQ(sys(c, NR_perf_event_open, M + 0x100, 0, (uint64_t)-1, (uint64_t)-1, 0), -L_EACCES);
}
/** @brief Reads the whole guest file at path through the guest's own open and read into buf: the length or -errno. */
static int64_t guest_slurp(rl_ctx *c, const char *path, char *buf, size_t cap)
{
    int64_t fd = gopen(c, path, L_O_RDONLY);
    if (fd < 0)
        return fd;
    size_t n = 0;
    for (int64_t r; n + 1 < cap && (r = sys(c, NR_read, fd, M + 0x800, cap - 1 - n > 0x700 ? 0x700 : cap - 1 - n, 0, 0)) > 0; n += (size_t)r)
        memcpy(buf + n, at(M + 0x800), (size_t)r);
    buf[n] = 0;
    S1(c, NR_close, fd);
    return (int64_t)n;
}

TEST(guest_file_handles_and_statx_use_listmount_ids)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    uint64_t req[4] = { 24, ~0ull, 0, 0 };
    memcpy(at(M), req, sizeof req);
    CHECK_EQ(S4(c, NR_listmount, M, M + 64, 1, 0), 1);
    memcpy(&req[1], at(M + 64), 8);
    req[2] = 2;
    memcpy(at(M), req, sizeof req);
    CHECK_EQ(S4(c, NR_statmount, M, M + 256, 512, 0), 0);
    uint32_t old;
    memcpy(&old, at(M + 256 + 56), 4);
    uint64_t path = str(M + 1024, ".");
    for (unsigned unique = 0; unique < 2; ++unique) {
        uint64_t expected = unique ? req[1] : old;
        uint32_t len = 128, mask, want = unique ? 0x4000 : 0x1000;
        uint64_t id = 0;
        memcpy(at(M + 64), &len, 4);
        CHECK_EQ(sys(c, NR_name_to_handle_at, CWD, path, M + 64, M + 224, unique), 0);
        memcpy(&id, at(M + 224), unique ? 8 : 4);
        CHECK_EQ(id, expected);
        CHECK_EQ(sys(c, NR_statx, CWD, path, 0, want, M + 256), 0);
        memcpy(&mask, at(M + 256), 4);
        memcpy(&id, at(M + 256 + 144), 8);
        CHECK_EQ(mask & 0x5000, want);
        CHECK_EQ(id, expected);
    }
}

TEST(guest_proc_mounts_use_guest_root_metadata_before_activation)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    char buf[4096];
    CHECK(guest_slurp(c, "/proc/self/mountinfo", buf, sizeof buf) > 0);
    CHECK(strstr(buf, "21 1 0:0 / / ") == buf);
    CHECK(strstr(buf, " - relift relift ") != NULL);
    CHECK(guest_slurp(c, "/proc/mounts", buf, sizeof buf) > 0);
    CHECK(strstr(buf, "relift / relift ") == buf);
}

/** @brief The guest's mount calls in a child where the guest has CAP_SYS_ADMIN: bind, tmpfs, remount, move, propagation and umount work in relift's view and the host's mounts do not change. The exit status counts failed checks. */
static int guest_mount_child(t_scoped_dir *d)
{
    int bad = 0;
#define EXPECT(cond)                                                    \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr, "  guest mount check failed: %s (line %d)\n", #cond, __LINE__); \
            bad++;                                                      \
        }                                                               \
    } while (0)
    static char before[1 << 16], after[1 << 16], info[1 << 16];
    int hm = open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC);
    ssize_t bn = hm >= 0 ? read(hm, before, sizeof before - 1) : -1;
    if (hm >= 0)
        close(hm);
    before[bn > 0 ? bn : 0] = 0;
    rl_ctx *c = boot(d);
    if (!c)
        return 90;
    const uint32_t ids[3] = { 0, 0, 0 };
    lx_cred_seed(ids, ids, NULL, 0, true);
    fixture();
    S4(c, NR_mkdirat, (uint64_t)-100, str(M, "a"), 0755, 0);
    S4(c, NR_mkdirat, (uint64_t)-100, str(M, "b"), 0755, 0);
    S4(c, NR_mkdirat, (uint64_t)-100, str(M, "t"), 0755, 0);
    S4(c, NR_mkdirat, (uint64_t)-100, str(M, "m"), 0755, 0);
    int64_t w = gopen(c, "a/x", L_O_CREAT | L_O_WRONLY);
    EXPECT(sys(c, NR_write, w, str(M + 0x100, "AX"), 2, 0, 0) == 2);
    S1(c, NR_close, w);
    EXPECT(!lx_mnt_active());
    EXPECT(sys(c, NR_mount, str(M, "a"), str(M + 0x40, "b"), 0, 0x1000, 0) == 0);
    EXPECT(lx_mnt_active());
    char buf[64];
    EXPECT(guest_slurp(c, "b/x", buf, sizeof buf) == 2 && !memcmp(buf, "AX", 2));
    EXPECT(sys(c, NR_mount, str(M, "none"), str(M + 0x40, "t"), str(M + 0x80, "tmpfs"), 0, str(M + 0xc0, "mode=0700,size=1m")) == 0);
    w = gopen(c, "t/y", L_O_CREAT | L_O_WRONLY);
    EXPECT(w >= 0);
    EXPECT(sys(c, NR_write, w, str(M + 0x100, "TY"), 2, 0, 0) == 2);
    S1(c, NR_close, w);
    EXPECT(guest_slurp(c, "t/y", buf, sizeof buf) == 2);
    struct stat st;
    char host_t[4200];
    snprintf(host_t, sizeof host_t, "%s/t/y", d->path);
    EXPECT(stat(host_t, &st) != 0);
    EXPECT(S4(c, NR_renameat, (uint64_t)-100, str(M, "t/y"), (uint64_t)-100, str(M + 0x40, "a/y")) == -L_EXDEV);
    EXPECT(sys(c, NR_mount, 0, str(M + 0x40, "b"), 0, 0x20 | 0x1000 | 1, 0) == 0);
    EXPECT(gopen(c, "b/z", L_O_CREAT | L_O_WRONLY) == -L_EROFS);
    EXPECT(gopen(c, "b/x", L_O_WRONLY) == -L_EROFS);
    EXPECT(guest_slurp(c, "b/x", buf, sizeof buf) == 2);
    EXPECT(S4(c, NR_mkdirat, (uint64_t)-100, str(M, "b/d"), 0755, 0) == -L_EROFS);
    EXPECT(S4(c, NR_unlinkat, (uint64_t)-100, str(M, "b/x"), 0, 0) == -L_EROFS);
    w = gopen(c, "a/z", L_O_CREAT | L_O_WRONLY);
    EXPECT(w >= 0);
    S1(c, NR_close, w);
    EXPECT(sys(c, NR_mount, str(M, "b"), str(M + 0x40, "m"), 0, 0x2000, 0) == 0);
    EXPECT(guest_slurp(c, "m/x", buf, sizeof buf) == 2);
    EXPECT(gopen(c, "m/q", L_O_CREAT | L_O_WRONLY) == -L_EROFS);
    EXPECT(sys(c, NR_mount, 0, str(M + 0x40, "m"), 0, 1 << 20, 0) == 0);
    EXPECT(sys(c, NR_mount, 0, str(M + 0x40, "m"), 0, (1 << 20) | (1 << 18), 0) == -L_EINVAL);
    int64_t n = guest_slurp(c, "/proc/self/mountinfo", info, sizeof info);
    EXPECT(n > 0);
    EXPECT(strstr(info, " - tmpfs none rw,mode=0700,size=1m") != NULL);
    EXPECT(strstr(info, " ro,relatime shared:") != NULL);
    EXPECT(guest_slurp(c, "/proc/mounts", info, sizeof info) > 0 && strstr(info, "none ") != NULL);
    EXPECT(S4(c, NR_mount, str(M, "none"), str(M + 0x40, "t"), str(M + 0x80, "ext4"), 0) == -L_EPERM);
    EXPECT(S4(c, NR_mount, str(M, "none"), str(M + 0x40, "t"), str(M + 0x80, "nosuchfs"), 0) == -L_ENODEV);
    EXPECT(sys(c, NR_mount, str(M, "none"), str(M + 0x40, "t"), str(M + 0x80, "tmpfs"), 0, str(M + 0xc0, "bogus=1")) == -L_EINVAL);
    EXPECT(S2(c, NR_umount2, str(M, "a"), 0) == -L_EINVAL);
    int64_t keep = gopen(c, "t/y", L_O_RDONLY);
    EXPECT(S2(c, NR_umount2, str(M, "t"), 0) == -L_EBUSY);
    S1(c, NR_close, keep);
    EXPECT(S2(c, NR_umount2, str(M, "t"), 4) == -L_EAGAIN);
    EXPECT(S2(c, NR_umount2, str(M, "t"), 4) == 0);
    EXPECT(gopen(c, "t/y", L_O_RDONLY) == -L_ENOENT);
    EXPECT(S2(c, NR_umount2, str(M, "m"), 2) == 0);
    EXPECT(S2(c, NR_umount2, str(M, "b"), 0) == -L_EINVAL);
    EXPECT(gopen(c, "b/x", L_O_RDONLY) == -L_ENOENT);
    EXPECT(gopen(c, "m/x", L_O_RDONLY) == -L_ENOENT);
    EXPECT(gopen(c, "a/x", L_O_RDONLY) >= 0);
    hm = open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC);
    ssize_t an = hm >= 0 ? read(hm, after, sizeof after - 1) : -1;
    if (hm >= 0)
        close(hm);
    after[an > 0 ? an : 0] = 0;
    EXPECT(strcmp(before, after) == 0);
#undef EXPECT
    return bad;
}

TEST(file_mappings_hold_the_mount_until_the_last_page_is_unmapped)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint32_t ids[3] = { 0, 0, 0 };
    lx_cred_seed(ids, ids, NULL, 0, true);
    CHECK_EQ(lx_mnt_activate(), 0);
    uint64_t point = str(M + 0x800, "mapped"), type = str(M + 0x840, "tmpfs");
    CHECK_EQ(S4(c, NR_mkdirat, CWD, point, 0755, 0), 0);
    for (int flags = 1; flags <= 2; flags++) {
        CHECK_EQ(sys(c, NR_mount, 0, point, type, 0, 0), 0);
        int64_t fd = gopen(c, "mapped/file", L_O_CREAT | L_O_RDWR);
        CHECK(fd >= 0);
        CHECK_EQ(S2(c, NR_ftruncate, fd, 2 * L_PAGE), 0);
        int64_t map = sys6(c, NR_mmap, 0, 2 * L_PAGE, L_PROT_READ, flags, fd, 0);
        CHECK(map > 0);
        CHECK_EQ(S1(c, NR_close, fd), 0);
        if (flags == L_MAP_PRIVATE) {
            CHECK_EQ(S2(c, NR_munmap, map + L_PAGE, L_PAGE), 0);
            CHECK_EQ(S4(c, NR_mremap, map, L_PAGE, 2 * L_PAGE, 0), map);
        }
        CHECK_EQ(S2(c, NR_munmap, map, L_PAGE), 0);
        CHECK_EQ(S2(c, NR_umount2, point, 0), -L_EBUSY);
        CHECK_EQ(sys(c, NR_mount, 0, point, type, 33, 0), flags == 1 ? -L_EBUSY : 0);
        CHECK_EQ(S2(c, NR_munmap, map + L_PAGE, L_PAGE), 0);
        CHECK_EQ(S2(c, NR_umount2, point, 0), 0);
    }
}

TEST(detached_tmpfs_is_hidden_until_attached_and_outlives_its_fd)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint32_t ids[3] = { 0, 0, 0 };
    lx_cred_seed(ids, ids, NULL, 0, true);
    CHECK_EQ(lx_mnt_activate(), 0);
    const uint64_t fs = str(M, "tmpfs"), key = str(M + 0x40, "mode"), value = str(M + 0x80, "0700");
    const uint64_t dst = str(M + 0xc0, "target"), miss = str(M + 0x100, "missing"), empty = str(M + 0x140, "");
    CHECK_EQ(S4(c, NR_mkdirat, (uint64_t)-100, dst, 0755, 0), 0);
    char before[16384], after[16384];
    int64_t n = guest_slurp(c, "/proc/self/mountinfo", before, sizeof before);
    CHECK(n > 0 && (size_t)n < sizeof before - 1);
    int64_t ctx = S2(c, NR_fsopen, fs, 1);
    CHECK(ctx >= 0);
    CHECK_EQ(S4(c, NR_fsmount, ctx, 1, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_fsconfig, ctx, 1, key, value, 0), 0);
    CHECK_EQ(sys(c, NR_fsconfig, ctx, 6, 0, 0, 0), 0);
    int64_t fsfd = S4(c, NR_fsmount, ctx, 1, 0, 0);
    CHECK(fsfd >= 0);
    CHECK_EQ(S2(c, NR_fcntl, fsfd, L_F_GETFD), L_FD_CLOEXEC);
    CHECK_EQ(S4(c, NR_fsmount, ctx, 1, 0, 0), -L_EBUSY);
    CHECK_EQ(S1(c, NR_close, ctx), 0);
    CHECK_EQ(guest_slurp(c, "/proc/self/mountinfo", after, sizeof after), n);
    CHECK(memcmp(before, after, (size_t)n) == 0);
    uint64_t unattached = str(M + 0x180, "unattached");
    int64_t early = S4(c, NR_openat, fsfd, unattached, L_O_CREAT | L_O_WRONLY, 0600);
    CHECK(early >= 0);
    CHECK_EQ(S4(c, NR_write, early, str(M + 0x440, "C"), 1, 0), 1);
    CHECK_EQ(S1(c, NR_close, early), 0);
    CHECK_EQ(gopen(c, "target/unattached", L_O_RDONLY), -L_ENOENT);
    uint64_t scratch = str(M + 0x4c0, "scratch"), scratch_file = str(M + 0x500, "scratch/file");
    CHECK_EQ(S4(c, NR_mkdirat, fsfd, scratch, 0700, 0), 0);
    int64_t scratch_fd = S4(c, NR_openat, fsfd, scratch_file, L_O_CREAT | L_O_WRONLY, 0600);
    CHECK(scratch_fd >= 0);
    CHECK_EQ(S1(c, NR_close, scratch_fd), 0);
    CHECK_EQ(S4(c, NR_unlinkat, fsfd, scratch_file, 0, 0), 0);
    CHECK_EQ(S4(c, NR_unlinkat, fsfd, scratch, 0x200, 0), 0);
    CHECK_EQ(sys(c, NR_move_mount, fsfd, empty, (uint64_t)-100, miss, 4), -L_ENOENT);
    CHECK_EQ(sys(c, NR_move_mount, fsfd, empty, (uint64_t)-100, dst, 4), 0);
    int64_t copy = S1(c, NR_dup, fsfd);
    CHECK(copy >= 0);
    CHECK_EQ(S1(c, NR_close, fsfd), 0);
    CHECK_EQ(S2(c, NR_umount2, dst, 0), -L_EBUSY);
    CHECK_EQ(S1(c, NR_close, copy), 0);
    CHECK_EQ(S4(c, NR_newfstatat, (uint64_t)-100, dst, M + 0x200, 0), 0);
    l_stat st;
    memcpy(&st, at(M + 0x200), sizeof st);
    CHECK_EQ(st.st_mode & 07777, 0700);
    int64_t fd = gopen(c, "target/file", L_O_CREAT | L_O_WRONLY);
    CHECK(fd >= 0);
    CHECK_EQ(S4(c, NR_write, fd, str(M + 0x400, "abc"), 3, 0), 3);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    char bytes[8];
    CHECK_EQ(guest_slurp(c, "target/file", bytes, sizeof bytes), 3);
    CHECK(memcmp(bytes, "abc", 3) == 0);
    CHECK_EQ(guest_slurp(c, "target/unattached", bytes, sizeof bytes), 1);
    CHECK_EQ(bytes[0], 'C');
    CHECK_EQ(S2(c, NR_umount2, dst, 0), 0);
    CHECK_EQ(gopen(c, "target/file", L_O_RDONLY), -L_ENOENT);
}

TEST(fspick_reconfigures_the_picked_tmpfs_after_its_path_moves)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint32_t ids[3] = { 0, 0, 0 };
    lx_cred_seed(ids, ids, NULL, 0, true);
    uint64_t from = str(M, "from"), to = str(M + 0x40, "to"), type = str(M + 0x80, "tmpfs");
    uint64_t ro = str(M + 0xc0, "ro"), rw = str(M + 0x100, "rw"), sub = str(M + 0x140, "from/sub");
    CHECK_EQ(S4(c, NR_mkdirat, CWD, from, 0755, 0), 0);
    CHECK_EQ(S4(c, NR_mkdirat, CWD, to, 0755, 0), 0);
    CHECK_EQ(sys(c, NR_mount, 0, from, type, 0, 0), 0);
    CHECK_EQ(S4(c, NR_mkdirat, CWD, sub, 0755, 0), 0);
    CHECK_EQ(S4(c, NR_fspick, CWD, sub, 0, 0), -L_EINVAL);
    int64_t writer = gopen(c, "from/file", L_O_CREAT | L_O_WRONLY);
    CHECK(writer >= 0);
    int64_t ctx = S4(c, NR_fspick, CWD, from, 1, 0);
    CHECK(ctx >= 0);
    CHECK_EQ(S2(c, NR_fcntl, ctx, L_F_GETFD), L_FD_CLOEXEC);
    CHECK_EQ(sys(c, NR_fsconfig, ctx, 0, ro, 0, 0), 0);
    CHECK_EQ(sys(c, NR_fsconfig, ctx, 7, 0, 0, 0), -L_EBUSY);
    CHECK_EQ(S1(c, NR_close, ctx), 0);
    CHECK_EQ(S1(c, NR_close, writer), 0);
    ctx = S4(c, NR_fspick, CWD, from, 1, 0);
    CHECK(ctx >= 0);
    CHECK_EQ(sys(c, NR_move_mount, CWD, from, CWD, to, 0), 0);
    CHECK_EQ(sys(c, NR_fsconfig, ctx, 0, ro, 0, 0), 0);
    CHECK_EQ(sys(c, NR_fsconfig, ctx, 7, 0, 0, 0), 0);
    CHECK_EQ(gopen(c, "to/file", L_O_WRONLY), -L_EROFS);
    CHECK_EQ(sys(c, NR_fsconfig, ctx, 0, rw, 0, 0), 0);
    CHECK_EQ(sys(c, NR_fsconfig, ctx, 7, 0, 0, 0), 0);
    CHECK_EQ(S1(c, NR_close, ctx), 0);
    writer = gopen(c, "to/file", L_O_WRONLY);
    CHECK(writer >= 0);
    CHECK_EQ(S1(c, NR_close, writer), 0);
    CHECK_EQ(S2(c, NR_umount2, to, 0), 0);
}

#if defined(__linux__)
static int inherited_tree(t_scoped_dir *d, bool child_attaches)
{
    rl_ctx *c = boot(d);
    if (!c)
        return 1;
    const uint32_t ids[3] = { 0, 0, 0 };
    lx_cred_seed(ids, ids, NULL, 0, true);
    uint64_t src = str(M, "src"), dst = str(M + 0x40, "dst");
    uint64_t type = str(M + 0x80, "tmpfs"), empty = str(M + 0xc0, "");
    if (S4(c, NR_mkdirat, CWD, src, 0755, 0) || S4(c, NR_mkdirat, CWD, dst, 0755, 0) ||
        sys(c, NR_mount, 0, src, type, 0, 0))
        return 2;
    int64_t fd = gopen(c, "src/file", L_O_CREAT | L_O_WRONLY);
    if (fd < 0 || S4(c, NR_write, fd, str(M + 0x200, "kept"), 4, 0) != 4 || S1(c, NR_close, fd))
        return 3;
    int64_t tree = S4(c, NR_open_tree, CWD, src, 1, 0);
    if (tree < 0 || S2(c, NR_umount2, src, 0))
        return 4;
    int p[2];
    if (pipe(p))
        return 5;
    int64_t pid = S1(c, NR_clone, L_SIGCHLD);
    if (pid < 0)
        return 6;
    int rc = 0;
    if ((pid == 0) == child_attaches) {
        close(p[1]);
        char data[16];
        if (read(p[0], data, 1) != 1 || sys(c, NR_move_mount, tree, empty, CWD, dst, 4) || S1(c, NR_close, tree))
            rc = 7;
        else if (guest_slurp(c, "dst/file", data, sizeof data) != 4 || strcmp(data, "kept"))
            rc = 8;
        close(p[0]);
    } else {
        close(p[0]);
        if (S1(c, NR_close, tree) || write(p[1], "x", 1) != 1)
            rc = 9;
        close(p[1]);
    }
    if (!pid) {
        lx_mnt_exit();
        _exit(rc);
    }
    int status = 0;
    if (waitpid((pid_t)pid, &status, 0) != pid || !WIFEXITED(status))
        return 10;
    if (!rc)
        rc = WEXITSTATUS(status);
    if (!rc && S2(c, NR_umount2, dst, 0))
        rc = 11;
    return rc;
}

TEST(open_tree_survives_child_close)
{
    T_SCOPED_DIR(d);
    CHECK_EQ(inherited_tree(&d, false), 0);
}

TEST(open_tree_survives_parent_close)
{
    T_SCOPED_DIR(d);
    CHECK_EQ(inherited_tree(&d, true), 0);
}
#endif

TEST(open_tree_clone_attaches_the_original_guest_mount_after_move)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint32_t ids[3] = { 0, 0, 0 };
    lx_cred_seed(ids, ids, NULL, 0, true);
    uint64_t src = str(M, "src"), saved = str(M + 0x40, "saved"), dst = str(M + 0x80, "dst");
    uint64_t type = str(M + 0xc0, "tmpfs"), empty = str(M + 0x100, "");
    CHECK_EQ(S4(c, NR_mkdirat, CWD, src, 0755, 0), 0);
    CHECK_EQ(S4(c, NR_mkdirat, CWD, saved, 0755, 0), 0);
    CHECK_EQ(S4(c, NR_mkdirat, CWD, dst, 0755, 0), 0);
    CHECK_EQ(sys(c, NR_mount, 0, src, type, 0, 0), 0);
    int64_t fd = gopen(c, "src/file", L_O_CREAT | L_O_WRONLY);
    CHECK(fd >= 0);
    CHECK_EQ(S4(c, NR_write, fd, str(M + 0x200, "original"), 8, 0), 8);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    int64_t tree = S4(c, NR_open_tree, CWD, src, 1 | L_O_CLOEXEC, 0);
    CHECK(tree >= 0);
    CHECK_EQ(S2(c, NR_fcntl, tree, L_F_GETFD), L_FD_CLOEXEC);
    CHECK_EQ(sys(c, NR_move_mount, CWD, src, CWD, saved, 0), 0);
    CHECK_EQ(sys(c, NR_mount, 0, src, type, 0, 0), 0);
    fd = gopen(c, "src/file", L_O_CREAT | L_O_WRONLY);
    CHECK(fd >= 0);
    CHECK_EQ(S4(c, NR_write, fd, str(M + 0x200, "replacement"), 11, 0), 11);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    CHECK_EQ(sys(c, NR_move_mount, tree, empty, CWD, dst, 4), 0);
    CHECK_EQ(S2(c, NR_umount2, dst, 0), -L_EBUSY);
    CHECK_EQ(S1(c, NR_close, tree), 0);
    char data[32];
    CHECK_EQ(guest_slurp(c, "dst/file", data, sizeof data), 8);
    CHECK(strcmp(data, "original") == 0);
    fd = gopen(c, "saved/file", L_O_TRUNC | L_O_WRONLY);
    CHECK(fd >= 0);
    CHECK_EQ(S4(c, NR_write, fd, str(M + 0x200, "same"), 4, 0), 4);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    CHECK_EQ(guest_slurp(c, "dst/file", data, sizeof data), 4);
    CHECK(strcmp(data, "same") == 0);
    CHECK_EQ(guest_slurp(c, "src/file", data, sizeof data), 11);
    CHECK(strcmp(data, "replacement") == 0);
    CHECK_EQ(S2(c, NR_umount2, dst, 0), 0);
    CHECK_EQ(guest_slurp(c, "saved/file", data, sizeof data), 4);
    CHECK_EQ(S2(c, NR_umount2, src, 0), 0);
    CHECK_EQ(S2(c, NR_umount2, saved, 0), 0);
}

TEST(detached_tree_remains_addressable_and_carries_nested_mounts)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint32_t ids[3] = {0, 0, 0};
    lx_cred_seed(ids, ids, NULL, 0, true);
    uint64_t src = str(M, "src"), dst = str(M + 0x40, "dst"), type = str(M + 0x80, "tmpfs");
    uint64_t file = str(M + 0xc0, "file"), empty = str(M + 0x100, ""), sub = str(M + 0x140, "src/sub");
    uint64_t leaf = str(M + 0x180, "sub/leaf"), data = str(M + 0x1c0, "A");
    CHECK_EQ(S4(c, NR_mkdirat, CWD, src, 0755, 0), 0);
    CHECK_EQ(S4(c, NR_mkdirat, CWD, dst, 0755, 0), 0);
    CHECK_EQ(sys(c, NR_mount, 0, src, type, 0, 0), 0);
    int64_t fd = gopen(c, "src/file", L_O_CREAT | L_O_WRONLY);
    CHECK(fd >= 0);
    CHECK_EQ(S4(c, NR_write, fd, data, 1, 0), 1);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    int64_t tree = S4(c, NR_open_tree, CWD, src, 1 | L_O_CLOEXEC, 0);
    CHECK(tree >= 0);
    fd = S4(c, NR_openat, tree, file, L_O_RDONLY, 0);
    CHECK(fd >= 0);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    CHECK_EQ(S1(c, NR_close, tree), 0);
    CHECK_EQ(S4(c, NR_mkdirat, CWD, sub, 0755, 0), 0);
    CHECK_EQ(sys(c, NR_mount, 0, sub, type, 0, 0), 0);
    fd = gopen(c, "src/sub/leaf", L_O_CREAT | L_O_WRONLY);
    CHECK(fd >= 0);
    CHECK_EQ(S4(c, NR_write, fd, data, 1, 0), 1);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    tree = S4(c, NR_open_tree, CWD, src, 1 | L_O_CLOEXEC | 0x8000, 0);
    CHECK(tree >= 0);
    fd = S4(c, NR_openat, tree, leaf, L_O_RDONLY, 0);
    CHECK(fd >= 0);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    uint64_t buf = M + 0x200, ids_out[3];
    CHECK_EQ(sys(c, NR_statx, CWD, src, 0, 0x4000, buf), 0);
    memcpy(&ids_out[0], at(buf + 144), 8);
    CHECK_EQ(sys(c, NR_statx, tree, empty, L_AT_EMPTY_PATH, 0x4000, buf), 0);
    memcpy(&ids_out[1], at(buf + 144), 8);
    CHECK_EQ(sys(c, NR_statx, tree, leaf, 0, 0x4000, buf), 0);
    memcpy(&ids_out[2], at(buf + 144), 8);
    CHECK(ids_out[0] && ids_out[1] && ids_out[2]);
    CHECK(ids_out[0] != ids_out[1] && ids_out[1] != ids_out[2]);
    CHECK_EQ(sys(c, NR_move_mount, tree, empty, CWD, dst, 4), 0);
    CHECK_EQ(sys(c, NR_statx, CWD, dst, 0, 0x4000, buf), 0);
    uint64_t id;
    memcpy(&id, at(buf + 144), 8);
    CHECK_EQ(id, ids_out[1]);
    CHECK_EQ(sys(c, NR_statx, CWD, str(M + 0x340, "dst/sub/leaf"), 0, 0x4000, buf), 0);
    memcpy(&id, at(buf + 144), 8);
    CHECK_EQ(id, ids_out[2]);
    uint64_t moved = str(M + 0x500, "moved"), moved_sub = str(M + 0x540, "moved/sub");
    CHECK_EQ(S4(c, NR_mkdirat, CWD, moved, 0755, 0), 0);
    CHECK_EQ(sys(c, NR_move_mount, CWD, dst, CWD, moved, 0), 0);
    CHECK_EQ(sys(c, NR_mount, 0, moved_sub, type, 0, 0), 0);
    fd = gopen(c, "moved/sub/top", L_O_CREAT | L_O_WRONLY);
    CHECK(fd >= 0);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    fd = S4(c, NR_openat, tree, str(M + 0x580, "sub/top"), L_O_RDONLY, 0);
    CHECK(fd >= 0);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    CHECK_EQ(S1(c, NR_close, tree), 0);
    CHECK_EQ(S2(c, NR_umount2, moved_sub, 0), 0);
    CHECK_EQ(sys(c, NR_move_mount, CWD, moved, CWD, dst, 0), 0);
    char out[8];
    CHECK_EQ(guest_slurp(c, "dst/sub/leaf", out, sizeof out), 1);
    CHECK_EQ(out[0], 'A');
    int64_t subdir = S4(c, NR_openat, CWD, sub, L_O_PATH | L_O_DIRECTORY, 0);
    CHECK(subdir >= 0);
    tree = S4(c, NR_open_tree, subdir, empty, 1 | L_O_CLOEXEC | L_AT_EMPTY_PATH, 0);
    CHECK(tree >= 0);
    fd = S4(c, NR_openat, tree, str(M + 0x380, "leaf"), L_O_RDONLY, 0);
    CHECK(fd >= 0);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    CHECK_EQ(S1(c, NR_close, tree), 0);
    CHECK_EQ(S1(c, NR_close, subdir), 0);
    uint64_t plain = str(M + 0x400, "src/plain");
    CHECK_EQ(S4(c, NR_mkdirat, CWD, plain, 0755, 0), 0);
    fd = gopen(c, "src/plain/marker", L_O_CREAT | L_O_WRONLY);
    CHECK(fd >= 0);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    tree = S4(c, NR_open_tree, CWD, plain, 1 | L_O_CLOEXEC, 0);
    CHECK(tree >= 0);
    fd = S4(c, NR_openat, tree, str(M + 0x440, "marker"), L_O_RDONLY, 0);
    CHECK(fd >= 0);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    CHECK_EQ(S4(c, NR_openat, tree, str(M + 0x480, "../file"), L_O_RDONLY, 0), -L_ENOENT);
    CHECK_EQ(S1(c, NR_close, tree), 0);
}

TEST(detached_move_follows_target_symlink_only_when_requested)
{
    if (!need_links())
        return;
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint32_t root[3] = { 0, 0, 0 };
    lx_cred_seed(root, root, NULL, 0, true);
    uint64_t source = str(M, "source"), target = str(M + 0x40, "target"), link = str(M + 0x80, "link");
    uint64_t type = str(M + 0xc0, "tmpfs"), empty = str(M + 0x100, "");
    CHECK_EQ(S4(c, NR_mkdirat, CWD, source, 0700, 0), 0);
    CHECK_EQ(S4(c, NR_mkdirat, CWD, target, 0700, 0), 0);
    CHECK_EQ(symlink("target", "link"), 0);
    CHECK_EQ(sys(c, NR_mount, 0, source, type, 0, 0), 0);
    int64_t fd = gopen(c, "source/marker", L_O_CREAT | L_O_WRONLY);
    CHECK(fd >= 0);
    CHECK_EQ(S4(c, NR_write, fd, str(M + 0x140, "X"), 1, 0), 1);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    int64_t tree = S4(c, NR_open_tree, CWD, source, 1 | L_O_CLOEXEC, 0);
    CHECK(tree >= 0);
    CHECK_EQ(sys(c, NR_move_mount, tree, empty, CWD, link, 4), -L_EINVAL);
    CHECK_EQ(sys(c, NR_move_mount, tree, empty, CWD, link, 4 | 0x10), 0);
    CHECK_EQ(S1(c, NR_close, tree), 0);
    char data[8];
    CHECK_EQ(guest_slurp(c, "target/marker", data, sizeof data), 1);
    CHECK_EQ(data[0], 'X');
    CHECK_EQ(S2(c, NR_umount2, target, 0), 0);
    CHECK_EQ(S2(c, NR_umount2, source, 0), 0);
}

TEST(ramfs_context_creates_detached_mount_and_reconfigures_its_backing)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint32_t root[3] = { 0, 0, 0 };
    lx_cred_seed(root, root, NULL, 0, true);
    uint64_t type = str(M, "ramfs"), target = str(M + 0x40, "ramfs");
    uint64_t empty = str(M + 0x80, ""), mode = str(M + 0xc0, "mode"), value = str(M + 0x100, "0751");
    CHECK_EQ(S4(c, NR_mkdirat, CWD, target, 0700, 0), 0);
    int64_t fs = S2(c, NR_fsopen, type, 1);
    CHECK(fs >= 0);
    CHECK_EQ(sys(c, NR_fsconfig, fs, 1, mode, value, 0), 0);
    CHECK_EQ(sys(c, NR_fsconfig, fs, 6, 0, 0, 0), 0);
    int64_t tree = S4(c, NR_fsmount, fs, 1, 0, 0);
    CHECK(tree >= 0);
    CHECK_EQ(sys(c, NR_move_mount, tree, empty, CWD, target, 4), 0);
    CHECK_EQ(S1(c, NR_close, tree), 0);
    CHECK_EQ(S1(c, NR_close, fs), 0);
    char resolved[4096], backing[4096];
    l_stat st;
    CHECK_EQ(lx_mnt_resolve("ramfs", true, resolved, backing, sizeof backing), 0);
    CHECK_EQ(hio_stat(HIO_CWD, backing, false, &st), 0);
    CHECK_EQ(st.st_mode & 0777, 0751);
    int64_t fd = gopen(c, "ramfs/file", L_O_CREAT | L_O_WRONLY);
    CHECK(fd >= 0);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    int64_t picked = S4(c, NR_fspick, CWD, target, 1, 0);
    CHECK(picked >= 0);
    CHECK_EQ(sys(c, NR_fsconfig, picked, 0, str(M + 0x140, "ro"), 0, 0), 0);
    CHECK_EQ(sys(c, NR_fsconfig, picked, 7, 0, 0, 0), 0);
    CHECK_EQ(S1(c, NR_close, picked), 0);
    CHECK_EQ(gopen(c, "ramfs/read-only", L_O_CREAT | L_O_WRONLY), -L_EROFS);
    CHECK_EQ(S2(c, NR_umount2, target, 0), 0);
}

TEST(mount_setattr_uses_the_attached_mount_identified_by_a_descriptor)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint32_t root[3] = { 0, 0, 0 };
    lx_cred_seed(root, root, NULL, 0, true);
    uint64_t source = str(M, "source"), target = str(M + 0x40, "target");
    uint64_t type = str(M + 0x80, "tmpfs"), empty = str(M + 0xc0, "");
    CHECK_EQ(S4(c, NR_mkdirat, CWD, source, 0700, 0), 0);
    CHECK_EQ(S4(c, NR_mkdirat, CWD, target, 0700, 0), 0);
    CHECK_EQ(sys(c, NR_mount, 0, source, type, 0, 0), 0);
    int64_t rootfd = gopen(c, "source", L_O_DIRECTORY);
    int64_t inner = gopen(c, "source/inner", L_O_CREAT | L_O_WRONLY);
    CHECK(rootfd >= 0 && inner >= 0);
    int64_t alias = S1(c, NR_dup, rootfd);
    CHECK(alias >= 0);
    CHECK_EQ(S1(c, NR_close, rootfd), 0);
    uint64_t attrs[4] = { 1, 0, 0, 0 };
    memcpy(at(M + 0x100), attrs, sizeof attrs);
    CHECK_EQ(sys(c, NR_mount_setattr, inner, empty, L_AT_EMPTY_PATH, M + 0x100, sizeof attrs), -L_EINVAL);
    CHECK_EQ(S1(c, NR_close, inner), 0);
    CHECK_EQ(sys(c, NR_move_mount, CWD, source, CWD, target, 0), 0);
    CHECK_EQ(sys(c, NR_mount_setattr, alias, empty, L_AT_EMPTY_PATH, M + 0x100, sizeof attrs), 0);
    int64_t writable = gopen(c, "source/writable", L_O_CREAT | L_O_WRONLY);
    CHECK(writable >= 0);
    CHECK_EQ(S1(c, NR_close, writable), 0);
    CHECK_EQ(gopen(c, "target/read-only", L_O_CREAT | L_O_WRONLY), -L_EROFS);
    CHECK_EQ(S1(c, NR_close, alias), 0);
    CHECK_EQ(S2(c, NR_umount2, target, 0), 0);
}

TEST(detached_mount_attributes_do_not_change_the_source_mount)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint32_t root[3] = { 0, 0, 0 };
    lx_cred_seed(root, root, NULL, 0, true);
    uint64_t source = str(M, "source"), target = str(M + 0x40, "target");
    uint64_t type = str(M + 0x80, "tmpfs"), empty = str(M + 0xc0, "");
    CHECK_EQ(S4(c, NR_mkdirat, CWD, source, 0700, 0), 0);
    CHECK_EQ(S4(c, NR_mkdirat, CWD, target, 0700, 0), 0);
    CHECK_EQ(sys(c, NR_mount, 0, source, type, 0, 0), 0);
    int64_t tree = S4(c, NR_open_tree, CWD, source, 1 | L_O_CLOEXEC, 0);
    CHECK(tree >= 0);
    uint64_t attrs[4] = { 1, 0, 0, 0 };
    memcpy(at(M + 0x100), attrs, sizeof attrs);
    CHECK_EQ(sys(c, NR_mount_setattr, tree, empty, L_AT_EMPTY_PATH, M + 0x100, sizeof attrs), 0);
    CHECK_EQ(sys(c, NR_move_mount, tree, empty, CWD, target, 4), 0);
    CHECK_EQ(S1(c, NR_close, tree), 0);
    int64_t fd = gopen(c, "source/writable", L_O_CREAT | L_O_WRONLY);
    CHECK(fd >= 0);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    CHECK_EQ(gopen(c, "target/read-only", L_O_CREAT | L_O_WRONLY), -L_EROFS);
    fd = gopen(c, "target/writable", L_O_RDONLY);
    CHECK(fd >= 0);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    CHECK_EQ(S2(c, NR_umount2, target, 0), 0);
    CHECK_EQ(S2(c, NR_umount2, source, 0), 0);
}

TEST(open_tree_releases_tmpfs_backing_after_the_last_detached_fd_closes)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const uint32_t root[3] = { 0, 0, 0 };
    lx_cred_seed(root, root, NULL, 0, true);
    uint64_t src = str(M, "src"), type = str(M + 0x80, "tmpfs");
    CHECK_EQ(S4(c, NR_mkdirat, CWD, src, 0755, 0), 0);
    CHECK_EQ(sys(c, NR_mount, 0, src, type, 0, 0), 0);
    char resolved[4096], backing[4096];
    CHECK_EQ(lx_mnt_resolve("src", true, resolved, backing, sizeof backing), 0);
    l_stat st;
    CHECK_EQ(hio_stat(HIO_CWD, backing, false, &st), 0);
    int64_t fd = S4(c, NR_open_tree, CWD, src, 1 | L_O_CLOEXEC, 0);
    CHECK(fd >= 0);
    int64_t dupfd = S1(c, NR_dup, fd);
    CHECK(dupfd >= 0);
    CHECK_EQ(S2(c, NR_umount2, src, 0), 0);
    CHECK_EQ(S1(c, NR_close, fd), 0);
    CHECK_EQ(hio_stat(HIO_CWD, backing, false, &st), 0);
    CHECK_EQ(S1(c, NR_close, dupfd), 0);
    CHECK_EQ(hio_stat(HIO_CWD, backing, false, &st), -L_ENOENT);
}

TEST(a_guests_mounts_live_in_relifts_view_and_never_reach_the_host)
{
    T_SCOPED_DIR(d);
#if defined(_WIN32)
    CHECK_EQ(guest_mount_child(&d), 0);
#else
    fflush(NULL);
    pid_t p = fork();
    if (p == 0)
        _exit(guest_mount_child(&d));
    CHECK(p > 0);
    int st = 0;
    CHECK_EQ(waitpid(p, &st, 0), p);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
#endif
}
/** @brief The mount flags a guest sets (noexec, nodev, nosuid) as the kernel enforces and reports them, in a child as the mount test runs: the answers a native program got in a user and mount namespace (oracle/mntflags.c). */
static int guest_flags_child(t_scoped_dir *d)
{
    int bad = 0;
#define EXPECT(cond)                                                    \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr, "  mount flags check failed: %s (line %d)\n", #cond, __LINE__); \
            bad++;                                                      \
        }                                                               \
    } while (0)
    rl_ctx *c = boot(d);
    if (!c)
        return 90;
    const uint32_t ids[3] = { 0, 0, 0 };
    lx_cred_seed(ids, ids, NULL, 0, true);
    S4(c, NR_mkdirat, (uint64_t)-100, str(M, "t"), 0755, 0);
    EXPECT(sys(c, NR_mount, str(M, "none"), str(M + 0x40, "t"), str(M + 0x80, "tmpfs"), 2 | 4 | 8, str(M + 0xc0, "size=1m")) == 0);
    l_statfs sf;
    EXPECT(S2(c, NR_statfs, str(M, "t"), M + 0x200) == 0);
    memcpy(&sf, at(M + 0x200), sizeof sf);
    EXPECT(sf.f_flags == 0x102e);
    EXPECT(sf.f_type == 0x01021994);
    int64_t f = gopen(c, "t/x", L_O_CREAT | L_O_RDWR);
    EXPECT(f >= 0);
    EXPECT(sys(c, NR_write, f, str(M + 0x100, "#!/bin/sh\n"), 10, 0, 0) == 10);
    EXPECT(S2(c, NR_fstatfs, f, M + 0x200) == 0);
    memcpy(&sf, at(M + 0x200), sizeof sf);
    EXPECT(sf.f_flags == 0x102e);
    EXPECT(S2(c, NR_statfs, str(M, "."), M + 0x200) == 0);
    memcpy(&sf, at(M + 0x200), sizeof sf);
    EXPECT(!(sf.f_flags & 8));
    EXPECT(S4(c, NR_execve, str(M, "t/x"), 0, 0, 0) == -L_EACCES);
    EXPECT(S4(c, NR_execve, str(M, "t/none"), 0, 0, 0) == -L_ENOENT);
    EXPECT(sys6(c, NR_mmap, 0, 4096, 1 | 4, 2, f, 0) == -L_EPERM);
    int64_t map = sys6(c, NR_mmap, 0, 4096, 1, 2, f, 0);
    EXPECT(map > 0);
    EXPECT(S2(c, NR_munmap, map, 4096) == 0);
    uint8_t sx[256];
    memset(at(M + 0x400), 0, 256);
    EXPECT(sys6(c, NR_statx, (uint64_t)-100, str(M, "t/x"), 0, 0x7ff, M + 0x400, 0) == 0);
    memcpy(sx, at(M + 0x400), 256);
    uint32_t mask;
    uint64_t old_id, uniq_id, parent_id;
    memcpy(&mask, sx, 4);
    memcpy(&old_id, sx + 144, 8);
    EXPECT((mask & 0x1000) && !(mask & 0x4000));
    EXPECT(old_id > 0 && old_id < 0x80000000u);
    EXPECT(sys6(c, NR_statx, (uint64_t)-100, str(M, "t/x"), 0, 0x5000, M + 0x400, 0) == 0);
    memcpy(sx, at(M + 0x400), 256);
    memcpy(&mask, sx, 4);
    memcpy(&uniq_id, sx + 144, 8);
    EXPECT((mask & 0x4000) && !(mask & 0x1000));
    EXPECT(uniq_id > 0x80000000ull);
    EXPECT(sys6(c, NR_statx, f, str(M, ""), 0x1000, 0x1000, M + 0x400, 0) == 0);
    memcpy(sx, at(M + 0x400), 256);
    uint64_t fd_id;
    memcpy(&fd_id, sx + 144, 8);
    EXPECT(fd_id == old_id);
    EXPECT(sys6(c, NR_statx, (uint64_t)-100, str(M, "."), 0, 0x1000, M + 0x400, 0) == 0);
    memcpy(sx, at(M + 0x400), 256);
    memcpy(&parent_id, sx + 144, 8);
    EXPECT(parent_id != old_id);
#if !defined(_WIN32)
    int64_t outside = gopen(c, "/dev/null", L_O_RDWR);
    EXPECT(outside >= 0);
    int64_t n = gopen(c, "t/n", L_O_CREAT | L_O_WRONLY);
    S1(c, NR_close, n);
    EXPECT(sys(c, NR_mount, str(M, "/dev/null"), str(M + 0x40, "t/n"), 0, 0x1000, 0) == 0);
    n = gopen(c, "t/n", L_O_RDWR);
    EXPECT(n >= 0);
    int64_t keep = S1(c, NR_dup, n);
    EXPECT(keep >= 0);
    S1(c, NR_close, n);
    EXPECT(S2(c, NR_umount2, str(M, "t/n"), 0) == -L_EBUSY);
    S1(c, NR_close, keep);
    EXPECT(sys(c, NR_mount, 0, str(M + 0x40, "t/n"), 0, 0x20 | 0x1000 | 4, 0) == 0);
    EXPECT(gopen(c, "t/n", L_O_RDWR) == -L_EACCES);
    EXPECT(gopen(c, "t/n", L_O_RDONLY) == -L_EACCES);
    EXPECT(S2(c, NR_umount2, str(M, "t/n"), 0) == 0);
    S1(c, NR_close, outside);
#endif
    S1(c, NR_close, f);
    EXPECT(S2(c, NR_umount2, str(M, "t"), 0) == 0);
#undef EXPECT
    return bad;
}

TEST(a_guests_noexec_nodev_and_nosuid_mounts_refuse_and_report_as_the_kernel_does)
{
    T_SCOPED_DIR(d);
#if defined(_WIN32)
    CHECK_EQ(guest_flags_child(&d), 0);
#else
    fflush(NULL);
    pid_t p = fork();
    if (p == 0)
        _exit(guest_flags_child(&d));
    CHECK(p > 0);
    int st = 0;
    CHECK_EQ(waitpid(p, &st, 0), p);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
#endif
}

/** @brief statx's old-style mount id of guest path p, or 0. */
static uint64_t mount_id_of(rl_ctx *c, const char *p)
{
    memset(at(M + 0x700), 0, 256);
    if (sys6(c, NR_statx, (uint64_t)-100, str(M + 0x680, p), 0, 0x1000, M + 0x700, 0) != 0)
        return 0;
    uint64_t id;
    memcpy(&id, at(M + 0x700 + 144), 8);
    return id;
}

/** @brief pivot_root, unshare(CLONE_NEWNS) and clone(CLONE_NEWNS) on the guest's table, in a child as the mount test runs: the answers a native program got in a user and mount namespace (oracle/pivot.c). put_old on the root's own mount is EBUSY, as the kernel answers when it lies on the root file system (the oracle's lay on another mount, so it got EINVAL). */
static int guest_pivot_child(t_scoped_dir *d)
{
    int bad = 0;
#define EXPECT(cond)                                                    \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr, "  pivot check failed: %s (line %d)\n", #cond, __LINE__); \
            bad++;                                                      \
        }                                                               \
    } while (0)
#if defined(__linux__)
    char host_before[1 << 20], host_after[1 << 20];
    long host_len = slurp("/proc/self/mountinfo", host_before, sizeof host_before);
    EXPECT(host_len > 0 && (size_t)host_len < sizeof host_before - 1);
#endif
    rl_ctx *c = boot(d);
    if (!c)
        return 90;
    if (hio_uid() != 0) {
        EXPECT(S1(c, NR_unshare, 0x20000) == -L_EPERM);
        EXPECT(S2(c, NR_pivot_root, str(M, "."), str(M + 0x40, ".")) == -L_EPERM);
    }
    const uint32_t ids[3] = { 0, 0, 0 };
    lx_cred_seed(ids, ids, NULL, 0, true);
    S4(c, NR_mkdirat, (uint64_t)-100, str(M, "r"), 0755, 0);
    S4(c, NR_mkdirat, (uint64_t)-100, str(M, "plain"), 0755, 0);
    EXPECT(S2(c, NR_pivot_root, str(M, "plain"), str(M + 0x40, "plain")) == -L_EINVAL);
    EXPECT(S2(c, NR_pivot_root, str(M, "none"), str(M + 0x40, "none")) == -L_ENOENT);
    EXPECT(sys(c, NR_mount, str(M, "r"), str(M + 0x40, "r"), 0, 0x1000, 0) == 0);
    S4(c, NR_mkdirat, (uint64_t)-100, str(M, "r/old"), 0755, 0);
    S4(c, NR_mkdirat, (uint64_t)-100, str(M, "r/inner"), 0755, 0);
    S4(c, NR_mkdirat, (uint64_t)-100, str(M, "r/shared"), 0755, 0);
    S1(c, NR_close, gopen(c, "r/f", L_O_CREAT | L_O_WRONLY));
    EXPECT(S2(c, NR_pivot_root, str(M, "r"), str(M + 0x40, "plain")) == -L_EBUSY);
    EXPECT(S2(c, NR_pivot_root, str(M, "r"), str(M + 0x40, "r/f")) == -L_ENOTDIR);
    EXPECT(S2(c, NR_pivot_root, str(M, "r"), str(M + 0x40, "r/nope")) == -L_ENOENT);
    EXPECT(S2(c, NR_pivot_root, str(M, "/"), str(M + 0x40, "/")) == -L_EINVAL);
    EXPECT(sys(c, NR_mount, 0, str(M + 0x40, "r"), 0, 1 << 20, 0) == 0);
    EXPECT(S2(c, NR_pivot_root, str(M, "r"), str(M + 0x40, "r/old")) == -L_EINVAL);
    EXPECT(sys(c, NR_mount, 0, str(M + 0x40, "r"), 0, 1 << 18, 0) == 0);
    uint64_t before = mount_id_of(c, "r");
    EXPECT(before != 0);
    EXPECT(S1(c, NR_unshare, 0x80000000u) == -L_EINVAL);
    EXPECT(S1(c, NR_unshare, 0x20000) == 0);
    uint64_t after = mount_id_of(c, "r");
    EXPECT(after != 0 && after != before);
    EXPECT(guest_slurp(c, "r/f", (char[8]){ 0 }, 8) == 0);
#if !defined(_WIN32)
    int64_t pid = sys(c, NR_clone, 0x20000 | 17, 0, 0, 0, 0);
    if (pid == 0) {
        int ok = sys(c, NR_mount, str(M, "none"), str(M + 0x40, "r/inner"), str(M + 0x80, "tmpfs"), 0, 0) == 0;
        int64_t w = gopen(c, "r/inner/c", L_O_CREAT | L_O_WRONLY);
        _Exit(ok && w >= 0 ? 0 : 1);
    }
    EXPECT(pid > 0);
    int st = 0;
    EXPECT(waitpid((pid_t)pid, &st, 0) == (pid_t)pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    EXPECT(gopen(c, "r/inner/c", L_O_RDONLY) == -L_ENOENT);
    pid = sys(c, NR_clone, 17, 0, 0, 0, 0);
    if (pid == 0) {
        int ok = sys(c, NR_mount, str(M, "none"), str(M + 0x40, "r/shared"), str(M + 0x80, "tmpfs"), 0, 0) == 0;
        int64_t w = gopen(c, "r/shared/c", L_O_CREAT | L_O_WRONLY);
        _Exit(ok && w >= 0 ? 0 : 1);
    }
    EXPECT(pid > 0);
    st = 0;
    EXPECT(waitpid((pid_t)pid, &st, 0) == (pid_t)pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    EXPECT(gopen(c, "r/shared/c", L_O_RDONLY) >= 0);
    EXPECT(sys(c, NR_clone, 0x20000 | 0x200 | 17, 0, 0, 0, 0) == -L_EINVAL);
#endif
    char base[4096] = "";
    if (S2(c, NR_getcwd, M + 0x400, 2048) > 0)
        snprintf(base, sizeof base, "%s", (const char *)at(M + 0x400));
    EXPECT(base[0] == '/');
    EXPECT(S1(c, NR_chdir, str(M, "r")) == 0);
    EXPECT(S2(c, NR_pivot_root, str(M, "."), str(M + 0x40, "old")) == 0);
    EXPECT(S2(c, NR_getcwd, M + 0x100, 256) == 2);
    EXPECT(!strcmp((const char *)at(M + 0x100), "/"));
    l_stat ls;
    EXPECT(sys(c, NR_newfstatat, (uint64_t)-100, str(M, "/f"), M + 0x200, 0, 0) == 0);
    EXPECT(sys(c, NR_newfstatat, (uint64_t)-100, str(M, "/old"), M + 0x200, 0, 0) == 0);
    char old_plain[4200];
    snprintf(old_plain, sizeof old_plain, "/old%s/plain", base);
    EXPECT(sys(c, NR_newfstatat, (uint64_t)-100, str(M + 0x300, old_plain), M + 0x200, 0, 0) == 0);
    memcpy(&ls, at(M + 0x200), sizeof ls);
    EXPECT((ls.st_mode & L_S_IFMT) == L_S_IFDIR);
    char info[1 << 14];
    EXPECT(guest_slurp(c, "/proc/self/mountinfo", info, sizeof info) > 0);
    EXPECT(strstr(info, "/r / ") != NULL);
    EXPECT(strstr(info, " / /old ") != NULL);
    EXPECT(S2(c, NR_umount2, str(M, "/old"), 2) == 0);
    EXPECT(sys(c, NR_newfstatat, (uint64_t)-100, str(M + 0x300, old_plain), M + 0x200, 0, 0) == -L_ENOENT);
    EXPECT(sys(c, NR_newfstatat, (uint64_t)-100, str(M, "/f"), M + 0x200, 0, 0) == 0);
#if defined(__linux__)
    long after_len = slurp("/proc/self/mountinfo", host_after, sizeof host_after);
    EXPECT(after_len > 0 && (size_t)after_len < sizeof host_after - 1 && after_len == host_len &&
           memcmp(host_before, host_after, (size_t)after_len) == 0);
#endif
#undef EXPECT
    return bad;
}

TEST(pivot_root_and_mount_namespaces_follow_the_kernel_in_the_guests_view)
{
    T_SCOPED_DIR(d);
#if defined(_WIN32)
    CHECK_EQ(guest_pivot_child(&d), 0);
#else
    fflush(NULL);
    pid_t p = fork();
    if (p == 0)
        _exit(guest_pivot_child(&d));
    CHECK(p > 0);
    int st = 0;
    CHECK_EQ(waitpid(p, &st, 0), p);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
#endif
}

#if defined(__linux__)
static int newns_nomem_child(t_scoped_dir *d)
{
    rl_ctx *c = boot(d);
    if (!c)
        return 90;
    const uint32_t ids[3] = { 0, 0, 0 };
    lx_cred_seed(ids, ids, NULL, 0, true);
    struct rlimit lim;
    if (getrlimit(RLIMIT_AS, &lim))
        return 92;
    lim.rlim_cur = 0;
    if (setrlimit(RLIMIT_AS, &lim))
        return 93;
    int64_t pid = sys(c, NR_clone, 0x20000 | 17, 0, 0, 0, 0);
    if (pid == 0)
        _Exit(0);
    if (pid > 0) {
        int st = 0;
        waitpid((pid_t)pid, &st, 0);
        return 1;
    }
    return pid == -L_ENOMEM ? 0 : 2;
}

TEST(clone_newns_fails_when_the_mount_table_cannot_be_copied)
{
    T_SCOPED_DIR(d);
    fflush(NULL);
    pid_t p = fork();
    if (p == 0)
        _exit(newns_nomem_child(&d));
    CHECK(p > 0);
    int st = 0;
    CHECK_EQ(waitpid(p, &st, 0), p);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}
#endif

TEST(stat_of_a_deep_path_without_mounts_bench)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    const char *dirs[] = { "a1", "a1/b2", "a1/b2/c3", "a1/b2/c3/d4", "a1/b2/c3/d4/e5" };
    for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++)
        mkdir(dirs[i], 0755);
    close(open("a1/b2/c3/d4/e5/f6", O_CREAT | O_WRONLY, 0644));
    char abs[4200];
    snprintf(abs, sizeof abs, "%s/a1/b2/c3/d4/e5/f6", d.path);
    int mounts = getenv("RELIFT_BENCH_MOUNTS") ? atoi(getenv("RELIFT_BENCH_MOUNTS")) : 0;
    if (mounts > 0) {
        const uint32_t ids[3] = { 0, 0, 0 };
        lx_cred_seed(ids, ids, NULL, 0, true);
        for (int i = 0; i < mounts; i++) {
            char name[32];
            snprintf(name, sizeof name, "m%d", i);
            mkdir(name, 0755);
            CHECK_EQ(sys(c, NR_mount, str(M + 0x100, "none"), str(M + 0x140, name), str(M + 0x180, "tmpfs"), 0, 0), 0);
        }
    }
    const uint64_t P = str(M, getenv("RELIFT_BENCH_PATH") ? getenv("RELIFT_BENCH_PATH") : abs);
    const int iters = getenv("RELIFT_BENCH_ITERS") ? atoi(getenv("RELIFT_BENCH_ITERS")) : 2000;
    double best = 1e30;
    for (int round = 0; round < 7; round++) {
        uint64_t t0 = rl_clock_ns();
        for (int i = 0; i < iters; i++)
            CHECK_EQ(sys(c, NR_newfstatat, (uint64_t)-100, P, M + 0x200, 0, 0), 0);
        double ns = (double)(rl_clock_ns() - t0) / iters;
        if (ns < best)
            best = ns;
    }
    fprintf(stderr, "  bench: newfstatat of an absolute 6-component path, guest root %s, %d guest mounts: %.0f ns per call (best of 7 x %d)\n", getenv("RELIFT_LINUX_ROOT") ? getenv("RELIFT_LINUX_ROOT") : "(none)", mounts, best, iters);
}
