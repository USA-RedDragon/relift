/**
 * @file mhost_linux.c
 * @brief mhost.h's calls that differ between POSIX hosts, on Linux and Android: descriptor paths and the process's
 * identity from /proc/self, the volumes from /proc/self/mountinfo and statfs, volume UUIDs from /dev/disk/by-uuid,
 * directory entries from getdents64. No Mac system call exists here, so every mh_native_* call answers MH_NOT_NATIVE.
 */
#if defined(__linux__)

#include "mac_priv.h"
#include "mhost.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <unistd.h>

enum {
    P_LP64 = 0x10,
    P_CONTROLT = 0x80,
    P_EXEC = 0x4000,
    P_TRACED = 0x2,
    P_IMPORTANCE_DONOR = 0x400000,
};

static int64_t fail(void) { return -(int64_t)mac_errno(errno); }

int64_t mh_fd_path(int fd, char *buf, size_t n)
{
    char link[64];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t k = readlink(link, buf, n - 1);
    if (k < 0)
        return fail();
    buf[k] = 0;
    return 0;
}

static void unescape(char *s)
{
    char *w = s;
    for (char *r = s; *r; r++) {
        if (r[0] == '\\' && r[1] >= '0' && r[1] <= '7' && r[2] >= '0' && r[2] <= '7' && r[3] >= '0' && r[3] <= '7') {
            *w++ = (char)((r[1] - '0') << 6 | (r[2] - '0') << 3 | (r[3] - '0'));
            r += 3;
        } else {
            *w++ = *r;
        }
    }
    *w = 0;
}

static bool mount_type_is_local(const char *type)
{
    static const char *const local[] = {
        "bcachefs", "btrfs", "devtmpfs", "erofs", "exfat", "ext2", "ext3", "ext4", "f2fs", "fuseblk", "hfs", "hfsplus",
        "iso9660", "jfs", "msdos", "nilfs2", "ntfs", "ntfs3", "overlay", "ramfs", "reiserfs", "rootfs",
        "squashfs", "tmpfs", "ubifs", "udf", "vfat", "xfs", "zfs",
    };
    for (size_t i = 0; i < sizeof local / sizeof local[0]; i++)
        if (!strcmp(type, local[i]))
            return true;
    return false;
}

static uint32_t mount_flags(const char *opts, const char *on, const char *type)
{
    uint32_t f = 0;
    char o[512];
    snprintf(o, sizeof o, "%s", opts);
    char *save = NULL;
    for (char *t = strtok_r(o, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
        if (!strcmp(t, "ro"))
            f |= MH_MNT_RDONLY;
        else if (!strcmp(t, "nosuid"))
            f |= MH_MNT_NOSUID;
        else if (!strcmp(t, "nodev"))
            f |= MH_MNT_NODEV;
        else if (!strcmp(t, "noexec"))
            f |= MH_MNT_NOEXEC;
        else if (!strcmp(t, "noatime"))
            f |= MH_MNT_NOATIME;
    }
    if (mount_type_is_local(type))
        f |= MH_MNT_LOCAL;
    if (!strcmp(on, "/"))
        f |= MH_MNT_ROOTFS;
    return f;
}

bool mh_linux_mountinfo(const char *line, mh_volume *out)
{
    char on[1024], opts[512], type[64], from[1024];
    const char *dash = strstr(line, " - ");
    if (!dash || sscanf(line, "%*s %*s %*s %*s %1023s %511s", on, opts) != 2 ||
        sscanf(dash + 3, "%63s %1023s", type, from) != 2)
        return false;
    unescape(on);
    unescape(from);
    memset(out, 0, sizeof *out);
    snprintf(out->on, sizeof out->on, "%s", on);
    snprintf(out->from, sizeof out->from, "%s", from);
    snprintf(out->type, sizeof out->type, "%s", type);
    out->flags = mount_flags(opts, on, type);
    return true;
}

int64_t mh_volumes(mh_volume *v, size_t max)
{
    FILE *f = fopen("/proc/self/mountinfo", "r");
    if (!f)
        return fail();
    size_t n = 0;
    char line[4096];
    while (n < max && fgets(line, sizeof line, f)) {
        mh_volume *x = &v[n];
        if (!mh_linux_mountinfo(line, x))
            continue;
        struct statfs sf;
        struct stat st;
        if (statfs(x->on, &sf) != 0 || stat(x->on, &st) != 0)
            continue;
        n++;
        x->fsid0 = (uint32_t)st.st_dev;
        x->fsid1 = (uint32_t)sf.f_type;
        x->bsize = (uint32_t)sf.f_bsize;
        x->blocks = (uint64_t)sf.f_blocks;
        x->bfree = (uint64_t)sf.f_bfree;
        x->bavail = (uint64_t)sf.f_bavail;
        x->files = (uint64_t)sf.f_files;
        x->ffree = (uint64_t)sf.f_ffree;
    }
    fclose(f);
    return (int64_t)n;
}

int64_t mh_volume_at(const char *path, mh_volume *out)
{
    char real[PATH_MAX];
    if (!realpath(path, real))
        return fail();
    enum { MAX_VOLUMES = 256 };
    mh_volume *v = calloc(MAX_VOLUMES, sizeof *v);
    if (!v)
        return -12;
    int64_t n = mh_volumes(v, MAX_VOLUMES);
    size_t best = 0;
    bool found = false;
    for (int64_t i = 0; i < n; i++) {
        size_t k = strlen(v[i].on);
        bool under = !strncmp(real, v[i].on, k) && (real[k] == '/' || real[k] == 0 || !strcmp(v[i].on, "/"));
        if (under && k >= best) {
            best = k;
            *out = v[i];
            found = true;
        }
    }
    free(v);
    return n < 0 ? n : found ? 0 : -2;
}

int64_t mh_volume_uuid(uint64_t dev, uint8_t out[16])
{
    memset(out, 0, 16);
    DIR *d = opendir("/dev/disk/by-uuid");
    if (!d)
        return 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        char p[512];
        struct stat st;
        snprintf(p, sizeof p, "/dev/disk/by-uuid/%s", e->d_name);
        if (e->d_name[0] == '.' || stat(p, &st) != 0 || (uint64_t)st.st_rdev != dev)
            continue;
        unsigned k = 0;
        for (const char *s = e->d_name; *s && k < 32; s++) {
            int h = (*s >= '0' && *s <= '9') ? *s - '0' : (*s >= 'a' && *s <= 'f') ? *s - 'a' + 10 : -1;
            if (h < 0)
                continue;
            out[k / 2] |= (uint8_t)(h << (k & 1 ? 0 : 4));
            k++;
        }
        break;
    }
    closedir(d);
    return 0;
}

int64_t mh_dir_read(int fd, mh_dirent *e, size_t max)
{
    uint8_t in[32768];
    size_t got = 0;
    off_t start = lseek(fd, 0, SEEK_CUR);
    if (start < 0)
        return fail();
    while (got < max) {
        long n = syscall(SYS_getdents64, fd, in, sizeof in);
        if (n < 0)
            return fail();
        if (n == 0)
            break;
        off_t resume = -1;
        for (long at = 0; at < n;) {
            uint16_t len;
            mh_dirent *d = &e[got];
            memcpy(&d->ino, in + at, 8);
            memcpy(&d->next, in + at + 8, 8);
            memcpy(&len, in + at + 16, 2);
            d->type = in[at + 18];
            snprintf(d->name, sizeof d->name, "%s", (const char *)in + at + 19);
            at += len;
            got++;
            resume = (off_t)d->next;
            if (got == max)
                break;
        }
        if (resume >= 0 && lseek(fd, resume, SEEK_SET) < 0)
            return fail();
    }
    return (int64_t)got;
}

int64_t mh_dir_tell(int fd)
{
    off_t o = lseek(fd, 0, SEEK_CUR);
    return o < 0 ? fail() : o;
}

int64_t mh_dir_seek(int fd, int64_t pos) { return lseek(fd, (off_t)pos, SEEK_SET) < 0 ? fail() : 0; }

/** @brief Field n (1-based) of /proc/self/stat, after the command name. */
static long long self_stat_field(int n)
{
    FILE *f = fopen("/proc/self/stat", "r");
    if (!f)
        return 0;
    char line[1024];
    char *ok = fgets(line, sizeof line, f);
    fclose(f);
    if (!ok)
        return 0;
    char *p = strrchr(line, ')');
    if (!p)
        return 0;
    p++;
    for (int i = 3; i <= n; i++) {
        while (*p == ' ')
            p++;
        if (i == n)
            return strtoll(p, NULL, 10);
        while (*p && *p != ' ')
            p++;
    }
    return 0;
}

static bool traced(void)
{
    FILE *f = fopen("/proc/self/status", "r");
    if (!f)
        return false;
    char line[256];
    long pid = 0;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "TracerPid: %ld", &pid) == 1)
            break;
    fclose(f);
    return pid != 0;
}

/**
 * The flags are the ones the Mac reports for an ordinary process (runtime/tools/macos/pidinfo.c): LP64, EXEC and
 * IMPORTANCE_DONOR always, CONTROLT with a controlling terminal (/proc/self/stat tty_nr), TRACED under a debugger.
 */
int64_t mh_ids(mh_identity *out)
{
    uid_t ruid, euid, suid;
    gid_t rgid, egid, sgid;
    if (getresuid(&ruid, &euid, &suid) != 0 || getresgid(&rgid, &egid, &sgid) != 0)
        return fail();
    out->pid = (uint32_t)getpid();
    out->ppid = (uint32_t)getppid();
    out->pgrp = (uint32_t)getpgrp();
    out->sid = (uint32_t)getsid(0);
    out->ruid = ruid;
    out->euid = euid;
    out->suid = suid;
    out->rgid = rgid;
    out->egid = egid;
    out->sgid = sgid;
    out->flags = P_LP64 | P_EXEC | P_IMPORTANCE_DONOR;
    if (self_stat_field(7) != 0)
        out->flags |= P_CONTROLT;
    if (traced())
        out->flags |= P_TRACED;
    return 0;
}

int64_t mh_native_getfsstat(void *buf, size_t size)
{
    (void)buf;
    (void)size;
    return MH_NOT_NATIVE;
}

int64_t mh_native_fstatfs(int fd, void *buf)
{
    (void)fd;
    (void)buf;
    return MH_NOT_NATIVE;
}

int64_t mh_native_getattrlist(const char *path, const void *al, void *buf, size_t size, uint64_t opts)
{
    (void)path;
    (void)al;
    (void)buf;
    (void)size;
    (void)opts;
    return MH_NOT_NATIVE;
}

int64_t mh_native_fgetattrlist(int fd, const void *al, void *buf, size_t size, uint64_t opts)
{
    (void)fd;
    (void)al;
    (void)buf;
    (void)size;
    (void)opts;
    return MH_NOT_NATIVE;
}

int64_t mh_native_getattrlistbulk(int fd, const void *al, void *buf, size_t size, uint64_t opts)
{
    (void)fd;
    (void)al;
    (void)buf;
    (void)size;
    (void)opts;
    return MH_NOT_NATIVE;
}

int64_t mh_native_getdirentries(int fd, void *buf, size_t size, int64_t *base)
{
    (void)fd;
    (void)buf;
    (void)size;
    (void)base;
    return MH_NOT_NATIVE;
}

int64_t mh_rename(int fromdir, const char *from, int todir, const char *to, uint32_t flags)
{
    unsigned host = (flags & MH_RENAME_SWAP ? 2u : 0u) | (flags & MH_RENAME_EXCL ? 1u : 0u);
    long rc = syscall(SYS_renameat2, fromdir == MH_CWD ? AT_FDCWD : fromdir, from, todir == MH_CWD ? AT_FDCWD : todir, to, host);
    return rc == 0 ? 0 : fail();
}

#endif
