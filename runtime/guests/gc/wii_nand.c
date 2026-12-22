/** @file wii_nand.c
 * IOS storage for one running disc. Guest handles keep offsets, not host file
 * descriptors: a successful write publishes a new inode for every reader. */
#include "wii_nand.h"
#include "wii_settings.h"
#include "core.h"
#include <relift/settings.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "hostio_win.h"

#define CONFIG "/shared2/sys/SYSCONF"
#define MENU "/title/00000001/00000002/data"
#define SETTINGS MENU "/setting.txt"
enum {
    INVALID = -101,
    DENIED = -102,
    IO_ERROR = -103,
    EXISTS = -105,
    MISSING = -106,
    FULL = -107,
    BUSY = -118,
    HANDLES = 16,
    PATH_CAP = 4096
};
typedef struct {
    char path[64];
    int mode;
    uint32_t pos;
} handle;
struct rl_wii_nand {
    char root[PATH_CAP - 128], data[64];
    handle files[HANDLES];
};

static int failure(void)
{
    switch (errno) {
    case ENOENT:
    case ENOTDIR:
        return MISSING;
    case EACCES:
    case EPERM:
        return DENIED;
    case EEXIST:
        return EXISTS;
    case ENOSPC:
        return -108;
    default:
        return IO_ERROR;
    }
}
static bool component(const char *p, size_t len)
{
    if (!len || len > 12 || p[0] == '.' || p[len - 1] == '.' || p[len - 1] == ' ')
        return false;
    for (size_t i = 0; i < len; i++)
        if ((unsigned char)p[i] < 32 || strchr("\\/:*?\"<>|", p[i]))
            return false;
    return true;
}
static bool ordinary(const char *path, struct stat *st)
{
#if defined(_WIN32)
    DWORD flags = GetFileAttributesA(path);
    if (flags != INVALID_FILE_ATTRIBUTES && (flags & FILE_ATTRIBUTE_REPARSE_POINT)) {
        errno = EACCES;
        return false;
    }
#endif
    if (lstat(path, st))
        return false;
    if (S_ISDIR(st->st_mode) || S_ISREG(st->st_mode))
        return true;
    errno = EACCES;
    return false;
}
/** No host paths or app-private metadata are valid guest names. Check every
 * existing component, including directories provided by an imported save. */
static int resolve_path(rl_wii_nand *n, const char *path, char *out, bool parents, bool usage)
{
    if (!n || !path || *path != '/' || strlen(path) >= 64)
        return INVALID;
    const size_t title_len = sizeof "/title/00010000/00000000" - 1;
    if (!usage && !strncmp(path, "/title/00010000/", sizeof "/title/00010000/" - 1) &&
        strncmp(path, n->data, title_len))
        return DENIED;
    strcpy(out, n->root);
    if (!path[1])
        return 0;
    for (const char *p = path + 1;;) {
        size_t len = strcspn(p, "/");
        if (!component(p, len))
            return INVALID;
        size_t at = strlen(out);
        out[at++] = '/';
        memcpy(out + at, p, len);
        out[at + len] = 0;
        struct stat st;
        if (!ordinary(out, &st)) {
            if (errno != ENOENT)
                return failure();
            if (!p[len])
                return 0;
            if (!parents)
                return MISSING;
            if (mkdir(out, 0700) && errno != EEXIST)
                return failure();
        } else if (p[len] && !S_ISDIR(st.st_mode))
            return MISSING;
        if (!p[len])
            return 0;
        p += len + 1;
    }
}
static int resolve(rl_wii_nand *n, const char *path, char *out, bool parents)
{
    return resolve_path(n, path, out, parents, false);
}
static bool below(const char *path, const char *dir)
{
    size_t k = strlen(dir);
    return !strncmp(path, dir, k) && (path[k] == '/' || !path[k]);
}
static bool writable(rl_wii_nand *n, const char *path)
{
    return below(path, n->data) || below(path, "/tmp") || !strcmp(path, CONFIG) ||
           !strcmp(path, MENU "/play_rec.dat") || !strcmp(path, MENU "/state.dat");
}
static bool child(rl_wii_nand *n, const char *path)
{
    return writable(n, path) && strcmp(path, n->data) && strcmp(path, "/tmp");
}
static bool replace(const char *path, const void *buf, size_t len)
{
    rl_file_save save;
    FILE *f = rl_file_save_begin(&save, path, NULL);
    return rl_file_save_complete(rl_file_save_end(&save, f && (!len || fwrite(buf, 1, len, f) == len)));
}
static bool seed(rl_wii_nand *n, const char *path, const void *data, size_t len, bool refresh)
{
    char host[PATH_CAP];
    if (resolve(n, path, host, true))
        return false;
    struct stat st;
    if (ordinary(host, &st)) {
        if (!S_ISREG(st.st_mode))
            return false;
        if (!refresh)
            return true;
    }
    return replace(host, data, len);
}
static bool directory(const char *p)
{
    struct stat st;
    return (!mkdir(p, 0700) || errno == EEXIST) && ordinary(p, &st) && S_ISDIR(st.st_mode);
}
static bool make_base(const char *base)
{
    char copy[PATH_CAP];
    if (strlen(base) >= sizeof copy)
        return false;
    strcpy(copy, base);
    for (char *p = copy + 1; *p; p++)
        if (*p == '/' && p[-1] != ':') {
            *p = 0;
            if (mkdir(copy, 0700) && errno != EEXIST)
                return false;
            *p = '/';
        }
    return directory(base);
}
static bool configure(rl_wii_nand *n, const uint8_t *defaults)
{
    char path[PATH_CAP];
    if (resolve(n, CONFIG, path, true))
        return false;
    FILE *file = fopen(path, "rb");
    if (!file)
        return errno == ENOENT && replace(path, defaults, 16384);
    uint8_t old[16384];
    size_t len = fread(old, 1, sizeof old, file);
    bool ok = !ferror(file);
    fclose(file);
    if (!ok)
        return false;
    if (len != sizeof old)
        return replace(path, defaults, 16384);
    uint8_t updated[16384];
    memcpy(updated, old, sizeof updated);
    rl_wii_settings_update(updated, defaults);
    return !memcmp(old, updated, sizeof updated) || replace(path, updated, sizeof updated);
}
rl_wii_nand *rl_wii_nand_mount(const char *root, uint32_t game_id, bool wide)
{
    rl_wii_nand *n = calloc(1, sizeof *n);
    if (!n)
        return NULL;
    rl_wii_declare_settings();
    const char *base = rl_setting_str("save.dir");
    char user[PATH_CAP];
    if (!*base && rl_settings_user_file(user, sizeof user)) {
        char *slash = strrchr(user, '/');
        if (slash) {
            strcpy(slash, "/save");
            base = user;
        }
    }
    if (!*base)
        base = "save";
    if ((!root && !make_base(base)) ||
        snprintf(n->root, sizeof n->root, "%s%s", root ? root : base, root ? "" : "/wii") >= (int)sizeof n->root ||
        !directory(n->root))
        goto fail;
    snprintf(n->data, sizeof n->data, "/title/00010000/%08x/data", game_id);
    const char *dirs[] = {n->data, "/tmp", "/shared2/menu/FaceLib", "/sys", "/shared1", "/import", "/ticket"};
    for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
        char host[PATH_CAP];
        if (resolve(n, dirs[i], host, true) || !directory(host))
            goto fail;
    }
    const char *locale = getenv("LC_ALL");
    if (!locale || !*locale)
        locale = getenv("LC_MESSAGES");
    if (!locale || !*locale)
        locale = getenv("LANG");
    uint8_t sys[16384], text[256], zeros[0x1020] = {0};
    rl_wii_settings(sys, text, (char)game_id, locale, wide);
    char host[PATH_CAP];
    if (resolve(n, SETTINGS, host, true))
        goto fail;
    FILE *previous = fopen(host, "rb");
    bool changed = false;
    if (previous) {
        uint8_t old[256];
        changed = fread(old, 1, 256, previous) != 256 || memcmp(old, text, 256);
        fclose(previous);
    }
    if (!configure(n, sys) || !seed(n, SETTINGS, text, sizeof text, changed) ||
        !seed(n, MENU "/state.dat", zeros, 32, false) || !seed(n, MENU "/play_rec.dat", zeros, 128, false) ||
        !seed(n, "/shared2/sys/NANDBOOTINFO", zeros, sizeof zeros, false) ||
        !seed(n, "/shared2/sys/flags.dat", zeros, 4, false) ||
        !seed(n, "/shared2/sys/net/02/config.dat", zeros, 0x91c, false))
        goto fail;
    return n;
fail:
    free(n);
    return NULL;
}
void rl_wii_nand_free(rl_wii_nand *n)
{
    free(n);
}

/** Attributes are host-private siblings, separate from the game's file bytes. */
static void metadata(const char *host, char *out)
{
    const char *name = strrchr(host, '/') + 1;
    snprintf(out, PATH_CAP, "%.*s.rl-%s", (int)(name - host), host, name);
}
int rl_wii_nand_getattr(rl_wii_nand *n, const char *path, rl_wii_attr *a)
{
    char host[PATH_CAP], meta[PATH_CAP];
    struct stat st;
    int rc = resolve(n, path, host, false);
    if (rc)
        return rc;
    if (!ordinary(host, &st))
        return failure();
    *a = (rl_wii_attr){.owner = 3, .group = 1, .other = 1};
    if (!writable(n, path))
        return 0;
    a->uid = 0x1000;
    a->other = 0;
    metadata(host, meta);
    if (!ordinary(meta, &st))
        return errno == ENOENT ? 0 : failure();
    FILE *f = fopen(meta, "rb");
    if (!f)
        return failure();
    uint8_t b[4];
    bool ok = fread(b, 1, 4, f) == 4;
    fclose(f);
    if (!ok)
        return IO_ERROR;
    a->attr = b[0];
    a->owner = b[1];
    a->group = b[2];
    a->other = b[3];
    return 0;
}
int rl_wii_nand_setattr(rl_wii_nand *n, const char *path, const rl_wii_attr *a)
{
    char host[PATH_CAP], meta[PATH_CAP];
    int rc = resolve(n, path, host, false);
    if (rc)
        return rc;
    if (!writable(n, path))
        return DENIED;
    struct stat st;
    if (!ordinary(host, &st))
        return failure();
    if (!a || a->owner > 3 || a->group > 3 || a->other > 3)
        return INVALID;
    metadata(host, meta);
    uint8_t b[] = {a->attr, a->owner, a->group, a->other};
    return replace(meta, b, 4) ? 0 : failure();
}
static int parent_access(rl_wii_nand *n, const char *path)
{
    if (!child(n, path))
        return DENIED;
    char parent[64];
    strcpy(parent, path);
    *strrchr(parent, '/') = 0;
    rl_wii_attr a;
    int rc = rl_wii_nand_getattr(n, parent, &a);
    return rc ? rc : (a.owner & 2) ? 0 : DENIED;
}
int rl_wii_nand_create(rl_wii_nand *n, const char *path, bool dir, const rl_wii_attr *a)
{
    char host[PATH_CAP];
    int rc = resolve(n, path, host, false);
    if (rc)
        return rc;
    struct stat st;
    if (ordinary(host, &st))
        return EXISTS;
    if ((rc = parent_access(n, path)))
        return rc;
    if (dir) {
        if (mkdir(host, 0700))
            return failure();
    } else if (!replace(host, NULL, 0))
        return failure();
    if (a && (rc = rl_wii_nand_setattr(n, path, a))) {
        if (dir)
            rmdir(host);
        else
            unlink(host);
        return rc;
    }
    return 0;
}
static bool busy(rl_wii_nand *n, const char *path)
{
    for (int i = 0; i < HANDLES; i++)
        if (n->files[i].mode && below(n->files[i].path, path))
            return true;
    return false;
}
int rl_wii_nand_rename(rl_wii_nand *n, const char *from, const char *to)
{
    char src[PATH_CAP], dst[PATH_CAP], a[PATH_CAP], b[PATH_CAP];
    int rc = resolve(n, from, src, false);
    if (rc)
        return rc;
    if ((rc = resolve(n, to, dst, false)) || (rc = parent_access(n, from)) || (rc = parent_access(n, to)))
        return rc;
    if (busy(n, from) || busy(n, to))
        return BUSY;
    if (!strcmp(from, to))
        return 0;
#if defined(_WIN32)
    if (!MoveFileExA(src, dst, MOVEFILE_REPLACE_EXISTING))
        return IO_ERROR;
#else
    if (rename(src, dst))
        return failure();
#endif
    metadata(src, a);
    metadata(dst, b);
    unlink(b);
    if (rename(a, b) && errno != ENOENT)
        return failure();
    return 0;
}
int rl_wii_nand_delete(rl_wii_nand *n, const char *path)
{
    char host[PATH_CAP], meta[PATH_CAP];
    int rc = resolve(n, path, host, false);
    if (rc)
        return rc;
    if ((rc = parent_access(n, path)))
        return rc;
    if (busy(n, path))
        return BUSY;
    struct stat st;
    if (!ordinary(host, &st))
        return failure();
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(host);
        if (!d)
            return failure();
        struct dirent *entry;
        while ((entry = readdir(d))) {
            if (entry->d_name[0] == '.')
                continue;
            char sub[64];
            if (snprintf(sub, sizeof sub, "%s/%s", path, entry->d_name) >= 64) {
                rc = INVALID;
                break;
            }
            if ((rc = rl_wii_nand_delete(n, sub)))
                break;
        }
        closedir(d);
        if (rc)
            return rc;
        if (rmdir(host))
            return failure();
    } else if (unlink(host))
        return failure();
    metadata(host, meta);
    unlink(meta);
    return 0;
}
static int scan(rl_wii_nand *n, const char *path, char *names, uint32_t max, uint32_t *count, uint32_t *blocks)
{
    char host[PATH_CAP];
    int rc = resolve_path(n, path, host, false, blocks != NULL);
    if (rc)
        return rc;
    struct stat st;
    if (!ordinary(host, &st))
        return failure();
    if (blocks) {
        (*count)++;
        if (S_ISREG(st.st_mode)) {
            *blocks += (uint32_t)((st.st_size + 16383) / 16384);
            return 0;
        }
    }
    DIR *d = opendir(host);
    if (!d)
        return failure();
    struct dirent *entry;
    while ((entry = readdir(d))) {
        size_t len = strlen(entry->d_name);
        if (!component(entry->d_name, len))
            continue;
        if (blocks) {
            char sub[64];
            if (snprintf(sub, sizeof sub, "%s%s%s", path, strcmp(path, "/") ? "/" : "", entry->d_name) >= 64) {
                rc = INVALID;
                break;
            }
            if ((rc = scan(n, sub, NULL, 0, count, blocks)))
                break;
        } else {
            if (names) {
                if (*count >= max)
                    break;
                memcpy(names, entry->d_name, len + 1);
                names += len + 1;
            }
            (*count)++;
        }
    }
    closedir(d);
    return rc;
}
int rl_wii_nand_usage(rl_wii_nand *n, const char *path, uint32_t *blocks, uint32_t *inodes)
{
    *blocks = *inodes = 0;
    return scan(n, path, NULL, 0, inodes, blocks);
}
int rl_wii_nand_list(rl_wii_nand *n, const char *path, char *names, uint32_t *count)
{
    uint32_t max = names ? *count : 0;
    *count = 0;
    return scan(n, path, names, max, count, NULL);
}

static handle *lookup(rl_wii_nand *n, int fd)
{
    return n && fd >= 0 && fd < HANDLES && n->files[fd].mode ? &n->files[fd] : NULL;
}
int rl_wii_nand_open(rl_wii_nand *n, const char *path, int mode)
{
    char host[PATH_CAP];
    int rc = resolve(n, path, host, false);
    if (rc)
        return rc;
    if (mode < 1 || mode > 3)
        return INVALID;
    struct stat st;
    if (!ordinary(host, &st))
        return failure();
    if (!S_ISREG(st.st_mode))
        return INVALID;
    rl_wii_attr a;
    if ((rc = rl_wii_nand_getattr(n, path, &a)))
        return rc;
    int rights = writable(n, path) ? a.owner : a.other;
    if ((mode & rights) != mode)
        return DENIED;
    for (int i = 0; i < HANDLES; i++)
        if (!n->files[i].mode) {
            n->files[i] = (handle){.mode = mode};
            strcpy(n->files[i].path, path);
            return i;
        }
    return FULL;
}
int rl_wii_nand_close(rl_wii_nand *n, int fd)
{
    handle *h = lookup(n, fd);
    if (!h)
        return INVALID;
    h->mode = 0;
    return 0;
}
int rl_wii_nand_stat(rl_wii_nand *n, int fd, uint32_t *size, uint32_t *pos)
{
    handle *h = lookup(n, fd);
    if (!h)
        return INVALID;
    char host[PATH_CAP];
    int rc = resolve(n, h->path, host, false);
    if (rc)
        return rc;
    struct stat st;
    if (!ordinary(host, &st))
        return failure();
    if (st.st_size > INT_MAX)
        return INVALID;
    *size = (uint32_t)st.st_size;
    *pos = h->pos;
    return 0;
}
int rl_wii_nand_seek(rl_wii_nand *n, int fd, int32_t offset, int whence)
{
    uint32_t size, pos;
    int rc = rl_wii_nand_stat(n, fd, &size, &pos);
    if (rc)
        return rc;
    if (whence < 0 || whence > 2)
        return INVALID;
    int64_t at = (int64_t)offset + (whence == 2 ? size : whence == 1 ? pos : 0);
    if (at < 0 || at > size)
        return INVALID;
    n->files[fd].pos = (uint32_t)at;
    return (int)at;
}
int rl_wii_nand_read(rl_wii_nand *n, int fd, void *buf, uint32_t size)
{
    handle *h = lookup(n, fd);
    if (!h || size > INT_MAX)
        return INVALID;
    if (!(h->mode & 1))
        return DENIED;
    char host[PATH_CAP];
    int rc = resolve(n, h->path, host, false);
    if (rc)
        return rc;
    FILE *f = fopen(host, "rb");
    if (!f)
        return failure();
    if (fseek(f, (long)h->pos, SEEK_SET)) {
        fclose(f);
        return IO_ERROR;
    }
    size_t got = fread(buf, 1, size, f);
    bool ok = !ferror(f);
    fclose(f);
    if (!ok)
        return IO_ERROR;
    h->pos += (uint32_t)got;
    return (int)got;
}
static bool copy_bytes(FILE *in, FILE *out, uint32_t count)
{
    uint8_t buf[16384];
    while (count) {
        size_t len = count > sizeof buf ? sizeof buf : count;
        if (fread(buf, 1, len, in) != len || fwrite(buf, 1, len, out) != len)
            return false;
        count -= (uint32_t)len;
    }
    return true;
}
int rl_wii_nand_write(rl_wii_nand *n, int fd, const void *buf, uint32_t size)
{
    handle *h = lookup(n, fd);
    if (!h || size > INT_MAX - h->pos)
        return INVALID;
    if (!(h->mode & 2))
        return DENIED;
    if (!size)
        return 0;
    uint32_t length, pos;
    int rc = rl_wii_nand_stat(n, fd, &length, &pos);
    if (rc)
        return rc;
    char host[PATH_CAP], stage[PATH_CAP];
    if ((rc = resolve(n, h->path, host, false)))
        return rc;
    FILE *in = fopen(host, "rb");
    if (!in)
        return failure();
    snprintf(stage, sizeof stage, "%s/.write", n->root);
    rl_file_save save;
    FILE *out = rl_file_save_begin(&save, host, stage);
    if (!out) {
        fclose(in);
        return failure();
    }
    uint32_t end = pos + size;
    bool ok = copy_bytes(in, out, pos) && fwrite(buf, 1, size, out) == size;
    if (ok && end < length)
        ok = !fseek(in, (long)end, SEEK_SET) && copy_bytes(in, out, length - end);
    fclose(in);
    if (!rl_file_save_complete(rl_file_save_end(&save, ok)))
        return IO_ERROR;
    h->pos = end;
    return (int)size;
}
