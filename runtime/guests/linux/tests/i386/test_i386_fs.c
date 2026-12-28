/**
 * @file test_i386_fs.c
 * @brief The Linux layer's file system calls as an i386 guest reaches them:
 * the i386 numbers of creat, link, symlink, mknod, the 16-bit and 32-bit
 * ownership calls, the extended attribute calls, sendfile64 with its 64-bit
 * offset, the *at calls with a 32-bit directory descriptor and the old forms
 * of epoll_create, inotify_init and eventfd. Each result is the one the
 * Linux kernel gives an i386 program in the same situation (recorded with a
 * native i386 program on a Linux host).
 */
#include "abi_i386.h"
#include "arch.h"
#include "linux_priv.h"
#include "sys_fs.h"
#include "runner.h"
#include "x86.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { IMG = 0x08048000, VDSO = 0x0804c000, M = 0x08049000 };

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
        .phdr = IMG + 0x34,
        .phent = 32,
        .phnum = 3,
    },
};
static rl_linux_program prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = modules,
    .module_count = 1,
    .code_lo = IMG,
    .code_hi = VDSO + 2 * L_PAGE,
    .stack_size = 0x800000,
    .hwcap = 0x178bfbff,
    .image_id = image_id,
    .vdso_base = VDSO,
};

static char *g_args[] = { "prog" };

static rl_ctx *boot(t_scoped_dir *dir)
{
    if (!t_scoped_dir_make(dir, "relift-i386fs-XXXXXX") || chdir(dir->path) != 0)
        return NULL;
    rl_x86_set_trampoline(1);
    memset(image, 0, sizeof image);
    rl_ctx *c = NULL;
    if (lx_start(&prog, 1, g_args, &c) != 0)
        return NULL;
    return c;
}

static uint8_t *at(uint64_t a) { return rl_mem_base() + a; }

static uint32_t str(uint32_t a, const char *s)
{
    memcpy(at(a), s, strlen(s) + 1);
    return a;
}

static int64_t sys6(rl_ctx *c, uint32_t nr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5)
{
    rl_x86_regs r;
    rl_x86_regs_get(c, &r);
    r.eax = nr;
    r.ebx = a0;
    r.ecx = a1;
    r.edx = a2;
    r.esi = a3;
    r.edi = a4;
    r.ebp = a5;
    rl_x86_regs_set(c, &r);
    int rc = rl_int80(c, rl_mem_base());
    rl_x86_regs_get(c, &r);
    return rc == RL_PENDING ? INT64_MIN : r.eax >= 0xfffff000u ? (int64_t)(int32_t)r.eax : (int64_t)r.eax;
}

static int64_t sys(rl_ctx *c, uint32_t nr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4) { return sys6(c, nr, a0, a1, a2, a3, a4, 0); }

#define S0(c, nr) sys(c, nr, 0, 0, 0, 0, 0)
#define S1(c, nr, a) sys(c, nr, (uint32_t)(a), 0, 0, 0, 0)
#define S2(c, nr, a, b) sys(c, nr, (uint32_t)(a), (uint32_t)(b), 0, 0, 0)
#define S3(c, nr, a, b, d) sys(c, nr, (uint32_t)(a), (uint32_t)(b), (uint32_t)(d), 0, 0)
#define S4(c, nr, a, b, d, e) sys(c, nr, (uint32_t)(a), (uint32_t)(b), (uint32_t)(d), (uint32_t)(e), 0)
#define S5(c, nr, a, b, d, e, f) sys(c, nr, (uint32_t)(a), (uint32_t)(b), (uint32_t)(d), (uint32_t)(e), (uint32_t)(f))

static const uint32_t CWD = (uint32_t)L_AT_FDCWD;

TEST(i386_path_calls_without_a_directory_argument)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t fd = S2(c, I386_creat, str(M, "f"), 0600);
    CHECK(fd >= 3);
    CHECK_EQ(S2(c, I386_link, M, str(M + 0x40, "g")), 0);
    CHECK_EQ(S2(c, I386_link, M, M + 0x40), -L_EEXIST);
    CHECK_EQ(S2(c, I386_symlink, M, str(M + 0x40, "s")), 0);
    CHECK_EQ(S3(c, I386_mknod, str(M + 0x80, "p"), L_S_IFIFO | 0600, 0), 0);
    CHECK_EQ(S3(c, I386_mknod, M + 0x80, L_S_IFIFO | 0600, 0), -L_EEXIST);
    CHECK_EQ(S5(c, I386_linkat, (uint32_t)-5, M, CWD, str(M + 0x40, "h"), 0), -L_EBADF);
    CHECK_EQ(S5(c, I386_linkat, CWD, M, CWD, M + 0x40, 0), 0);
    CHECK_EQ(S4(c, I386_mknodat, 99, str(M + 0x80, "q"), L_S_IFIFO | 0600, 0), -L_EBADF);
    CHECK_EQ(S4(c, I386_mknodat, CWD, M + 0x80, L_S_IFIFO | 0600, 0), 0);
    CHECK_EQ(S3(c, I386_symlinkat, M, CWD, str(M + 0x40, "s2")), 0);
    struct stat hs;
    CHECK_EQ(stat("h", &hs), 0);
    CHECK_EQ(hs.st_nlink, 3);
    CHECK_EQ(stat("q", &hs), 0);
    CHECK(S_ISFIFO(hs.st_mode));
}

TEST(i386_ownership_calls_take_16_bit_and_32_bit_ids)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t fd = S2(c, I386_creat, str(M, "f"), 0600);
    CHECK(fd >= 3);
    CHECK_EQ(S3(c, I386_chown, M, 0xffff, 0xffff), 0);
    CHECK_EQ(S3(c, I386_lchown, M, 0xffff, 0xffff), 0);
    CHECK_EQ(S3(c, I386_chown32, M, 0xffffffffu, 0xffffffffu), 0);
    CHECK_EQ(S3(c, I386_lchown32, M, 0xffffffffu, 0xffffffffu), 0);
    CHECK_EQ(S3(c, I386_fchown, fd, 0xffff, 0xffff), 0);
    CHECK_EQ(S3(c, I386_fchown32, 99, 0xffffffffu, 0xffffffffu), -L_EBADF);
    CHECK_EQ(S3(c, I386_fchown, fd, getuid() & 0xffff, 0xffff), 0);
    if (getuid() != 0) {
        CHECK_EQ(S3(c, I386_chown, M, 0, 0), -L_EPERM);
        CHECK_EQ(S3(c, I386_chown32, M, 0, 0), -L_EPERM);
    }
    CHECK_EQ(S5(c, I386_fchownat, CWD, M, 0xffffffffu, 0xffffffffu, 0), 0);
    CHECK_EQ(S2(c, I386_fchmod, fd, 0640), 0);
    CHECK_EQ(S4(c, I386_fchmodat2, CWD, M, 0600, 1), -L_EINVAL);
    CHECK_EQ(S4(c, I386_fchmodat2, CWD, M, 0604, 0), 0);
    struct stat hs;
    CHECK_EQ(stat("f", &hs), 0);
    CHECK_EQ(hs.st_mode & 0777, 0604);
}

TEST(i386_sendfile64_takes_a_64_bit_offset)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t fd = sys(c, I386_open, str(M, "f"), L_O_CREAT | L_O_RDWR, 0600, 0, 0);
    CHECK(fd >= 3);
    CHECK_EQ(S3(c, I386_write, fd, str(M + 0x40, "abcdef"), 6), 6);
    CHECK_EQ(S1(c, I386_pipe, M + 0x80), 0);
    uint32_t pp[2];
    memcpy(pp, at(M + 0x80), 8);
    uint64_t off = 2;
    memcpy(at(M + 0x90), &off, 8);
    CHECK_EQ(S4(c, I386_sendfile64, pp[1], fd, M + 0x90, 10), 4);
    memcpy(&off, at(M + 0x90), 8);
    CHECK_EQ(off, 6);
    CHECK_EQ(S3(c, I386_read, pp[0], M + 0x100, 16), 4);
    CHECK(memcmp(at(M + 0x100), "cdef", 4) == 0);
}

TEST(i386_extended_attributes_and_the_old_descriptor_calls)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t fd = S2(c, I386_creat, str(M, "f"), 0600);
    CHECK(fd >= 3);
    str(M + 0x40, "user.relift");
    str(M + 0x80, "nofile");
    CHECK_EQ(S4(c, I386_getxattr, M + 0x80, M + 0x40, M + 0x100, 10), -L_ENOENT);
    CHECK_EQ(S4(c, I386_lgetxattr, M + 0x80, M + 0x40, M + 0x100, 10), -L_ENOENT);
    CHECK_EQ(S4(c, I386_fgetxattr, 99, M + 0x40, M + 0x100, 10), -L_EBADF);
    CHECK_EQ(S3(c, I386_listxattr, M + 0x80, M + 0x100, 10), -L_ENOENT);
    CHECK_EQ(S3(c, I386_llistxattr, M + 0x80, M + 0x100, 10), -L_ENOENT);
    CHECK_EQ(S3(c, I386_flistxattr, 99, M + 0x100, 10), -L_EBADF);
    CHECK_EQ(S2(c, I386_removexattr, M + 0x80, M + 0x40), -L_ENOENT);
    CHECK_EQ(S2(c, I386_lremovexattr, M + 0x80, M + 0x40), -L_ENOENT);
    CHECK_EQ(S2(c, I386_fremovexattr, 99, M + 0x40), -L_EBADF);
    CHECK_EQ(S5(c, I386_setxattr, M + 0x80, M + 0x40, str(M + 0xc0, "v"), 1, 0), -L_ENOENT);
    CHECK_EQ(S5(c, I386_lsetxattr, M + 0x80, M + 0x40, M + 0xc0, 1, 0), -L_ENOENT);
    CHECK_EQ(S5(c, I386_fsetxattr, 99, M + 0x40, M + 0xc0, 1, 0), -L_EBADF);
    int64_t sr = S5(c, I386_fsetxattr, fd, M + 0x40, M + 0xc0, 1, 0);
    if (sr == 0) {
        CHECK_EQ(S4(c, I386_getxattr, M, M + 0x40, M + 0x100, 10), 1);
        CHECK(S3(c, I386_listxattr, M, M + 0x200, 256) >= 12);
        CHECK_EQ(S2(c, I386_removexattr, M, M + 0x40), 0);
    } else {
        CHECK_EQ(sr, -L_ENOTSUP);
    }
    CHECK_EQ(S1(c, I386_epoll_create, 0), -L_EINVAL);
    int64_t ep = S1(c, I386_epoll_create, 1);
    CHECK(ep >= 3);
    CHECK_EQ(S3(c, I386_fcntl64, ep, L_F_GETFD, 0), 0);
    int64_t e = S1(c, I386_eventfd, 5);
    int64_t in = S0(c, I386_inotify_init);
    int64_t in1 = S1(c, I386_inotify_init1, 0x1234);
#if defined(__linux__)
    CHECK(e >= 3);
    CHECK_EQ(S3(c, I386_read, e, M + 0x300, 8), 8);
    CHECK_EQ(at(M + 0x300)[0], 5);
    CHECK(in >= 3);
    CHECK_EQ(in1, -L_EINVAL);
    CHECK(S3(c, I386_inotify_add_watch, in, str(M + 0x400, "."), 0x100) >= 1);
    CHECK_EQ(S2(c, I386_inotify_rm_watch, in, 999), -L_EINVAL);
#else
    CHECK_EQ(e, -L_ENOSYS);
    CHECK_EQ(in, -L_ENOSYS);
    (void)in1;
#endif
    int64_t mf = S2(c, I386_memfd_create, str(M + 0x500, "m"), 0);
    CHECK(mf >= 3);
    CHECK_EQ(S3(c, I386_close_range, mf, mf, 0), 0);
    CHECK_EQ(S3(c, I386_close_range, 5, 4, 0), -L_EINVAL);
}

TEST(i386_truncate_sync_file_range_and_fallocate_take_split_64_bit_values)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t fd = sys(c, I386_open, str(M, "f"), L_O_CREAT | L_O_RDWR, 0644, 0, 0);
    CHECK(fd >= 3);
    struct stat hs;
    CHECK_EQ(S2(c, I386_truncate, M, 7), 0);
    CHECK_EQ(stat("f", &hs), 0);
    CHECK_EQ(hs.st_size, 7);
    CHECK_EQ(S2(c, I386_truncate, M, 0xffffffffu), -L_EINVAL);
    CHECK_EQ(S2(c, I386_ftruncate, fd, 0xffffffffu), -L_EINVAL);
    CHECK_EQ(S3(c, I386_truncate64, M, 0, 1), 0);
    CHECK_EQ(stat("f", &hs), 0);
    CHECK_EQ(hs.st_size, 1ll << 32);
    CHECK_EQ(S3(c, I386_truncate64, M, 5, 0), 0);
    CHECK_EQ(sys(c, I386_sync_file_range, fd, 0, 0, 10, 0), 0);
    CHECK_EQ(sys(c, I386_sync_file_range, fd, 0, 0x80000000u, 10, 0), -L_EINVAL);
    CHECK_EQ(sys(c, I386_fallocate, fd, 0, 0, 0, 100), 0);
    CHECK_EQ(stat("f", &hs), 0);
    CHECK_EQ(hs.st_size, 100);
    CHECK_EQ(sys(c, I386_fallocate, fd, 0, 0, 0x80000000u, 10), -L_EINVAL);
    CHECK_EQ(S0(c, I386_sync), 0);
    CHECK_EQ(S1(c, I386_syncfs, fd), 0);
    CHECK_EQ(S1(c, I386_fchdir, fd), -L_ENOTDIR);
    CHECK_EQ(S1(c, I386_chroot, M), -L_ENOTDIR);
    CHECK_EQ(sys(c, I386_renameat2, CWD, M, CWD, str(M + 0x40, "g"), 1), 0);
    CHECK_EQ(S4(c, I386_faccessat2, CWD, M + 0x40, 4, 0), 0);
    CHECK_EQ(S4(c, I386_faccessat2, (uint32_t)-5, M + 0x40, 4, 0), -L_EBADF);
}

TEST(i386_old_stat_layouts_statfs64_readdir_getdents_and_select)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    CHECK_EQ(mkdir("dd", 0755), 0);
    close(open("dd/a", O_CREAT | O_WRONLY, 0644));
    int64_t f = sys(c, I386_open, str(M, "f"), L_O_CREAT | L_O_RDWR, 0644, 0, 0);
    CHECK(f >= 3);
    CHECK_EQ(S3(c, I386_write, f, str(M + 0x40, "0123456789"), 10), 10);
    struct stat hs;
    CHECK_EQ(stat("f", &hs), 0);
    if (hs.st_ino > 0xffffffffull) {
        CHECK_EQ(S2(c, I386_stat, M, M + 0x100), -L_EOVERFLOW);
        t_note("the scratch file system's inodes do not fit 32 bits");
        return;
    }
    memset(at(M + 0x100), 0xee, 64);
    CHECK_EQ(S2(c, I386_stat, M, M + 0x100), 0);
    uint32_t w;
    uint16_t h;
    memcpy(&w, at(M + 0x104), 4);
    CHECK_EQ(w, (uint32_t)hs.st_ino);
    memcpy(&h, at(M + 0x108), 2);
    CHECK_EQ(h, (uint16_t)hs.st_mode);
    memcpy(&h, at(M + 0x10a), 2);
    CHECK_EQ(h, 1);
    memcpy(&w, at(M + 0x114), 4);
    CHECK_EQ(w, 10);
    memcpy(&w, at(M + 0x13c), 4);
    CHECK_EQ(w, 0);
    CHECK_EQ(S2(c, I386_lstat, M, M + 0x100), 0);
    CHECK_EQ(S2(c, I386_fstat, f, M + 0x100), 0);
    CHECK_EQ(S2(c, I386_fstat, 99, M + 0x100), -L_EBADF);
    int64_t os = S2(c, I386_oldstat, M, M + 0x200);
    if (hs.st_ino > 0xffff) {
        CHECK_EQ(os, -L_EOVERFLOW);
        CHECK_EQ(S2(c, I386_oldfstat, f, M + 0x200), -L_EOVERFLOW);
        CHECK_EQ(S2(c, I386_oldlstat, M, M + 0x200), -L_EOVERFLOW);
    } else {
        CHECK_EQ(os, 0);
        memcpy(&w, at(M + 0x210), 4);
        CHECK_EQ(w, 10);
    }
    CHECK_EQ(S2(c, I386_oldstat, str(M + 0x40, "nofile"), M + 0x200), -L_ENOENT);
    CHECK_EQ(S3(c, I386_statfs64, str(M + 0x40, "."), 80, M + 0x300), -L_EINVAL);
    CHECK_EQ(S3(c, I386_statfs64, M + 0x40, 84, M + 0x300), 0);
    memcpy(&w, at(M + 0x304), 4);
    CHECK(w > 0);
    CHECK_EQ(S3(c, I386_fstatfs64, f, 88, M + 0x300), -L_EINVAL);
    CHECK_EQ(S3(c, I386_fstatfs64, f, 84, M + 0x300), 0);
    CHECK_EQ(S3(c, I386_fstatfs64, 99, 84, M + 0x300), -L_EBADF);
    CHECK_EQ(S3(c, I386_statfs64, str(M + 0x40, "nofile"), 84, M + 0x300), -L_ENOENT);
    int64_t dd = sys(c, I386_open, str(M + 0x40, "dd"), L_O_RDONLY | L_O_DIRECTORY, 0, 0, 0);
    CHECK(dd >= 3);
    int got = 0;
    for (int k = 0; k < 3; k++) {
        CHECK_EQ(S3(c, I386_readdir, dd, M + 0x400, 1), 1);
        memcpy(&h, at(M + 0x408), 2);
        CHECK_EQ(h, strlen((const char *)at(M + 0x40a)));
        got += strcmp((const char *)at(M + 0x40a), "a") == 0;
    }
    CHECK_EQ(got, 1);
    CHECK_EQ(S3(c, I386_readdir, dd, M + 0x400, 1), 0);
    CHECK_EQ(S3(c, I386_readdir, f, M + 0x400, 1), -L_ENOTDIR);
    CHECK_EQ(S3(c, I386_readdir, 99, M + 0x400, 1), -L_EBADF);
    CHECK_EQ(S3(c, I386_lseek, dd, 0, 0), 0);
    CHECK_EQ(S3(c, I386_getdents, dd, M + 0x400, 8), -L_EINVAL);
    CHECK_EQ(S3(c, I386_getdents, dd, M + 0x400, 512), 48);
    memcpy(&h, at(M + 0x408), 2);
    CHECK_EQ(h, 16);
    CHECK_EQ(S3(c, I386_getdents, f, M + 0x400, 512), -L_ENOTDIR);
    CHECK_EQ(S1(c, I386_pipe, M + 0x500), 0);
    uint32_t pp[2];
    memcpy(pp, at(M + 0x500), 8);
    uint32_t off32 = 2;
    memcpy(at(M + 0x510), &off32, 4);
    CHECK_EQ(S4(c, I386_sendfile, pp[1], f, M + 0x510, 4), 4);
    memcpy(&off32, at(M + 0x510), 4);
    CHECK_EQ(off32, 6);
    off32 = (uint32_t)-1;
    memcpy(at(M + 0x510), &off32, 4);
    CHECK_EQ(S4(c, I386_sendfile, pp[1], f, M + 0x510, 4), -L_EINVAL);
    uint32_t rs = 1u << pp[0], tv[2] = { 0, 0 };
    memcpy(at(M + 0x520), &rs, 4);
    memcpy(at(M + 0x528), tv, 8);
    uint32_t sel[5] = { pp[0] + 1, M + 0x520, 0, 0, M + 0x528 };
    memcpy(at(M + 0x540), sel, 20);
    CHECK_EQ(S1(c, I386_select, M + 0x540), 1);
    CHECK_EQ(S1(c, I386_select, 0), -L_EFAULT);
    memcpy(at(M + 0x520), &rs, 4);
    CHECK_EQ(S5(c, I386__newselect, pp[0] + 1, M + 0x520, 0, 0, M + 0x528), 1);
    tv[1] = 2000000;
    memcpy(at(M + 0x528), tv, 8);
    CHECK_EQ(S5(c, I386__newselect, 0, 0, 0, 0, M + 0x528), 0);
    CHECK_EQ(S1(c, I386_setfsuid, 0xffff), (int64_t)(getuid() > 0xffff ? 65534 : getuid()));
    CHECK_EQ(S1(c, I386_setfsgid, 0xffff), (int64_t)(getgid() > 0xffff ? 65534 : getgid()));
    CHECK_EQ(S1(c, I386_setfsuid32, 0xffffffffu), (int64_t)getuid());
    CHECK_EQ(S1(c, I386_setfsgid32, 0xffffffffu), (int64_t)getgid());
    CHECK_EQ(S2(c, I386_ustat, 0, M + 0x600), -L_EINVAL);
    CHECK_EQ(S1(c, I386_uselib, str(M + 0x40, "nofile")), -L_ENOENT);
    CHECK_EQ(S1(c, I386_uselib, str(M + 0x40, "dd")), -L_EACCES);
    if (getuid() != 0)
        CHECK_EQ(S1(c, I386_uselib, M), -L_EACCES);
    CHECK_EQ(chmod("f", 0755), 0);
    CHECK_EQ(S1(c, I386_uselib, M), -L_ENOEXEC);
}

TEST(i386_preadv_takes_a_split_offset_and_openat2_a_32_bit_dirfd)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t f = sys(c, I386_open, str(M, "f"), L_O_CREAT | L_O_RDWR, 0644, 0, 0);
    CHECK_EQ(S3(c, I386_write, f, str(M + 0x40, "0123456789"), 10), 10);
    uint32_t v[4] = { M + 0x100, 3, M + 0x200, 4 };
    memcpy(at(M + 0x80), v, sizeof v);
    CHECK_EQ(S5(c, I386_preadv, f, M + 0x80, 2, 2, 0), 7);
    CHECK(memcmp(at(M + 0x200), "5678", 4) == 0);
    CHECK_EQ(S5(c, I386_preadv, f, M + 0x80, 2, 0, 1), 0);
    CHECK_EQ(S5(c, I386_preadv, f, M + 0x80, 2, 0, 0x80000000u), -L_EINVAL);
    CHECK_EQ(S5(c, I386_pwritev, f, M + 0x80, 1, 20, 0), 3);
    struct stat hs;
    CHECK_EQ(stat("f", &hs), 0);
    CHECK_EQ(hs.st_size, 23);
    CHECK_EQ(sys(c, I386_preadv2, f, M + 0x80, 2, 0xffffffffu, 0xffffffffu), 7);
    uint64_t how[3] = { L_O_RDONLY, 0, 0 };
    memcpy(at(M + 0x300), how, sizeof how);
    CHECK(S4(c, I386_openat2, CWD, M, M + 0x300, 24) >= 3);
    CHECK_EQ(S4(c, I386_openat2, (uint32_t)-5, str(M + 0x400, "f"), M + 0x300, 24), -L_EBADF);
}

TEST(i386_splice_tee_vmsplice_and_copy_file_range_take_64_bit_offsets_by_pointer)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t f = sys(c, I386_open, str(M, "f"), L_O_CREAT | L_O_RDWR, 0644, 0, 0);
    CHECK_EQ(S3(c, I386_write, f, str(M + 0x40, "0123456789"), 10), 10);
    CHECK_EQ(S1(c, I386_pipe, M + 0x80), 0);
    uint32_t p[2];
    memcpy(p, at(M + 0x80), 8);
    uint64_t off = 3;
    memcpy(at(M + 0x90), &off, 8);
    CHECK_EQ(sys(c, I386_splice, f, M + 0x90, p[1], 0, 4), 4);
    memcpy(&off, at(M + 0x90), 8);
    CHECK_EQ(off, 7);
    CHECK_EQ(S3(c, I386_read, p[0], M + 0x100, 8), 4);
    CHECK(memcmp(at(M + 0x100), "3456", 4) == 0);
    uint32_t v[2] = { M + 0x40, 2 };
    memcpy(at(M + 0x200), v, 8);
    CHECK_EQ(S4(c, I386_vmsplice, p[1], M + 0x200, 1, 0), 2);
    CHECK_EQ(S4(c, I386_tee, p[0], p[1], 2, 0), -L_EINVAL);
    int64_t g = sys(c, I386_open, str(M + 0x300, "g"), L_O_CREAT | L_O_RDWR, 0644, 0, 0);
    uint64_t in = 8;
    memcpy(at(M + 0x310), &in, 8);
    CHECK_EQ(sys(c, I386_copy_file_range, f, M + 0x310, g, 0, 100), 2);
    memcpy(&in, at(M + 0x310), 8);
    CHECK_EQ(in, 10);
}

TEST(i386_aio_takes_32_bit_iocb_pointers_and_a_32_bit_timespec)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t f = sys(c, I386_open, str(M, "f"), L_O_CREAT | L_O_RDWR, 0644, 0, 0);
    CHECK_EQ(S3(c, I386_write, f, str(M + 0x40, "0123456789"), 10), 10);
    memset(at(M + 0x80), 0, 4);
    CHECK_EQ(S2(c, I386_io_setup, 4, M + 0x80), 0);
    uint32_t ctx;
    memcpy(&ctx, at(M + 0x80), 4);
    CHECK(ctx != 0);
    uint8_t cb[64];
    memset(cb, 0, sizeof cb);
    uint64_t data = 9, buf = M + 0x300, n = 4;
    int64_t off = 2;
    uint32_t fd = (uint32_t)f;
    memcpy(cb, &data, 8);
    memcpy(cb + 20, &fd, 4);
    memcpy(cb + 24, &buf, 8);
    memcpy(cb + 32, &n, 8);
    memcpy(cb + 40, &off, 8);
    memcpy(at(M + 0x100), cb, 64);
    uint32_t list = M + 0x100;
    memcpy(at(M + 0x180), &list, 4);
    CHECK_EQ(S3(c, I386_io_submit, ctx, 1, M + 0x180), 1);
    uint32_t ts[2] = { 1, 0 };
    memcpy(at(M + 0x1c0), ts, 8);
    CHECK_EQ(S5(c, I386_io_getevents, ctx, 1, 4, M + 0x200, M + 0x1c0), 1);
    uint64_t ev[4];
    memcpy(ev, at(M + 0x200), 32);
    CHECK_EQ(ev[0], 9);
    CHECK_EQ(ev[2], 4);
    CHECK(memcmp(at(M + 0x300), "2345", 4) == 0);
    CHECK_EQ(S2(c, I386_ioprio_get, 9, 0), -L_EINVAL);
    CHECK_EQ(S1(c, I386_io_destroy, ctx), 0);
}

TEST(i386_signalfd_takes_a_32_bit_mask_layout_and_dirfd)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    uint32_t mask[2] = { 1u << 9, 0 };
    memcpy(at(M), mask, 8);
    CHECK_EQ(S4(c, I386_rt_sigprocmask, 0, M, 0, 8), 0);
    int64_t s = S4(c, I386_signalfd4, 0xffffffffu, M, 8, L_O_NONBLOCK);
    CHECK(s >= 3);
    CHECK_EQ(S3(c, I386_signalfd, 0xffffffffu, M, 4), -L_EINVAL);
    CHECK_EQ(S3(c, I386_read, s, M + 0x100, 128), -L_EAGAIN);
    lx_signal_raise(10, 0);
    CHECK_EQ(S3(c, I386_read, s, M + 0x100, 128), 128);
    uint32_t signo;
    memcpy(&signo, at(M + 0x100), 4);
    CHECK_EQ(signo, 10);
}

TEST(i386_pidfd_open_and_getfd_reach_the_shared_handlers)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    int64_t me = S0(c, I386_getpid);
    int64_t pf = S2(c, I386_pidfd_open, me, 0);
    CHECK(pf >= 3);
    CHECK_EQ(lx_pidfd_pid((int)pf), me);
    CHECK_EQ(S2(c, I386_pidfd_open, 0xffffffffu, 0), -L_EINVAL);
    CHECK(S3(c, I386_pidfd_getfd, pf, 1, 0) >= 3);
}

TEST(i386_statfs_umount_and_mount_use_the_32_bit_layouts)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    memset(at(M + 0x100), 0xee, 72);
    CHECK_EQ(S2(c, I386_statfs, str(M, "."), M + 0x100), 0);
    uint32_t w[16];
    memcpy(w, at(M + 0x100), 64);
    CHECK(w[1] > 0);
    CHECK_EQ(w[12], 0);
    CHECK_EQ(at(M + 0x100 + 64)[0], 0xee);
    CHECK_EQ(S2(c, I386_statfs, str(M, "nofile"), M + 0x100), -L_ENOENT);
    CHECK_EQ(S2(c, I386_statfs, 8, M + 0x100), -L_EFAULT);
    CHECK_EQ(S2(c, I386_statfs, str(M, "."), 8), -L_EFAULT);
    int64_t f = sys(c, I386_open, str(M, "f"), L_O_CREAT | L_O_RDWR, 0644, 0, 0);
    CHECK_EQ(S2(c, I386_fstatfs, f, M + 0x100), 0);
    CHECK_EQ(S2(c, I386_fstatfs, 999, M + 0x100), -L_EBADF);
    CHECK_EQ(S1(c, I386_umount, str(M, "nodir")), -L_ENOENT);
    CHECK_EQ(S1(c, I386_umount, 8), -L_EFAULT);
    CHECK_EQ(S2(c, I386_swapon, str(M, "f"), 0x40000000), -L_EINVAL);
    CHECK(S3(c, I386_sysfs, 3, 0, 0) >= 3);
}

TEST(i386_newer_at_calls_sign_extend_the_dirfd)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    sys(c, I386_open, str(M, "f"), L_O_CREAT | L_O_RDWR, 0644, 0, 0);
    int64_t t = S3(c, I386_open_tree, 0xffffff9cu, str(M, "f"), 0);
    CHECK(t >= 3);
    CHECK_EQ(S3(c, I386_fcntl64, t, L_F_GETFL, 0), L_O_PATH);
    CHECK_EQ(sys(c, I386_file_getattr, 0xffffff9cu, str(M, "nofile"), M + 0x100, 24, 0), -L_ENOENT);
    uint32_t sz = 128;
    memcpy(at(M + 0x200), &sz, 4);
    CHECK_EQ(sys(c, I386_name_to_handle_at, 0xffffff9cu, str(M, "f"), M + 0x200, M + 0x300, 0), 0);
    CHECK_EQ(S3(c, I386_open_by_handle_at, 999, M + 0x200, 0), -L_EBADF);
    CHECK_EQ(S4(c, I386_removexattrat, 0xffffff9cu, str(M, "f"), 2, str(M + 0x20, "user.a")), -L_EINVAL);
    CHECK_EQ(S4(c, I386_statmount, M + 0x400, M + 0x500, 0x1000, 1), -L_EINVAL);
}

TEST(i386_fanotify_mark_takes_its_mask_in_two_words)
{
    T_SCOPED_DIR(d);
    rl_ctx *c = boot(&d);
    CHECK(c != NULL);
    CHECK_EQ(S1(c, I386_userfaultfd, 0), -L_ENOSYS);
    CHECK_EQ(S2(c, I386_io_uring_setup, 4, M), -L_ENOSYS);
    CHECK_EQ(S4(c, I386_io_uring_enter, 999, 0, 0, 0), -L_ENOSYS);
    CHECK_EQ(S4(c, I386_io_uring_register, 999, 0, 0, 0), -L_ENOSYS);
    memcpy(at(M), "0123456789", 10);
    uint32_t iov[4] = { M + 0x40, 4, M + 3, 4 };
    memcpy(at(M + 0x100), iov, 16);
    int64_t me = S0(c, I386_getpid);
    CHECK_EQ(sys6(c, I386_process_vm_readv, (uint32_t)me, M + 0x100, 1, M + 0x108, 1, 0), 4);
    CHECK(memcmp(at(M + 0x40), "3456", 4) == 0);
    int64_t g = S2(c, I386_fanotify_init, 0x200 | 0x400 | 0x800 | 0x2, 0);
    if (g < 0)
        return;
    CHECK_EQ(sys6(c, I386_fanotify_mark, (uint32_t)g, 1, 0x100, 0, 0xffffff9cu, str(M + 0x200, ".")), 0);
    CHECK_EQ(sys6(c, I386_fanotify_mark, (uint32_t)g, 1, 0, 0, 0xffffff9cu, str(M + 0x200, ".")), -L_EINVAL);
}
