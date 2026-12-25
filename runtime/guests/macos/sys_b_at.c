/**
 * @file sys_b_at.c
 * @brief The BSD calls that name a file relative to a directory descriptor (the *at family, renameatx_np, lchown) and
 * the vector reads and writes at an offset (preadv, pwritev and their nocancel numbers), with xnu's flag checks and
 * errno values (tests/bsd_b_cases.h, checked on the Mac by tests/oracle/bsd_b_oracle.c). fstatat (469) answers the
 * 32-bit-inode struct stat, 120 bytes. Flags xnu takes that no host gives (D_AT_SYMLINK_NOFOLLOW_ANY,
 * D_AT_RESOLVE_BENEATH, D_RENAME_SECLUDE and their rename forms) are named and answer ENOSYS.
 */
#include "mac_priv.h"
#include "mhost.h"

#include <stdio.h>
#include <string.h>

enum {
    D_AT_FDCWD = -2,
    D_AT_SYMLINK_NOFOLLOW = 0x20,
    D_AT_SYMLINK_FOLLOW = 0x40,
    D_AT_REMOVEDIR = 0x80,
    D_AT_REMOVEDIR_DATALESS = 0x100,
    D_AT_SYMLINK_NOFOLLOW_ANY = 0x800,
    D_AT_RESOLVE_BENEATH = 0x2000,
    D_RENAME_SECLUDE = 0x1,
    D_RENAME_SWAP = 0x2,
    D_RENAME_EXCL = 0x4,
    D_RENAME_NOFOLLOW_ANY = 0x10,
    D_RENAME_RESOLVE_BENEATH = 0x20,
    D_UIO_MAXIOV = 1024,
    E_PERM = 1,
    E_BADF = 9,
    E_FAULT = 14,
    E_INVAL = 22,
    E_NAMETOOLONG = 63,
    E_LOOP = 62,
    E_NOTCAPABLE = 107,
    LINK_LIMIT = 32,
    D_PATH_MAX_D = 1024,
};

typedef struct at_path {
    int dir;
    char guest[D_PATH_MAX_D];
    char buf[D_PATH_MAX_D + 512];
    const char *host;
} at_path;

static int take_path(at_path *p, int64_t dirfd, uint64_t at)
{
    if (!mac_get_str(p->guest, at, sizeof p->guest))
        return E_FAULT;
    p->dir = mac_host_dir(dirfd);
    if (p->dir == -1 && p->guest[0] != '/')
        return E_BADF;
    if (p->dir == -1)
        p->dir = MH_CWD;
#if defined(_WIN32)
    mac_fd *f = mac_fd_of((uint64_t)dirfd);
    if (p->dir != MH_CWD && f && p->guest[0] != '/') {
        char joined[D_PATH_MAX_D];
        if (snprintf(joined, sizeof joined, "%s/%s", f->path, p->guest) >= (int)sizeof joined)
            return E_NAMETOOLONG;
        memcpy(p->guest, joined, sizeof joined);
        p->dir = MH_CWD;
    }
#endif
    p->host = mac_host_path(p->guest, p->buf, sizeof p->buf);
    return 0;
}

static int walk(int dir, const char *path, bool noany, bool beneath, bool follow_last)
{
    if (!noany && !beneath)
        return 0;
    if (beneath && path[0] == '/')
        return E_NOTCAPABLE;
    char rest[2 * D_PATH_MAX_D], done[D_PATH_MAX_D] = "", cand[D_PATH_MAX_D + 260], link[D_PATH_MAX_D];
    if (snprintf(rest, sizeof rest, "%s", path) >= (int)sizeof rest)
        return E_NAMETOOLONG;
    int depth = 0, links = 0;
    size_t at = 0;
    while (rest[at]) {
        while (rest[at] == '/')
            at++;
        if (!rest[at])
            break;
        size_t end = at;
        while (rest[end] && rest[end] != '/')
            end++;
        size_t more = end;
        while (rest[more] == '/')
            more++;
        bool last = rest[more] == 0;
        char c[256];
        size_t n = end - at;
        if (n >= sizeof c)
            return E_NAMETOOLONG;
        memcpy(c, rest + at, n);
        c[n] = 0;
        at = end;
        if (strcmp(c, ".") == 0)
            continue;
        snprintf(cand, sizeof cand, "%s%s%s", done, done[0] ? "/" : "", c);
        if (strcmp(c, "..") == 0) {
            if (beneath && depth == 0)
                return E_NOTCAPABLE;
            depth--;
            snprintf(done, sizeof done, "%s", cand);
            continue;
        }
        mh_file st;
        if (mh_stat(dir, cand, true, &st) != 0)
            return 0;
        if ((st.mode & 0170000) == 0120000 && (!last || follow_last)) {
            if (noany || ++links > LINK_LIMIT)
                return E_LOOP;
            int64_t k = mh_readlink(dir, cand, link, sizeof link - 1);
            if (k < 0)
                return 0;
            link[k] = 0;
            if (link[0] == '/')
                return E_NOTCAPABLE;
            char next[2 * D_PATH_MAX_D];
            if (snprintf(next, sizeof next, "%s/%s", link, rest + at) >= (int)sizeof next)
                return E_NAMETOOLONG;
            memcpy(rest, next, sizeof rest);
            at = 0;
            continue;
        }
        snprintf(done, sizeof done, "%s", cand);
        depth++;
    }
    return 0;
}

static int at_walk(const at_path *p, uint64_t flags, bool follow_last)
{
    bool any = (flags & D_AT_SYMLINK_NOFOLLOW_ANY) != 0;
    return walk(p->dir, p->host, any, (flags & D_AT_RESOLVE_BENEATH) != 0, follow_last && !any);
}

static bool no_follow(uint64_t flags) { return (flags & (D_AT_SYMLINK_NOFOLLOW | D_AT_SYMLINK_NOFOLLOW_ANY)) != 0; }

static int rc_of(int64_t rc) { return rc < 0 ? (int)-rc : 0; }

static int beyond(uint64_t flags, uint64_t known) { return flags & ~known ? E_INVAL : 0; }

static int put_stat32(uint64_t at, const mh_file *st)
{
    uint8_t s[120];
    memset(s, 0, sizeof s);
    uint32_t dev = (uint32_t)st->dev, ino = (uint32_t)st->ino, rdev = (uint32_t)st->rdev;
    uint16_t mode = (uint16_t)st->mode, nlink = (uint16_t)st->nlink;
    int32_t blksize = (int32_t)st->blksize;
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
    return mac_copyout(at, s, sizeof s) ? 0 : E_FAULT;
}

static int fstatat32(const uint64_t a[8])
{
    int err = beyond(a[3], D_AT_SYMLINK_NOFOLLOW | D_AT_SYMLINK_NOFOLLOW_ANY | D_AT_RESOLVE_BENEATH);
    at_path p;
    if (err || (err = take_path(&p, (int64_t)a[0], a[1])) != 0 || (err = at_walk(&p, a[3], !(a[3] & D_AT_SYMLINK_NOFOLLOW))) != 0)
        return err;
    mh_file st;
    int64_t rc = mh_stat(p.dir, p.host, no_follow(a[3]), &st);
    if (rc != 0)
        return rc_of(rc);
    if (p.host != p.guest && strcmp(p.guest, MAC_CACHE_GUEST_PATH) == 0) {
        st.dev = MAC_CACHE_FSID;
        st.ino = MAC_CACHE_INODE;
    }
    return put_stat32(a[2], &st);
}

static int vector_io(const uint64_t a[8], bool write, uint64_t r[2])
{
    int64_t off = (int64_t)a[3];
    if ((int64_t)a[2] <= 0 || a[2] > D_UIO_MAXIOV)
        return E_INVAL;
    mac_fd *f = mac_fd_of(a[0]);
    if (!f)
        return E_BADF;
    if (off < 0)
        return E_INVAL;
    if (write && f->host < 0)
        return E_BADF;
    uint64_t done = 0;
    for (uint64_t i = 0; i < a[2]; i++) {
        uint64_t v[2];
        if (!mac_copyin(v, a[1] + i * 16, 16))
            return E_FAULT;
        if (!v[1])
            continue;
        if ((int64_t)v[1] < 0 || !mac_user_span(v[0], v[1], write ? RL_VM_R : RL_VM_W))
            return E_FAULT;
        uint64_t pos = (uint64_t)off + done;
        int64_t k;
        if (f->mem) {
            k = pos < f->size ? (int64_t)(f->size - pos) : 0;
            if ((uint64_t)k > v[1])
                k = (int64_t)v[1];
            if (k)
                memcpy(mac_host(v[0]), f->mem + pos, (size_t)k);
        } else {
            k = write ? mh_pwrite(f->host, mac_host(v[0]), v[1], pos) : mh_pread(f->host, mac_host(v[0]), v[1], pos);
        }
        if (k < 0) {
            if (done)
                break;
            return rc_of(k);
        }
        done += (uint64_t)k;
        if ((uint64_t)k < v[1])
            break;
    }
    r[0] = done;
    return 0;
}

static int two_paths(at_path *from, at_path *to, const uint64_t a[8])
{
    int err = take_path(from, (int64_t)a[0], a[1]);
    return err ? err : take_path(to, (int64_t)a[2], a[3]);
}

int mac_sys_b_at(uint32_t nr, const uint64_t a[8], uint64_t r[2])
{
    at_path p, q;
    int err;
    r[0] = 0;
    /// coverage:region macos/bsd-syscalls
    switch (nr) {
    case 465:
        if ((err = two_paths(&p, &q, a)) != 0)
            return err;
        return rc_of(mh_rename(p.dir, p.host, q.dir, q.host, 0));
    case 488: {
        uint64_t fl = a[4];
        if ((fl & D_RENAME_SWAP) && (fl & D_RENAME_EXCL))
            return E_INVAL;
        err = beyond(fl, D_RENAME_SECLUDE | D_RENAME_SWAP | D_RENAME_EXCL | D_RENAME_NOFOLLOW_ANY | D_RENAME_RESOLVE_BENEATH);
        if (err || (err = two_paths(&p, &q, a)) != 0)
            return err;
        bool any = (fl & D_RENAME_NOFOLLOW_ANY) != 0, under = (fl & D_RENAME_RESOLVE_BENEATH) != 0;
        if ((err = walk(p.dir, p.host, any, under, false)) != 0 || (err = walk(q.dir, q.host, any, under, false)) != 0)
            return err;
        return rc_of(mh_rename(p.dir, p.host, q.dir, q.host, (uint32_t)(fl & (D_RENAME_SWAP | D_RENAME_EXCL))));
    }
    case 467:
        err = beyond(a[3], D_AT_SYMLINK_NOFOLLOW | D_AT_SYMLINK_NOFOLLOW_ANY | D_AT_RESOLVE_BENEATH);
        if (err || (err = take_path(&p, (int64_t)a[0], a[1])) != 0 || (err = at_walk(&p, a[3], !(a[3] & D_AT_SYMLINK_NOFOLLOW))) != 0)
            return err;
        return rc_of(mh_chmod(p.dir, p.host, (uint32_t)a[2], no_follow(a[3])));
    case 468:
        err = beyond(a[4], D_AT_SYMLINK_NOFOLLOW | D_AT_SYMLINK_NOFOLLOW_ANY | D_AT_RESOLVE_BENEATH);
        if (err || (err = take_path(&p, (int64_t)a[0], a[1])) != 0 || (err = at_walk(&p, a[4], !(a[4] & D_AT_SYMLINK_NOFOLLOW))) != 0)
            return err;
        return rc_of(mh_chown(p.dir, p.host, (uint32_t)a[2], (uint32_t)a[3], no_follow(a[4])));
    case 364:
        if ((err = take_path(&p, D_AT_FDCWD, a[0])) != 0)
            return err;
        return rc_of(mh_chown(p.dir, p.host, (uint32_t)a[1], (uint32_t)a[2], true));
    case 469:
        return fstatat32(a);
    case 471:
        err = beyond(a[4], D_AT_SYMLINK_FOLLOW | D_AT_SYMLINK_NOFOLLOW_ANY | D_AT_RESOLVE_BENEATH);
        if (err || (err = two_paths(&p, &q, a)) != 0 || (err = at_walk(&p, a[4], (a[4] & D_AT_SYMLINK_FOLLOW) != 0)) != 0 ||
            (err = at_walk(&q, a[4], false)) != 0)
            return err;
        return rc_of(mh_link(p.dir, p.host, q.dir, q.host, (a[4] & D_AT_SYMLINK_FOLLOW) != 0));
    case 472:
        err = beyond(a[2], D_AT_REMOVEDIR | D_AT_REMOVEDIR_DATALESS | D_AT_SYMLINK_NOFOLLOW_ANY | D_AT_RESOLVE_BENEATH);
        if (err || (err = take_path(&p, (int64_t)a[0], a[1])) != 0 || (err = at_walk(&p, a[2], false)) != 0)
            return err;
        return rc_of(mh_unlink(p.dir, p.host, (a[2] & (D_AT_REMOVEDIR | D_AT_REMOVEDIR_DATALESS)) != 0));
    case 473: {
        if ((err = take_path(&p, (int64_t)a[0], a[1])) != 0)
            return err;
        char link[D_PATH_MAX_D];
        int64_t k = mh_readlink(p.dir, p.host, link, sizeof link);
        if (k < 0)
            return rc_of(k);
        uint64_t n = (uint64_t)k < a[3] ? (uint64_t)k : a[3];
        if (n && !mac_copyout(a[2], link, n))
            return E_FAULT;
        r[0] = n;
        return 0;
    }
    case 474: {
        char target[D_PATH_MAX_D];
        if (!mac_get_str(target, a[0], sizeof target))
            return E_FAULT;
        if ((err = take_path(&p, (int64_t)a[1], a[2])) != 0)
            return err;
        return rc_of(mh_symlink(target, p.dir, p.host));
    }
    case 475:
        if ((err = take_path(&p, (int64_t)a[0], a[1])) != 0)
            return err;
        return rc_of(mh_mkdir(p.dir, p.host, (uint32_t)a[2]));
    case 553:
        if ((err = take_path(&p, (int64_t)a[0], a[1])) != 0)
            return err;
        return rc_of(mh_mknod(p.dir, p.host, 0010000u | ((uint32_t)a[2] & 07777), 0));
    case 554: {
        if ((err = take_path(&p, (int64_t)a[0], a[1])) != 0)
            return err;
        mh_identity id;
        if ((a[2] & 0170000) != 0010000 && (mh_ids(&id) != 0 || id.euid != 0))
            return E_PERM;
        return rc_of(mh_mknod(p.dir, p.host, (uint32_t)a[2], (uint32_t)a[3]));
    }
    case 540:
    case 542:
        return vector_io(a, false, r);
    case 541:
    case 543:
        return vector_io(a, true, r);
    default:
        return 78;
    }
    /// coverage:end
}
