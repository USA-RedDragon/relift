/**
 * @file fs.c
 * @brief getfsstat64, fstatfs64, getattrlist, fgetattrlist, getattrlistbulk and getdirentries64. On a Mac host they
 * are the host's own calls (mhost.h's mh_native_*), on other hosts records in the Mac's layouts (struct statfs with
 * 64-bit inodes, 2168 bytes; getattrlist's packed attribute buffers; getdirentries64's entries) built from relift's
 * view of the guest's files: the guest reaches the host's files at their own paths and the shared cache at its Preboot
 * path (mac_host_path), so the volumes it can see are the host's mounts and that one, never the Mac's own mount table.
 * The Mac's answers are the format reference (runtime/tools/macos/sccap-hello.txt, fga.txt, dircap.txt, bulkcap.txt;
 * tests/test_macos.c).
 */
#include "mac_priv.h"
#include "mhost.h"
#include "mhost_a.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    STATFS_SIZE = 2168,
    APFS_TYPENUM = 0x1a,
    ATTR_BIT_MAP_COUNT = 5,
    ATTR_CMN_NAME = 0x1,
    ATTR_CMN_DEVID = 0x2,
    ATTR_CMN_FSID = 0x4,
    ATTR_CMN_OBJTYPE = 0x8,
    ATTR_CMN_FULLPATH = 0x08000000,
    ATTR_VOL_INFO = 0x80000000u,
    ATTR_VOL_CAPABILITIES = 0x20000,
    ATTR_VOL_UUID = 0x40000,
    ATTR_VOL_MOUNTFLAGS = 0x4000,
    FSOPT_NOFOLLOW = 0x1,
    FSOPT_REPORT_FULLSIZE = 0x4,
    VREG = 1,
    VDIR = 2,
    VLNK = 5,
    VOL_CAP_FMT = 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x40 | 0x100 | 0x200 | 0x400 | 0x800 | 0x20000,
    VOL_CAP_INT = 0x2,
    VOL_CAP_FMT_VALID = 0x07ffffff,
    VOL_CAP_INT_VALID = 0x01ffffff,
    MAC_EINVAL = 22,
    MAC_EFAULT = 14,
    MAC_ERANGE = 34,
    MAC_EBADF = 9,
    MAC_ENOTDIR = 20,
    MAC_ENOMEM = 12,
    S_TYPE = 0170000,
    S_DIR = 0040000,
    S_LNK = 0120000,
    S_BLK = 0060000,
    S_CHR = 0020000,
    S_SOCK = 0140000,
    S_FIFO = 0010000,
    MAX_VOLUMES = 256,
};

/** @brief The cache's Preboot volume: the numbers of the volume holding relift's copy, with the fsid the layer's stat
 * answers for the cache (MAC_CACHE_FSID). */
static bool preboot(mh_volume *c)
{
    if (!mac.prog || !mac.prog->cache_path || mh_volume_at(mac.prog->cache_path, c) != 0)
        return false;
    snprintf(c->on, sizeof c->on, "%s", "/System/Volumes/Preboot");
    snprintf(c->from, sizeof c->from, "%s", "relift");
    snprintf(c->type, sizeof c->type, "%s", "apfs");
    c->subtype = 1;
    c->flags = MH_MNT_RDONLY | MH_MNT_LOCAL | MH_MNT_DONTBROWSE;
    c->fsid0 = (uint32_t)MAC_CACHE_FSID;
    c->fsid1 = APFS_TYPENUM;
    return true;
}

/** @brief The volumes the guest can see: the host's, then the cache's Preboot volume. How many, or a negative errno. */
static int64_t volumes(mh_volume *v, size_t max)
{
    int64_t n = mh_volumes(v, max - 1);
    if (n >= 0 && preboot(&v[n]))
        n++;
    return n;
}

static void statfs_record(const mh_volume *x, uint8_t out[STATFS_SIZE])
{
    memset(out, 0, STATFS_SIZE);
    uint32_t bsize = x->bsize;
    int32_t iosize = (int32_t)x->bsize;
    uint64_t q[5] = { x->blocks, x->bfree, x->bavail, x->files, x->ffree };
    uint32_t w[6] = { x->fsid0, x->fsid1, 0, x->fsid1, x->flags, x->subtype };
    memcpy(out, &bsize, 4);
    memcpy(out + 4, &iosize, 4);
    memcpy(out + 8, q, sizeof q);
    memcpy(out + 48, w, sizeof w);
    memcpy(out + 72, x->type, strnlen(x->type, 15));
    memcpy(out + 88, x->on, strnlen(x->on, 1023));
    memcpy(out + 1112, x->from, strnlen(x->from, 1023));
}

int mac_getfsstat(uint64_t buf, uint64_t size, uint64_t r[2])
{
    if (buf && !mac_user_span(buf, size, RL_VM_W))
        return MAC_EFAULT;
    int64_t got = mh_native_getfsstat(buf ? mac_host(buf) : NULL, buf ? size : 0);
    if (got != MH_NOT_NATIVE) {
        if (got < 0)
            return (int)-got;
        r[0] = (uint64_t)got;
        return 0;
    }
    mh_volume *v = calloc(MAX_VOLUMES, sizeof *v);
    if (!v)
        return MAC_ENOMEM;
    int64_t n = volumes(v, MAX_VOLUMES);
    if (n < 0) {
        free(v);
        return (int)-n;
    }
    if (!buf) {
        free(v);
        r[0] = (uint64_t)n;
        return 0;
    }
    uint64_t k = size / STATFS_SIZE < (uint64_t)n ? size / STATFS_SIZE : (uint64_t)n;
    uint8_t rec[STATFS_SIZE];
    for (uint64_t i = 0; i < k; i++) {
        statfs_record(&v[i], rec);
        memcpy(mac_host(buf + i * STATFS_SIZE), rec, STATFS_SIZE);
    }
    free(v);
    r[0] = k;
    return 0;
}

/** @brief Appends n bytes to the attribute buffer b at *at, 4-byte aligned, as getattrlist packs them. */
static void pack(uint8_t *b, size_t cap, size_t *at, const void *p, size_t n)
{
    if (*at + n <= cap)
        memcpy(b + *at, p, n);
    *at += (n + 3) & ~(size_t)3;
}

/** @brief The volume holding host path host as the guest sees it: the cache's Preboot volume for the cache. */
static int64_t volume_of(const char *host, bool cache, mh_volume *out)
{
    if (cache)
        return preboot(out) ? 0 : -2;
    return mh_volume_at(host, out);
}

/** @brief Answers an attribute list (the 24-byte struct attrlist at al_at) for the object at host path host, named path
 * to the guest, into size bytes at buf. */
static int attr_reply(const char *path, const char *host, uint64_t al_at, uint64_t buf, uint64_t size, uint64_t opts,
                      uint64_t r[2])
{
    uint8_t al[24];
    if (!mac_copyin(al, al_at, sizeof al))
        return MAC_EFAULT;
    uint16_t count;
    uint32_t cmn, vol, dir, file, fork;
    memcpy(&count, al, 2);
    memcpy(&cmn, al + 4, 4);
    memcpy(&vol, al + 8, 4);
    memcpy(&dir, al + 12, 4);
    memcpy(&file, al + 16, 4);
    memcpy(&fork, al + 20, 4);
    const uint32_t cmn_ok = ATTR_CMN_DEVID | ATTR_CMN_FSID | ATTR_CMN_OBJTYPE | ATTR_CMN_FULLPATH;
    const uint32_t vol_ok = ATTR_VOL_INFO | ATTR_VOL_MOUNTFLAGS | ATTR_VOL_CAPABILITIES | ATTR_VOL_UUID;
    if (count != ATTR_BIT_MAP_COUNT)
        return MAC_EINVAL;
    if ((cmn & ~cmn_ok) || (vol & ~vol_ok) || dir || file || fork || (opts & ~(uint64_t)(FSOPT_NOFOLLOW | FSOPT_REPORT_FULLSIZE)) ||
        (vol && !(vol & ATTR_VOL_INFO))) {
        rl_report_unknown(0x4154545200000000ull ^ cmn ^ ((uint64_t)vol << 16) ^ file, "macos",
                          "getattrlist common 0x%x volume 0x%x dir 0x%x file 0x%x options 0x%llx is not answered (EINVAL)",
                          cmn, vol, dir, file, (unsigned long long)opts);
        return MAC_EINVAL;
    }
    mh_file st;
    int64_t rc = mh_stat(MH_CWD, host, (opts & FSOPT_NOFOLLOW) != 0, &st);
    if (rc != 0)
        return (int)-rc;
    bool cache = strcmp(path, MAC_CACHE_GUEST_PATH) == 0;
    mh_volume vol_rec;
    memset(&vol_rec, 0, sizeof vol_rec);
    if (((cmn & ATTR_CMN_FSID) || (vol & ATTR_VOL_MOUNTFLAGS)) && (rc = volume_of(host, cache, &vol_rec)) != 0)
        return (int)-rc;
    int32_t dev = cache ? (int32_t)MAC_CACHE_FSID : (int32_t)st.dev;
    uint32_t fsid[2] = { (uint32_t)dev, vol_rec.fsid1 };
    uint8_t b[4096];
    size_t at = 4;
    size_t ref_at = 0;
    char full[1024];
    if (cmn & ATTR_CMN_DEVID)
        pack(b, sizeof b, &at, &dev, 4);
    if (cmn & ATTR_CMN_FSID)
        pack(b, sizeof b, &at, fsid, 8);
    if (cmn & ATTR_CMN_OBJTYPE) {
        uint32_t t = (st.mode & S_TYPE) == S_DIR ? VDIR : (st.mode & S_TYPE) == S_LNK ? VLNK : VREG;
        pack(b, sizeof b, &at, &t, 4);
    }
    if (cmn & ATTR_CMN_FULLPATH) {
        if (cache)
            snprintf(full, sizeof full, "%s", path);
        else if ((rc = mh_realpath(host, full, sizeof full)) != 0)
            return (int)-rc;
        ref_at = at;
        at += 8;
    }
    if (vol & ATTR_VOL_MOUNTFLAGS) {
        pack(b, sizeof b, &at, &vol_rec.flags, 4);
    }
    if (vol & ATTR_VOL_CAPABILITIES) {
        uint32_t c[8] = { VOL_CAP_FMT, VOL_CAP_INT, 0, 0, VOL_CAP_FMT_VALID, VOL_CAP_INT_VALID, 0, 0 };
        pack(b, sizeof b, &at, c, sizeof c);
    }
    if (vol & ATTR_VOL_UUID) {
        uint8_t u[16];
        mh_volume_uuid(st.dev, u);
        pack(b, sizeof b, &at, u, 16);
    }
    if (cmn & ATTR_CMN_FULLPATH) {
        size_t n = strlen(full) + 1;
        int32_t off = (int32_t)(at - ref_at);
        uint32_t len = (uint32_t)n;
        memcpy(b + ref_at, &off, 4);
        memcpy(b + ref_at + 4, &len, 4);
        pack(b, sizeof b, &at, full, n);
    }
    if (at > sizeof b)
        return MAC_ERANGE;
    uint32_t total = (uint32_t)at;
    memcpy(b, &total, 4);
    uint64_t k = at < size ? at : size;
    if (k < 4)
        return MAC_ERANGE;
    if (!(opts & FSOPT_REPORT_FULLSIZE) && k < at) {
        uint32_t t = (uint32_t)k;
        memcpy(b, &t, 4);
    }
    if (!mac_user_span(buf, k, RL_VM_W))
        return MAC_EFAULT;
    memcpy(mac_host(buf), b, k);
    r[0] = 0;
    return 0;
}

int mac_getattrlist(const uint64_t a[8], uint64_t r[2])
{
    char path[1024], hp[1024];
    if (!mac_get_str(path, a[0], sizeof path))
        return MAC_EFAULT;
    const char *host = mac_host_path(path, hp, sizeof hp);
    if (host == path) {
        uint8_t al[24];
        if (!mac_copyin(al, a[1], sizeof al))
            return MAC_EFAULT;
        if (!mac_user_span(a[2], a[3], RL_VM_W))
            return MAC_EFAULT;
        int64_t got = mh_native_getattrlist(host, al, mac_host(a[2]), a[3], a[4]);
        if (got != MH_NOT_NATIVE) {
            r[0] = 0;
            return got < 0 ? (int)-got : 0;
        }
    }
    return attr_reply(path, host, a[1], a[2], a[3], a[4], r);
}

int mac_fgetattrlist(const uint64_t a[8], uint64_t r[2])
{
    uint64_t fd = a[0];
    if (fd >= MAC_FDS || !mac.fds[fd].used)
        return 9;
    const mac_fd *f = &mac.fds[fd];
    char hp[1024];
    if (f->mem)
        return attr_reply(f->path, mac.prog->exec_path, a[1], a[2], a[3], a[4], r);
    if (strcmp(f->path, MAC_CACHE_GUEST_PATH) != 0) {
        uint8_t al[24];
        if (!mac_copyin(al, a[1], sizeof al))
            return MAC_EFAULT;
        if (!mac_user_span(a[2], a[3], RL_VM_W))
            return MAC_EFAULT;
        int64_t got = mh_native_fgetattrlist(f->host, al, mac_host(a[2]), a[3], a[4]);
        if (got != MH_NOT_NATIVE) {
            r[0] = 0;
            return got < 0 ? (int)-got : 0;
        }
    }
    int64_t rc = mh_fd_path(f->host, hp, sizeof hp);
    if (rc != 0)
        return (int)-rc;
    return attr_reply(f->path, hp, a[1], a[2], a[3], a[4], r);
}

int mac_fstatfs(uint64_t fd, uint64_t buf)
{
    if (fd >= MAC_FDS || !mac.fds[fd].used)
        return MAC_EBADF;
    const mac_fd *f = &mac.fds[fd];
    if (!mac_user_span(buf, STATFS_SIZE, RL_VM_W))
        return MAC_EFAULT;
    bool cache = !strcmp(f->path, MAC_CACHE_GUEST_PATH);
    if (!cache && !f->mem) {
        int64_t got = mh_native_fstatfs(f->host, mac_host(buf));
        if (got != MH_NOT_NATIVE)
            return got < 0 ? (int)-got : 0;
    }
    char hp[1024];
    int64_t rc = 0;
    if (f->mem)
        snprintf(hp, sizeof hp, "%s", mac.prog->exec_path);
    else if (!cache)
        rc = mh_fd_path(f->host, hp, sizeof hp);
    mh_volume v;
    if (rc == 0)
        rc = volume_of(hp, cache, &v);
    if (rc != 0)
        return (int)-rc;
    uint8_t rec[STATFS_SIZE];
    statfs_record(&v, rec);
    memcpy(mac_host(buf), rec, STATFS_SIZE);
    return 0;
}

/**
 * @brief getdirentries64 (BSD 344) in the Mac's layout (runtime/tools/macos/dircap.c, dircap.txt): records of
 * d_ino, d_seekoff, d_reclen, d_namlen, d_type and the name with its NUL, each (25 + namlen + 7) & ~7 bytes; *basep the
 * position the read started at, 0x7fffffff once the end is reached; with a buffer of at least 1024 bytes its last 4
 * bytes hold 1 when this read reached the end (GETDIRENTRIES64_EOF) and are not used for records. The entries are the
 * host directory's, in its order, with the host's seek cookies.
 */
int mac_getdirentries64(uint64_t fd, uint64_t buf, uint64_t size, uint64_t basep, uint64_t r[2])
{
    if (fd >= MAC_FDS || !mac.fds[fd].used)
        return MAC_EBADF;
    int h = mac.fds[fd].host;
    if (h < 0)
        return MAC_ENOTDIR;
    bool flag = size >= 1024;
    uint64_t room = flag ? size - 4 : size;
    if ((basep && !mac_user_span(basep, 8, RL_VM_W)) || !mac_user_span(buf, size, RL_VM_W))
        return MAC_EFAULT;
    int64_t base = 0;
    int64_t got = mh_native_getdirentries(h, mac_host(buf), size, &base);
    if (got != MH_NOT_NATIVE) {
        if (got < 0)
            return (int)-got;
        if (basep && !mac_copyout(basep, &base, 8))
            return MAC_EFAULT;
        r[0] = (uint64_t)got;
        return 0;
    }
    int64_t start = mh_dir_tell(h);
    if (start < 0)
        return (int)-start;
    uint8_t *out = calloc(1, room ? room : 1);
    mh_dirent *in = calloc(64, sizeof *in);
    if (!out || !in) {
        free(out);
        free(in);
        return MAC_ENOMEM;
    }
    uint64_t used = 0;
    bool eof = false, full = false;
    int64_t resume = start;
    while (!full) {
        int64_t n = mh_dir_read(h, in, 64);
        if (n < 0) {
            free(out);
            free(in);
            return (int)-n;
        }
        if (n == 0) {
            eof = true;
            break;
        }
        for (int64_t i = 0; i < n; i++) {
            const mh_dirent *e = &in[i];
            uint16_t namlen = (uint16_t)strlen(e->name);
            uint16_t rec = (uint16_t)((25 + namlen + 7) & ~7);
            if (used + rec > room) {
                full = true;
                break;
            }
            uint8_t *d = out + used;
            uint64_t seek = (uint64_t)e->next;
            memcpy(d, &e->ino, 8);
            memcpy(d + 8, &seek, 8);
            memcpy(d + 16, &rec, 2);
            memcpy(d + 18, &namlen, 2);
            d[20] = e->type;
            memcpy(d + 21, e->name, namlen + 1u);
            used += rec;
            resume = e->next;
        }
    }
    free(in);
    if (full && used == 0) {
        free(out);
        return MAC_EINVAL;
    }
    mh_dir_seek(h, resume);
    base = eof && used == 0 ? 0x7fffffff : start;
    memcpy(mac_host(buf), out, used);
    free(out);
    if (flag) {
        uint32_t f = eof ? 1u : 0u;
        memcpy(mac_host(buf + size - 4), &f, 4);
    }
    if (basep && !mac_copyout(basep, &base, 8))
        return MAC_EFAULT;
    r[0] = used;
    return 0;
}

/**
 * @brief getattrlistbulk (BSD 461) for the attributes /bin/ls's fts asks (runtime/tools/macos/bulkcap.c on the M2,
 * bulkcap.txt): common RETURNED_ATTRS, NAME, DEVID, OBJTYPE, FILEID and file LINKCOUNT. Each entry is its length, the
 * returned attribute set, then the attributes in bit order, the file attributes only for an object that is not a
 * directory, the name last; padded to 8 bytes. "." and ".." are left out; the answer is how many entries, 0 at the end.
 * Any other attribute is not answered (ENOSYS) and named.
 */
int mac_getattrlistbulk(const uint64_t a[8], uint64_t r[2])
{
    enum { RETURNED = 0x80000000u, FILEID = 0x02000000u, LINKCOUNT = 0x1u };
    const uint32_t cmn_ok = RETURNED | FILEID | ATTR_CMN_OBJTYPE | ATTR_CMN_DEVID | ATTR_CMN_NAME;
    uint8_t al[24] = { 0 };
    if (!mac_copyin(al, a[1], sizeof al))
        return MAC_EFAULT;
    uint32_t w[5];
    memcpy(w, al + 4, sizeof w);
    uint64_t fd = a[0], buf = a[2], size = a[3], opts = a[4];
    if ((w[0] & ~cmn_ok) || w[1] || w[2] || (w[3] & ~LINKCOUNT) || w[4] || !(w[0] & RETURNED) ||
        (opts & ~(uint64_t)(FSOPT_NOFOLLOW | 0x8))) {
        rl_report_unknown(0x42554c4b00000000ull ^ w[0] ^ ((uint64_t)w[3] << 32), "macos",
                          "getattrlistbulk common 0x%x volume 0x%x dir 0x%x file 0x%x fork 0x%x options 0x%llx is not "
                          "answered (ENOSYS)",
                          w[0], w[1], w[2], w[3], w[4], (unsigned long long)opts);
        return 78;
    }
    if (fd >= MAC_FDS || !mac.fds[fd].used)
        return MAC_EBADF;
    int h = mac.fds[fd].host;
    if (h < 0)
        return MAC_ENOTDIR;
    if (!mac_user_span(buf, size, RL_VM_W))
        return MAC_EFAULT;
    int64_t native = mh_native_getattrlistbulk(h, al, mac_host(buf), size, opts);
    if (native != MH_NOT_NATIVE) {
        if (native < 0)
            return (int)-native;
        r[0] = (uint64_t)native;
        return 0;
    }
    uint8_t *out = calloc(1, size ? size : 1);
    mh_dirent *in = calloc(64, sizeof *in);
    if (!out || !in) {
        free(out);
        free(in);
        return MAC_ENOMEM;
    }
    uint64_t used = 0, count = 0;
    bool full = false;
    int64_t resume = mh_dir_tell(h);
    if (resume < 0) {
        free(out);
        free(in);
        return (int)-resume;
    }
    while (!full) {
        int64_t n = mh_dir_read(h, in, 64);
        if (n < 0) {
            free(out);
            free(in);
            return (int)-n;
        }
        if (n == 0)
            break;
        for (int64_t i = 0; i < n; i++) {
            const char *name = in[i].name;
            int64_t off = in[i].next;
            if (!strcmp(name, ".") || !strcmp(name, "..")) {
                resume = off;
                continue;
            }
            mh_file st;
            if (mh_stat(h, name, true, &st) != 0) {
                resume = off;
                continue;
            }
            uint32_t type = st.mode & S_TYPE;
            bool dir = type == S_DIR;
            uint32_t file = dir ? 0 : (w[3] & LINKCOUNT);
            uint32_t body = 24;
            body += (w[0] & ATTR_CMN_NAME) ? 8 : 0;
            body += (w[0] & ATTR_CMN_DEVID) ? 4 : 0;
            body += (w[0] & ATTR_CMN_OBJTYPE) ? 4 : 0;
            body += (w[0] & FILEID) ? 8 : 0;
            body += file ? 4 : 0;
            uint32_t namelen = (uint32_t)strlen(name) + 1;
            uint32_t total = (body + ((w[0] & ATTR_CMN_NAME) ? namelen : 0) + 7) & ~7u;
            if (used + total > size) {
                full = true;
                break;
            }
            uint8_t *e = out + used;
            uint32_t set[5] = { w[0], 0, 0, file, 0 };
            memcpy(e, &total, 4);
            memcpy(e + 4, set, sizeof set);
            uint32_t p = 24;
            uint32_t name_ref = 0;
            if (w[0] & ATTR_CMN_NAME) {
                name_ref = p;
                p += 8;
            }
            if (w[0] & ATTR_CMN_DEVID) {
                int32_t dev = (int32_t)st.dev;
                memcpy(e + p, &dev, 4);
                p += 4;
            }
            if (w[0] & ATTR_CMN_OBJTYPE) {
                uint32_t t = dir ? VDIR : type == S_LNK ? VLNK : type == S_BLK ? 3u : type == S_CHR ? 4u
                           : type == S_SOCK ? 6u : type == S_FIFO ? 7u : VREG;
                memcpy(e + p, &t, 4);
                p += 4;
            }
            if (w[0] & FILEID) {
                memcpy(e + p, &st.ino, 8);
                p += 8;
            }
            if (file) {
                memcpy(e + p, &st.nlink, 4);
                p += 4;
            }
            if (w[0] & ATTR_CMN_NAME) {
                int32_t rel = (int32_t)(p - name_ref);
                memcpy(e + name_ref, &rel, 4);
                memcpy(e + name_ref + 4, &namelen, 4);
                memcpy(e + p, name, namelen);
            }
            used += total;
            count++;
            resume = off;
        }
    }
    free(in);
    if (full && count == 0) {
        free(out);
        return MAC_ERANGE;
    }
    mh_dir_seek(h, resume);
    memcpy(mac_host(buf), out, used);
    free(out);
    r[0] = count;
    return 0;
}

int64_t mac_statfs64_all(uint8_t *out, uint64_t max)
{
    int64_t got = mh_native_getfsstat(NULL, 0);
    if (got != MH_NOT_NATIVE) {
        if (got < 0 || !max)
            return got;
        return mh_native_getfsstat(out, max * STATFS_SIZE);
    }
    mh_volume *v = calloc(MAX_VOLUMES, sizeof *v);
    if (!v)
        return -MAC_ENOMEM;
    int64_t n = volumes(v, MAX_VOLUMES);
    for (int64_t i = 0; i < n && (uint64_t)i < max; i++)
        statfs_record(&v[i], out + i * STATFS_SIZE);
    free(v);
    return n;
}

int mac_statfs64_of(const char *path, uint64_t fd, uint8_t out[STATFS_SIZE])
{
    char hp[1024], real[1024];
    bool cache;
    int64_t rc = 0;
    if (path) {
        cache = strcmp(path, MAC_CACHE_GUEST_PATH) == 0;
        const char *host = mac_host_path(path, hp, sizeof hp);
        if (!cache) {
            int64_t got = mh_native_statfs(host, out);
            if (got != MH_NOT_NATIVE)
                return got < 0 ? (int)-got : 0;
            mh_file st;
            rc = mh_stat(MH_CWD, host, false, &st);
            if (rc == 0)
                rc = mh_realpath(host, real, sizeof real);
        }
    } else {
        if (fd >= MAC_FDS || !mac.fds[fd].used)
            return MAC_EBADF;
        const mac_fd *f = &mac.fds[fd];
        cache = !strcmp(f->path, MAC_CACHE_GUEST_PATH);
        if (!cache && !f->mem) {
            if (f->host < 0)
                return MAC_EBADF;
            int64_t got = mh_native_fstatfs(f->host, out);
            if (got != MH_NOT_NATIVE)
                return got < 0 ? (int)-got : 0;
        }
        if (f->mem)
            snprintf(real, sizeof real, "%s", mac.prog->exec_path);
        else if (!cache)
            rc = mh_fd_path(f->host, real, sizeof real);
    }
    mh_volume v;
    if (rc == 0)
        rc = volume_of(real, cache, &v);
    if (rc != 0)
        return (int)-rc;
    statfs_record(&v, out);
    return 0;
}
