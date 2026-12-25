/**
 * @file test_linux_fs.c
 * @brief The file system calls of sys_fs.c as an arm64 guest reaches them
 * through `svc #0`: truncate, fchdir, chroot, sync, syncfs,
 * sync_file_range, fallocate, renameat2 and faccessat2, each with the
 * results and errors the Linux kernel gives in the same situation
 * (recorded with a native program on a Linux host).
 */
#include "arm64.h"
#include "linux_priv.h"
#include "runner.h"
#include "sys_fs.h"
#include "sys_proc.h"

#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>
#include <errno.h>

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
    if (symlink("f", "s") != 0 || symlink("nofile", "dangle") != 0)
        abort();
}

TEST(truncate_follows_links_and_refuses_directories_and_negative_sizes)
{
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
    CHECK(strcmp(strrchr(cwd, '/'), "/dd") == 0);
    CHECK_EQ(chdir(".."), 0);
    CHECK_EQ(S1(c, NR_chroot, str(M, "nofile")), -L_ENOENT);
    CHECK_EQ(S1(c, NR_chroot, str(M, "f")), -L_ENOTDIR);
    if (getuid() != 0)
        CHECK_EQ(S1(c, NR_chroot, str(M, "dd")), -L_EPERM);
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
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    int64_t gs = lx_fd_install(s, false);
    CHECK_EQ(S4(c, NR_fallocate, gs, 0, 0, 10), -L_ENODEV);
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
    int64_t dd = gopen(c, "dd", L_O_RDONLY | L_O_DIRECTORY);
    CHECK(dd >= 3);
    close(open("dd/a", O_CREAT | O_WRONLY, 0644));
    close(open("dd/b", O_CREAT | O_WRONLY, 0644));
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

TEST(openat2_checks_open_how_and_resolves_with_its_flags)
{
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
#endif
