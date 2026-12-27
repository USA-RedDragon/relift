#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "mod_file.h"
#include "data_sha256.h"
#include "mod_save.h"
#include <errno.h>
#include <relift/filesave.h>
#include <relift/mod_file.h>
#include <relift/save_paths.h>
#include <relift/settings.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__wasi__)
#include <limits.h>
#include <wasi/libc-find-relpath.h>
#endif
struct rl_save_parent {
    atomic_uint refs;
    int dir;
    bool uncertain;
};

static int descend(int parent, const char *name, bool *uncertain, bool create_dirs, bool follow)
{
    int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | (follow ? 0 : O_NOFOLLOW);
    int fd = openat(parent, name, flags);
    if (create_dirs && fd < 0 && errno == ENOENT) {
        if (mkdirat(parent, name, 0700) && errno != EEXIST)
            return -1;
        if (fsync(parent))
            *uncertain = true;
        fd = openat(parent, name, flags);
    }
    return fd;
}
static int walk_dirs(rl_save_parent *s, int fd, char *path, bool create_dirs, bool follow)
{
    char *ctx = NULL;
    for (char *p = strtok_r(path, "/", &ctx); fd >= 0 && p; p = strtok_r(NULL, "/", &ctx)) {
        if (!strcmp(p, "."))
            continue;
        int child = !follow && !strcmp(p, "..") ? -1 : descend(fd, p, &s->uncertain, create_dirs, follow);
        close(fd);
        fd = child;
    }
    return fd;
}
#if defined(__wasi__)
static bool has_parent_component(const char *path)
{
    for (const char *p = path; *p;) {
        p += strspn(p, "/");
        size_t len = strcspn(p, "/");
        if (len == 2 && p[0] == '.' && p[1] == '.')
            return true;
        p += len;
    }
    return false;
}
#endif
static bool pin_root(rl_save_parent *s, char *path, bool create_dirs)
{
#if defined(__wasi__)
    if (has_parent_component(path))
        return false;
    char storage[PATH_MAX], *relative = storage;
    const char *prefix;
    int preopen = __wasilibc_find_relpath(path, &prefix, &relative, sizeof storage);
    if (preopen < 0 || *relative == '/' || has_parent_component(relative))
        return false;
    if (relative != storage) {
        size_t len = strlen(relative);
        if (len >= sizeof storage)
            return false;
        memcpy(storage, relative, len + 1);
    }
    int fd = openat(preopen, ".", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    path = storage;
#else
    int fd = open(*path == '/' ? "/" : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
#endif
    s->dir = walk_dirs(s, fd, path, create_dirs, false);
    return s->dir >= 0;
}
#if !defined(__wasi__)
static bool pin_global_root(rl_save_parent *s, char *base, char *path)
{
    int fd = open(base, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0 && errno == ENOENT) {
        fd = open(*base == '/' ? "/" : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        fd = walk_dirs(s, fd, base, true, true);
    }
    s->dir = walk_dirs(s, fd, path, true, false);
    return s->dir >= 0;
}
#endif
static bool pin_child(rl_save_parent *s, const rl_save_parent *p, const char *name)
{
    s->dir = descend(p->dir, name, &s->uncertain, true, false);
    return s->dir >= 0;
}
static void close_parent(rl_save_parent *s)
{
    if (s) {
        close(s->dir);
        free(s);
    }
}
static rl_mod_file_result load(const rl_save_parent *s, const char *name, void *data, size_t cap, size_t *size)
{
    int fd = openat(s->dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return errno == ENOENT ? RL_MOD_FILE_NOT_FOUND : RL_MOD_FILE_IO;
    struct stat st;
    rl_mod_file_result rc = RL_MOD_FILE_IO;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_nlink <= 1 && (uintmax_t)st.st_size <= SIZE_MAX) {
        *size = (size_t)st.st_size;
        if (*size > cap)
            rc = RL_MOD_FILE_TOO_SMALL;
        else {
            size_t off = 0;
            while (off < *size) {
                ssize_t n = read(fd, (char *)data + off, *size - off);
                if (n < 0 && errno == EINTR)
                    continue;
                if (n <= 0)
                    break;
                off += (size_t)n;
            }
            if (off == *size)
                rc = RL_MOD_FILE_OK;
        }
    }
    close(fd);
    return rc;
}
static rl_mod_file_result store(const rl_save_parent *s, const char *name, const void *data, size_t size)
{
    static atomic_uint counter;
    char tmp[48];
    int fd = -1;
    for (unsigned i = 0; i < 128; i++) {
        snprintf(tmp, sizeof tmp, ".stage-%u", atomic_fetch_add(&counter, 1));
        fd = openat(s->dir, tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd >= 0 || errno != EEXIST)
            break;
    }
    if (fd < 0)
        return RL_MOD_FILE_IO;
    size_t off = 0;
    while (off < size) {
        ssize_t n = write(fd, (const char *)data + off, size - off);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        off += (size_t)n;
    }
    bool ok = off == size && !fsync(fd);
    if (close(fd) || !ok || renameat(s->dir, tmp, s->dir, name)) {
        unlinkat(s->dir, tmp, 0);
        return RL_MOD_FILE_IO;
    }
    return fsync(s->dir) || s->uncertain ? RL_MOD_FILE_COMMITTED_UNCERTAIN : RL_MOD_FILE_OK;
}
#else
#include "mod_file_win.h"
#endif

struct rl_mod_file_scope {
    rl_save_parent *parent;
};

void rl_save_parent_retain(rl_save_parent *p) { atomic_fetch_add_explicit(&p->refs, 1, memory_order_relaxed); }

void rl_save_parent_release(rl_save_parent *p)
{
    if (p && atomic_fetch_sub_explicit(&p->refs, 1, memory_order_acq_rel) == 1)
        close_parent(p);
}

static rl_mod_file_result open_parent(char *path, bool create_dirs, char *trusted, rl_save_parent **out)
{
    *out = NULL;
    rl_save_parent *p = calloc(1, sizeof *p);
    if (!p)
        return RL_MOD_FILE_IO;
    atomic_init(&p->refs, 1);
#if !defined(_WIN32) && !defined(__wasi__)
    bool ok = trusted ? pin_global_root(p, trusted, path) : pin_root(p, path, create_dirs);
#else
    (void)trusted;
    bool ok = pin_root(p, path, create_dirs);
#endif
    if (!ok) {
        free(p);
        return RL_MOD_FILE_UNAVAILABLE;
    }
    *out = p;
    return RL_MOD_FILE_OK;
}

bool rl_save_relative_valid(const char *relative)
{
    if (!relative || strpbrk(relative, "\\:"))
        return false;
    const char *leaf = relative;
    for (;;) {
        size_t n = strcspn(leaf, "/");
        if (!n || leaf[n - 1] == '.' || leaf[n - 1] == ' ')
            return false;
        if (!leaf[n])
            return true;
        leaf += n + 1;
    }
}

rl_save_parent *rl_save_parent_open(const char *mount, const char *relative)
{
    if (!mount || !*mount || !rl_save_relative_valid(relative))
        return NULL;
    char path[4096];
    size_t m = strlen(mount);
    if (m >= sizeof path)
        return NULL;
    memcpy(path, mount, m + 1);
#ifdef _WIN32
    for (char *p = path; *p; ++p)
        if (*p == '\\') *p = '/';
#endif
    char *slash = strrchr(path, '/');
    if (!slash || !slash[1] || !strcmp(slash+1,".") || !strcmp(slash+1,".."))
        return NULL;
    slash[1] = 0;
    rl_save_parent *parent;
    open_parent(path, false, NULL, &parent);
    return parent;
}

static rl_mod_file_result directory(const rl_save_parent *root, const char *name, rl_save_parent **out)
{
    *out = NULL;
    rl_save_parent *sub = calloc(1, sizeof *sub);
    if (!sub)
        return RL_MOD_FILE_IO;
    atomic_init(&sub->refs, 1);
    sub->uncertain = root->uncertain;
    if (!pin_child(sub, root, name)) {
        free(sub);
        return RL_MOD_FILE_UNAVAILABLE;
    }
    *out = sub;
    return RL_MOD_FILE_OK;
}

void rl_mod_file_scope_close(rl_mod_file_scope *s)
{
    if (s) {
        rl_save_parent_release(s->parent);
        free(s);
    }
}

static rl_mod_file_result open_global_parent(const char *id, rl_save_parent **out)
{
#if defined(_WIN32) || defined(__wasi__)
    char root[4096], path[4352];
    if (!rl_file_save_path(root, sizeof root, "save/mod-data", ""))
        return RL_MOD_FILE_UNAVAILABLE;
    snprintf(path, sizeof path, "%s/%s/global", root, id);
    return open_parent(path, true, NULL, out);
#else
    char base[4096] = ".", path[128];
    const char *managed = "save/mod-data";
    const char *dir = rl_setting_str("save.dir");
    if (*dir) {
        size_t len = strlen(dir);
        while (len > 1 && rl_save_path_sep(dir[len - 1]))
            len--;
        if (len >= sizeof base)
            return RL_MOD_FILE_UNAVAILABLE;
        memcpy(base, dir, len);
        base[len] = 0;
        managed = "mod-data";
    } else {
        const char *app = rl_settings_app();
        if (!app || !rl_settings_user_dir(base, sizeof base - sizeof "/save", app))
            memcpy(base, ".", sizeof ".");
    }
    size_t len = strlen(base);
    if (len + !rl_save_path_sep(base[len - 1]) + strlen(managed) >= sizeof base)
        return RL_MOD_FILE_UNAVAILABLE;
    snprintf(path, sizeof path, "%s/%s/global", managed, id);
    return open_parent(path, true, base, out);
#endif
}

static rl_mod_file_result acquire(uint32_t mod, const rl_mod_save_file *event, rl_mod_file_scope **out)
{
    if (!out)
        return RL_MOD_FILE_INVALID;
    *out = NULL;
    const char *key = rl_mod_file_key(mod), *game = rl_settings_game();
    if (!key || !*key)
        return RL_MOD_FILE_INVALID;
    rl_mod_file_scope *s = calloc(1, sizeof *s);
    if (!s)
        return RL_MOD_FILE_IO;
    rl_data_sha256_state hash;
    uint8_t digest[32];
    char id[65];
    rl_data_sha256_init(&hash);
    if (!game)
        game = "";
    rl_data_sha256_add(&hash, (const uint8_t *)game, strlen(game) + 1);
    rl_data_sha256_add(&hash, (const uint8_t *)key, strlen(key) + 1);
    if (event) {
        rl_mod_save_file copy = *event;
        s->parent = rl_save_event_parent(&copy);
        if (!s->parent) {
            free(s);
            return RL_MOD_FILE_UNAVAILABLE;
        }
        rl_data_sha256_add(&hash, (const uint8_t *)copy.user_id, sizeof copy.user_id);
        const char *slot = copy.path + strlen(copy.mount);
        while (slot > copy.path && slot[-1] != '/' && slot[-1] != '\\') --slot;
        rl_data_sha256_add(&hash, (const uint8_t *)slot, strlen(slot)+1);
    }
    rl_data_sha256_final(&hash, digest);
    for (size_t i = 0; i < sizeof digest; i++)
        snprintf(id + i * 2, 3, "%02x", digest[i]);
    rl_mod_file_result result = RL_MOD_FILE_UNAVAILABLE;
    if (event) {
        rl_save_parent *mods;
        result = directory(s->parent, ".relift-mods", &mods);
        rl_save_parent_release(s->parent);
        if (result == RL_MOD_FILE_OK)
            result = directory(mods, id, &s->parent);
        rl_save_parent_release(mods);
    } else {
        result = open_global_parent(id, &s->parent);
    }
    if (result != RL_MOD_FILE_OK) {
        free(s);
        return result;
    }
    *out = s;
    return RL_MOD_FILE_OK;
}

rl_mod_file_result rl_mod_file_scope_open(uint32_t mod, rl_mod_file_scope **out) { return acquire(mod, NULL, out); }

rl_mod_file_result rl_mod_file_scope_from_save(uint32_t mod, const rl_mod_save_file *event, rl_mod_file_scope **out)
{
    if (!event) {
        if (out)
            *out = NULL;
        return RL_MOD_FILE_INVALID;
    }
    return acquire(mod, event, out);
}

static bool valid(const char *name)
{
    if (!name || !*name || *name == '.')
        return false;
    size_t i = 0;
    for (; name[i]; i++)
        if (i >= 128 || !strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-", name[i]))
            return false;
    return name[i - 1] != '.';
}
rl_mod_file_result rl_mod_file_read(const rl_mod_file_scope *s, const char *name, void *data, size_t cap, size_t *size)
{
    if (!s || !valid(name) || (!data && cap) || !size)
        return RL_MOD_FILE_INVALID;
    *size = 0;
    return load(s->parent, name, data, cap, size);
}
rl_mod_file_result rl_mod_file_write(const rl_mod_file_scope *s, const char *name, const void *data, size_t size)
{
    if (!s || !valid(name) || (!data && size))
        return RL_MOD_FILE_INVALID;
    return store(s->parent, name, data, size);
}