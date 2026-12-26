/**
 * @file bsd.c
 * @brief The BSD system calls a command-line program and dyld make: files (with Darwin's open flags, struct stat and
 * errno values), memory (mmap and friends over the guest space), the process's identity and time, and the calls dyld
 * asks the kernel about the shared region and code signing. Guest paths are host paths, except the executable's own
 * path, which opens the program file held in the build. shared_region_check_np follows xnu's vm_unix.c: the address
 * -1 (DYLD_VM_END_MWL) only closes map-with-linking and writes nothing; any other bad address gives EFAULT.
 */
#include "mac_priv.h"
#include "mach_vm.h"
#include "mhost.h"
#include "mhost_a.h"
#include "sys_a.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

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
    D_ENOSPC = 28,
    D_ENXIO = 6,
};

const char *mac_host_path(const char *guest, char *buf, size_t n)
{
    size_t k = strlen(MAC_CACHE_GUEST_PATH);
    if (strncmp(guest, MAC_CACHE_GUEST_PATH, k) == 0) {
        snprintf(buf, n, "%s%s", mac.prog->cache_path, guest + k);
        return buf;
    }
    return guest;
}

static mac_fd *fd_of(uint64_t fd) { return fd < MAC_FDS && mac.fds[fd].used ? &mac.fds[fd] : NULL; }

static int fd_new(void) { return mac_fd_alloc(0); }

/**
 * @brief shm_open of the Mac's feature-flags object: a descriptor of the bytes the import stored, read once and kept
 * for the run, as the Mac answers an ordinary process (runtime/tools/macos/shmcap.c: read-only, mode 0644, 32 KiB).
 */
int mac_shm_open(const char *name, uint64_t oflag, uint64_t r[2])
{
    static uint8_t *bytes;
    static uint64_t size;
    if (strcmp(name, MAC_FEATURE_FLAGS_SHM) != 0 || (oflag & (D_O_WRONLY | D_O_RDWR | D_O_CREAT))) {
        rl_report_unknown(0x53484d0000000000ull ^ oflag ^ (uint64_t)strlen(name), "macos",
                          "shm_open of %s with flags 0x%llx is not answered (ENOSYS)", name, (unsigned long long)oflag);
        return D_ENOSYS;
    }
    if (!bytes) {
        const char *p = mac.prog ? mac.prog->feature_flags_path : NULL;
        FILE *f = p ? fopen(p, "rb") : NULL;
        if (!f) {
            rl_log(RL_LOG_ERROR, "macos", "the Mac's feature flags (%s) do not open; run relift import again", p ? p : "?");
            return D_ENOENT;
        }
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint8_t *b = n > 0 ? malloc((size_t)n) : NULL;
        if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) {
            fclose(f);
            free(b);
            return D_ENOENT;
        }
        fclose(f);
        bytes = b;
        size = (uint64_t)n;
    }
    int g = fd_new();
    if (g < 0)
        return 24;
    mac_fd *d = &mac.fds[g];
    d->mem = bytes;
    d->size = size;
    d->shm = true;
    snprintf(d->path, sizeof d->path, "%s", name);
    r[0] = (uint64_t)g;
    return 0;
}

/** @brief The host descriptor a guest directory descriptor names, MH_CWD for AT_FDCWD; -1 when it names none. */
static int host_dir(int64_t dirfd)
{
    if ((int32_t)dirfd == D_AT_FDCWD)
        return MH_CWD;
    mac_fd *f = fd_of((uint64_t)dirfd);
    return f && f->host >= 0 ? f->host : -1;
}

mac_fd *mac_fd_of(uint64_t fd) { return fd_of(fd); }

int mac_host_dir(int64_t dirfd) { return host_dir(dirfd); }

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
        if (d == -1) {
            /* coverage: macos/bsd-syscalls 6 */
            f->used = false;
            return D_EBADF;
        }
        char hp[1024];
        int64_t h = mh_open(d, mac_host_path(path, hp, sizeof hp), (uint32_t)flags, (uint32_t)mode);
        if (h < 0) {
            f->used = false;
            return (int)-h;
        }
        f->host = (int)h;
    }
    f->cloexec = (flags & D_O_CLOEXEC) != 0;
    r[0] = (uint64_t)g;
    return 0;
}

/** @brief Writes Darwin's struct stat (the 64-bit-inode one, 144 bytes) at guest address at. */
static int put_stat(uint64_t at, const mh_file *st)
{
    uint8_t s[144];
    memset(s, 0, sizeof s);
    int32_t dev = (int32_t)st->dev, rdev = (int32_t)st->rdev, blksize = (int32_t)st->blksize;
    uint16_t mode = (uint16_t)st->mode, nlink = (uint16_t)st->nlink;
    int64_t t[8] = { st->atime[0], st->atime[1], st->mtime[0], st->mtime[1],
                     st->ctime[0], st->ctime[1], st->btime[0], st->btime[1] };
    memcpy(s + 0, &dev, 4);
    memcpy(s + 4, &mode, 2);
    memcpy(s + 6, &nlink, 2);
    memcpy(s + 8, &st->ino, 8);
    memcpy(s + 16, &st->uid, 4);
    memcpy(s + 20, &st->gid, 4);
    memcpy(s + 24, &rdev, 4);
    memcpy(s + 32, t, sizeof t);
    memcpy(s + 96, &st->size, 8);
    memcpy(s + 104, &st->blocks, 8);
    memcpy(s + 112, &blksize, 4);
    memcpy(s + 116, &st->flags, 4);
    return mac_copyout(at, s, sizeof s) ? 0 : D_EFAULT;
}

int mac_fstat_of(uint64_t fd, mh_file *out)
{
    mac_fd *f = fd_of(fd);
    if (!f)
        return D_EBADF;
    mh_file st;
    memset(&st, 0, sizeof st);
    if (mac_kevent_is_kq(f)) {
        st.mode = 0010000;
    } else if (f->shm) {
        st.mode = 0644;
        st.size = f->size;
    } else if (f->mem) {
        st.mode = 0100755;
        st.nlink = 1;
        st.size = f->size;
        st.ino = 0x5ec0de;
        st.blksize = 4096;
        st.blocks = (f->size + 511) / 512;
    } else {
        int64_t rc = mh_fstat(f->host, &st);
        if (rc != 0)
            return (int)-rc;
        if (strcmp(f->path, MAC_CACHE_GUEST_PATH) == 0) {
            st.dev = MAC_CACHE_FSID;
            st.ino = MAC_CACHE_INODE;
        }
    }
    *out = st;
    return 0;
}

static int do_fstat(uint64_t fd, uint64_t at)
{
    mh_file st;
    int err = mac_fstat_of(fd, &st);
    return err ? err : put_stat(at, &st);
}

int mac_stat_of(int64_t dirfd, uint64_t path_at, bool nofollow, mh_file *out)
{
    char path[512];
    if (!mac_get_str(path, path_at, sizeof path))
        return D_EFAULT;
    int d = host_dir(dirfd);
    if (d == -1)
        return D_EBADF;
    mh_file st;
    char hp[1024];
    const char *host = mac_host_path(path, hp, sizeof hp);
    int64_t rc = mh_stat(d, host, nofollow, &st);
    if (rc != 0)
        return (int)-rc;
    if (host != path && strcmp(path, MAC_CACHE_GUEST_PATH) == 0) {
        st.dev = MAC_CACHE_FSID;
        st.ino = MAC_CACHE_INODE;
    }
    *out = st;
    return 0;
}

static int do_stat(int64_t dirfd, uint64_t path_at, uint64_t at, bool nofollow)
{
    mh_file st;
    int err = mac_stat_of(dirfd, path_at, nofollow, &st);
    return err ? err : put_stat(at, &st);
}

static int do_read(uint64_t fd, uint64_t buf, uint64_t n, int64_t off, uint64_t r[2])
{
    mac_fd *f = fd_of(fd);
    if (!f)
        return D_EBADF;
    if (mac_kevent_is_kq(f))
        return D_ENXIO;
    if (!mac_user_span(buf, n, RL_VM_W))
        return D_EFAULT;
    if (f->dtype == MAC_DTYPE_SOCKET && f->sock) {
        if (off >= 0)
            return 29;
        mh_iov v = { n ? mac_host(buf) : NULL, n };
        return mac_sock_rw(f, false, &v, 1, r);
    }
    if (f->mem) {
        uint64_t pos = off >= 0 ? (uint64_t)off : f->off;
        uint64_t k = pos < f->size ? f->size - pos : 0;
        if (k > n)
            k = n;
        if (k)
            memcpy(mac_host(buf), f->mem + pos, k);
        if (off < 0)
            f->off += k;
        r[0] = k;
        return 0;
    }
    int64_t k = off >= 0 ? mh_pread(f->host, mac_host(buf), n, (uint64_t)off) : mh_read(f->host, mac_host(buf), n);
    if (k < 0)
        return (int)-k;
    r[0] = (uint64_t)k;
    return 0;
}

static int do_write(uint64_t fd, uint64_t buf, uint64_t n, uint64_t r[2])
{
    mac_fd *f = fd_of(fd);
    if (mac_kevent_is_kq(f))
        return D_ENXIO;
    if (!f || f->host < 0)
        return D_EBADF;
    if (!mac_user_span(buf, n, RL_VM_R))
        return D_EFAULT;
    if (f->dtype == MAC_DTYPE_SOCKET && f->sock) {
        mh_iov v = { n ? mac_host(buf) : NULL, n };
        return mac_sock_rw(f, true, &v, 1, r);
    }
    int64_t k = mh_write(f->host, mac_host(buf), n);
    if (k < 0)
        return (int)-k;
    r[0] = (uint64_t)k;
    return 0;
}

typedef struct old_map {
    struct old_map *next;
    rl_vm_block block;
    uint8_t *bytes;
} old_map;

static void finish_maps(old_map *saved, bool rollback)
{
    while (saved) {
        old_map *next = saved->next;
        rl_vm_block *b = &saved->block;
        if (rollback) {
            int content = saved->bytes ? RL_VM_KEEP : RL_VM_DISCARD;
            if (rl_vm_set(&mac.vm, b->addr, b->size, b->perm, b->tag, content) ||
                (saved->bytes && rl_vm_kernel_write_checked(&mac.vm, b->addr, saved->bytes, b->size)))
                rl_log(RL_LOG_ERROR, "macos", "could not restore mapping at 0x%llx", (unsigned long long)b->addr);
        }
        free(saved->bytes);
        free(saved);
        saved = next;
    }
}

static int replace_mapping(uint64_t at, uint64_t size, uint32_t prot, const void *data, uint64_t n, old_map **undo)
{
    old_map *before = *undo;
    for (uint64_t p = at; p < at + size;) {
        rl_vm_block block = rl_vm_query(&mac.vm, p);
        uint64_t end = block.addr + block.size;
        if (end <= p)
            return D_ENOMEM;
        if (end > at + size)
            end = at + size;
        block.addr = p;
        block.size = end - p;
        old_map *old = malloc(sizeof *old);
        if (!old)
            return D_ENOMEM;
        *old = (old_map){ .block = block, .next = *undo };
        if (block.tag || block.perm) {
            old->bytes = malloc(block.size);
            if (!old->bytes || rl_vm_kernel_read_checked(&mac.vm, old->bytes, p, block.size)) {
                if (old->bytes)
                    rl_vm_set(&mac.vm, p, block.size, block.perm, block.tag, RL_VM_KEEP);
                free(old->bytes);
                free(old);
                return D_ENOMEM;
            }
        }
        *undo = old;
        p = end;
    }
    if (rl_vm_set(&mac.vm, at, size, mac_vm_perm(prot), 1, RL_VM_FRESH) ||
        (n && rl_vm_kernel_write_checked(&mac.vm, at, data, n)))
        return D_ENOMEM;

    static const uint8_t zero[MAC_PAGE];
    for (old_map *old = *undo; old != before; old = old->next) {
        rl_vm_block *b = &old->block;
        if (!old->bytes)
            continue;
        uint64_t p = b->addr < at + n ? at + n : b->addr;
        while (p < b->addr + b->size) {
            uint64_t k = b->addr + b->size - p;
            if (k > MAC_PAGE)
                k = MAC_PAGE;
            if (rl_vm_kernel_write_checked(&mac.vm, p, zero, k))
                return D_ENOMEM;
            p += k;
        }
    }
    return 0;
}

/** @brief The Mach VM flags an anonymous mmap takes in its descriptor argument: the alias (user tag) in the top byte,
 * the superpage size, VM_FLAGS_PURGABLE and VM_FLAGS_4GB_CHUNK; any other bit is EINVAL, as xnu's mmap answers. */
#define MAC_MMAP_VM_FLAGS (0xff000000u | 0x70000u | 0x2u | 0x4u)

static int do_mmap(const uint64_t a[8], uint64_t r[2], old_map **undo)
{
    uint64_t len = a[1], flags = a[3], off = a[5];
    if (!len || len > UINT64_MAX - (MAC_PAGE - 1))
        return D_EINVAL;
    uint64_t size = (len + MAC_PAGE - 1) & ~(MAC_PAGE - 1);
    uint64_t at = flags & D_MAP_FIXED ? a[0] : mac.heap_next;
    if (at & (MAC_PAGE - 1))
        return D_EINVAL;
    if (mac_beyond_window(at, size) || (!(flags & D_MAP_FIXED) && at + size > MAC_HEAP_HI))
        return D_ENOMEM;
    uint8_t *staged = NULL;
    const uint8_t *data = NULL;
    uint64_t n = 0;
    uint32_t tag = 0;
    if (flags & D_MAP_ANON) {
        int32_t fd = (int32_t)a[4];
        if (fd != -1) {
            if ((uint32_t)fd & ~MAC_MMAP_VM_FLAGS)
                return D_EINVAL;
            tag = (uint32_t)fd >> 24;
        }
    } else {
        mac_fd *f = fd_of((uint32_t)a[4]);
        if (!f)
            return D_EBADF;
        if (off > INT64_MAX || len - 1 > INT64_MAX - off)
            return D_EINVAL;
        if (f->mem) {
            if (off < f->size) {
                n = f->size - off < len ? f->size - off : len;
                data = f->mem + off;
            }
        } else {
            staged = malloc(len);
            if (!staged)
                return D_ENOMEM;
            while (n < len) {
                int64_t got = mh_pread(f->host, staged + n, len - n, off + n);
                if (got < 0) {
                    free(staged);
                    return (int)-got;
                }
                if (!got)
                    break;
                n += (uint64_t)got;
            }
            data = staged;
        }
    }
    old_map *single = NULL;
    int err = replace_mapping(at, size, (uint32_t)a[2], data, n, undo ? undo : &single);
    finish_maps(single, err != 0);
    free(staged);
    if (err)
        return err;
    mac_vm_forget(at, size);
    if (tag)
        mac_vm_set_tag(at, size, tag);
    if (!(flags & D_MAP_FIXED))
        mac.heap_next = at + size + MAC_PAGE;
    r[0] = at;
    return 0;
}

static int do_ioctl(uint64_t fd, uint64_t req, uint64_t arg)
{
    mac_fd *f = fd_of(fd);
    if (!f)
        return D_EBADF;
    if (f->host < 0 || !mh_isatty(f->host))
        return D_ENOTTY;
    if (req == 0x40487413u) {
        uint8_t z[72] = { 0 };
        if (!mac_copyout(arg, z, sizeof z))
            return D_EFAULT;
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
    case 0:
    case 1:
    case 2:
    case 67:
        return mac_fd_fcntl(f, (uint32_t)cmd, arg, r);
    /* coverage: macos/bsd-syscalls 48 */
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
        if (!mac_copyout(arg, f->path, n))
            return D_EFAULT;
        return 0;
    }
    default:
        return D_EINVAL;
    }
}

/**
 * @brief Copies a sysctl's value out as the kernel does: the size to *oldlenp, the value to old when it is given and
 * large enough (ENOMEM otherwise, with the needed size reported).
 */
static int sysctl_out(const void *v, uint64_t size, uint64_t old, uint64_t oldlenp)
{
    uint64_t have = 0;
    if (oldlenp && !mac_copyin(&have, oldlenp, 8))
        return D_EFAULT;
    if (old) {
        if (have < size)
            return D_ENOMEM;
        if (!mac_copyout(old, v, size))
            return D_EFAULT;
    }
    if (oldlenp && !mac_copyout(oldlenp, &size, 8))
        return D_EFAULT;
    return 0;
}

bool mac_cpu_sysctl(const char *name, const void **v, uint32_t *size)
{
#if defined(RL_MAC_X64)
    /* An x86_64 process gets the Mac's own answers (sysctl_table_x86.c), but the CPU features are relift's. */
    static uint32_t val;
    /* relift is no translator: the process is not translated, whatever Rosetta told the captured one. */
    static const uint32_t not_translated = 0;
    if (strcmp(name, "sysctl.proc_translated") == 0) {
        *v = &not_translated;
        *size = 4;
        return true;
    }
    if (!mac_x86_feature_sysctl(name, &val))
        return false;
    *v = &val;
    *size = 4;
    return true;
#else
    if (strcmp(name, "hw.optional.arm.caps") == 0) {
        *v = mac_cpu_caps;
        *size = sizeof mac_cpu_caps;
        return true;
    }
    for (uint32_t i = 0; i < mac_cpu_flag_count; i++)
        if (strcmp(mac_cpu_flags[i].name, name) == 0) {
            *v = &mac_cpu_flags[i].value;
            *size = 4;
            return true;
        }
    return false;
#endif
}

/**
 * @brief The sysctls that are live state rather than a fact of the Mac, computed now in the Mac's layout: kern.boottime
 * (struct timeval: 64-bit seconds, 32-bit microseconds, 4 bytes of padding) from the host's wall clock less the time
 * since it booted, and kern.usrstack64, this process's stack top. Writes the value to out (16 bytes) and its size.
 */
bool mac_live_sysctl(const char *name, uint8_t out[16], uint32_t *size)
{
    memset(out, 0, 16);
    if (strcmp(name, "kern.boottime") == 0) {
        struct timespec boot;
#if defined(CLOCK_BOOTTIME)
        clock_gettime(CLOCK_BOOTTIME, &boot);
#else
        clock_gettime(CLOCK_MONOTONIC, &boot);
#endif
        uint64_t up = (uint64_t)boot.tv_sec * 1000000000u + (uint64_t)boot.tv_nsec;
        struct timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        int64_t ns = (int64_t)now.tv_sec * 1000000000 + now.tv_nsec - (int64_t)up;
        int64_t sec = ns / 1000000000;
        int32_t usec = (int32_t)(ns % 1000000000 / 1000);
        memcpy(out, &sec, 8);
        memcpy(out + 8, &usec, 4);
        *size = 16;
        return true;
    }
    if (strcmp(name, "kern.usrstack64") == 0) {
        uint64_t top = MAC_STACK_TOP;
        memcpy(out, &top, 8);
        *size = 8;
        return true;
    }
    return false;
}

/** @brief Copies out sysctl name's computed value (the CPU profile's or live state's); false when the table answers. */
static bool computed_out(const char *name, uint64_t old, uint64_t oldlenp, int *err)
{
    const void *v;
    uint32_t size;
    uint8_t buf[16];
    if (mac_cpu_sysctl(name, &v, &size)) {
        *err = sysctl_out(v, size, old, oldlenp);
        return true;
    }
    if (mac_live_sysctl(name, buf, &size)) {
        *err = sysctl_out(buf, size, old, oldlenp);
        return true;
    }
    return false;
}

/** @brief Copies out the value of the table row s, or the computed one when s is the CPU profile's or live state. */
static int sysctl_row_out(const mac_sysctl *s, uint64_t old, uint64_t oldlenp)
{
    int err;
    if (computed_out(s->name, old, oldlenp, &err))
        return err;
    return sysctl_out(s->value, s->size, old, oldlenp);
}

static const mac_sysctl *sysctl_by_name(const char *name)
{
    for (uint32_t i = 0; i < mac_sysctl_count; i++)
        if (strcmp(mac_sysctls[i].name, name) == 0)
            return &mac_sysctls[i];
    return NULL;
}

static const mac_sysctl *sysctl_by_mib(const int32_t *mib, uint32_t n)
{
    for (uint32_t i = 0; i < mac_sysctl_count; i++)
        if (mac_sysctls[i].mib_len == n && memcmp(mac_sysctls[i].mib, mib, n * 4) == 0)
            return &mac_sysctls[i];
    return NULL;
}

/** @brief A sysctl the table lacks: refused with ENOENT, its name or MIB logged so the next stop names itself. */
static int sysctl_unknown(const char *name, const int32_t *mib, uint32_t n)
{
    char text[160];
    if (name) {
        snprintf(text, sizeof text, "%s", name);
    } else {
        size_t k = 0;
        for (uint32_t i = 0; i < n && k + 12 < sizeof text; i++)
            k += (size_t)snprintf(text + k, sizeof text - k, "%s%d", i ? "." : "", mib[i]);
        text[k] = 0;
    }
    uint64_t key = 0x5359534354000000ull;
    for (const char *p = text; *p; p++)
        key = (key ^ (uint8_t)*p) * 0x100000001b3ull;
    rl_report_unknown(key, "macos", "sysctl %s is not in the captured table (returns ENOENT)", text);
    return D_ENOENT;
}

static int do_sysctlbyname(uint64_t name_at, uint64_t name_len, uint64_t old, uint64_t oldlenp)
{
    char name[128];
    if (name_len >= sizeof name)
        return D_ENOENT;
    if (!mac_copyin(name, name_at, name_len))
        return D_EFAULT;
    name[name_len] = 0;
    int err;
    if (computed_out(name, old, oldlenp, &err))
        return err;
    const mac_sysctl *s = sysctl_by_name(name);
    if (!s)
        return sysctl_unknown(name, NULL, 0);
    return sysctl_out(s->value, s->size, old, oldlenp);
}

/**
 * @brief sysctl(2) by numeric MIB. The meta MIBs {0, 3} (name to MIB, the name as the new value) and {0, 1, ...}
 * (MIB to name) are answered from the same table, as the kernel's sysctl tree answers them.
 */
static int do_sysctl(uint64_t mib_at, uint64_t n, uint64_t old, uint64_t oldlenp, uint64_t newp, uint64_t newlen)
{
    int32_t mib[16];
    if (n == 0 || n > 16)
        return D_EINVAL;
    if (!mac_copyin(mib, mib_at, n * 4))
        return D_EFAULT;
    if (mib[0] == 0 && n == 2 && mib[1] == 3) {
        char name[128];
        if (newlen == 0 || newlen >= sizeof name)
            return D_ENOENT;
        if (!mac_copyin(name, newp, newlen))
            return D_EFAULT;
        name[newlen] = 0;
        const mac_sysctl *s = sysctl_by_name(name);
        if (!s)
            return sysctl_unknown(name, NULL, 0);
        return sysctl_out(s->mib, (uint64_t)s->mib_len * 4, old, oldlenp);
    }
    if (mib[0] == 0 && n > 2 && mib[1] == 1) {
        const mac_sysctl *s = sysctl_by_mib(mib + 2, (uint32_t)n - 2);
        if (!s)
            return sysctl_unknown(NULL, mib, (uint32_t)n);
        return sysctl_out(s->name, strlen(s->name) + 1, old, oldlenp);
    }
    if (newp)
        return 1;
    const mac_sysctl *s = sysctl_by_mib(mib, (uint32_t)n);
    if (!s)
        return sysctl_unknown(NULL, mib, (uint32_t)n);
    return sysctl_row_out(s, old, oldlenp);
}

/** @brief AMFI's dyld policy flags for an ordinary unsandboxed process, as amfi_check_dyld_policy_self returned them on
 * the Mac (macOS 26.4.1, 25E253; runtime/tools/macos/macsys.c). */
#define MAC_AMFI_DYLD_FLAGS 0x1dfull

/**
 * @brief __mac_syscall(policy, call, arg) for the MAC policies dyld and libSystem reach, answered as the Mac answers an
 * unsandboxed process (runtime/tools/macos/macsys.c): AMFI call 0x5a (the dyld policy query; arg points at the input
 * flags and the address of the output word) gives 0 with the flags above; a Sandbox call gives 0. Any other policy or
 * call is refused with ENOSYS and named.
 */
static int do_mac_syscall(uint64_t policy_at, uint64_t call, uint64_t arg)
{
    char policy[32];
    if (!mac_get_str(policy, policy_at, sizeof policy))
        return D_EFAULT;
    if (strcmp(policy, "AMFI") == 0 && call == 0x5a) {
        uint64_t out = 0;
        if (arg > UINT64_MAX - 8 || !mac_copyin(&out, arg + 8, 8))
            return D_EFAULT;
        uint64_t flags = MAC_AMFI_DYLD_FLAGS;
        if (out && !mac_copyout(out, &flags, 8))
            return D_EFAULT;
        return 0;
    }
    if (strcmp(policy, "Sandbox") == 0)
        return 0;
    rl_report_unknown(0x4d41435359530000ull ^ (call << 8) ^ (uint8_t)policy[0], "macos",
                      "__mac_syscall %s call %llu is not answered (returns ENOSYS)", policy, (unsigned long long)call);
    return D_ENOSYS;
}

/**
 * @brief map_with_linking_np (BSD 550): maps each region (struct mwl_region: fd, protections, file offset, address,
 * size) at its address over what is there, then applies the link info's chained fixups to the pages mapped, as xnu's
 * dyld pager does when they are first touched.
 */
static int do_map_with_linking(const uint64_t a[8])
{
    uint64_t regions = a[0], count = a[1], info_at = a[2], info_size = a[3];
    if (count == 0 || count > 8 || info_size < 40 || info_size > (1u << 20))
        return D_EINVAL;
    if (!mac_user_span(info_at, info_size, RL_VM_R) || !mac_user_span(regions, 32 * count, RL_VM_R))
        return D_EFAULT;
    uint8_t *info = malloc(info_size);
    if (!info)
        return D_ENOMEM;
    memcpy(info, mac_host(info_at), info_size);
    uint8_t table[8][32];
    memcpy(table, mac_host(regions), 32 * count);
    old_map *undo = NULL;
    mac_link l;
    int err = mac_link_parse(info, info_size, &l);
    for (uint64_t i = 0; !err && i < count; i++) {
        const uint8_t *rg = table[i];
        int32_t fd;
        uint32_t prot;
        uint64_t off, at, size;
        memcpy(&fd, rg, 4);
        memcpy(&prot, rg + 4, 4);
        memcpy(&off, rg + 8, 8);
        memcpy(&at, rg + 16, 8);
        memcpy(&size, rg + 24, 8);
        if ((at | size | off) & (MAC_PAGE - 1)) {
            err = D_EINVAL;
            break;
        }
        const uint64_t m[8] = { at, size, prot | 3u, D_MAP_FIXED, (uint64_t)(int64_t)fd, off, 0, 0 };
        uint64_t r[2];
        err = do_mmap(m, r, &undo);
        if (!err)
            err = mac_link_apply(&l, at, at + size);
        if (!err && rl_vm_set(&mac.vm, at, size, mac_vm_perm(prot), 1, RL_VM_KEEP))
            err = D_ENOMEM;
    }
    finish_maps(undo, err != 0);
    free(info);
    return err;
}

int mac_bsd(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[8], uint64_t r[2], int *pend)
{
    (void)mem;
    switch (nr) {
    case 1:
        fflush(stdout);
        *pend = 1;
        /* coverage: macos/bsd-syscalls 1 */
        return rl_pend_exit_process(c, (uint32_t)a[0] & 0xff), 0;
    case 3:
    /* coverage: macos/bsd-syscalls 396 */
    case 396:
        /* coverage: macos/bsd-syscalls 3 */
        return do_read(a[0], a[1], a[2], -1, r);
    /* coverage: macos/bsd-syscalls 153 */
    case 153:
    /* coverage: macos/bsd-syscalls 414 */
    case 414:
        return do_read(a[0], a[1], a[2], (int64_t)a[3], r);
    case 4:
    /* coverage: macos/bsd-syscalls 397 */
    case 397:
        /* coverage: macos/bsd-syscalls 4 */
        return do_write(a[0], a[1], a[2], r);
    case 5:
    /* coverage: macos/bsd-syscalls 398 */
    case 398:
        /* coverage: macos/bsd-syscalls 5 */
        return do_open(D_AT_FDCWD, a[0], a[1], a[2], r);
    /* coverage: macos/bsd-syscalls 463 */
    case 463:
    /* coverage: macos/bsd-syscalls 464 */
    case 464:
        return do_open((int64_t)a[0], a[1], a[2], a[3], r);
    case 6:
    /* coverage: macos/bsd-syscalls 399 */
    case 399: {
        mac_fd *f = fd_of(a[0]);
        if (!f)
            return D_EBADF;
        int kerr = mac_kevent_close(a[0]);
        if (kerr)
            return kerr;
        if (f->dtype == MAC_DTYPE_SOCKET) {
            mac_sock_close(f);
            return 0;
        }
        if (f->host > 2)
            mh_close(f->host);
        f->used = false;
        return 0;
    }
    /* coverage: macos/bsd-syscalls 339 */
    case 339:
        return do_fstat(a[0], a[1]);
    /* coverage: macos/bsd-syscalls 338 */
    case 338:
        return do_stat(D_AT_FDCWD, a[0], a[1], false);
    /* coverage: macos/bsd-syscalls 340 */
    case 340:
        return do_stat(D_AT_FDCWD, a[0], a[1], true);
    /* coverage: macos/bsd-syscalls 470 */
    case 470:
        return do_stat((int64_t)a[0], a[1], a[2], (a[3] & 0x20) != 0);
    /* coverage: macos/bsd-syscalls 199 */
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
        int64_t o = mh_lseek(f->host, (int64_t)a[1], (int)a[2]);
        if (o < 0)
            return (int)-o;
        r[0] = (uint64_t)o;
        return 0;
    }
    /* coverage: macos/bsd-syscalls 33 */
    case 33:
    /* coverage: macos/bsd-syscalls 466 */
    case 466: {
        char path[512];
        uint64_t p = nr == 33 ? a[0] : a[1];
        if (!mac_get_str(path, p, sizeof path))
            return D_EFAULT;
        int d = nr == 33 ? MH_CWD : host_dir((int64_t)a[0]);
        if (d == -1)
            return D_EBADF;
        int64_t rc = mh_access(d, path, (int)(nr == 33 ? a[1] : a[2]));
        return rc != 0 ? (int)-rc : 0;
    }
    case 54:
        /* coverage: macos/bsd-syscalls 54 */
        return do_ioctl(a[0], a[1], a[2]);
    case 92:
    case 406:
        /* coverage: macos/bsd-syscalls 92 406 */
        return do_fcntl(a[0], a[1], a[2], r);
    case 197:
        /* coverage: macos/bsd-syscalls 197 */
        return do_mmap(a, r, NULL);
    /* coverage: macos/bsd-syscalls 74 */
    case 74: {
        uint64_t lo = a[0] & ~(MAC_PAGE - 1), hi = (a[0] + a[1] + MAC_PAGE - 1) & ~(MAC_PAGE - 1);
        return rl_vm_set(&mac.vm, lo, hi - lo, mac_vm_perm((uint32_t)a[2]), 1, RL_VM_KEEP) ? D_ENOMEM : 0;
    }
    case 20:
        /* coverage: macos/bsd-syscalls 20 */
        r[0] = mh_pid();
        return 0;
    /* coverage: macos/bsd-syscalls 39 */
    case 39:
    /* coverage: macos/bsd-syscalls 24 */
    case 24:
    /* coverage: macos/bsd-syscalls 25 */
    case 25:
    /* coverage: macos/bsd-syscalls 47 */
    case 47:
    /* coverage: macos/bsd-syscalls 43 */
    case 43: {
        mh_identity id;
        int64_t rc = mh_ids(&id);
        if (rc != 0)
            return (int)-rc;
        r[0] = nr == 39 ? id.ppid : nr == 24 ? id.ruid : nr == 25 ? id.euid : nr == 47 ? id.rgid : id.egid;
        return 0;
    }
    /* coverage: macos/bsd-syscalls 327 */
    case 327:
        r[0] = 0;
        return 0;
    /* coverage: macos/bsd-syscalls 294 */
    case 294:
        if (a[0] == UINT64_MAX)
            return 0;
        if (!mac_copyout(a[0], &mac.cache_base, 8))
            return D_EFAULT;
        return 0;
    /* coverage: macos/bsd-syscalls 169 */
    case 169:
    /* coverage: macos/bsd-syscalls 170 */
    case 170:
        if (a[2] && a[3]) {
            uint8_t z[64] = { 0 };
            if (!mac_copyout(a[2], z, a[3] < sizeof z ? a[3] : sizeof z))
                return D_EFAULT;
        }
        return 0;
    /* coverage: macos/bsd-syscalls 500 */
    case 500:
        if (a[1] > 256)
            return D_EINVAL;
        if (!mac_user_span(a[0], a[1], RL_VM_W))
            return D_EFAULT;
        if (!rl_host_random(mac_host(a[0]), a[1]))
            return D_EINVAL;
        return 0;
    /* coverage: macos/bsd-syscalls 116 */
    case 116: {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        if (a[0]) {
            int64_t t[2] = { tv.tv_sec, tv.tv_usec };
            if (!mac_copyout(a[0], t, 12))
                return D_EFAULT;
        }
        if (a[2]) {
            uint64_t now = mac_ticks(c);
            if (!mac_copyout(a[2], &now, 8))
                return D_EFAULT;
        }
        r[0] = 0;
        return 0;
    }
    case 83:
    case 86:
        return mac_timer_call(c, nr == 83, a);
    case 37:
    /* coverage: macos/bsd-syscalls 46 */
    case 46:
    case 48:
    /* coverage: macos/bsd-syscalls 329 */
    case 329:
    /* coverage: macos/bsd-syscalls 53 */
    case 53:
    case 52:
    case 111:
    case 328:
    case 330:
    case 410:
    case 422:
        return mac_signal_call(c, nr, a, r);
    case 360:
    case 361:
    case 366:
    case 372:
        return mac_sys_b_thread(c, nr, a, r, pend);
    case 367:
    case 368:
    case 478:
        return mac_sys_b_workq(c, nr, a, r, pend);
    case 362:
    case 363:
    case 369:
    case 374:
    case 443:
        return mac_sys_b_kevent(c, nr, a, r);
    case 375:
    case 530:
        return mac_sys_b_kworkloop(c, nr, a, r);
    case 515:
    case 516:
    case 544:
        return mac_sys_b_ulock(nr, a, r);
    case 297:
    case 298:
    case 299:
    case 300:
    case 301:
    case 302:
    case 303:
    case 304:
    case 305:
    case 306:
    case 307:
    case 308:
    case 309:
    case 312:
        return mac_sys_b_psynch(nr, a, r);
    case 381:
        /* coverage: macos/bsd-syscalls 381 */
        return do_mac_syscall(a[0], a[1], a[2]);
    /* coverage: macos/bsd-syscalls 427 */
    case 427: {
        uint32_t fsid[2] = { 0, 0 };
        if (!mac_copyin(fsid, a[2], 8))
            return D_EFAULT;
        if (fsid[0] != MAC_CACHE_FSID || a[3] != MAC_CACHE_INODE) {
            rl_report_unknown(0x4653475041544800ull, "macos", "fsgetpath of fsid 0x%x inode 0x%llx is not answered (ENOENT)", fsid[0],
                              (unsigned long long)a[3]);
            return D_ENOENT;
        }
        uint64_t need = sizeof MAC_CACHE_GUEST_PATH;
        if (a[1] < need)
            return D_ENOSPC;
        if (!mac_copyout(a[0], MAC_CACHE_GUEST_PATH, need))
            return D_EFAULT;
        r[0] = need;
        return 0;
    }
    case 202:
        /* coverage: macos/bsd-syscalls 202 */
        return do_sysctl(a[0], a[1], a[2], a[3], a[4], a[5]);
    case 274:
        /* coverage: macos/bsd-syscalls 274 */
        return do_sysctlbyname(a[0], a[1], a[2], a[3]);
    /* coverage: macos/bsd-syscalls 520 */
    case 520:
    /* coverage: macos/bsd-syscalls 521 */
    case 521: {
        char why[512] = "";
        uint64_t at = nr == 521 ? a[4] : a[5];
        if (at)
            mac_get_str(why, at, sizeof why);
        rl_log(RL_LOG_ERROR, "macos", "the guest aborts: namespace %llu, code 0x%llx: %s", (unsigned long long)(nr == 521 ? a[0] : a[1]),
               (unsigned long long)(nr == 521 ? a[1] : a[2]), why[0] ? why : "(no reason given)");
        mac_die_by_signal(MAC_SIGABRT);
        *pend = 1;
        return rl_pend_exit_process(c, 128 + MAC_SIGABRT), 0;
    }
    /* coverage: macos/bsd-syscalls 347 */
    case 347:
        return mac_getfsstat(a[0], a[1], r);
    case 266: {
        char name[256];
        if (!mac_get_str(name, a[0], sizeof name))
            return D_EFAULT;
        /* coverage: macos/bsd-syscalls 266 */
        return mac_shm_open(name, a[1], r);
    }
    /* coverage: macos/bsd-syscalls 220 */
    case 220:
        return mac_getattrlist(a, r);
    /* coverage: macos/bsd-syscalls 228 */
    case 228:
        return mac_fgetattrlist(a, r);
    /* coverage: macos/bsd-syscalls 346 */
    case 346:
        r[0] = 0;
        return mac_fstatfs(a[0], a[1]);
    /* coverage: macos/bsd-syscalls 344 */
    case 344:
        return mac_getdirentries64(a[0], a[1], a[2], a[3], r);
    /* coverage: macos/bsd-syscalls 461 */
    case 461:
        return mac_getattrlistbulk(a, r);
    case 550:
        r[0] = 0;
        /* coverage: macos/bsd-syscalls 550 */
        return do_map_with_linking(a);
    /* coverage: macos/bsd-syscalls 12 */
    case 12: {
        char path[1024], hp[1024];
        if (!mac_get_str(path, a[0], sizeof path))
            return D_EFAULT;
        r[0] = 0;
        int64_t rc = mh_chdir(mac_host_path(path, hp, sizeof hp));
        return rc != 0 ? (int)-rc : 0;
    }
    /* coverage: macos/bsd-syscalls 13 */
    case 13: {
        mac_fd *f = fd_of(a[0]);
        if (!f)
            return D_EBADF;
        if (f->host < 0)
            return 20;
        r[0] = 0;
        int64_t rc = mh_fchdir(f->host);
        return rc != 0 ? (int)-rc : 0;
    }
    case 336:
        /* coverage: macos/bsd-syscalls 336 */
        return mac_proc_info(a, r);
    case 184:
        return mac_sigreturn(c, a, pend);
    case 483:
        /* coverage: macos/bsd-syscalls 483 */
        return mac_csrctl(a);
    case 38:
        /* coverage: macos/bsd-syscalls 38 */
        return mac_crossarch_trap();
    case 364:
    case 465:
    case 467:
    case 468:
    case 469:
    case 471:
    case 472:
    case 473:
    case 474:
    case 475:
    case 488:
    case 540:
    case 541:
    case 542:
    case 543:
    case 553:
    case 554:
        return mac_sys_b_at(nr, a, r);
    case 285:
    case 286:
    case 287:
    case 288:
    case 289:
    case 290:
    case 293:
    case 310:
    case 311:
    case 324:
    case 325:
    case 331:
    case 332:
    case 333:
    case 453:
    case 482:
    case 527:
    case 528:
    case 534:
        return mac_sys_b_proc(nr, a, r);
    default: {
        int own = mac_sys_a(c, nr, a, r, pend);
        if (own >= 0)
            return own;
        if (rl_report_unknown(0x4253440000000000ull | nr, "macos", "system call %u (%s) is not implemented (returns ENOSYS)", nr,
                              mac_bsd_name(nr) ? mac_bsd_name(nr) : "?"))
            rl_log(RL_LOG_WARN, "macos", "arguments 0x%llx 0x%llx 0x%llx 0x%llx", (unsigned long long)a[0], (unsigned long long)a[1],
                   (unsigned long long)a[2], (unsigned long long)a[3]);
        return D_ENOSYS;
    }
    }
}