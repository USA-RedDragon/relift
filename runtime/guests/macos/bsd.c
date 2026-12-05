/**
 * @file bsd.c
 * @brief The BSD system calls a command-line program and dyld make: files (with Darwin's open flags, struct stat and
 * errno values), memory (mmap and friends over the guest space), the process's identity and time, and the calls dyld
 * asks the kernel about the shared region and code signing. Guest paths are host paths, except the executable's own
 * path, which opens the program file held in the build.
 */
#include "mac_priv.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

enum {
    D_O_WRONLY = 0x1,
    D_O_RDWR = 0x2,
    D_O_NONBLOCK = 0x4,
    D_O_APPEND = 0x8,
    D_O_NOFOLLOW = 0x100,
    D_O_CREAT = 0x200,
    D_O_TRUNC = 0x400,
    D_O_EXCL = 0x800,
    D_O_DIRECTORY = 0x100000,
    D_O_CLOEXEC = 0x1000000,
    D_AT_FDCWD = -2,
    D_MAP_FIXED = 0x10,
    D_MAP_ANON = 0x1000,
    D_EBADF = 9,
    D_EINVAL = 22,
    D_ENOMEM = 12,
    D_EFAULT = 14,
    D_ENOENT = 2,
    D_ENOTTY = 25,
    D_ENOSYS = 78,
    D_ENOTSUP = 45,
};

static mac_fd *fd_of(uint64_t fd) { return fd < MAC_FDS && mac.fds[fd].used ? &mac.fds[fd] : NULL; }

static int fd_new(void)
{
    for (int i = 0; i < MAC_FDS; i++)
        if (!mac.fds[i].used) {
            memset(&mac.fds[i], 0, sizeof mac.fds[i]);
            mac.fds[i].used = true;
            mac.fds[i].host = -1;
            return i;
        }
    return -1;
}

static int host_flags(uint64_t f)
{
    int o = (f & D_O_RDWR) ? O_RDWR : (f & D_O_WRONLY) ? O_WRONLY : O_RDONLY;
    if (f & D_O_NONBLOCK)
        o |= O_NONBLOCK;
    if (f & D_O_APPEND)
        o |= O_APPEND;
    if (f & D_O_NOFOLLOW)
        o |= O_NOFOLLOW;
    if (f & D_O_CREAT)
        o |= O_CREAT;
    if (f & D_O_TRUNC)
        o |= O_TRUNC;
    if (f & D_O_EXCL)
        o |= O_EXCL;
    if (f & D_O_DIRECTORY)
        o |= O_DIRECTORY;
    return o | O_CLOEXEC;
}

static int host_dir(int64_t dirfd)
{
    if ((int32_t)dirfd == D_AT_FDCWD)
        return AT_FDCWD;
    mac_fd *f = fd_of((uint64_t)dirfd);
    return f && f->host >= 0 ? f->host : -100000;
}

static int do_open(int64_t dirfd, uint64_t path_at, uint64_t flags, uint64_t mode, uint64_t r[2])
{
    char path[512];
    if (!mac_get_str(path, path_at, sizeof path))
        return D_EFAULT;
    int g = fd_new();
    if (g < 0)
        return 24;
    mac_fd *f = &mac.fds[g];
    snprintf(f->path, sizeof f->path, "%s", path);
    if (strcmp(path, mac.prog->exec_path) == 0) {
        f->mem = mac.prog->file;
        f->size = mac.prog->file_size;
    } else {
        int d = host_dir(dirfd);
        if (d == -100000) {
            f->used = false;
            return D_EBADF;
        }
        f->host = openat(d, path, host_flags(flags), (mode_t)mode);
        if (f->host < 0) {
            f->used = false;
            return mac_errno(errno);
        }
    }
    r[0] = (uint64_t)g;
    return 0;
}

/** @brief Writes Darwin's struct stat (the 64-bit-inode one, 144 bytes) at guest address at. */
static void put_stat(uint64_t at, const struct stat *st)
{
    uint8_t s[144];
    memset(s, 0, sizeof s);
    int32_t dev = (int32_t)st->st_dev, rdev = (int32_t)st->st_rdev, blksize = (int32_t)st->st_blksize;
    uint16_t mode = (uint16_t)st->st_mode, nlink = (uint16_t)st->st_nlink;
    uint64_t ino = st->st_ino;
    uint32_t uid = st->st_uid, gid = st->st_gid;
    int64_t t[8] = { st->st_atim.tv_sec, st->st_atim.tv_nsec, st->st_mtim.tv_sec, st->st_mtim.tv_nsec,
                     st->st_ctim.tv_sec, st->st_ctim.tv_nsec, st->st_ctim.tv_sec, st->st_ctim.tv_nsec };
    int64_t size = st->st_size, blocks = st->st_blocks;
    memcpy(s + 0, &dev, 4);
    memcpy(s + 4, &mode, 2);
    memcpy(s + 6, &nlink, 2);
    memcpy(s + 8, &ino, 8);
    memcpy(s + 16, &uid, 4);
    memcpy(s + 20, &gid, 4);
    memcpy(s + 24, &rdev, 4);
    memcpy(s + 32, t, sizeof t);
    memcpy(s + 96, &size, 8);
    memcpy(s + 104, &blocks, 8);
    memcpy(s + 112, &blksize, 4);
    rl_vm_kernel_write(&mac.vm, at, s, sizeof s);
}

static int do_fstat(uint64_t fd, uint64_t at)
{
    mac_fd *f = fd_of(fd);
    if (!f)
        return D_EBADF;
    struct stat st;
    if (f->mem) {
        memset(&st, 0, sizeof st);
        st.st_mode = S_IFREG | 0755;
        st.st_nlink = 1;
        st.st_size = (off_t)f->size;
        st.st_ino = 0x5ec0de;
        st.st_blksize = 4096;
        st.st_blocks = (blkcnt_t)((f->size + 511) / 512);
    } else if (fstat(f->host, &st) != 0) {
        return mac_errno(errno);
    }
    put_stat(at, &st);
    return 0;
}

static int do_stat(int64_t dirfd, uint64_t path_at, uint64_t at, bool nofollow)
{
    char path[512];
    if (!mac_get_str(path, path_at, sizeof path))
        return D_EFAULT;
    struct stat st;
    if (fstatat(host_dir(dirfd), path, &st, nofollow ? AT_SYMLINK_NOFOLLOW : 0) != 0)
        return mac_errno(errno);
    put_stat(at, &st);
    return 0;
}

static int do_read(uint64_t fd, uint64_t buf, uint64_t n, int64_t off, uint64_t r[2])
{
    mac_fd *f = fd_of(fd);
    if (!f)
        return D_EBADF;
    if (!rl_vm_contains(&mac.vm, buf, n))
        return D_EFAULT;
    if (f->mem) {
        uint64_t pos = off >= 0 ? (uint64_t)off : f->off;
        uint64_t k = pos < f->size ? f->size - pos : 0;
        if (k > n)
            k = n;
        rl_vm_kernel_write(&mac.vm, buf, f->mem + pos, k);
        if (off < 0)
            f->off += k;
        r[0] = k;
        return 0;
    }
    ssize_t k = off >= 0 ? pread(f->host, mac.vm.base + buf, n, off) : read(f->host, mac.vm.base + buf, n);
    if (k < 0)
        return mac_errno(errno);
    r[0] = (uint64_t)k;
    return 0;
}

static int do_write(uint64_t fd, uint64_t buf, uint64_t n, uint64_t r[2])
{
    mac_fd *f = fd_of(fd);
    if (!f || f->host < 0)
        return D_EBADF;
    if (!rl_vm_contains(&mac.vm, buf, n))
        return D_EFAULT;
    ssize_t k = write(f->host, mac.vm.base + buf, n);
    if (k < 0)
        return mac_errno(errno);
    r[0] = (uint64_t)k;
    return 0;
}

static int do_mmap(const uint64_t a[8], uint64_t r[2])
{
    uint64_t addr = a[0], len = a[1], flags = a[3];
    uint32_t prot = (uint32_t)a[2];
    int64_t fd = (int64_t)(int32_t)a[4];
    uint64_t off = a[5];
    if (len == 0)
        return D_EINVAL;
    uint64_t size = (len + MAC_PAGE - 1) & ~(MAC_PAGE - 1), at;
    if (flags & D_MAP_FIXED) {
        at = addr;
        if (rl_vm_set(&mac.vm, at, size, RL_VM_RW, 1, RL_VM_FRESH) != 0)
            return D_ENOMEM;
    } else {
        at = mac_alloc(size, 3);
        if (!at)
            return D_ENOMEM;
    }
    if (!(flags & D_MAP_ANON) && fd >= 0) {
        mac_fd *f = fd_of((uint64_t)fd);
        if (!f)
            return D_EBADF;
        if (f->mem) {
            uint64_t k = off < f->size ? f->size - off : 0;
            rl_vm_kernel_write(&mac.vm, at, f->mem + off, k < len ? k : len);
        } else if (pread(f->host, mac.vm.base + at, len, (off_t)off) < 0) {
            return mac_errno(errno);
        }
    }
    rl_vm_set(&mac.vm, at, size, mac_vm_perm(prot), 1, RL_VM_KEEP);
    r[0] = at;
    return 0;
}

static int do_ioctl(uint64_t fd, uint64_t req, uint64_t arg)
{
    mac_fd *f = fd_of(fd);
    if (!f)
        return D_EBADF;
    if (f->host < 0 || !isatty(f->host))
        return D_ENOTTY;
    if (req == 0x40487413u) {
        uint8_t z[72] = { 0 };
        rl_vm_kernel_write(&mac.vm, arg, z, sizeof z);
        return 0;
    }
    return D_ENOTTY;
}

static int do_fcntl(uint64_t fd, uint64_t cmd, uint64_t arg, uint64_t r[2])
{
    mac_fd *f = fd_of(fd);
    if (!f)
        return D_EBADF;
    switch (cmd) {
    case 1:
    case 2:
    case 48:
    case 97:
    case 98:
        r[0] = 0;
        return 0;
    case 3:
        r[0] = 0;
        return 0;
    case 50: {
        size_t n = strlen(f->path) + 1;
        rl_vm_kernel_write(&mac.vm, arg, f->path, n);
        return 0;
    }
    default:
        return D_EINVAL;
    }
}

static int do_sysctlbyname(uint64_t name_at, uint64_t name_len, uint64_t old, uint64_t oldlenp, uint64_t r[2])
{
    char name[128];
    if (name_len >= sizeof name)
        return D_ENOENT;
    rl_vm_kernel_read(&mac.vm, name, name_at, name_len);
    name[name_len] = 0;
    uint64_t v64 = 0;
    const char *str = NULL;
    int size = 4;
    if (strcmp(name, "hw.pagesize") == 0 || strcmp(name, "vm.pagesize") == 0)
        v64 = MAC_PAGE, size = 8;
    else if (strcmp(name, "hw.ncpu") == 0 || strcmp(name, "hw.activecpu") == 0 || strcmp(name, "hw.logicalcpu") == 0 ||
             strcmp(name, "hw.physicalcpu") == 0)
        v64 = 8;
    else if (strcmp(name, "kern.osrelease") == 0)
        str = "25.4.0";
    else if (strcmp(name, "kern.osversion") == 0)
        str = "25E253";
    else if (strcmp(name, "kern.ostype") == 0)
        str = "Darwin";
    else if (strcmp(name, "hw.cachelinesize") == 0)
        v64 = 128, size = 8;
    else {
        rl_report_unknown(0x5359534354000000ull ^ (uint64_t)name_len, "macos", "sysctl %s is not answered (ENOENT)", name);
        return D_ENOENT;
    }
    uint64_t have = 0;
    rl_vm_kernel_read(&mac.vm, &have, oldlenp, 8);
    uint64_t need = str ? strlen(str) + 1 : (uint64_t)size;
    if (old) {
        if (have < need)
            return D_ENOMEM;
        if (str)
            rl_vm_kernel_write(&mac.vm, old, str, need);
        else
            rl_vm_kernel_write(&mac.vm, old, &v64, need);
    }
    rl_vm_kernel_write(&mac.vm, oldlenp, &need, 8);
    r[0] = 0;
    return 0;
}

int mac_bsd(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[8], uint64_t r[2], int *pend)
{
    (void)mem;
    switch (nr) {
    case 1:
        fflush(stdout);
        *pend = 1;
        return rl_pend_exit_process(c, (uint32_t)a[0] & 0xff), 0;
    case 3:
    case 396:
        return do_read(a[0], a[1], a[2], -1, r);
    case 153:
    case 414:
        return do_read(a[0], a[1], a[2], (int64_t)a[3], r);
    case 4:
    case 397:
        return do_write(a[0], a[1], a[2], r);
    case 5:
    case 398:
        return do_open(D_AT_FDCWD, a[0], a[1], a[2], r);
    case 463:
    case 464:
        return do_open((int64_t)a[0], a[1], a[2], a[3], r);
    case 6:
    case 399: {
        mac_fd *f = fd_of(a[0]);
        if (!f)
            return D_EBADF;
        if (f->host > 2)
            close(f->host);
        f->used = false;
        return 0;
    }
    case 339:
        return do_fstat(a[0], a[1]);
    case 338:
        return do_stat(D_AT_FDCWD, a[0], a[1], false);
    case 340:
        return do_stat(D_AT_FDCWD, a[0], a[1], true);
    case 470:
        return do_stat((int64_t)a[0], a[1], a[2], (a[3] & 0x20) != 0);
    case 199: {
        mac_fd *f = fd_of(a[0]);
        if (!f)
            return D_EBADF;
        if (f->mem) {
            int64_t base = a[2] == 0 ? 0 : a[2] == 1 ? (int64_t)f->off : (int64_t)f->size;
            f->off = (uint64_t)(base + (int64_t)a[1]);
            r[0] = f->off;
            return 0;
        }
        off_t o = lseek(f->host, (off_t)a[1], (int)a[2]);
        if (o < 0)
            return mac_errno(errno);
        r[0] = (uint64_t)o;
        return 0;
    }
    case 33:
    case 466: {
        char path[512];
        uint64_t p = nr == 33 ? a[0] : a[1];
        if (!mac_get_str(path, p, sizeof path))
            return D_EFAULT;
        if (faccessat(nr == 33 ? AT_FDCWD : host_dir((int64_t)a[0]), path, (int)(nr == 33 ? a[1] : a[2]), 0) != 0)
            return mac_errno(errno);
        return 0;
    }
    case 54:
        return do_ioctl(a[0], a[1], a[2]);
    case 92:
    case 406:
        return do_fcntl(a[0], a[1], a[2], r);
    case 197:
        return do_mmap(a, r);
    case 73:
    case 75:
        return 0;
    case 74: {
        uint64_t lo = a[0] & ~(MAC_PAGE - 1), hi = (a[0] + a[1] + MAC_PAGE - 1) & ~(MAC_PAGE - 1);
        rl_vm_set(&mac.vm, lo, hi - lo, mac_vm_perm((uint32_t)a[2]), 1, RL_VM_KEEP);
        return 0;
    }
    case 20:
        r[0] = (uint64_t)getpid();
        return 0;
    case 39:
        r[0] = (uint64_t)getppid();
        return 0;
    case 24:
    case 25:
        r[0] = getuid();
        return 0;
    case 47:
    case 43:
        r[0] = getgid();
        return 0;
    case 327:
        r[0] = 0;
        return 0;
    case 372:
        r[0] = 0x1000 + (uint64_t)getpid();
        return 0;
    case 294:
        rl_vm_kernel_write(&mac.vm, a[0], &mac.cache_base, 8);
        return 0;
    case 169:
    case 170:
        if (a[2] && a[3]) {
            uint8_t z[64] = { 0 };
            rl_vm_kernel_write(&mac.vm, a[2], z, a[3] < sizeof z ? a[3] : sizeof z);
        }
        return 0;
    case 500:
        if (a[1] > 256)
            return D_EINVAL;
        if (!rl_host_random(mac.vm.base + a[0], a[1]))
            return D_EINVAL;
        return 0;
    case 116: {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        if (a[0]) {
            int64_t t[2] = { tv.tv_sec, tv.tv_usec };
            rl_vm_kernel_write(&mac.vm, a[0], t, 12);
        }
        if (a[2]) {
            uint64_t now = rl_mrs_cntpct(c);
            rl_vm_kernel_write(&mac.vm, a[2], &now, 8);
        }
        r[0] = 0;
        return 0;
    }
    case 46:
    case 48:
    case 329:
        if (nr != 46 && a[2]) {
            uint32_t z = 0;
            rl_vm_kernel_write(&mac.vm, a[2], &z, 4);
        }
        return 0;
    case 53:
    case 366:
    case 515:
    case 516:
        return 0;
    case 194: {
        uint64_t lim[2] = { 0x7fffffffffffffffull, 0x7fffffffffffffffull };
        if ((a[0] & 0xff) == 3)
            lim[0] = MAC_STACK_SIZE;
        rl_vm_kernel_write(&mac.vm, a[1], lim, 16);
        return 0;
    }
    case 274:
        return do_sysctlbyname(a[0], a[1], a[2], a[3], r);
    default:
        if (rl_report_unknown(0x4253440000000000ull | nr, "macos", "system call %u (%s) is not implemented (returns ENOSYS)", nr,
                              mac_bsd_name(nr) ? mac_bsd_name(nr) : "?"))
            rl_log(RL_LOG_WARN, "macos", "arguments 0x%llx 0x%llx 0x%llx 0x%llx", (unsigned long long)a[0], (unsigned long long)a[1],
                   (unsigned long long)a[2], (unsigned long long)a[3]);
        return D_ENOSYS;
    }
}
