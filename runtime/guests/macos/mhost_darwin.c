/**
 * @file mhost_darwin.c
 * @brief mhost.h's calls that differ between POSIX hosts, on macOS and iOS: the host is a Mac, so the guest's volume,
 * attribute and directory calls are the host's own (the mh_native_* calls pass straight through, the same records the
 * guest would get running natively), descriptor paths come from F_GETPATH, the volumes from getfsstat, directory
 * entries from getdirentries64, and the process's identity from proc_pidinfo, flags included.
 */
#if defined(__APPLE__)

#include "mac_priv.h"
#include "mhost.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

extern ssize_t __getdirentries64(int fd, void *buf, size_t n, off_t *base);
extern int proc_pidinfo(int pid, int flavor, uint64_t arg, void *buf, int size);

enum { PROC_PIDT_SHORTBSDINFO = 13, SHORTBSDINFO_SIZE = 64 };

static int64_t fail(void) { return -(int64_t)mac_errno(errno); }

int64_t mh_fd_path(int fd, char *buf, size_t n)
{
    char p[MAXPATHLEN];
    if (fcntl(fd, F_GETPATH, p) != 0)
        return fail();
    if (strlen(p) >= n)
        return -63;
    memcpy(buf, p, strlen(p) + 1);
    return 0;
}

static void volume_of_statfs(const struct statfs *s, mh_volume *x)
{
    memset(x, 0, sizeof *x);
    memcpy(x->on, s->f_mntonname, sizeof x->on - 1 < sizeof s->f_mntonname ? sizeof x->on - 1 : sizeof s->f_mntonname);
    memcpy(x->from, s->f_mntfromname,
           sizeof x->from - 1 < sizeof s->f_mntfromname ? sizeof x->from - 1 : sizeof s->f_mntfromname);
    memcpy(x->type, s->f_fstypename, sizeof x->type - 1);
    x->flags = s->f_flags;
    x->subtype = s->f_fssubtype;
    x->fsid0 = (uint32_t)s->f_fsid.val[0];
    x->fsid1 = (uint32_t)s->f_fsid.val[1];
    x->bsize = s->f_bsize;
    x->blocks = s->f_blocks;
    x->bfree = s->f_bfree;
    x->bavail = s->f_bavail;
    x->files = s->f_files;
    x->ffree = s->f_ffree;
}

int64_t mh_volumes(mh_volume *v, size_t max)
{
    int n = getfsstat(NULL, 0, MNT_NOWAIT);
    if (n < 0)
        return fail();
    struct statfs *s = calloc((size_t)n + 1, sizeof *s);
    if (!s)
        return -12;
    n = getfsstat(s, (int)(((size_t)n + 1) * sizeof *s), MNT_NOWAIT);
    if (n < 0) {
        free(s);
        return fail();
    }
    size_t k = (size_t)n < max ? (size_t)n : max;
    for (size_t i = 0; i < k; i++)
        volume_of_statfs(&s[i], &v[i]);
    free(s);
    return (int64_t)k;
}

int64_t mh_volume_at(const char *path, mh_volume *out)
{
    struct statfs s;
    if (statfs(path, &s) != 0)
        return fail();
    volume_of_statfs(&s, out);
    return 0;
}

int64_t mh_volume_uuid(uint64_t dev, uint8_t out[16])
{
    memset(out, 0, 16);
    enum { MAX_VOLUMES = 256 };
    mh_volume *v = calloc(MAX_VOLUMES, sizeof *v);
    if (!v)
        return -12;
    int64_t n = mh_volumes(v, MAX_VOLUMES);
    for (int64_t i = 0; i < n; i++) {
        if (v[i].fsid0 != (uint32_t)dev)
            continue;
        struct attrlist al = { .bitmapcount = ATTR_BIT_MAP_COUNT, .volattr = ATTR_VOL_INFO | ATTR_VOL_UUID };
        struct {
            uint32_t len;
            uuid_t uuid;
        } __attribute__((packed)) r;
        if (getattrlist(v[i].on, &al, &r, sizeof r, 0) == 0)
            memcpy(out, r.uuid, 16);
        break;
    }
    free(v);
    return n < 0 ? n : 0;
}

int64_t mh_dir_read(int fd, mh_dirent *e, size_t max)
{
    uint8_t in[8192];
    size_t got = 0;
    while (got < max) {
        off_t base = 0;
        ssize_t n = __getdirentries64(fd, in, sizeof in, &base);
        if (n < 0)
            return fail();
        if (n == 0)
            break;
        int64_t resume = -1;
        off_t after = lseek(fd, 0, SEEK_CUR);
        for (ssize_t at = 0; at < n;) {
            uint16_t len, namlen;
            mh_dirent *d = &e[got];
            memcpy(&d->ino, in + at, 8);
            memcpy(&d->next, in + at + 8, 8);
            memcpy(&len, in + at + 16, 2);
            memcpy(&namlen, in + at + 18, 2);
            if (len == 0)
                break;
            d->type = in[at + 20];
            size_t k = namlen < sizeof d->name - 1 ? namlen : sizeof d->name - 1;
            memcpy(d->name, in + at + 21, k);
            d->name[k] = 0;
            at += len;
            got++;
            if (got == max && at < n)
                resume = d->next;
            d->next = at < n ? d->next : (int64_t)after;
            if (got == max)
                break;
        }
        if (resume > 0 && lseek(fd, (off_t)resume, SEEK_SET) < 0)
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

int64_t mh_ids(mh_identity *out)
{
    uint8_t b[SHORTBSDINFO_SIZE];
    if (proc_pidinfo(getpid(), PROC_PIDT_SHORTBSDINFO, 0, b, sizeof b) != (int)sizeof b)
        return fail();
    uint32_t w[16];
    memcpy(w, b, sizeof w);
    out->pid = w[0];
    out->ppid = w[1];
    out->pgrp = w[2];
    out->flags = w[8];
    out->euid = w[9];
    out->egid = w[10];
    out->ruid = w[11];
    out->rgid = w[12];
    out->suid = w[13];
    out->sgid = w[14];
    out->sid = (uint32_t)getsid(0);
    return 0;
}

int64_t mh_native_getfsstat(void *buf, size_t size)
{
    int n = getfsstat(buf, buf ? (int)size : 0, MNT_NOWAIT);
    return n < 0 ? fail() : n;
}

int64_t mh_native_fstatfs(int fd, void *buf) { return fstatfs(fd, buf) == 0 ? 0 : fail(); }

int64_t mh_native_getattrlist(const char *path, const void *al, void *buf, size_t size, uint64_t opts)
{
    return getattrlist(path, (void *)(uintptr_t)al, buf, size, (unsigned)opts) == 0 ? 0 : fail();
}

int64_t mh_native_fgetattrlist(int fd, const void *al, void *buf, size_t size, uint64_t opts)
{
    return fgetattrlist(fd, (void *)(uintptr_t)al, buf, size, (unsigned)opts) == 0 ? 0 : fail();
}

int64_t mh_native_getattrlistbulk(int fd, const void *al, void *buf, size_t size, uint64_t opts)
{
    int n = getattrlistbulk(fd, (void *)(uintptr_t)al, buf, size, opts);
    return n < 0 ? fail() : n;
}

int64_t mh_native_getdirentries(int fd, void *buf, size_t size, int64_t *base)
{
    off_t b = 0;
    ssize_t n = __getdirentries64(fd, buf, size, &b);
    if (n < 0)
        return fail();
    *base = (int64_t)b;
    return n;
}

int64_t mh_rename(int fromdir, const char *from, int todir, const char *to, uint32_t flags)
{
    return renameatx_np(fromdir == MH_CWD ? AT_FDCWD : fromdir, from, todir == MH_CWD ? AT_FDCWD : todir, to, flags) == 0 ? 0 : fail();
}

#endif
