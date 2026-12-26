/**
 * @file sys_a_fs.c
 * @brief The older file system calls as xnu's vfs_syscalls.c answers a 64-bit process: stat, fstat and lstat in the
 * 32-bit-inode struct stat (120 bytes), statfs and fstatfs in struct user64_statfs (303 of its 336 bytes copied out,
 * as munge_statfs's partial copy), getfsstat (whole 336-byte records, as many as fit), getdirentries (struct dirent
 * with a 32-bit inode, records rounded to 4 bytes, the position before the read through basep), and pathconf and
 * fpathconf (the file system's limits, vn_pathconf's own answers, and PIPE_BUF alone for a pipe or socket). The
 * records come from the same answers the 64-bit calls give (bsd.c, fs.c).
 */
#include "mhost.h"
#include "mhost_a.h"
#include "sys_a.h"

#include <stdlib.h>
#include <string.h>

enum {
    E_BADF = 9,
    E_NOMEM = 12,
    E_FAULT = 14,
    E_NOTDIR = 20,
    E_INVAL = 22,
    STAT_OLD = 120,
    STATFS64 = 2168,
    STATFS_OLD = 336,
    STATFS_COPY = 303,
    MAXVOL = 256,
    D_AT_FDCWD = -2,
};

static void put_old_stat(uint8_t s[STAT_OLD], const mh_file *st)
{
    memset(s, 0, STAT_OLD);
    int32_t dev = (int32_t)st->dev, rdev = (int32_t)st->rdev, blksize = (int32_t)st->blksize;
    uint32_t ino = (uint32_t)st->ino;
    uint16_t mode = (uint16_t)st->mode, nlink = (uint16_t)st->nlink;
    int64_t t[6] = { st->atime[0], st->atime[1], st->mtime[0], st->mtime[1], st->ctime[0], st->ctime[1] };
    memcpy(s + 0, &dev, 4);
    memcpy(s + 4, &ino, 4);
    memcpy(s + 8, &mode, 2);
    memcpy(s + 10, &nlink, 2);
    memcpy(s + 12, &st->uid, 4);
    memcpy(s + 16, &st->gid, 4);
    memcpy(s + 20, &rdev, 4);
    memcpy(s + 24, t, sizeof t);
    memcpy(s + 72, &st->size, 8);
    memcpy(s + 80, &st->blocks, 8);
    memcpy(s + 88, &blksize, 4);
    memcpy(s + 92, &st->flags, 4);
}

static int out_stat(int err, const mh_file *st, uint64_t at)
{
    if (err)
        return err;
    uint8_t s[STAT_OLD];
    put_old_stat(s, st);
    return mac_copyout(at, s, sizeof s) ? 0 : E_FAULT;
}

static void old_statfs(const uint8_t *n, uint8_t o[STATFS_OLD])
{
    memset(o, 0, STATFS_OLD);
    uint32_t bsize, owner, type, flags, sub;
    int32_t iosize;
    memcpy(&bsize, n, 4);
    memcpy(&iosize, n + 4, 4);
    memcpy(&owner, n + 56, 4);
    memcpy(&type, n + 60, 4);
    memcpy(&flags, n + 64, 4);
    memcpy(&sub, n + 68, 4);
    int64_t l[2] = { bsize, iosize };
    memcpy(o + 8, l, 16);
    memcpy(o + 24, n + 8, 40);
    memcpy(o + 64, n + 48, 8);
    memcpy(o + 72, &owner, 4);
    int16_t r1 = (int16_t)sub, t = (int16_t)type;
    memcpy(o + 76, &r1, 2);
    memcpy(o + 78, &t, 2);
    int64_t f = flags;
    memcpy(o + 80, &f, 8);
    memcpy(o + 104, n + 72, strnlen((const char *)n + 72, 14));
    memcpy(o + 119, n + 88, strnlen((const char *)n + 88, 89));
    memcpy(o + 209, n + 1112, strnlen((const char *)n + 1112, 89));
}

static int do_statfs(uint64_t path_at, uint64_t fd, uint64_t buf)
{
    uint8_t n[STATFS64], o[STATFS_OLD];
    char path[1024];
    if (path_at && !mac_get_str(path, path_at, sizeof path))
        return E_FAULT;
    int err = mac_statfs64_of(path_at ? path : NULL, fd, n);
    if (err)
        return err;
    old_statfs(n, o);
    return mac_copyout(buf, o, STATFS_COPY) ? 0 : E_FAULT;
}

static int do_getfsstat(uint64_t buf, uint64_t size, uint64_t r[2])
{
    if ((uint32_t)size > 0x7fffffff)
        return E_INVAL;
    uint8_t *all = malloc((size_t)MAXVOL * STATFS64);
    if (!all)
        return E_NOMEM;
    int64_t n = mac_statfs64_all(all, MAXVOL);
    if (n < 0) {
        free(all);
        return (int)-n;
    }
    if (n > MAXVOL)
        n = MAXVOL;
    uint64_t k = (uint64_t)n;
    if (buf) {
        uint64_t fit = (uint32_t)size / STATFS_OLD;
        if (fit < k)
            k = fit;
        uint8_t o[STATFS_OLD];
        for (uint64_t i = 0; i < k; i++) {
            old_statfs(all + i * STATFS64, o);
            if (!mac_copyout(buf + i * STATFS_OLD, o, STATFS_OLD)) {
                free(all);
                return E_FAULT;
            }
        }
    }
    free(all);
    r[0] = k;
    return 0;
}

static int do_getdirentries(uint64_t fd, uint64_t buf, uint64_t count, uint64_t basep, uint64_t r[2])
{
    if (fd >= MAC_FDS || !mac.fds[fd].used)
        return E_BADF;
    mac_fd *f = &mac.fds[fd];
    if (f->host < 0 || f->mem || f->dtype != MAC_DTYPE_VNODE)
        return E_BADF;
    mh_file st;
    if (mh_fstat(f->host, &st) != 0 || (st.mode & 0170000) != 0040000)
        return E_INVAL;
    uint32_t room = (uint32_t)count;
    if (!mac_user_span(buf, room, RL_VM_W) || !mac_user_span(basep, 8, RL_VM_W))
        return E_FAULT;
    int64_t start = mh_dir_tell(f->host);
    if (start < 0)
        return (int)-start;
    uint8_t *out = calloc(1, room ? room : 1);
    mh_dirent *in = calloc(64, sizeof *in);
    if (!out || !in) {
        free(out);
        free(in);
        return E_NOMEM;
    }
    uint32_t used = 0;
    bool full = false;
    int64_t resume = start;
    while (!full) {
        int64_t n = mh_dir_read(f->host, in, 64);
        if (n < 0) {
            free(out);
            free(in);
            return (int)-n;
        }
        if (n == 0)
            break;
        bool last = n < 64;
        for (int64_t i = 0; i < n; i++) {
            const mh_dirent *e = &in[i];
            uint8_t namlen = (uint8_t)strnlen(e->name, 255);
            uint16_t rec = (uint16_t)((8 + namlen + 1 + 3) & ~3);
            if (used + rec > room) {
                full = true;
                break;
            }
            uint8_t *d = out + used;
            uint32_t ino = (uint32_t)e->ino;
            memcpy(d, &ino, 4);
            memcpy(d + 4, &rec, 2);
            d[6] = e->type;
            d[7] = namlen;
            memcpy(d + 8, e->name, namlen);
            used += rec;
            resume = e->next;
        }
        if (last && !full)
            break;
    }
    free(in);
    if (full)
        mh_dir_seek(f->host, resume);
    if (full && used == 0) {
        free(out);
        return E_INVAL;
    }
    memcpy(mac_host(buf), out, used);
    free(out);
    if (!mac_copyout(basep, &start, 8))
        return E_FAULT;
    r[0] = used;
    return 0;
}

static int pathconf_of(int host_fd, const char *host, uint32_t name, uint64_t r[2])
{
    static const int64_t fixed[28] = { [5] = 1024, [6] = 512,    [7] = 200112, [8] = 200112, [13] = 1,  [15] = 1,
                                       [16] = 1,   [17] = 1,     [20] = 4096,  [21] = 65536, [22] = 4096, [23] = 4096,
                                       [24] = 255 };
    int64_t v = 0;
    switch (name) {
    case 5:
    case 6:
    case 7:
    case 8:
    case 13:
    case 14:
    case 15:
    case 16:
    case 17:
    case 19:
    case 20:
    case 21:
    case 22:
    case 23:
    case 24:
    case 25:
        v = fixed[name];
        break;
    case 1:
    case 4:
    case 10:
    case 11:
    case 12:
    case 18:
    case 26:
    case 27: {
#if defined(__APPLE__)
        int64_t rc = mh_pathconf(host_fd, host, (int)name, &v);
#else
        int64_t rc = 0;
        if (name == 1 || name == 4 || name == 18)
            rc = mh_pathconf(host_fd, host, (int)name, &v);
        else if (name == 10)
            rc = mh_pathconf(host_fd, host, 4, &v);
        else
            v = name == 26 ? 18 : name == 27 ? 4096 : 1;
#endif
        if (rc < 0)
            return (int)-rc;
        break;
    }
    default:
        return E_INVAL;
    }
    r[0] = (uint64_t)v;
    return 0;
}

static int do_pathconf(uint64_t path_at, uint64_t name, uint64_t r[2])
{
    char path[1024], hp[1024];
    if (!mac_get_str(path, path_at, sizeof path))
        return E_FAULT;
    const char *host = mac_host_path(path, hp, sizeof hp);
    mh_file st;
    int64_t rc = mh_stat(MH_CWD, host, false, &st);
    if (rc < 0)
        return (int)-rc;
    return pathconf_of(-1, host, (uint32_t)name, r);
}

static int do_fpathconf(uint64_t fd, uint64_t name, uint64_t r[2])
{
    if (fd >= MAC_FDS || !mac.fds[fd].used)
        return E_BADF;
    mac_fd *f = &mac.fds[fd];
    if (f->dtype == MAC_DTYPE_PIPE || f->dtype == MAC_DTYPE_SOCKET) {
        if ((uint32_t)name != 6)
            return E_INVAL;
        r[0] = 512;
        return 0;
    }
    if (f->dtype != MAC_DTYPE_VNODE)
        return E_BADF;
    if (f->mem) {
        char hp[1024];
        const char *host = mac_host_path(mac.prog->exec_path, hp, sizeof hp);
        return pathconf_of(-1, host, (uint32_t)name, r);
    }
    return pathconf_of(f->host, NULL, (uint32_t)name, r);
}

int mac_sys_a_fs(uint32_t nr, const uint64_t a[8], uint64_t r[2])
{
    r[0] = 0;
    mh_file st;
    switch (nr) {
    case 18:
        return do_getfsstat(a[0], a[1], r);
    case 157:
        return do_statfs(a[0], 0, a[1]);
    case 158:
        return do_statfs(0, (uint32_t)a[0], a[1]);
    case 188:
        return out_stat(mac_stat_of(D_AT_FDCWD, a[0], false, &st), &st, a[1]);
    case 189:
        return out_stat(mac_fstat_of((uint32_t)a[0], &st), &st, a[1]);
    case 190:
        return out_stat(mac_stat_of(D_AT_FDCWD, a[0], true, &st), &st, a[1]);
    case 191:
        return do_pathconf(a[0], a[1], r);
    case 192:
        return do_fpathconf((uint32_t)a[0], a[1], r);
    case 196:
        return do_getdirentries((uint32_t)a[0], a[1], a[2], a[3], r);
    default:
        return E_INVAL;
    }
}
