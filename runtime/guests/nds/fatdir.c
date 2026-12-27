/**
 * @file fatdir.c
 * @brief A host folder as the disk of a DSi memory card: relift builds the volume's metadata (the MBR, the FAT boot
 * sectors, the FATs and the directories with long names) in memory when the folder is opened and reads file data
 * from the host files on demand after checking the seed CRC at open. The seed files are never changed. Flush publishes
 * dirty sectors in a new, immutable generation under .relift-sd or .relift-nand. A single directory rename publishes
 * both partitions. Unpublished staging directories are ignored; the next launch replays committed generations in
 * order over the same seed. Guest names, FAT chains and deletion records are data, never host operations. Keep the
 * seed unchanged; move the journal aside with the application stopped to reset to the original card. This protects
 * against process interruption, not media failure. Space grows with the number of sectors changed across flushes.
 *
 * The SD card is one FAT32 partition at sector 8192 with 32 KiB clusters, at least 4 GiB and twice the folder's data
 * plus 256 MiB. The eMMC is the NAND layout of a 240 MB console from GBATEK: the main partition (FAT16) at sector
 * 877h of 66F89h sectors from the subfolder main (or twln) and the photo partition (FAT12) at 6784Dh of 105B3h sectors
 * from photo (or twlp), with GBATEK's boot sector fields; the stage-2 area before the first partition reads zeros.
 * Every file and folder carries the date 2000-01-01 00:00; dates the program writes are not given back to the host.
 *
 * Fresh C from GBATEK ("DSi SD/MMC Partition Table", "DSi SD/MMC Filesystem (FAT)") and the FAT layout it gives.
 */
#include "nds_int.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "crc32.h"
#if defined(__wasi__)
rl_nds_blockdev *nds_fatdir_open(const char *path, bool nand, char *err, size_t errlen)
{
    (void)path;
    (void)nand;
    if (err && errlen)
        snprintf(err, errlen, "DSi folder storage requires a native host");
    return NULL;
}
#else
#if !defined(_WIN32)
#include <sys/statvfs.h>
#endif
#define FS_GUEST_PATH 1024u
#include "fs_host.h"

#ifndef O_BINARY
#define O_BINARY 0
#endif

enum { SEC = 512, DATE_2000 = 0x2821 };

static const char sd_store[] = ".relift-sd", nand_store[] = ".relift-nand";

/** @brief A file or folder of a partition: its path below the partition's folder, its size and its clusters. */
typedef struct fd_node {
    char *rel;
    bool dir;
    uint64_t size;
    uint32_t first, nclust;
    int parent;
    /** @brief A folder's children are the nodes [kid0, kid1); the names of its entries; its built directory bytes. */
    size_t kid0, kid1;
    uint8_t sfn[11];
    uint8_t ntcase;
    bool lfn;
    uint8_t *dirdata;
    uint32_t dirlen;
} fd_node;

/** @brief One FAT partition: geometry, boot sectors, the built FAT and the cluster owners (node + 1 and chain index). */
typedef struct fd_part {
    char *host;
    uint32_t lba, sectors;
    unsigned spc, reserved, nfats, rootent, type;
    uint32_t fatsec, clusters, rootsec, datasec;
    uint8_t boot[SEC], fsinfo[SEC];
    uint8_t *fat;
    fd_node *n;
    size_t nn;
    uint32_t *own, *pos;
    fs_handle root;
} fd_part;

typedef struct ov_ent {
    uint64_t lba;
    uint8_t *data;
    bool dirty;
} ov_ent;

typedef struct fatdir {
    rl_nds_blockdev b;
    fd_part p[2];
    unsigned np;
    uint8_t mbr[SEC];
    ov_ent *ov;
    size_t ovcap, ovn;
    bool changed;
    char *cpath;
    int cfd;
    fs_handle root, store;
    uint32_t seed_crc, generation, attempt;
} fatdir;

static void say(char *err, size_t errlen, const char *fmt, ...)
{
    if (!err || !errlen)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
}

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v);
    put16(p + 2, v >> 16);
}

static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }

static char *join(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    char *s = malloc(la + lb + 2);
    if (!s)
        return NULL;
    memcpy(s, a, la);
    size_t k = la;
    if (la && lb)
        s[k++] = '/';
    memcpy(s + k, b, lb + 1);
    return s;
}

static const char *base_name(const char *rel)
{
    const char *s = strrchr(rel, '/');
    return s ? s + 1 : rel;
}

static ov_ent *ov_find(fatdir *f, uint64_t lba)
{
    if (!f->ovcap)
        return NULL;
    size_t i = (size_t)(lba * 0x9E3779B97F4A7C15ull >> 20) & (f->ovcap - 1);
    while (f->ov[i].data) {
        if (f->ov[i].lba == lba)
            return &f->ov[i];
        i = (i + 1) & (f->ovcap - 1);
    }
    return NULL;
}

static int ov_put(fatdir *f, uint64_t lba, const uint8_t *data, bool dirty);

static int ov_grow(fatdir *f)
{
    size_t cap = f->ovcap ? f->ovcap * 2 : 1024;
    ov_ent *old = f->ov;
    size_t oldcap = f->ovcap;
    f->ov = calloc(cap, sizeof *f->ov);
    if (!f->ov) {
        f->ov = old;
        return -1;
    }
    f->ovcap = cap;
    f->ovn = 0;
    for (size_t i = 0; i < oldcap; i++)
        if (old[i].data) {
            size_t j = (size_t)(old[i].lba * 0x9E3779B97F4A7C15ull >> 20) & (cap - 1);
            while (f->ov[j].data)
                j = (j + 1) & (cap - 1);
            f->ov[j] = old[i];
            f->ovn++;
        }
    free(old);
    return 0;
}

static int ov_put(fatdir *f, uint64_t lba, const uint8_t *data, bool dirty)
{
    ov_ent *e = ov_find(f, lba);
    if (e) {
        memcpy(e->data, data, SEC);
        e->dirty |= dirty;
        return 0;
    }
    if ((f->ovn + 1) * 4 > f->ovcap * 3 && ov_grow(f) != 0)
        return -1;
    uint8_t *d = malloc(SEC);
    if (!d)
        return -1;
    memcpy(d, data, SEC);
    size_t i = (size_t)(lba * 0x9E3779B97F4A7C15ull >> 20) & (f->ovcap - 1);
    while (f->ov[i].data)
        i = (i + 1) & (f->ovcap - 1);
    f->ov[i] = (ov_ent){.lba = lba, .data = d, .dirty = dirty};
    f->ovn++;
    return 0;
}

static void host_close(fatdir *f)
{
    if (f->cpath) {
        close(f->cfd);
        free(f->cpath);
        f->cpath = NULL;
    }
}

/** @brief Reopen each seed component relative to its pinned parent, including on a cache miss after mount. */
static fs_handle walk(fs_handle root, const char *rel, bool parent)
{
    fs_handle h = fs_host_directory(root, ".");
    while (h != FS_HANDLE_INVALID && *rel) {
        if (*rel == '/') {
            rel++;
            continue;
        }
        const char *slash = strchr(rel, '/');
        if (!slash && parent)
            break;
        size_t n = slash ? (size_t)(slash - rel) : strlen(rel);
        char part[256];
        if (!n || n >= sizeof part) {
            fs_host_close(h);
            return FS_HANDLE_INVALID;
        }
        memcpy(part, rel, n);
        part[n] = 0;
        fs_handle next = fs_host_directory(h, part);
        fs_host_close(h);
        h = next;
        rel += n + (slash != NULL);
    }
    return h;
}

static bool has_parent_component(const char *path, const char *separators)
{
    while (*path) {
        path += strspn(path, separators);
        size_t n = strcspn(path, separators);
        if (n == 2 && path[0] == '.' && path[1] == '.')
            return true;
        path += n;
    }
    return false;
}

static fs_handle card_root(const char *path)
{
#if defined(_WIN32)
    char full[FS_GUEST_PATH + 1];
    if ((path[0] && path[1] == ':' && has_parent_component(path + 2, "/\\")) ||
        has_parent_component(path, "/\\"))
        return FS_HANDLE_INVALID;
    DWORD n = GetFullPathNameA(path, sizeof full, full, NULL);
    if (n < 3 || n >= sizeof full || !((full[0] >= 'A' && full[0] <= 'Z') || (full[0] >= 'a' && full[0] <= 'z')) ||
        full[1] != ':' || full[2] != '\\')
        return FS_HANDLE_INVALID;
    char drive[] = {full[0], ':', '\\', 0};
    fs_handle start = fs_host_root(drive);
    path = full + 3;
    for (char *p = full + 3; *p; p++)
        if (*p == '\\')
            *p = '/';
    if (start == FS_HANDLE_INVALID)
        return start;
    fs_handle root = walk(start, path, false);
    fs_host_close(start);
    return root;
#else
    if (has_parent_component(path, "/"))
        return FS_HANDLE_INVALID;
    const char *end = path + strlen(path), *leaf;
    do {
        while (end > path && end[-1] == '/')
            end--;
        if (end == path)
            return fs_host_root(*path == '/' ? "/" : ".");
        leaf = end;
        while (leaf > path && leaf[-1] != '/')
            leaf--;
        if (end - leaf != 1 || *leaf != '.')
            break;
        end = leaf;
    } while (true);

    char name[256];
    size_t len = (size_t)(end - leaf);
    if (len >= sizeof name)
        return FS_HANDLE_INVALID;
    memcpy(name, leaf, len);
    name[len] = 0;
    char *parent_path = leaf == path ? strdup(".") : strndup(path, (size_t)(leaf - path));
    if (!parent_path)
        return FS_HANDLE_INVALID;
    fs_handle parent = fs_host_user_base(parent_path);
    free(parent_path);
    if (parent == FS_HANDLE_INVALID)
        return parent;
    fs_handle root = fs_host_directory(parent, name);
    fs_host_close(parent);
    return root;
#endif
}

static int seed_file(const fd_part *p, const fd_node *n)
{
    fs_handle parent = walk(p->root, n->rel, true);
    if (parent == FS_HANDLE_INVALID)
        return -1;
    int fd = fs_host_file(parent, base_name(n->rel), O_RDONLY | O_BINARY);
    fs_host_close(parent);
    return fd;
}

static int host_read(fatdir *f, const fd_part *p, const fd_node *n, uint64_t off, uint8_t *out)
{
    memset(out, 0, SEC);
    if (off >= n->size)
        return 0;
    char *path = join(p->host, n->rel);
    if (!path)
        return -1;
    if (!f->cpath || strcmp(f->cpath, path)) {
        host_close(f);
        f->cfd = seed_file(p, n);
        if (f->cfd < 0) {
            free(path);
            return -1;
        }
        f->cpath = path;
    } else {
        free(path);
    }
    size_t want = n->size - off < SEC ? (size_t)(n->size - off) : SEC, got = 0;
    while (got < want) {
        ssize_t r = pread(f->cfd, out + got, want - got, (off_t)(off + got));
        if (r <= 0)
            return -1;
        got += (size_t)r;
    }
    return 0;
}

/** @brief The built content of sector rel of partition p (the overlay is not looked at). */
static int part_read(fatdir *f, const fd_part *p, uint32_t rel, uint8_t *out)
{
    memset(out, 0, SEC);
    if (rel < p->reserved) {
        if (rel == 0 || (p->type == 32 && rel == 6))
            memcpy(out, p->boot, SEC);
        else if (p->type == 32 && (rel == 1 || rel == 7))
            memcpy(out, p->fsinfo, SEC);
        return 0;
    }
    if (rel < p->rootsec) {
        memcpy(out, p->fat + (size_t)((rel - p->reserved) % p->fatsec) * SEC, SEC);
        return 0;
    }
    if (rel < p->datasec) {
        const fd_node *r = &p->n[0];
        size_t at = (size_t)(rel - p->rootsec) * SEC;
        if (r->dirdata && at < r->dirlen)
            memcpy(out, r->dirdata + at, r->dirlen - at < SEC ? r->dirlen - at : SEC);
        return 0;
    }
    uint32_t c = (rel - p->datasec) / p->spc, within = (rel - p->datasec) % p->spc;
    if (c >= p->clusters || !p->own[c])
        return 0;
    const fd_node *n = &p->n[p->own[c] - 1];
    uint64_t off = ((uint64_t)p->pos[c] * p->spc + within) * SEC;
    if (n->dir) {
        if (n->dirdata && off < n->dirlen)
            memcpy(out, n->dirdata + off, n->dirlen - off < SEC ? (size_t)(n->dirlen - off) : SEC);
        return 0;
    }
    return host_read(f, p, n, off, out);
}

static int vol_read(fatdir *f, uint64_t lba, uint8_t *out)
{
    const ov_ent *e = ov_find(f, lba);
    if (e) {
        memcpy(out, e->data, SEC);
        return 0;
    }
    if (lba == 0) {
        memcpy(out, f->mbr, SEC);
        return 0;
    }
    for (unsigned i = 0; i < f->np; i++)
        if (lba >= f->p[i].lba && lba < (uint64_t)f->p[i].lba + f->p[i].sectors)
            return part_read(f, &f->p[i], (uint32_t)(lba - f->p[i].lba), out);
    memset(out, 0, SEC);
    return 0;
}

static int fd_read(rl_nds_blockdev *d, uint64_t lba, uint32_t count, uint8_t *out)
{
    fatdir *f = (fatdir *)d;
    for (uint32_t i = 0; i < count; i++)
        if (vol_read(f, lba + i, out + (size_t)i * SEC) != 0)
            return -1;
    return 0;
}

static int fd_write(rl_nds_blockdev *d, uint64_t lba, uint32_t count, const uint8_t *in)
{
    fatdir *f = (fatdir *)d;
    if (d->readonly || lba >= d->sectors || count > d->sectors - lba)
        return -1;
    for (uint32_t i = 0; i < count; i++)
        if (ov_put(f, lba + i, in + (size_t)i * SEC, true) != 0)
            return -1;
    f->changed = true;

    return 0;
}

static bool sfn_char(unsigned char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c && strchr("!#$%&'()-@^_`{}~", c)); }

static unsigned char upper(unsigned char c) { return c >= 'a' && c <= 'z' ? (unsigned char)(c - 32) : c; }

/** @brief name as a plain 8.3 name, with the case bits of a lower-case base (08h) or extension (10h); false when it needs a long name. */
static bool plain83(const char *name, uint8_t out[11], uint8_t *ntcase)
{
    const char *dot = strrchr(name, '.');
    size_t bl = dot ? (size_t)(dot - name) : strlen(name), el = dot ? strlen(dot + 1) : 0;
    if (!bl || bl > 8 || el > 3 || (dot && !el))
        return false;
    memset(out, ' ', 11);
    *ntcase = 0;
    for (unsigned part = 0; part < 2; part++) {
        const char *s = part ? dot + 1 : name;
        size_t l = part ? el : bl;
        bool lo = false, up = false;
        for (size_t i = 0; i < l; i++) {
            unsigned char c = (unsigned char)s[i];
            if (c >= 'a' && c <= 'z')
                lo = true;
            if (c >= 'A' && c <= 'Z')
                up = true;
            if (!sfn_char(upper(c)))
                return false;
            out[(part ? 8 : 0) + i] = upper(c);
        }
        if (lo && up)
            return false;
        if (lo)
            *ntcase |= part ? 0x10 : 0x08;
    }
    return out[0] != 0xE5;
}

/** @brief The basis of a generated short name (up to 6 base and 3 extension characters). */
static void basis(const char *name, char base[9], char ext[4])
{
    const char *dot = strrchr(name, '.');
    if (dot == name)
        dot = NULL;
    size_t k = 0;
    for (const char *s = name; *s && s != dot && k < 6; s++) {
        unsigned char c = upper((unsigned char)*s);
        if (c == ' ' || c == '.')
            continue;
        base[k++] = sfn_char(c) ? (char)c : '_';
    }
    if (!k)
        base[k++] = '_';
    base[k] = 0;
    k = 0;
    for (const char *s = dot ? dot + 1 : ""; *s && k < 3; s++) {
        unsigned char c = upper((unsigned char)*s);
        if (c == ' ' || c == '.')
            continue;
        ext[k++] = sfn_char(c) ? (char)c : '_';
    }
    ext[k] = 0;
}

static unsigned lfn_entries(const char *name)
{
    unsigned n = 0;
    for (const unsigned char *s = (const unsigned char *)name; *s; s++)
        if ((*s & 0xC0) != 0x80)
            n++;
    return (n + 12) / 13;
}

/** @brief UTF-8 to UCS-2; returns the length, or -1 for a name longer than 255 characters. */
static int ucs2(const char *name, uint16_t out[256])
{
    int n = 0;
    const unsigned char *s = (const unsigned char *)name;
    while (*s) {
        uint32_t c = *s++;
        unsigned more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (more)
            c &= 0x3Fu >> more;
        while (more-- && (*s & 0xC0) == 0x80)
            c = c << 6 | (*s++ & 0x3Fu);
        if (n == 255)
            return -1;
        out[n++] = c > 0xFFFF ? '_' : (uint16_t)c;
    }
    return n;
}

static uint8_t sfn_sum(const uint8_t sfn[11])
{
    uint8_t s = 0;
    for (unsigned i = 0; i < 11; i++)
        s = (uint8_t)(((s & 1) << 7) + (s >> 1) + sfn[i]);
    return s;
}

static bool name_ok(const char *name)
{
    if (!*name || strlen(name) > 255 || name[strlen(name) - 1] == '.' || name[strlen(name) - 1] == ' ')
        return false;
    for (const unsigned char *s = (const unsigned char *)name; *s; s++)
        if (*s < 32 || strchr("\\/:*?\"<>|", *s))
            return false;
    return true;
}

static int node_cmp(const void *a, const void *b) { return strcmp(((const fd_node *)a)->rel, ((const fd_node *)b)->rel); }

static int push(fd_part *p, size_t *cap, fd_node n)
{
    if (p->nn == *cap) {
        size_t c = *cap ? *cap * 2 : 64;
        fd_node *g = realloc(p->n, c * sizeof *g);
        if (!g)
            return -1;
        p->n = g;
        *cap = c;
    }
    p->n[p->nn++] = n;
    return 0;
}

/** @brief Reads the tree of the partition's folder breadth first: every folder's children sorted and side by side. */
static int scan(fd_part *p, char *err, size_t errlen)
{
    size_t cap = 0;
    char *root = malloc(1);
    if (!root || push(p, &cap, (fd_node){.rel = root, .dir = true, .parent = -1}) != 0)
        return -1;
    root[0] = 0;
    for (size_t i = 0; i < p->nn; i++) {
        p->n[i].kid0 = p->n[i].kid1 = p->nn;
        if (!p->n[i].dir)
            continue;
        if (p->root == FS_HANDLE_INVALID)
            continue;
        fs_handle h = walk(p->root, p->n[i].rel, false);
        if (h == FS_HANDLE_INVALID)
            return -1;
        fs_iter it;
        if (fs_iter_start(h, &it)) {
            fs_host_close(h);
            return -1;
        }
        size_t first = p->nn;
        char nm[FS_GUEST_PATH + 1];
        int rc;
        while ((rc = fs_iter_next(h, &it, nm)) > 0) {
            if (!strcmp(nm, ".") || !strcmp(nm, ".."))
                continue;
            fs_entry st;
            if (!name_ok(nm) || fs_host_stat(h, nm, &st) || (!st.directory && !st.regular) ||
                (st.regular && st.size > UINT32_MAX)) {
                say(err, errlen, "unsupported FAT entry or link: %s/%s", p->n[i].rel, nm);
                rc = -1;
                break;
            }
            if (!i && st.directory && (!strcmp(nm, sd_store) || !strcmp(nm, nand_store) ||
                                      !strncmp(nm, ".relift-stage-", sizeof ".relift-stage-" - 1)))
                continue;
            char *rel = join(p->n[i].rel, nm);
            if (!rel || push(p, &cap, (fd_node){.rel = rel, .dir = st.directory, .size = st.directory ? 0 : st.size,
                                               .parent = (int)i})) {
                free(rel);
                rc = -1;
                break;
            }
        }
        fs_iter_end(&it);
        fs_host_close(h);
        if (rc < 0)
            return -1;
        p->n[i].kid0 = first;
        p->n[i].kid1 = p->nn;
        qsort(p->n + first, p->nn - first, sizeof *p->n, node_cmp);
    }
    return 0;
}

/** @brief Gives each child of folder d its short name: plain 8.3 names first, then generated NAME~N ones. */
static void short_names(fd_part *p, size_t d)
{
    fd_node *dir = &p->n[d];
    for (size_t k = dir->kid0; k < dir->kid1; k++) {
        fd_node *c = &p->n[k];
        c->lfn = !plain83(base_name(c->rel), c->sfn, &c->ntcase);
        for (size_t j = dir->kid0; !c->lfn && j < k; j++)
            if (!p->n[j].lfn && !memcmp(p->n[j].sfn, c->sfn, 11))
                c->lfn = true;
    }
    for (size_t k = dir->kid0; k < dir->kid1; k++) {
        fd_node *c = &p->n[k];
        if (!c->lfn)
            continue;
        c->ntcase = 0;
        char base[9], ext[4];
        basis(base_name(c->rel), base, ext);
        for (unsigned num = 1; num < 1000000; num++) {
            char tail[9];
            int tl = snprintf(tail, sizeof tail, "~%u", num);
            size_t keep = strlen(base);
            if (keep + (size_t)tl > 8)
                keep = 8 - (size_t)tl;
            memset(c->sfn, ' ', 11);
            memcpy(c->sfn, base, keep);
            memcpy(c->sfn + keep, tail, (size_t)tl);
            memcpy(c->sfn + 8, ext, strlen(ext));
            bool used = false;
            for (size_t j = dir->kid0; !used && j < dir->kid1; j++)
                used = j != k && (!p->n[j].lfn || j < k) && !memcmp(p->n[j].sfn, c->sfn, 11);
            if (!used)
                break;
        }
    }
}

static uint32_t dir_entries(const fd_part *p, size_t d)
{
    const fd_node *dir = &p->n[d];
    uint32_t n = d ? 2 : 0;
    for (size_t k = dir->kid0; k < dir->kid1; k++)
        n += 1 + (p->n[k].lfn ? lfn_entries(base_name(p->n[k].rel)) : 0);
    return n;
}

static void dirent_put(uint8_t *e, const uint8_t sfn[11], uint8_t attr, uint8_t ntcase, uint32_t first, uint32_t size)
{
    memset(e, 0, 32);
    memcpy(e, sfn, 11);
    e[11] = attr;
    e[12] = ntcase;
    put16(e + 16, DATE_2000);
    put16(e + 18, DATE_2000);
    put16(e + 20, first >> 16);
    put16(e + 24, DATE_2000);
    put16(e + 26, first & 0xFFFF);
    put32(e + 28, size);
}

static void dir_build(fd_part *p, size_t d)
{
    fd_node *dir = &p->n[d];
    uint8_t *e = dir->dirdata;
    if (d) {
        static const uint8_t dot[11] = {'.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '};
        static const uint8_t dotdot[11] = {'.', '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '};
        dirent_put(e, dot, 0x10, 0, dir->first, 0);
        dirent_put(e + 32, dotdot, 0x10, 0, dir->parent > 0 ? p->n[dir->parent].first : 0, 0);
        e += 64;
    }
    for (size_t k = dir->kid0; k < dir->kid1; k++) {
        const fd_node *c = &p->n[k];
        if (c->lfn) {
            uint16_t u[256];
            int len = ucs2(base_name(c->rel), u);
            unsigned cnt = ((unsigned)len + 12) / 13;
            uint8_t sum = sfn_sum(c->sfn);
            for (unsigned s = cnt; s >= 1; s--) {
                static const uint8_t at[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
                memset(e, 0, 32);
                e[0] = (uint8_t)(s | (s == cnt ? 0x40 : 0));
                e[11] = 0x0F;
                e[13] = sum;
                for (unsigned j = 0; j < 13; j++) {
                    int idx = (int)((s - 1) * 13 + j);
                    uint16_t ch = idx < len ? u[idx] : idx == len ? 0 : 0xFFFF;
                    put16(e + at[j], ch);
                }
                e += 32;
            }
        }
        dirent_put(e, c->sfn, c->dir ? 0x10 : 0x20, c->ntcase, c->first, c->dir ? 0 : (uint32_t)c->size);
        e += 32;
    }
}

static void fat_set(fd_part *p, uint32_t c, uint32_t v)
{
    if (p->type == 12) {
        uint8_t *b = p->fat + c * 3 / 2;
        if (c & 1) {
            b[0] = (uint8_t)((b[0] & 0x0F) | (v & 0x0F) << 4);
            b[1] = (uint8_t)(v >> 4);
        } else {
            b[0] = (uint8_t)v;
            b[1] = (uint8_t)((b[1] & 0xF0) | ((v >> 8) & 0x0F));
        }
    } else if (p->type == 16) {
        put16(p->fat + c * 2, v);
    } else {
        put32(p->fat + c * 4, v & 0x0FFFFFFF);
    }
}

static uint32_t eoc(const fd_part *p) { return p->type == 12 ? 0xFFF : p->type == 16 ? 0xFFFF : 0x0FFFFFFF; }

/** @brief The FAT type of a cluster count (Microsoft's rule). */
static unsigned fat_bits(uint32_t clusters) { return clusters < 4085 ? 12 : clusters < 65525 ? 16 : 32; }

static void boot_build(fd_part *p, bool nand, uint8_t drive)
{
    uint8_t *b = p->boot;
    memset(b, 0, SEC);
    memcpy(b, nand ? "\xE9\x00\x00TWL     " : "\xEB\x58\x90RELIFT  ", 11);
    put16(b + 0x0B, SEC);
    b[0x0D] = (uint8_t)p->spc;
    put16(b + 0x0E, p->reserved);
    b[0x10] = (uint8_t)p->nfats;
    put16(b + 0x11, p->rootent);
    b[0x15] = 0xF8;
    put16(b + 0x18, nand ? 0x20 : 63);
    put16(b + 0x1A, nand ? 0x10 : 255);
    put32(b + 0x1C, p->lba);
    put32(b + 0x20, p->sectors);
    if (p->type == 32) {
        put32(b + 0x24, p->fatsec);
        put32(b + 0x2C, 2);
        put16(b + 0x30, 1);
        put16(b + 0x32, 6);
        b[0x40] = 0x80;
        b[0x42] = 0x29;
        memcpy(b + 0x43, "RELI", 4);
        memcpy(b + 0x47, "NO NAME    FAT32   ", 19);
        uint8_t *s = p->fsinfo;
        memset(s, 0, SEC);
        put32(s, 0x41615252);
        put32(s + 0x1E4, 0x61417272);
        put32(s + 0x1E8, 0xFFFFFFFF);
        put32(s + 0x1EC, 0xFFFFFFFF);
        put32(s + 0x1FC, 0xAA550000);
    } else {
        put16(b + 0x16, p->fatsec);
        b[0x24] = drive;
        b[0x26] = 0x29;
        put32(b + 0x27, 0x12345678);
        memset(b + 0x2B, ' ', 11);
    }
    b[0x1FE] = 0x55;
    b[0x1FF] = 0xAA;
}

static void chs(uint8_t *out, uint64_t lba, unsigned heads, unsigned spt)
{
    uint64_t cyl = lba / (heads * spt), head = lba / spt % heads, sec = lba % spt + 1;
    if (cyl > 1023)
        cyl = 1023, head = heads - 1, sec = spt;
    out[0] = (uint8_t)head;
    out[1] = (uint8_t)(sec | (cyl >> 8) << 6);
    out[2] = (uint8_t)cyl;
}

/** @brief Lays out partition p for its tree: short names, directory sizes, clusters, the FAT and the directories. */
static int layout(fd_part *p, bool nand, uint8_t drive, char *err, size_t errlen)
{
    for (size_t d = 0; d < p->nn; d++)
        if (p->n[d].dir)
            short_names(p, d);
    uint64_t csize = (uint64_t)p->spc * SEC, need = 0;
    for (size_t i = 0; i < p->nn; i++) {
        fd_node *n = &p->n[i];
        if (n->dir) {
            n->dirlen = dir_entries(p, i) * 32;
            if (i == 0 && p->rootent) {
                if (n->dirlen > p->rootent * 32u) {
                    say(err, errlen, "%s has more entries than the root folder of a FAT16 partition holds", p->host);
                    return -1;
                }
                n->dirdata = calloc(1, p->rootent * 32u);
                if (!n->dirdata)
                    return -1;
                continue;
            }
            n->nclust = (uint32_t)((n->dirlen + csize - 1) / csize);
            if (!n->nclust)
                n->nclust = 1;
            n->dirdata = calloc(n->nclust, (size_t)csize);
            if (!n->dirdata)
                return -1;
        } else {
            n->nclust = (uint32_t)((n->size + csize - 1) / csize);
        }
        need += n->nclust;
    }
    if (!nand) {
        uint64_t c = need * 2 + 8192;
        p->clusters = (uint32_t)(c < 131072 ? 131072 : c > 0x03FFFFF0u ? 0x03FFFFF0u : c);
        p->type = 32;
        p->rootent = 0;
        p->reserved = 32;
        p->fatsec = (uint32_t)(((uint64_t)p->clusters + 2) * 4 + SEC - 1) / SEC;
        p->sectors = p->reserved + p->nfats * p->fatsec + p->clusters * p->spc;
    } else {
        uint32_t rootsecs = p->rootent * 32 / SEC;
        p->clusters = (p->sectors - p->reserved - rootsecs - p->nfats * p->fatsec) / p->spc;
        p->type = fat_bits(p->clusters);
    }
    if (need > p->clusters) {
        say(err, errlen, "%s holds more data than its partition (%u clusters of %u bytes)", p->host, p->clusters, (unsigned)csize);
        return -1;
    }
    p->rootsec = p->reserved + p->nfats * p->fatsec;
    p->datasec = p->rootsec + p->rootent * 32 / SEC;
    p->fat = calloc(p->fatsec, SEC);
    p->own = calloc(p->clusters, sizeof *p->own);
    p->pos = calloc(p->clusters, sizeof *p->pos);
    if (!p->fat || !p->own || !p->pos)
        return -1;
    fat_set(p, 0, (eoc(p) & ~0xFFu) | 0xF8);
    fat_set(p, 1, eoc(p));
    uint32_t next = 2;
    for (size_t i = 0; i < p->nn; i++) {
        fd_node *n = &p->n[i];
        if (!n->nclust)
            continue;
        n->first = next;
        for (uint32_t k = 0; k < n->nclust; k++) {
            fat_set(p, next + k, k + 1 == n->nclust ? eoc(p) : next + k + 1);
            p->own[next + k - 2] = (uint32_t)i + 1;
            p->pos[next + k - 2] = k;
        }
        next += n->nclust;
    }
    for (size_t d = 0; d < p->nn; d++)
        if (p->n[d].dir)
            dir_build(p, d);
    boot_build(p, nand, drive);
    return 0;
}
/** @brief The journal uses only runtime-generated single components. A committed directory is nonempty,
 * so neither POSIX rename nor Windows FileRenameInformation can replace a concurrent writer's commit. */
static const char *store_name(const fatdir *f) { return f->np == 2 ? nand_store : sd_store; }

/** @brief Detect accidental seed changes, including same-size edits. This is not authentication. */
static int seed_bytes(fatdir *f, const fd_part *p, const fd_node *n)
{
    int fd = seed_file(p, n);
    if (fd < 0)
        return -1;
    uint8_t buf[16384];
    uint64_t left = n->size;
    while (left) {
        ssize_t size = read(fd, buf, left < sizeof buf ? (size_t)left : sizeof buf);
        if (size <= 0)
            break;
        f->seed_crc = rl_crc32(f->seed_crc, buf, (size_t)size);
        left -= (size_t)size;
    }
    bool ok = !left && read(fd, buf, 1) == 0;
    close(fd);
    return ok ? 0 : -1;
}

/** @brief Snapshot the high generation before replay. A hole is damage, not an older valid card. */
static int generation_count(fs_handle store, uint32_t *last)
{
    fs_iter it;
    if (fs_iter_start(store, &it))
        return -1;
    char name[FS_GUEST_PATH + 1];
    int rc;
    *last = 1;
    while ((rc = fs_iter_next(store, &it, name)) > 0) {
        if (!strcmp(name, ".") || !strcmp(name, "..") || !strcmp(name, "delta") || !strncmp(name, "pending-", 8))
            continue;
        if (strlen(name) != 8 || strspn(name, "0123456789abcdef") != 8) {
            rc = -1;
            break;
        }
        uint32_t gen = (uint32_t)strtoul(name, NULL, 16);
        if (gen < 2) {
            rc = -1;
            break;
        }
        if (gen > *last)
            *last = gen;
    }
    fs_iter_end(&it);
    return rc;
}

static int replay(fatdir *f)
{
    for (unsigned i = 0; i < f->np; i++) {
        const fd_part *p = &f->p[i];
        f->seed_crc = rl_crc32(f->seed_crc, p->boot, SEC);
        for (size_t j = 0; j < p->nn; j++) {
            const fd_node *n = &p->n[j];
            f->seed_crc = rl_crc32(f->seed_crc, (const uint8_t *)n->rel, strlen(n->rel) + 1);
            if (n->dir)
                f->seed_crc = rl_crc32(f->seed_crc, n->dirdata, n->dirlen);
            else if (seed_bytes(f, p, n))
                return -1;
        }
    }
    f->store = fs_host_directory(f->root, store_name(f));
    if (f->store == FS_HANDLE_INVALID)
        return errno == ENOENT ? 0 : -1;
    uint32_t last;
    if (generation_count(f->store, &last))
        return -1;
    while (f->generation < last) {
        char name[32];
        snprintf(name, sizeof name, "%08x", f->generation + 1);
        fs_handle dir = fs_host_directory(f->store, f->generation ? name : ".");
        if (dir == FS_HANDLE_INVALID)
            return -1;
        fs_entry st;
        int fd = !fs_host_stat(dir, "delta", &st) && st.regular ? fs_host_file(dir, "delta", O_RDONLY) : -1;
        fs_host_close(dir);
        if (fd < 0)
            return -1;
        uint8_t h[16], record[SEC + 4];
        bool ok = read(fd, h, sizeof h) == sizeof h && !memcmp(h, "RLD1", 4) && get32(h + 4) == f->seed_crc &&
                  get32(h + 8) == f->generation + 1 && st.size == sizeof h + (uint64_t)get32(h + 12) * sizeof record;
        for (uint32_t i = 0; ok && i < get32(h + 12); i++)
            ok = read(fd, record, sizeof record) == sizeof record && get32(record) < f->b.sectors &&
                 !ov_put(f, get32(record), record + 4, false);
        close(fd);
        if (!ok)
            return -1;
        f->generation++;
    }
    return 0;
}

static int fd_flush(rl_nds_blockdev *d)
{
    fatdir *f = (fatdir *)d;
    if (!f->changed)
        return 0;
    if (d->readonly || f->generation == UINT32_MAX)
        return -1;
    bool first = !f->generation;
    fs_handle parent = first ? f->root : f->store;
    char pending[64], name[32];
    if (first)
        snprintf(name, sizeof name, "%s", store_name(f));
    else
        snprintf(name, sizeof name, "%08x", f->generation + 1);
    for (;;) {
        if (f->attempt == UINT32_MAX)
            return -1;
        snprintf(pending, sizeof pending, "%s%s-%08x", first ? ".relift-stage-" : "pending-", name, ++f->attempt);
        if (!fs_host_mkdir(parent, pending))
            break;
        if (errno != EEXIST)
            return -1;
    }
    fs_handle dir = fs_host_directory(parent, pending);
    if (dir == FS_HANDLE_INVALID) {
        fs_host_unlink(parent, pending, true);
        return -1;
    }
    int fd = fs_host_file(dir, "delta", O_CREAT | O_EXCL | O_WRONLY);
    if (fd < 0) {
        fs_host_close(dir);
        fs_host_unlink(parent, pending, true);
        return -1;
    }
    uint32_t count = 0;
    for (size_t i = 0; i < f->ovcap; i++)
        count += f->ov[i].dirty;
    uint8_t h[16] = "RLD1", record[SEC + 4];
    put32(h + 4, f->seed_crc);
    put32(h + 8, f->generation + 1);
    put32(h + 12, count);
    bool ok = write(fd, h, sizeof h) == sizeof h;
    for (size_t i = 0; ok && i < f->ovcap; i++) {
        if (!f->ov[i].dirty)
            continue;
        put32(record, (uint32_t)f->ov[i].lba);
        memcpy(record + 4, f->ov[i].data, SEC);
        ok = write(fd, record, sizeof record) == sizeof record;
    }
    if (ok && fsync(fd))
        ok = false;
    fs_entry st;
    if (close(fd) || !ok || !fs_host_stat(parent, name, &st) || errno != ENOENT ||
        fs_host_rename(parent, pending, parent, name)) {
        fs_host_unlink(dir, "delta", false);
        fs_host_close(dir);
        fs_host_unlink(parent, pending, true);
        return -1;
    }
    if (first)
        f->store = dir;
    else
        fs_host_close(dir);
    f->generation++;
    for (size_t i = 0; i < f->ovcap; i++)
        f->ov[i].dirty = false;
    f->changed = false;
    return 0;
}

static void nodes_free(fd_node *v, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        free(v[i].rel);
        free(v[i].dirdata);
    }
    free(v);
}

static void part_free(fd_part *p)
{
    nodes_free(p->n, p->nn);
    free(p->host);
    free(p->fat);
    free(p->own);
    free(p->pos);
    if (p->root != FS_HANDLE_INVALID)
        fs_host_close(p->root);
}

static void fatdir_free(fatdir *f)
{
    host_close(f);
    for (unsigned i = 0; i < f->np; i++)
        part_free(&f->p[i]);
    for (size_t i = 0; i < f->ovcap; i++)
        free(f->ov[i].data);
    if (f->store != FS_HANDLE_INVALID)
        fs_host_close(f->store);
    if (f->root != FS_HANDLE_INVALID)
        fs_host_close(f->root);
    free(f->ov);
    free(f);
}

static void fd_close(rl_nds_blockdev *d)
{
    fd_flush(d);
    fatdir_free((fatdir *)d);
}

/**
 * coverage: nds/dsi sdmmc.card.fs
 */
rl_nds_blockdev *nds_fatdir_open(const char *path, bool nand, char *err, size_t errlen)
{
    fatdir *f = calloc(1, sizeof *f);
    if (!f) {
        say(err, errlen, "out of memory");
        return NULL;
    }
    f->np = nand ? 2 : 1;
    f->root = card_root(path);
    f->store = f->p[0].root = f->p[1].root = FS_HANDLE_INVALID;
    if (f->root == FS_HANDLE_INVALID) {
        say(err, errlen, "cannot open card folder without following links");
        fatdir_free(f);
        return NULL;
    }
    static const struct {
        uint32_t lba, sectors, fatsec;
    } twl[2] = {{0x877, 0x66F89, 0x34}, {0x6784D, 0x105B3, 0x09}};
    int rc = 0;
    for (unsigned i = 0; rc == 0 && i < f->np; i++) {
        fd_part *p = &f->p[i];
        const char *part = nand ? (i ? "photo" : "main") : ".";
        p->root = fs_host_directory(f->root, part);
        if (nand && p->root == FS_HANDLE_INVALID && errno == ENOENT) {
            part = i ? "twlp" : "twln";
            p->root = fs_host_directory(f->root, part);
        }
        if (p->root == FS_HANDLE_INVALID && (!nand || errno != ENOENT))
            rc = -1;
        p->host = join(path, part);
        p->nfats = 2;
        if (nand) {
            p->lba = twl[i].lba;
            p->sectors = twl[i].sectors;
            p->fatsec = twl[i].fatsec;
            p->spc = 0x20;
            p->reserved = 1;
            p->rootent = 0x200;
        } else {
            p->lba = 8192;
            p->spc = 64;
        }
        if (!p->host)
            rc = -1;
        if (rc == 0)
            rc = scan(p, err, errlen);
        if (rc == 0)
            rc = layout(p, nand, (uint8_t)i, err, errlen);
        if (rc == 0) {
            uint8_t *e = f->mbr + 0x1BE + 16 * i;
            unsigned heads = nand ? 16 : 255, spt = nand ? 32 : 63;
            chs(e + 1, p->lba, heads, spt);
            e[4] = nand ? 0x06 : 0x0C;
            chs(e + 5, (uint64_t)p->lba + p->sectors - 1, heads, spt);
            put32(e + 8, p->lba);
            put32(e + 12, p->sectors);
        }
    }
    if (rc != 0) {
        if (err && !*err)
            say(err, errlen, "cannot present the folder %s as a FAT volume", path);
        fatdir_free(f);
        return NULL;
    }
    f->mbr[0x1FE] = 0x55;
    f->mbr[0x1FF] = 0xAA;
    const fd_part *last = &f->p[f->np - 1];
    f->b = (rl_nds_blockdev){.sectors = nand ? 0x78000 : (uint64_t)last->lba + last->sectors,
                             .read = fd_read,
                             .write = fd_write,
                             .flush = fd_flush,
                             .close = fd_close};
#if !defined(_WIN32)
    f->b.readonly = faccessat(f->root, ".", W_OK, 0) != 0;
#endif
    if (replay(f)) {
        say(err, errlen, "cannot replay DSi card journal (invalid generation, link or changed seed)");
        fatdir_free(f);
        return NULL;
    }
    return &f->b;
}
#endif
