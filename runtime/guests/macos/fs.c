/**
 * @file fs.c
 * @brief getfsstat64 and getattrlist from relift's own view of the guest's files, in the Mac's record layouts (struct
 * statfs with 64-bit inodes, 2168 bytes; getattrlist's packed attribute buffer). The guest reaches the host's files at
 * their own paths and the shared cache at its Preboot path (mac_host_path), so the volumes it can see are the host's
 * mounts and that one: those are the records, never the Mac's own mount table. The Mac's answers for hello are the
 * format reference (runtime/tools/macos/sccap-hello.txt, tests/test_macos.c).
 */
#include "mac_priv.h"

#include <dirent.h>
#include <sys/syscall.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>

enum {
    STATFS_SIZE = 2168,
    MNT_RDONLY = 0x1,
    MNT_NOEXEC = 0x4,
    MNT_NOSUID = 0x8,
    MNT_NODEV = 0x10,
    MNT_LOCAL = 0x1000,
    MNT_ROOTFS = 0x4000,
    MNT_DONTBROWSE = 0x100000,
    MNT_NOATIME = 0x10000000,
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
};

/** @brief One volume the guest can see. */
typedef struct volume {
    char on[1024];
    char from[1024];
    char type[16];
    uint32_t flags;
    int32_t fsid0;
    uint32_t fsid1;
    uint32_t subtype;
    struct statfs st;
} volume;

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

static uint32_t mount_flags(const char *opts, const char *on, const char *from)
{
    uint32_t f = 0;
    char o[512];
    snprintf(o, sizeof o, "%s", opts);
    for (char *t = strtok(o, ","); t; t = strtok(NULL, ",")) {
        if (!strcmp(t, "ro"))
            f |= MNT_RDONLY;
        else if (!strcmp(t, "nosuid"))
            f |= MNT_NOSUID;
        else if (!strcmp(t, "nodev"))
            f |= MNT_NODEV;
        else if (!strcmp(t, "noexec"))
            f |= MNT_NOEXEC;
        else if (!strcmp(t, "noatime"))
            f |= MNT_NOATIME;
    }
    if (from[0] == '/')
        f |= MNT_LOCAL;
    if (!strcmp(on, "/"))
        f |= MNT_ROOTFS;
    return f;
}

/** @brief The volumes the guest can see: the host's mounts (/proc/self/mountinfo), then the cache's Preboot volume
 * with the fsid the layer's stat answers for the cache (MAC_CACHE_FSID). Returns how many, at most max. */
static size_t volumes(volume *v, size_t max)
{
    size_t n = 0;
    FILE *f = fopen("/proc/self/mountinfo", "r");
    char line[4096];
    while (f && n + 1 < max && fgets(line, sizeof line, f)) {
        char on[1024], opts[512], type[64], from[1024];
        char *dash = strstr(line, " - ");
        if (!dash || sscanf(line, "%*s %*s %*s %*s %1023s %511s", on, opts) != 2 ||
            sscanf(dash + 3, "%63s %1023s", type, from) != 2)
            continue;
        unescape(on);
        unescape(from);
        volume *x = &v[n];
        memset(x, 0, sizeof *x);
        struct stat st;
        if (statfs(on, &x->st) != 0 || stat(on, &st) != 0)
            continue;
        snprintf(x->on, sizeof x->on, "%s", on);
        snprintf(x->from, sizeof x->from, "%s", from);
        snprintf(x->type, sizeof x->type, "%s", type);
        x->flags = mount_flags(opts, on, from);
        x->fsid0 = (int32_t)st.st_dev;
        x->fsid1 = (uint32_t)x->st.f_type;
        n++;
    }
    if (f)
        fclose(f);
    volume *c = &v[n];
    memset(c, 0, sizeof *c);
    if (mac.prog && mac.prog->cache_path && statfs(mac.prog->cache_path, &c->st) == 0) {
        snprintf(c->on, sizeof c->on, "%s", "/System/Volumes/Preboot");
        snprintf(c->from, sizeof c->from, "%s", "relift");
        snprintf(c->type, sizeof c->type, "%s", "apfs");
        c->subtype = 1;
        c->flags = MNT_RDONLY | MNT_LOCAL | MNT_DONTBROWSE;
        c->fsid0 = (int32_t)MAC_CACHE_FSID;
        c->fsid1 = APFS_TYPENUM;
        n++;
    }
    return n;
}

static void statfs_record(const volume *x, uint8_t out[STATFS_SIZE])
{
    memset(out, 0, STATFS_SIZE);
    uint32_t bsize = (uint32_t)x->st.f_bsize;
    int32_t iosize = (int32_t)x->st.f_bsize;
    uint64_t q[5] = { x->st.f_blocks, x->st.f_bfree, x->st.f_bavail, x->st.f_files, x->st.f_ffree };
    uint32_t w[6] = { (uint32_t)x->fsid0, x->fsid1, 0, x->fsid1, x->flags, x->subtype };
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
    enum { MAX_VOLUMES = 256 };
    volume *v = calloc(MAX_VOLUMES, sizeof *v);
    if (!v)
        return 12;
    size_t n = volumes(v, MAX_VOLUMES);
    if (!buf) {
        free(v);
        r[0] = n;
        return 0;
    }
    size_t k = size / STATFS_SIZE < n ? size / STATFS_SIZE : n;
    uint8_t rec[STATFS_SIZE];
    for (size_t i = 0; i < k; i++) {
        if (!rl_vm_contains(&mac.vm, buf + i * STATFS_SIZE, STATFS_SIZE)) {
            free(v);
            return MAC_EFAULT;
        }
        statfs_record(&v[i], rec);
        rl_vm_kernel_write(&mac.vm, buf + i * STATFS_SIZE, rec, STATFS_SIZE);
    }
    free(v);
    r[0] = k;
    return 0;
}

/** @brief The UUID of the block device behind st_dev, from /dev/disk/by-uuid; all zero when it has none. */
static void volume_uuid(dev_t dev, uint8_t out[16])
{
    memset(out, 0, 16);
    DIR *d = opendir("/dev/disk/by-uuid");
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d))) {
        char p[512];
        struct stat st;
        snprintf(p, sizeof p, "/dev/disk/by-uuid/%s", e->d_name);
        if (e->d_name[0] == '.' || stat(p, &st) != 0 || st.st_rdev != dev)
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
}

/** @brief Appends n bytes to the attribute buffer b at *at, 4-byte aligned, as getattrlist packs them. */
static void pack(uint8_t *b, size_t cap, size_t *at, const void *p, size_t n)
{
    if (*at + n <= cap)
        memcpy(b + *at, p, n);
    *at += (n + 3) & ~(size_t)3;
}

/** @brief The mount flags of the volume holding host path host: the longest mount point that prefixes it. */
static uint32_t volume_flags(const char *host, bool cache)
{
    if (cache)
        return MNT_RDONLY | MNT_LOCAL | MNT_DONTBROWSE;
    char real[PATH_MAX];
    if (!realpath(host, real))
        return 0;
    enum { MAX_VOLUMES = 256 };
    volume *v = calloc(MAX_VOLUMES, sizeof *v);
    if (!v)
        return 0;
    size_t n = volumes(v, MAX_VOLUMES), best = 0;
    uint32_t f = 0;
    for (size_t i = 0; i < n; i++) {
        size_t k = strlen(v[i].on);
        bool under = !strncmp(real, v[i].on, k) && (real[k] == '/' || real[k] == 0 || !strcmp(v[i].on, "/"));
        if (under && k >= best) {
            best = k;
            f = v[i].flags;
        }
    }
    free(v);
    return f;
}

/** @brief Answers an attribute list (the 24-byte struct attrlist at al_at) for the object at host path host, named path
 * to the guest, into size bytes at buf. */
static int attr_reply(const char *path, const char *host, uint64_t al_at, uint64_t buf, uint64_t size, uint64_t opts,
                      uint64_t r[2])
{
    uint8_t al[24];
    rl_vm_kernel_read(&mac.vm, al, al_at, sizeof al);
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
    struct stat st;
    int rc = (opts & FSOPT_NOFOLLOW) ? lstat(host, &st) : stat(host, &st);
    if (rc != 0)
        return mac_errno(errno);
    bool cache = strcmp(path, MAC_CACHE_GUEST_PATH) == 0;
    int32_t dev = cache ? (int32_t)MAC_CACHE_FSID : (int32_t)st.st_dev;
    struct statfs sf;
    if (statfs(host, &sf) != 0)
        return mac_errno(errno);
    uint32_t fsid[2] = { (uint32_t)dev, cache ? APFS_TYPENUM : (uint32_t)sf.f_type };
    uint8_t b[4096];
    size_t at = 4;
    size_t ref_at = 0;
    char full[PATH_MAX];
    if (cmn & ATTR_CMN_DEVID)
        pack(b, sizeof b, &at, &dev, 4);
    if (cmn & ATTR_CMN_FSID)
        pack(b, sizeof b, &at, fsid, 8);
    if (cmn & ATTR_CMN_OBJTYPE) {
        uint32_t t = S_ISDIR(st.st_mode) ? VDIR : S_ISLNK(st.st_mode) ? VLNK : VREG;
        pack(b, sizeof b, &at, &t, 4);
    }
    if (cmn & ATTR_CMN_FULLPATH) {
        if (cache)
            snprintf(full, sizeof full, "%s", path);
        else if (!realpath(host, full))
            return mac_errno(errno);
        ref_at = at;
        at += 8;
    }
    if (vol & ATTR_VOL_MOUNTFLAGS) {
        uint32_t f = volume_flags(host, cache);
        pack(b, sizeof b, &at, &f, 4);
    }
    if (vol & ATTR_VOL_CAPABILITIES) {
        uint32_t c[8] = { VOL_CAP_FMT, VOL_CAP_INT, 0, 0, VOL_CAP_FMT_VALID, VOL_CAP_INT_VALID, 0, 0 };
        pack(b, sizeof b, &at, c, sizeof c);
    }
    if (vol & ATTR_VOL_UUID) {
        uint8_t u[16];
        volume_uuid(st.st_dev, u);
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
    if (!rl_vm_contains(&mac.vm, buf, k))
        return MAC_EFAULT;
    rl_vm_kernel_write(&mac.vm, buf, b, k);
    r[0] = 0;
    return 0;
}

int mac_getattrlist(const uint64_t a[8], uint64_t r[2])
{
    char path[1024], hp[1024];
    if (!mac_get_str(path, a[0], sizeof path))
        return MAC_EFAULT;
    return attr_reply(path, mac_host_path(path, hp, sizeof hp), a[1], a[2], a[3], a[4], r);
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
    char link[64];
    snprintf(link, sizeof link, "/proc/self/fd/%d", f->host);
    ssize_t n = readlink(link, hp, sizeof hp - 1);
    if (n < 0)
        return mac_errno(errno);
    hp[n] = 0;
    return attr_reply(f->path, hp, a[1], a[2], a[3], a[4], r);
}

/** @brief The volume holding host path host (the longest mount point that prefixes its real path), or the cache's
 * Preboot volume; false when none does. */
static bool volume_of(const char *host, bool cache, volume *out)
{
    enum { MAX_VOLUMES = 256 };
    volume *v = calloc(MAX_VOLUMES, sizeof *v);
    if (!v)
        return false;
    size_t n = volumes(v, MAX_VOLUMES), best = 0;
    bool found = false;
    char real[PATH_MAX];
    if (!cache && !realpath(host, real)) {
        free(v);
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        bool preboot = !strcmp(v[i].on, "/System/Volumes/Preboot") && !strcmp(v[i].from, "relift");
        if (cache) {
            if (preboot) {
                *out = v[i];
                found = true;
            }
            continue;
        }
        size_t k = strlen(v[i].on);
        bool under = !preboot && !strncmp(real, v[i].on, k) && (real[k] == '/' || real[k] == 0 || !strcmp(v[i].on, "/"));
        if (under && k >= best) {
            best = k;
            *out = v[i];
            found = true;
        }
    }
    free(v);
    return found;
}

/** @brief The host path behind guest descriptor fd, and whether it is the shared cache. */
static bool fd_host_path(uint64_t fd, char *hp, size_t n, bool *cache)
{
    if (fd >= MAC_FDS || !mac.fds[fd].used)
        return false;
    const mac_fd *f = &mac.fds[fd];
    *cache = !strcmp(f->path, MAC_CACHE_GUEST_PATH);
    if (f->mem) {
        snprintf(hp, n, "%s", mac.prog->exec_path);
        return true;
    }
    char link[64];
    snprintf(link, sizeof link, "/proc/self/fd/%d", f->host);
    ssize_t k = readlink(link, hp, n - 1);
    if (k < 0)
        return false;
    hp[k] = 0;
    return true;
}

int mac_fstatfs(uint64_t fd, uint64_t buf)
{
    char hp[PATH_MAX];
    bool cache = false;
    if (!fd_host_path(fd, hp, sizeof hp, &cache))
        return 9;
    volume v;
    if (!volume_of(hp, cache, &v))
        return 2;
    uint8_t rec[STATFS_SIZE];
    statfs_record(&v, rec);
    if (!rl_vm_contains(&mac.vm, buf, STATFS_SIZE))
        return MAC_EFAULT;
    rl_vm_kernel_write(&mac.vm, buf, rec, STATFS_SIZE);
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
        return 9;
    int h = mac.fds[fd].host;
    if (h < 0)
        return 20;
    bool flag = size >= 1024;
    uint64_t room = flag ? size - 4 : size;
    if (room > (1u << 20) || !rl_vm_contains(&mac.vm, buf, size))
        return MAC_EFAULT;
    off_t start = lseek(h, 0, SEEK_CUR);
    if (start < 0)
        return mac_errno(errno);
    uint8_t *out = calloc(1, room ? room : 1);
    uint8_t in[32768];
    if (!out)
        return 12;
    uint64_t used = 0;
    bool eof = false, full = false;
    off_t resume = start;
    while (!full) {
        long n = syscall(SYS_getdents64, h, in, sizeof in);
        if (n < 0) {
            int e = errno;
            free(out);
            return mac_errno(e);
        }
        if (n == 0) {
            eof = true;
            break;
        }
        for (long at = 0; at < n;) {
            uint64_t ino;
            int64_t off;
            uint16_t len;
            memcpy(&ino, in + at, 8);
            memcpy(&off, in + at + 8, 8);
            memcpy(&len, in + at + 16, 2);
            uint8_t type = in[at + 18];
            const char *name = (const char *)in + at + 19;
            uint16_t namlen = (uint16_t)strlen(name);
            uint16_t rec = (uint16_t)((25 + namlen + 7) & ~7);
            if (used + rec > room) {
                full = true;
                break;
            }
            uint8_t *d = out + used;
            uint64_t seek = (uint64_t)off;
            memcpy(d, &ino, 8);
            memcpy(d + 8, &seek, 8);
            memcpy(d + 16, &rec, 2);
            memcpy(d + 18, &namlen, 2);
            d[20] = type;
            memcpy(d + 21, name, namlen + 1u);
            used += rec;
            resume = off;
            at += len;
        }
    }
    if (full && used == 0) {
        free(out);
        return MAC_EINVAL;
    }
    lseek(h, resume, SEEK_SET);
    int64_t base = eof && used == 0 ? 0x7fffffff : (int64_t)start;
    rl_vm_kernel_write(&mac.vm, buf, out, used);
    free(out);
    if (flag) {
        uint32_t f = eof ? 1u : 0u;
        rl_vm_kernel_write(&mac.vm, buf + size - 4, &f, 4);
    }
    if (basep)
        rl_vm_kernel_write(&mac.vm, basep, &base, 8);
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
    rl_vm_kernel_read(&mac.vm, al, a[1], sizeof al);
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
        return 9;
    int h = mac.fds[fd].host;
    if (h < 0)
        return 20;
    if (size > (1u << 20) || !rl_vm_contains(&mac.vm, buf, size))
        return MAC_EFAULT;
    uint8_t *out = calloc(1, size ? size : 1);
    if (!out)
        return 12;
    uint8_t in[32768];
    uint64_t used = 0, count = 0;
    bool full = false;
    off_t resume = lseek(h, 0, SEEK_CUR);
    while (!full) {
        long n = syscall(SYS_getdents64, h, in, sizeof in);
        if (n < 0) {
            int e = errno;
            free(out);
            return mac_errno(e);
        }
        if (n == 0)
            break;
        for (long at = 0; at < n;) {
            uint16_t len;
            int64_t off;
            memcpy(&off, in + at + 8, 8);
            memcpy(&len, in + at + 16, 2);
            const char *name = (const char *)in + at + 19;
            at += len;
            if (!strcmp(name, ".") || !strcmp(name, "..")) {
                resume = off;
                continue;
            }
            struct stat st;
            if (fstatat(h, name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
                resume = off;
                continue;
            }
            bool dir = S_ISDIR(st.st_mode);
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
                int32_t dev = (int32_t)st.st_dev;
                memcpy(e + p, &dev, 4);
                p += 4;
            }
            if (w[0] & ATTR_CMN_OBJTYPE) {
                uint32_t t = dir ? VDIR : S_ISLNK(st.st_mode) ? VLNK : S_ISBLK(st.st_mode) ? 3u : S_ISCHR(st.st_mode) ? 4u
                           : S_ISSOCK(st.st_mode) ? 6u : S_ISFIFO(st.st_mode) ? 7u : VREG;
                memcpy(e + p, &t, 4);
                p += 4;
            }
            if (w[0] & FILEID) {
                uint64_t ino = st.st_ino;
                memcpy(e + p, &ino, 8);
                p += 8;
            }
            if (file) {
                uint32_t links = (uint32_t)st.st_nlink;
                memcpy(e + p, &links, 4);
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
    if (full && count == 0) {
        free(out);
        return MAC_ERANGE;
    }
    lseek(h, resume, SEEK_SET);
    rl_vm_kernel_write(&mac.vm, buf, out, used);
    free(out);
    r[0] = count;
    return 0;
}
