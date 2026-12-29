/**
 * @file fs.c
 * @brief Files and descriptors: the guest's descriptor table over the
 * host's descriptors and the system calls that use it.
 */
#include "hostfs2.h"
#include "hostfsat.h"
#include "hostio.h"
#include "sys_fs.h"
#include "sys_proc.h"
#include "alsa.h"
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "linux_priv.h"
#include "hostns.h"
#include "mnt.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PATH_CAP 4096u
#define NAME_CAP 256u
#define IOV_MAX_COUNT 1024u

/** @brief Sets the guest root from the program or RELIFT_LINUX_ROOT (a debugging override; empty turns the root off). */
static void root_init(void)
{
    free(lx.root);
    lx.root = NULL;
    lx.root_len = 0;
    const char *r = getenv("RELIFT_LINUX_ROOT");
    if (!r)
        r = lx.prog ? lx.prog->root : NULL;
    if (!r || !*r)
        return;
    size_t n = strlen(r);
    while (n > 1 && r[n - 1] == '/')
        n--;
    lx.root = malloc(n + 1);
    if (!lx.root)
        return;
    memcpy(lx.root, r, n);
    lx.root[n] = 0;
    lx.root_len = n;
}

/** @brief Whether guest descriptor fd is in the comma list of an execve's passed descriptors (RELIFT_LINUX_EXEC fds=). */
static bool passed(const char *list, int fd)
{
    for (const char *p = list; p && *p >= '0' && *p <= '9';) {
        char *end;
        long v = strtol(p, &end, 10);
        if (v == fd)
            return true;
        p = *end == ',' ? end + 1 : end;
    }
    return false;
}

enum { MOUNT_STATE_PATH = 0, MOUNT_STATE_ROOT = 3, MOUNT_STATE_NS_MOUNT = 4, MOUNT_STATE_NS_UTS = 5,
       EXEC_TREE_ANCHOR = 6, EXEC_KEEP_CAP = LX_MAX_FDS + 2 };

static bool restore_anchor_alias(int fd, unsigned source, const char *path);

static bool pinned_mount_type(unsigned type) { return type == LX_FD_DETACHED_MOUNT || type == LX_FD_MOUNT_NS; }

static bool restore_mount_object(int fd, unsigned type, int backing)
{
    return type == LX_FD_MOUNT_NS ? lx_mnt_ns_restore(fd, backing) : lx_mount_restore(fd, type, backing);
}

static bool restore_mounts(const char *p, int backing)
{
    while (*p && *p != ';') {
        if (*p++ != ',')
            return false;
        char *end;
        unsigned long fd = strtoul(p, &end, 10);
        if (end == p || *end != ':' || fd > LX_MAX_FDS)
            return false;
        p = end + 1;
        unsigned long type = strtoul(p, &end, 10);
        if (end == p || *end != ':')
            return false;
        p = end + 1;
        uint64_t value = strtoull(p, &end, 16);
        if (end == p)
            return false;
        p = end;
        if (type == MOUNT_STATE_PATH || type == MOUNT_STATE_ROOT) {
            if (fd >= LX_MAX_FDS || lx.fds[fd].host < 0)
                return false;
            lx.fds[fd].mount_id = value;
            lx.fds[fd].at_mount_root = type == MOUNT_STATE_ROOT;
            continue;
        }
        if (type == MOUNT_STATE_NS_MOUNT || type == MOUNT_STATE_NS_UTS) {
            if (fd >= LX_MAX_FDS || lx.fds[fd].host < 0)
                return false;
            lx.fds[fd].ns = (lx_ns_token){ value, type == MOUNT_STATE_NS_MOUNT ? LX_NS_MOUNT : LX_NS_UTS };
            continue;
        }
        if (type == EXEC_TREE_ANCHOR) {
            if (fd >= LX_MAX_FDS || lx.fds[fd].host < 0 || !lx.fds[fd].mount_id || lx.fds[fd].tree_anchor ||
                value > LX_MAX_FDS || *p++ != ':')
                return false;
            char path[PATH_CAP];
            size_t len = 0;
            while (*p && *p != ',' && *p != ';') {
                if (len == sizeof path - 1 || !p[1] || !isxdigit((unsigned char)p[0]) || !isxdigit((unsigned char)p[1]))
                    return false;
                char byte[] = { p[0], p[1], 0 };
                unsigned long code = strtoul(byte, NULL, 16);
                if (!code)
                    return false;
                path[len++] = (char)code;
                p += 2;
            }
            if (!len || path[0] != '/')
                return false;
            path[len] = 0;
            if (!(value == LX_MAX_FDS ? lx_mount_restore_anchor((int)fd, backing++, path) :
                  restore_anchor_alias((int)fd, (unsigned)value, path)))
                return false;
            continue;
        }
        if (type != LX_FD_FS_CONTEXT && !pinned_mount_type((unsigned)type))
            return false;
        if (fd == LX_MAX_FDS) {
            if (!pinned_mount_type((unsigned)type) || value != fd || !restore_mount_object((int)fd, (unsigned)type, backing++))
                return false;
            continue;
        }
        lx_fd *file = &lx.fds[fd];
        if (file->host >= 0 || file->object || value > fd)
            return false;
        if (value == fd) {
            if (!restore_mount_object((int)fd, (unsigned)type, backing++))
                return false;
        } else {
            lx_fd_object *object = lx.fds[value].object;
            if (!object || object->type != type)
                return false;
            file->object = object;
            object->refs++;
        }
    }
    if (!*p)
        return true;
    if (strncmp(p, ";cwd=", 5))
        return false;
    p += 5;
    char cwd[PATH_CAP];
    size_t n = 0;
    while (*p) {
        if (!p[1] || n == sizeof cwd - 1)
            return false;
        char byte[] = { p[0], p[1], 0 };
        char *end;
        unsigned long value = strtoul(byte, &end, 16);
        if (*end || !value || value > 255)
            return false;
        cwd[n++] = (char)value;
        p += 2;
    }
    cwd[n] = 0;
    lx_mnt_set_cwd(cwd);
    return true;
}

bool lx_fs_init(void)
{
    root_init();
    for (int i = 0; i < LX_MAX_FDS; i++)
        lx.fds[i].host = -1;
    const char *exec = getenv("RELIFT_LINUX_EXEC");
    const char *mounts = exec ? strstr(exec, ";mnt=") : NULL;
    int base = -1;
    if (mounts) {
        char *end;
        long first = strtol(mounts + 5, &end, 10);
        if (first < 3 || first > LX_MAX_FDS)
            return false;
        base = (int)first;
        mounts = end;
    }
    if (!lx_mnt_init(lx.prog ? lx.prog->name : NULL, base, mounts ? base + 1 : -1))
        return false;
    const char *list = exec ? strstr(exec, "fds=") : NULL;
    if (list)
        list += 4;
    for (int i = 0; i < 3; i++) {
        if (list && !passed(list, i))
            continue;
        int64_t h = hio_dup(i, 16);
        lx.fds[i].host = h < 0 ? i : (int)h;
        lx_event_received(&lx.fds[i]);
    }
    for (const char *p = list; p && *p >= '0' && *p <= '9';) {
        char *end;
        long v = strtol(p, &end, 10);
        p = *end == ',' ? end + 1 : end;
        if (v < 3 || v >= LX_MAX_FDS)
            continue;
        int64_t h = hio_dup((int)v, 16);
        if (h >= 0) {
            hio_close((int)v);
            lx.fds[v].host = (int)h;
            lx_event_received(&lx.fds[v]);
        } else if (mounts) {
            return false;
        }
    }
    return (!mounts || restore_mounts(mounts, base + 2)) && lx_timerfd_restore(exec ? strstr(exec, ";tfd=") : NULL);
}

static int64_t host_path(const char *guest, char *out, size_t cap, bool follow);
static int64_t alloc_fd(int host, int min, bool cloexec);
static size_t guest_name(char *path, size_t len);
static int64_t sys_close(rl_ctx *c, uint8_t *mem, const uint64_t a[6]);
static int64_t iov_get(uint64_t addr, uint64_t cnt, uint64_t (*v)[2], uint64_t *total, uint32_t need);

static bool fd_open(const lx_fd *file)
{
    return file->host >= 0 || file->virt || file->vdir || file->object;
}

/** @brief One entry per installed mount object, including objects awaiting the last I/O unpin. Guarded by lx_big. */
static lx_fd_object *mount_objects;

typedef struct lx_tree_anchor {
    lx_fd_object *object;
    unsigned refs;
    char path[];
} lx_tree_anchor;

static lx_tree_anchor *retain_anchor(lx_tree_anchor *anchor)
{
    if (anchor)
        anchor->refs++;
    return anchor;
}

static lx_tree_anchor *new_anchor(lx_fd_object *object, const char *path)
{
    size_t len = strlen(path) + 1;
    lx_tree_anchor *anchor = malloc(sizeof *anchor + len);
    if (!anchor)
        return NULL;
    anchor->object = object;
    anchor->refs = 1;
    memcpy(anchor->path, path, len);
    return anchor;
}

static void track_mount_object(lx_fd_object *object)
{
    object->prev = &mount_objects;
    object->next = mount_objects;
    if (mount_objects)
        mount_objects->prev = &object->next;
    mount_objects = object;
}

bool lx_fd_restore_mount_anchor(int fd, void *data, void (*destroy)(void *), int backing, const char *path)
{
    lx_fd_object *object = malloc(sizeof *object);
    lx_tree_anchor *anchor = object ? new_anchor(object, path) : NULL;
    if (!anchor) {
        free(object);
        destroy(data);
        hio_close(backing);
        return false;
    }
    *object = (lx_fd_object){ .data = data, .destroy = destroy, .backing = backing, .type = LX_FD_DETACHED_MOUNT, .refs = 1 };
    lx.fds[fd].tree_anchor = anchor;
    track_mount_object(object);
    return true;
}

static bool restore_anchor_alias(int fd, unsigned source, const char *path)
{
    lx_fd *slot = &lx.fds[source];
    lx_fd_object *object = slot->tree_anchor ? slot->tree_anchor->object : slot->object;
    if (!object || object->type != LX_FD_DETACHED_MOUNT)
        return false;
    lx_tree_anchor *anchor = new_anchor(object, path);
    if (!anchor)
        return false;
    object->refs++;
    lx.fds[fd].tree_anchor = anchor;
    return true;
}

void lx_fd_mount_refs(bool acquire)
{
    for (lx_fd_object *object = mount_objects; object; object = object->next) {
        if (object->type == LX_FD_MOUNT_NS)
            lx_mnt_ns_ref(object->data, acquire);
        else
            lx_detached_ref(object->data, acquire);
    }
}

static void put_object(lx_fd_object *object)
{
    if (object && !--object->refs) {
        if (object->prev) {
            *object->prev = object->next;
            if (object->next)
                object->next->prev = object->prev;
        }
        object->destroy(object->data);
        if (object->backing >= 0)
            hio_close(object->backing);
        free(object);
    }
}

static int64_t duplicate_object(const lx_fd *file, int min, bool cloexec)
{
    int64_t fd = alloc_fd(-1, min, cloexec);
    if (fd >= 0) {
        lx.fds[fd].object = file->object;
        file->object->refs++;
    }
    return fd;
}

int64_t lx_dup_cloexec(int fd)
{
    const lx_fd *file = lx_io_fd(fd);
    if (!file)
        return -L_EBADF;
    if (file->object) {
        lx_mutex_lock(&lx_big);
        int64_t duplicate = duplicate_object(file, 0, true);
        lx_mutex_unlock(&lx_big);
        return duplicate;
    }
    int h = file->host;
    if (h < 0)
        return -L_EBADF;
    int64_t n = hio_dup(h, 0);
    if (n < 0)
        return n;
    lx_mutex_lock(&lx_big);
    uint8_t records = file->records;
    int64_t g = alloc_fd((int)n, 0, true);
    if (g >= 0) {
        lx.fds[g].records = records;
        lx.fds[g].mount_id = file->mount_id;
        lx.fds[g].at_mount_root = file->at_mount_root;
        lx.fds[g].ns = file->ns;
        lx.fds[g].managed_eventfd = file->managed_eventfd;
        lx.fds[g].tree_anchor = retain_anchor(file->tree_anchor);
        lx.fds[g].timer = lx_timerfd_ref(file->timer);
    }
    lx_mutex_unlock(&lx_big);
    if (g >= 0 && records == LX_RECORDS_PIDFD)
        lx_pidfd_dup(h, (int)n);
    else if (g >= 0 && records == LX_RECORDS_SIGNALFD)
        lx_signalfd_dup(h, (int)n);
    return g;
}

int64_t lx_fd_install_records_locked(int64_t host, bool cloexec, uint8_t records)
{
    if (host < 0)
        return host;
    int64_t fd = alloc_fd((int)host, 0, cloexec);
    if (fd >= 0)
        lx.fds[fd].records = records;
    return fd;
}

int64_t lx_fd_install(int host, bool cloexec)
{
    lx_mutex_lock(&lx_big);
    int64_t r = alloc_fd(host, 0, cloexec);
    if (r >= 0)
        lx_event_received(&lx.fds[r]);
    lx_mutex_unlock(&lx_big);
    return r;
}

int64_t lx_fd_install_object_locked(unsigned type, void *data, void (*destroy)(void *), bool cloexec, int backing, int min)
{
    lx_fd_object *object = malloc(sizeof *object);
    if (!object) {
        destroy(data);
        if (backing >= 0)
            hio_close(backing);
        return -L_ENOMEM;
    }
    *object = (lx_fd_object){ .data = data, .destroy = destroy, .type = type, .refs = 1, .backing = backing };
    int64_t fd = alloc_fd(-1, min, cloexec);
    if (fd >= 0) {
        lx.fds[fd].object = object;
        if (pinned_mount_type(type))
            track_mount_object(object);
    }
    if (fd < 0)
        put_object(object);
    return fd;
}

int64_t lx_fd_install_object(unsigned type, void *data, void (*destroy)(void *), bool cloexec, int backing, int min)
{
    lx_mutex_lock(&lx_big);
    int64_t fd = lx_fd_install_object_locked(type, data, destroy, cloexec, backing, min);
    lx_mutex_unlock(&lx_big);
    return fd;
}

int64_t lx_fd_get_object(int fd, unsigned type, void **data)
{
    const lx_fd *file = lx_io_fd(fd);
    if (!file || !fd_open(file))
        return -L_EBADF;
    if (!file->object || file->object->type != type)
        return -L_EINVAL;
    *data = file->object->data;
    return 0;
}

void lx_fd_close(int fd)
{
    lx_mutex_lock(&lx_big);
    sys_close(NULL, NULL, (uint64_t[6]){ (uint64_t)fd });
    lx_mutex_unlock(&lx_big);
}

size_t lx_guest_name(char *path, size_t len) { return guest_name(path, len); }

int64_t lx_iov_get(uint64_t addr, uint64_t cnt, uint64_t (*v)[2], uint64_t *total, uint32_t need) { return iov_get(addr, cnt, v, total, need); }

int64_t lx_host_path(const char *path, char *out, size_t cap) { return host_path(path, out, cap, true); }

static int dir_arg(int64_t dirfd, const char *path, int *host);

int64_t lx_host_path_at(const char *path, char *out, size_t cap, bool follow) { return host_path(path, out, cap, follow); }

int lx_dir_arg(int64_t dirfd, const char *path, int *host) { return dir_arg(dirfd, path, host); }

typedef struct lx_open {
    lx_fd file;
    unsigned refs;
    int fd;
    struct lx_open *next, **prev;
} lx_open;

typedef struct io_scope {
    int first;
    lx_open *one;
    lx_open **many;
    bool oom;
} io_scope;

static _Thread_local io_scope *current_io;
static lx_open *active;

static bool holds_mount(const lx_fd *file, uint64_t id, bool writers_only)
{
    if (file->object && file->object->type == LX_FD_DETACHED_MOUNT)
        return !writers_only && lx_detached_id(file->object->data) == id;
    if (file->mount_id != id || file->host < 0)
        return false;
    if (!writers_only)
        return true;
    int64_t flags = hio_get_status_flags(file->host);
    return flags >= 0 && (flags & L_O_ACCMODE) != L_O_RDONLY;
}

bool lx_fs_mount_busy(uint64_t id, bool writers_only)
{
    for (int fd = 0; fd < LX_MAX_FDS; fd++)
        if (holds_mount(&lx.fds[fd], id, writers_only))
            return true;
    for (const lx_open *o = active; o; o = o->next)
        if (holds_mount(&o->file, id, writers_only))
            return true;
    return lx_vma_mount_busy(id, writers_only);
}

static int64_t dispose(lx_fd *file)
{
    if (file->dir)
        hio_dir_close(file->dir);
    free(file->vdir);
    put_object(file->object);
    if (file->tree_anchor && !--file->tree_anchor->refs) {
        put_object(file->tree_anchor->object);
        free(file->tree_anchor);
    }
    lx_timerfd_drop(file->timer);
    if (file->records == LX_RECORDS_SIGNALFD && file->host >= 0)
        lx_signalfd_drop(file->host);
    if (file->records == LX_RECORDS_PIDFD && file->host >= 0)
        lx_pidfd_drop(file->host);
    return file->host < 0 ? 0 : hio_close(file->host);
}

static void unpin(int fd, lx_open *o)
{
    if (--o->refs)
        return;
    lx_fd *slot = &lx.fds[fd];
    if (slot->inflight == o) {
        slot->inflight = NULL;
        slot->kind = o->file.kind;
        slot->rcv_timeout_ns = o->file.rcv_timeout_ns;
        slot->snd_timeout_ns = o->file.snd_timeout_ns;
        if (slot->virt)
            slot->virt_pos = o->file.virt_pos;
    } else if (o->file.records == LX_RECORDS_MQ) {
        lx_mq_close(o->file.host, LX_MQ_RELEASE);
    } else {
        dispose(&o->file);
    }
    *o->prev = o->next;
    if (o->next)
        o->next->prev = o->prev;
    free(o);
}

void lx_io_fork_child(void)
{
    while (active) {
        active->refs = 1;
        unpin(active->fd, active);
    }
}

static void release_io(io_scope *scope)
{
    if (!scope || !scope->one)
        return;
    lx_mutex_lock(&lx_big);
    unpin(scope->first, scope->one);
    if (scope->many)
        for (int fd = 0; fd < LX_MAX_FDS; fd++)
            if (scope->many[fd])
                unpin(fd, scope->many[fd]);
    lx_mutex_unlock(&lx_big);
    free(scope->many);
    *scope = (io_scope){ .first = -1, .oom = scope->oom };
}

int64_t lx_io_call(lx_sys_fn *fn, rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    io_scope scope = { .first = -1 };
    io_scope *outer = current_io;
    current_io = &scope;
    int64_t result = fn(c, mem, a);
    current_io = outer;
    release_io(&scope);
    return scope.oom ? -L_ENOMEM : result;
}

static lx_fd *pin_locked(int fd)
{
    if (fd < 0 || fd >= LX_MAX_FDS)
        return NULL;
    lx_fd *slot = &lx.fds[fd];
    io_scope *s = current_io;
    if (!s)
        return slot;
    if (fd == s->first)
        return &s->one->file;
    if (s->many && s->many[fd])
        return &s->many[fd]->file;
    if (s->one && !s->many) {
        s->many = calloc(LX_MAX_FDS, sizeof *s->many);
        if (!s->many) {
            s->oom = true;
            return NULL;
        }
    }
    lx_open *o = slot->inflight;
    if (!o && fd_open(slot)) {
        o = malloc(sizeof *o);
        if (o) {
            *o = (lx_open){ .file = *slot, .fd = fd, .prev = &active, .next = active };
            if (active)
                active->prev = &o->next;
            active = o;
            slot->inflight = o;
            o->file.dir = NULL;
        } else {
            s->oom = true;
        }
    }
    if (o)
        o->refs++;
    if (!o)
        return NULL;
    if (!s->one) {
        s->first = fd;
        s->one = o;
    } else {
        s->many[fd] = o;
    }
    return &o->file;
}

lx_fd *lx_io_fd(int fd)
{
    io_scope *s = current_io;
    if (!s || fd < 0 || fd >= LX_MAX_FDS || fd == s->first || (s->many && s->many[fd]))
        return pin_locked(fd);
    lx_mutex_lock(&lx_big);
    lx_fd *file = pin_locked(fd);
    lx_mutex_unlock(&lx_big);
    return file;
}

void *lx_fd_mount_ns_id(uint64_t id)
{
    void *data = NULL;
    lx_mutex_lock(&lx_big);
    for (int i = 0; i < LX_MAX_FDS; ++i) {
        const lx_fd_object *object = lx.fds[i].object;
        if (object && object->type == LX_FD_MOUNT_NS && lx_mnt_query_id(object->data) == id) {
            const lx_fd *file = pin_locked(i);
            if (file)
                data = file->object->data;
            break;
        }
    }
    lx_mutex_unlock(&lx_big);
    return data;
}

static int object_leader(const lx_fd_object *object)
{
    int first = -1;
    for (int i = 0; i < LX_MAX_FDS; i++) {
        if (lx.fds[i].object != object)
            continue;
        if (!lx.fds[i].cloexec)
            return i;
        if (first < 0)
            first = i;
    }
    return first;
}

static int anchor_leader(const lx_fd_object *object, bool surviving)
{
    for (int i = 0; i < LX_MAX_FDS; i++)
        if (lx.fds[i].tree_anchor && lx.fds[i].tree_anchor->object == object && (!surviving || !lx.fds[i].cloexec))
            return i;
    return -1;
}

static int save_exec_fds(int (*keep)[2], char *state, size_t cap)
{
    int n = 0, base = 3;
    size_t at = (size_t)snprintf(state, cap, ";fds=");
    for (int i = 0; i < LX_MAX_FDS; i++) {
        if (lx.fds[i].host < 0 || lx.fds[i].cloexec)
            continue;
        lx_fd *file = pin_locked(i);
        if (!file)
            return -L_ENOMEM;
        if (at >= cap)
            return -L_E2BIG;
        at += (size_t)snprintf(state + at, cap - at, n ? ",%d" : "%d", i);
        keep[n][0] = i;
        keep[n++][1] = file->host;
        if (i >= base)
            base = i + 1;
    }
    if (at >= cap)
        return -L_E2BIG;
    int timers = lx_timerfd_save(state + at, cap - at);
    if (timers < 0)
        return timers;
    at += (size_t)timers;
    at += (size_t)snprintf(state + at, cap - at, ";mnt=%d", base);
    lx_mnt_backings(&keep[n][1], &keep[n + 1][1]);
    keep[n++][0] = base++;
    keep[n++][0] = base++;
    for (int i = 0; i < LX_MAX_FDS; i++) {
        lx_fd *slot = &lx.fds[i];
        if (!slot->object) {
            if (slot->cloexec || slot->host < 0)
                continue;
            if (slot->mount_id) {
                if (at >= cap)
                    return -L_E2BIG;
                at += (size_t)snprintf(state + at, cap - at, ",%d:%d:%llx", i, slot->at_mount_root ? MOUNT_STATE_ROOT : MOUNT_STATE_PATH,
                                       (unsigned long long)slot->mount_id);
            }
            if (slot->ns.type) {
                if (at >= cap)
                    return -L_E2BIG;
                at += (size_t)snprintf(state + at, cap - at, ",%d:%d:%llx", i, slot->ns.type == LX_NS_MOUNT ? MOUNT_STATE_NS_MOUNT : MOUNT_STATE_NS_UTS,
                                       (unsigned long long)slot->ns.id);
            }
            continue;
        }
        if (slot->object->type == LX_FD_IO_URING)
            continue;
        if (at >= cap)
            return -L_E2BIG;
        int leader = object_leader(slot->object);
        if (slot->cloexec && (leader != i || !pinned_mount_type(slot->object->type)))
            continue;
        if (slot->cloexec && anchor_leader(slot->object, true) >= 0)
            continue;
        if (leader == i) {
            if (n >= EXEC_KEEP_CAP)
                return -L_E2BIG;
            if (!pin_locked(i))
                return -L_ENOMEM;
            keep[n][0] = base++;
            keep[n++][1] = slot->object->backing;
        }
        int fd = slot->cloexec ? LX_MAX_FDS : i;
        at += (size_t)snprintf(state + at, cap - at, ",%d:%u:%x", fd, slot->object->type, (unsigned)(slot->cloexec ? fd : leader));
    }
    for (int i = 0; i < LX_MAX_FDS; i++) {
        const lx_tree_anchor *anchor = lx.fds[i].tree_anchor;
        if (!anchor || lx.fds[i].cloexec)
            continue;
        int leader = object_leader(anchor->object);
        if (leader < 0 || lx.fds[leader].cloexec)
            leader = anchor_leader(anchor->object, true);
        unsigned source = (unsigned)leader;
        if (leader == i) {
            if (n >= EXEC_KEEP_CAP)
                return -L_E2BIG;
            keep[n][0] = base++;
            keep[n++][1] = anchor->object->backing;
            source = LX_MAX_FDS;
        }
        if (at >= cap)
            return -L_E2BIG;
        at += (size_t)snprintf(state + at, cap - at, ",%d:%d:%x:", i, EXEC_TREE_ANCHOR, source);
        for (const unsigned char *p = (const unsigned char *)anchor->path; *p && at < cap; p++)
            at += (size_t)snprintf(state + at, cap - at, "%02x", (unsigned)*p);
    }
    for (lx_fd_object *object = mount_objects; object; object = object->next) {
        if (object_leader(object) >= 0 || anchor_leader(object, true) >= 0)
            continue;
        int leader = anchor_leader(object, false);
        if (leader < 0)
            return -L_EBUSY;
        if (n >= EXEC_KEEP_CAP || at >= cap)
            return -L_E2BIG;
        if (!pin_locked(leader))
            return -L_ENOMEM;
        keep[n][0] = base++;
        keep[n++][1] = object->backing;
        at += (size_t)snprintf(state + at, cap - at, ",%d:%u:%x", LX_MAX_FDS, object->type, (unsigned)LX_MAX_FDS);
    }
    char cwd[PATH_CAP];
    if (lx_mnt_cwd(cwd, sizeof cwd)) {
        if (at >= cap)
            return -L_E2BIG;
        at += (size_t)snprintf(state + at, cap - at, ";cwd=");
        for (const unsigned char *p = (const unsigned char *)cwd; *p && at < cap; p++)
            at += (size_t)snprintf(state + at, cap - at, "%02x", (unsigned)*p);
    }
    return at < cap ? n : -L_E2BIG;
}

int lx_fs_exec_fds(int (*keep)[2], char *state, size_t cap)
{
    lx_mutex_lock(&lx_big);
    int result = save_exec_fds(keep, state, cap);
    lx_mutex_unlock(&lx_big);
    return result;
}

static int64_t drop_fd(int fd)
{
    lx_fd *slot = &lx.fds[fd];
    if (slot->virt && lx.pending_lib == slot->virt)
        lx.pending_lib = NULL;
    int64_t result = 0;
    if (slot->records == LX_RECORDS_MQ)
        result = lx_mq_close(slot->host, slot->inflight ? LX_MQ_FLUSH : LX_MQ_CLOSE);
    else if (!slot->inflight)
        result = dispose(slot);
    else if (slot->dir)
        hio_dir_close(slot->dir);
    *slot = (lx_fd){ .host = -1 };
    return result;
}

void lx_fs_shutdown(void)
{
    for (int i = 0; i < LX_MAX_FDS; i++)
        drop_fd(i);
}

int lx_host_fd(int fd)
{
    lx_fd *file = lx_io_fd(fd);
    return file ? file->host : -1;
}

static int64_t alloc_fd(int host, int min, bool cloexec)
{
    for (int i = min < 0 ? 0 : min; i < LX_MAX_FDS; i++)
        if (!fd_open(&lx.fds[i])) {
            lx.fds[i] = (lx_fd){ .host = host, .cloexec = cloexec };
            return i;
        }
    if (host >= 0)
        hio_close(host);
    return -L_EMFILE;
}

const char *lx_vdir_fd(int fd)
{
    lx_fd *file = lx_io_fd(fd);
    return file ? file->vdir : NULL;
}

const rl_linux_module *lx_virt_fd(int fd)
{
    lx_fd *file = lx_io_fd(fd);
    return file ? file->virt : NULL;
}

/** @brief The paths the loader's configuration lives at: a dynamic program finds none, whatever the machine under it has. */
static const char *const loader_absent[] = { "/etc/ld.so.cache", "/etc/ld.so.preload", "/etc/ld.so.conf" };

/** @brief Writes the lexically normalized absolute path (no ".", ".." or doubled slashes) to out; false for a relative or too long path. */
static bool normalize(const char *path, char *out, size_t cap)
{
    if (path[0] != '/')
        return false;
    size_t n = 0;
    const char *p = path;
    while (*p) {
        while (*p == '/')
            p++;
        const char *e = p;
        while (*e && *e != '/')
            e++;
        size_t len = (size_t)(e - p);
        if (len == 0) {
            break;
        } else if (len == 1 && p[0] == '.') {
        } else if (len == 2 && p[0] == '.' && p[1] == '.') {
            while (n > 0 && out[n - 1] != '/')
                n--;
            if (n > 0)
                n--;
        } else {
            if (n + 1 + len + 1 > cap)
                return false;
            out[n++] = '/';
            memcpy(out + n, p, len);
            n += len;
        }
        p = e;
    }
    if (n == 0)
        out[n++] = '/';
    out[n] = 0;
    return true;
}

/** @brief The first components that stay the host's under a guest root: the kernel's views and the scratch directories. */
static const char *const root_passthrough[] = { "proc", "dev", "sys", "tmp", "run" };

/** @brief Whether the normalized absolute guest path lies in the guest root: the root holds its first component and that is not a host view. */
static bool in_root(const char *norm)
{
    const char *first = norm + 1;
    size_t len = strcspn(first, "/");
    if (len == 0)
        return true;
    for (size_t i = 0; i < sizeof root_passthrough / sizeof *root_passthrough; i++)
        if (strlen(root_passthrough[i]) == len && memcmp(first, root_passthrough[i], len) == 0)
            return false;
    char host[PATH_CAP];
    if (lx.root_len + 1 + len >= sizeof host)
        return false;
    memcpy(host, lx.root, lx.root_len);
    host[lx.root_len] = '/';
    memcpy(host + lx.root_len + 1, first, len);
    host[lx.root_len + 1 + len] = 0;
    l_stat st;
    return hio_stat(HIO_CWD, host, true, &st) == 0;
}

/**
 * @brief The host path of a guest path under the guest root: an absolute
 * path in the root (in_root) is looked up component by component below
 * it, its symbolic links read and followed as the guest sees them (an
 * absolute target starts again at the root, at most 40 of them), the last
 * component's only when follow is set; any other path is the host's as it
 * is. A relative path stays relative to the host's working directory,
 * which getcwd reports as a guest path. 0, or -ENAMETOOLONG or -ELOOP.
 */
static int64_t mnt_walk(const char *guest, char *out, size_t cap, bool follow, char *resolved);
static const char *base_of(const char *path);

static int64_t mnt_path(const char *guest, char *out, size_t cap, bool follow) { return mnt_walk(guest, out, cap, follow, NULL); }

static int64_t host_path(const char *guest, char *out, size_t cap, bool follow)
{
    if (lx_mnt_active())
        return mnt_path(guest, out, cap, follow);
    char norm[PATH_CAP];
    if (!lx.root || guest[0] != '/' || !normalize(guest, norm, sizeof norm) || !in_root(norm)) {
        size_t n = strlen(guest);
        if (n >= cap)
            return -L_ENAMETOOLONG;
        memcpy(out, guest, n + 1);
        return 0;
    }
    size_t glen = strlen(guest);
    bool slash = glen > 1 && guest[glen - 1] == '/';
    char done[PATH_CAP], rest[PATH_CAP];
    size_t dlen = 0;
    done[0] = 0;
    memcpy(rest, norm, strlen(norm) + 1);
    int links = 0;
    const char *p = rest;
    for (;;) {
        while (*p == '/')
            p++;
        if (!*p)
            break;
        size_t len = strcspn(p, "/");
        if (len == 2 && p[0] == '.' && p[1] == '.') {
            while (dlen > 0 && done[dlen - 1] != '/')
                dlen--;
            if (dlen > 0)
                dlen--;
            done[dlen] = 0;
            p += len;
            continue;
        }
        if (len == 1 && p[0] == '.') {
            p += len;
            continue;
        }
        if (dlen + 1 + len >= sizeof done)
            return -L_ENAMETOOLONG;
        size_t mark = dlen;
        done[dlen++] = '/';
        memcpy(done + dlen, p, len);
        dlen += len;
        done[dlen] = 0;
        p += len;
        bool last = strspn(p, "/") == strlen(p);
        if (last && !follow)
            continue;
        char host[PATH_CAP], target[PATH_CAP];
        if (lx.root_len + dlen >= sizeof host)
            return -L_ENAMETOOLONG;
        memcpy(host, lx.root, lx.root_len);
        memcpy(host + lx.root_len, done, dlen + 1);
        l_stat st;
        if (hio_stat(HIO_CWD, host, true, &st) != 0 || (st.st_mode & L_S_IFMT) != L_S_IFLNK)
            continue;
        if (++links > 40)
            return -L_ELOOP;
        int64_t n = hio_readlink(HIO_CWD, host, target, sizeof target - 1);
        if (n <= 0)
            continue;
        target[n] = 0;
        char next[PATH_CAP];
        size_t tail = strlen(p);
        if (target[0] == '/') {
            dlen = 0;
        } else {
            dlen = mark;
        }
        done[dlen] = 0;
        if ((size_t)n + 1 + tail >= sizeof next)
            return -L_ENAMETOOLONG;
        memcpy(next, target, (size_t)n);
        next[n] = '/';
        memcpy(next + n + 1, p, tail + 1);
        memcpy(rest, next, strlen(next) + 1);
        p = rest;
    }
    if (dlen == 0) {
        done[0] = '/';
        done[1] = 0;
        dlen = 1;
    }
    if (!in_root(done)) {
        if (dlen + 1 >= cap)
            return -L_ENAMETOOLONG;
        memcpy(out, done, dlen + 1);
        return 0;
    }
    size_t n = lx.root_len + (dlen == 1 ? 0 : dlen);
    if (n + 2 >= cap)
        return -L_ENAMETOOLONG;
    memcpy(out, lx.root, lx.root_len);
    if (dlen == 1)
        out[lx.root_len] = 0;
    else
        memcpy(out + lx.root_len, done, dlen + 1);
    if (slash || dlen == 1) {
        out[n] = '/';
        out[n + 1] = 0;
    }
    return 0;
}

/** @brief The guest's name for a host path: a path below the guest root loses the root's prefix, any other stays; in place, returns the new length. */
static size_t guest_name(char *path, size_t len)
{
    if (lx_mnt_active()) {
        char g[PATH_CAP];
        if (lx_mnt_guest_name(path, g, sizeof g)) {
            size_t n = strlen(g);
            memcpy(path, g, n + 1);
            return n;
        }
        return len;
    }
    if (!lx.root || len < lx.root_len || memcmp(path, lx.root, lx.root_len) != 0)
        return len;
    if (len == lx.root_len) {
        path[0] = '/';
        path[1] = 0;
        return 1;
    }
    if (path[lx.root_len] != '/')
        return len;
    memmove(path, path + lx.root_len, len - lx.root_len + 1);
    return len - lx.root_len;
}

/**
 * @brief host_path while the guest's mount table is active: the path is
 * made absolute against the guest's working directory, then walked in
 * guest path space component by component, each prefix mapped through the
 * deepest mount covering it, its symbolic links read and followed as the
 * guest sees them (an absolute target starts again at /, at most 40), the
 * last component's only when follow is set. The mount the walk ends in is
 * recorded for lx_mnt_write_ok. 0, or -ENAMETOOLONG or -ELOOP.
 */
/** @brief A resolved guest path through the mount table; under the guest root's own mount, a first component the root does not hold stays the host's, as without the table (in_root). */
typedef struct root_memo {
    size_t len;
    char first[NAME_CAP];
    bool in;
} root_memo;

static int64_t map_guest(const char *done, char *out, size_t cap, lx_mnt_hit *hit, root_memo *memo)
{
    int64_t rc = lx_mnt_map(done, out, cap, hit);
    if (rc < 0 || hit->kind != LX_MNT_ROOT || !lx.root)
        return rc;
    size_t len = strcspn(done + 1, "/");
    if (memo->len != len || memcmp(memo->first, done + 1, len) != 0) {
        if (len >= sizeof memo->first)
            return rc;
        memcpy(memo->first, done + 1, len);
        memo->first[len] = 0;
        memo->len = len;
        memo->in = in_root(done);
    }
    if (memo->in)
        return rc;
    size_t n = strlen(done);
    if (n >= cap)
        return -L_ENAMETOOLONG;
    memcpy(out, done, n + 1);
    return 0;
}

static int64_t mnt_walk_from(const char *guest, char *out, size_t cap, bool follow, char *resolved,
                            void *detached, const char *start, bool *inside)
{
    char abs[PATH_CAP], rest[PATH_CAP], done[PATH_CAP], host[PATH_CAP], target[PATH_CAP];
    if (guest[0] == '/') {
        if (strlen(guest) >= sizeof abs)
            return -L_ENAMETOOLONG;
        strcpy(abs, guest);
    } else {
        char cwd[PATH_CAP];
        const char *base = detached ? start : base_of(guest);
        if (base)
            snprintf(cwd, sizeof cwd, "%s", base);
        else if (!lx_mnt_cwd(cwd, sizeof cwd))
            strcpy(cwd, "/");
        if ((size_t)snprintf(abs, sizeof abs, "%s/%s", strcmp(cwd, "/") ? cwd : "", guest) >= sizeof abs)
            return -L_ENAMETOOLONG;
    }
    size_t glen = strlen(guest);
    bool slash = glen > 1 && guest[glen - 1] == '/';
    strcpy(rest, abs);
    size_t dlen = 0;
    done[0] = 0;
    int links = 0;
    lx_mnt_hit hit;
    root_memo memo = { .len = SIZE_MAX };
    const char *p = rest;
    for (;;) {
        while (*p == '/')
            p++;
        if (!*p)
            break;
        size_t len = strcspn(p, "/");
        if (len == 2 && p[0] == '.' && p[1] == '.') {
            while (dlen > 0 && done[dlen - 1] != '/')
                dlen--;
            if (dlen > 0)
                dlen--;
            done[dlen] = 0;
            p += len;
            continue;
        }
        if (len == 1 && p[0] == '.') {
            p += len;
            continue;
        }
        if (dlen + 1 + len >= sizeof done)
            return -L_ENAMETOOLONG;
        size_t mark = dlen;
        done[dlen++] = '/';
        memcpy(done + dlen, p, len);
        dlen += len;
        done[dlen] = 0;
        p += len;
        bool last = strspn(p, "/") == strlen(p);
        if (last && !follow)
            continue;
        int64_t rc = detached ? lx_detached_map(detached, done, host, sizeof host, &hit) : map_guest(done, host, sizeof host, &hit, &memo);
        if (rc < 0)
            return rc;
        l_stat st;
        if (hio_stat(HIO_CWD, host, true, &st) != 0 || (st.st_mode & L_S_IFMT) != L_S_IFLNK)
            continue;
        if (++links > 40)
            return -L_ELOOP;
        int64_t n = hio_readlink(HIO_CWD, host, target, sizeof target - 1);
        if (n <= 0)
            continue;
        target[n] = 0;
        char next[PATH_CAP];
        size_t tail = strlen(p);
        if (target[0] == '/')
            detached = NULL;
        dlen = target[0] == '/' ? 0 : mark;
        done[dlen] = 0;
        if ((size_t)n + 1 + tail >= sizeof next)
            return -L_ENAMETOOLONG;
        memcpy(next, target, (size_t)n);
        next[n] = '/';
        memcpy(next + n + 1, p, tail + 1);
        memcpy(rest, next, strlen(next) + 1);
        p = rest;
    }
    if (dlen == 0) {
        done[0] = '/';
        done[1] = 0;
    }
    if (resolved)
        strcpy(resolved, done);
    int64_t rc = detached ? lx_detached_map(detached, done, out, cap, &hit) : map_guest(done, out, cap, &hit, &memo);
    if (rc < 0)
        return rc;
    lx_mnt_note(&hit);
    if (inside)
        *inside = detached != NULL;
    size_t n = strlen(out);
    if (slash && n > 1 && out[n - 1] != '/') {
        if (n + 1 >= cap)
            return -L_ENAMETOOLONG;
        out[n] = '/';
        out[n + 1] = 0;
    }
    return 0;
}

static int64_t mnt_walk(const char *guest, char *out, size_t cap, bool follow, char *resolved)
{
    return mnt_walk_from(guest, out, cap, follow, resolved, NULL, NULL, NULL);
}

static lx_fd_object *tree_dir(const lx_fd *file)
{
    if (!file)
        return NULL;
    if (file->tree_anchor)
        return file->tree_anchor->object;
    return file->object && file->object->type == LX_FD_DETACHED_MOUNT ? file->object : NULL;
}

static bool tree_dir_rebase(const lx_fd *file, lx_fd_object *tree, char base[PATH_CAP])
{
    char backing[PATH_CAP], actual[PATH_CAP];
    lx_mnt_hit hit;
    strcpy(base, file->tree_anchor->path);
    for (;;) {
        if (lx_detached_map(tree->data, base, backing, sizeof backing, &hit) < 0 || hit.id != file->mount_id)
            return false;
        if (hit.at_root)
            break;
        char *slash = strrchr(base, '/');
        if (!slash || !slash[1])
            return false;
        if (slash == base)
            slash++;
        *slash = 0;
    }
    if (hio_fd_path(file->host, actual, sizeof actual) < 0)
        return false;
    size_t n = strlen(backing);
    if (n == 1 && backing[0] == '/')
        n = 0;
    if (strncmp(actual, backing, n) || (actual[n] && actual[n] != '/'))
        return false;
    const char *suffix = actual + n;
    size_t prefix = (base[1] || !*suffix) ? strlen(base) : 0;
    size_t len = strlen(suffix);
    if (prefix + len >= PATH_CAP)
        return false;
    memcpy(base + prefix, suffix, len + 1);
    return true;
}

static int64_t tree_walk(const lx_fd *file, lx_fd_object *tree, const char *path, char out[PATH_CAP],
                         bool follow, char *resolved, bool *inside)
{
    char base[PATH_CAP] = "/";
    if (file->tree_anchor) {
        char host[PATH_CAP], checked[PATH_CAP];
        bool still_inside;
        l_stat held, current;
        if (!tree_dir_rebase(file, tree, base) ||
            mnt_walk_from(base, host, sizeof host, true, checked, tree->data, "/", &still_inside) < 0 ||
            !still_inside || strcmp(base, checked) || lx_mnt_last().id != file->mount_id ||
            hio_fstat(file->host, &held) < 0 || hio_stat(HIO_CWD, host, true, &current) < 0 ||
            held.st_dev != current.st_dev || held.st_ino != current.st_ino)
            return -L_ESTALE;
    }
    return mnt_walk_from(path, out, PATH_CAP, follow, resolved, tree->data, base, inside);
}

int64_t lx_mnt_resolve(const char *guest, bool follow, char *resolved, char *host, size_t cap) { return mnt_walk(guest, host, cap, follow, resolved); }

/** @brief Records the guest working directory chdir reached, as a resolved guest path. */
static void mnt_chdir(const char *path)
{
    char resolved[PATH_CAP], host[PATH_CAP];
    if (mnt_walk(path, host, sizeof host, true, resolved) == 0)
        lx_mnt_set_cwd(resolved);
}

/** @brief The module of the program that answers to the absolute path, NULL when none does. */
static const rl_linux_module *module_at(const char *path)
{
    char norm[PATH_CAP];
    if (!lx.prog || !normalize(path, norm, sizeof norm))
        return NULL;
    for (uint32_t i = 0; i < lx.prog->module_count; i++) {
        const rl_linux_module *m = &lx.prog->modules[i];
        for (uint32_t k = 0; k < m->path_count; k++)
            if (strcmp(m->paths[k], norm) == 0)
                return m;
    }
    return NULL;
}

static bool vdir_exists(const char *dir);

/** @brief Whether the absolute guest path names a file or directory of the guest root itself (a directory the import's files lie in is then the root's real one, with every file in it). */
static bool root_real(const char *path)
{
    if (!lx.root || path[0] != '/')
        return false;
    char hp[PATH_CAP];
    if (host_path(path, hp, sizeof hp, true) != 0 || strncmp(hp, lx.root, lx.root_len) != 0)
        return false;
    l_stat st;
    return hio_stat(HIO_CWD, hp, false, &st) == 0;
}

/** @brief Whether the file name is a shared object's: it has a ".so" that ends the name or a version suffix. */
static bool shared_object_name(const char *leaf)
{
    for (const char *p = strstr(leaf, ".so"); p; p = strstr(p + 1, ".so"))
        if (p[3] == 0 || p[3] == '.')
            return true;
    return false;
}

/** @brief Whether some module of the program is named leaf (a file of that name elsewhere is a probe miss of the loader's search). */
static bool module_named(const char *leaf)
{
    for (uint32_t i = 0; i < lx.prog->module_count; i++) {
        const rl_linux_module *m = &lx.prog->modules[i];
        for (uint32_t k = 0; k < m->path_count; k++) {
            const char *p = strrchr(m->paths[k], '/');
            if (strcmp(p ? p + 1 : m->paths[k], leaf) == 0)
                return true;
        }
    }
    return false;
}

/**
 * @brief What a dynamic program's open of a path that is not a module
 * finds: the loader's configuration and the probes of its library search
 * find nothing (a miss must not reach a file of the machine the program
 * runs on, whose libraries are not the ones the program was lifted with),
 * as does any other name in a directory the import's files lie in, and a
 * shared object the import does not hold at all: a stat or access of it
 * (c NULL) or an open of one the guest root does not hold finds nothing,
 * an open of one that exists (a load of an unknown name) stops the
 * program with a report. Returns false when the open goes on to the host
 * file system.
 */
static bool loader_miss(rl_ctx *c, const char *path, int64_t *result)
{
    char norm[PATH_CAP];
    if (!lx.dynamic || !normalize(path, norm, sizeof norm))
        return false;
    for (size_t i = 0; i < sizeof loader_absent / sizeof *loader_absent; i++)
        if (strcmp(norm, loader_absent[i]) == 0) {
            *result = -L_ENOENT;
            return true;
        }
    const char *leaf = strrchr(norm, '/');
    leaf = leaf ? leaf + 1 : norm;
    char parent[PATH_CAP];
    size_t plen = (size_t)(leaf - norm);
    memcpy(parent, norm, plen);
    parent[plen > 1 ? plen - 1 : plen] = 0;
    if (plen > 1 && vdir_exists(parent) && !root_real(norm)) {
        *result = -L_ENOENT;
        return true;
    }
    if (!shared_object_name(leaf))
        return false;
    if (module_named(leaf)) {
        *result = -L_ENOENT;
        return true;
    }
    if (!c || (lx.root && !root_real(norm))) {
        /* A stat or access probe, or an open of a name the guest root
         * does not hold either: nothing is there, as for the loader's own
         * probes. Only an open of a shared object that exists stops. */
        *result = -L_ENOENT;
        return true;
    }
    rl_guest_fatal(c, "linux", "the program loads the library %s, which is not in the import: import it with a sysroot that holds it", norm);
    *result = LX_PENDING;
    return true;
}

/** @brief Whether some file of the program lies under the directory path (without a trailing slash). */
static bool vdir_exists(const char *dir)
{
    char norm[PATH_CAP];
    if (!lx.prog || !normalize(dir, norm, sizeof norm))
        return false;
    size_t n = strcmp(norm, "/") == 0 ? 0 : strlen(norm);
    for (uint32_t i = 0; i < lx.prog->module_count; i++) {
        const rl_linux_module *m = &lx.prog->modules[i];
        for (uint32_t k = 0; k < m->path_count; k++)
            if (strncmp(m->paths[k], norm, n) == 0 && m->paths[k][n] == '/' && m->paths[k][n + 1] != 0)
                return true;
    }
    return false;
}

/**
 * @brief The index-th distinct entry under the directory (its first path
 * component below it, a directory when more follows), counting "." and "..";
 * false past the last one.
 */
static bool vdir_entry(const char *dir, uint64_t index, char *name, uint8_t *type)
{
    if (index == 0 || index == 1) {
        strcpy(name, index ? ".." : ".");
        *type = L_DT_DIR;
        return true;
    }
    size_t n = strcmp(dir, "/") == 0 ? 0 : strlen(dir);
    uint64_t seen = 2;
    for (uint32_t i = 0; i < lx.prog->module_count; i++) {
        const rl_linux_module *m = &lx.prog->modules[i];
        for (uint32_t k = 0; k < m->path_count; k++) {
            const char *p = m->paths[k];
            if (strncmp(p, dir, n) != 0 || p[n] != '/' || p[n + 1] == 0)
                continue;
            const char *leaf = p + n + 1;
            size_t len = strcspn(leaf, "/");
            if (len >= NAME_CAP)
                continue;
            bool dup = false;
            for (uint32_t j = 0; j <= i && !dup; j++) {
                const rl_linux_module *o = &lx.prog->modules[j];
                for (uint32_t l = 0; l < o->path_count && (j < i || l < k); l++) {
                    const char *q = o->paths[l];
                    if (strncmp(q, dir, n) == 0 && q[n] == '/' && strncmp(q + n + 1, leaf, len) == 0 &&
                        (q[n + 1 + len] == 0 || q[n + 1 + len] == '/') && strcspn(q + n + 1, "/") == len) {
                        dup = true;
                        break;
                    }
                }
            }
            if (dup)
                continue;
            if (seen++ == index) {
                memcpy(name, leaf, len);
                name[len] = 0;
                *type = leaf[len] ? L_DT_DIR : L_DT_REG;
                return true;
            }
        }
    }
    return false;
}

static void vdir_stat(l_stat *st)
{
    memset(st, 0, sizeof *st);
    st->st_dev = 0x7e57;
    st->st_ino = 0x900;
    st->st_mode = L_S_IFDIR | 0755;
    st->st_nlink = 2;
    st->st_blksize = 4096;
}

static void virt_stat(const rl_linux_module *m, l_stat *st)
{
    memset(st, 0, sizeof *st);
    st->st_dev = 0x7e57;
    st->st_ino = 0x1000 + (uint64_t)(m - lx.prog->modules);
    st->st_mode = L_S_IFREG | 0755;
    st->st_nlink = 1;
    st->st_size = (int64_t)m->file_size;
    st->st_blksize = 4096;
    st->st_blocks = (int64_t)((m->file_size + 511) / 512);
}

enum { BASES = 4 };

/** @brief The guest directories relative paths start from while the mount table is active, keyed by the path buffer dir_arg saw: a dirfd's guest path, so that mnt_path joins the path to it rather than to the working directory. */
static _Thread_local struct {
    const char *path;
    char dir[PATH_CAP];
} g_base[BASES];
static _Thread_local unsigned g_base_next;

static int dir_arg(int64_t dirfd, const char *path, int *host)
{
    if (path[0] == '/' || (int)dirfd == L_AT_FDCWD) {
        *host = HIO_CWD;
        if (lx_mnt_active())
            base_of(path);
        return 0;
    }
    const lx_fd *file = lx_io_fd((int)dirfd);
    if (file && file->tree_anchor && path[0])
        return -L_ENOTSUP;
    *host = file ? file->host : -1;
    if (*host < 0)
        return -L_EBADF;
    if (lx_mnt_active()) {
        unsigned i = g_base_next++ % BASES;
        if (lx_fd_guest_dir((int)dirfd, g_base[i].dir, sizeof g_base[i].dir) == 0) {
            g_base[i].path = path;
            *host = HIO_CWD;
        } else {
            g_base[i].path = NULL;
        }
    }
    return 0;
}

/** @brief The guest directory dir_arg recorded for path buffer path, taken once, or NULL. */
static const char *base_of(const char *path)
{
    for (unsigned i = 0; i < BASES; i++)
        if (g_base[i].path == path) {
            g_base[i].path = NULL;
            return g_base[i].dir;
        }
    return NULL;
}

/** @brief A path lookup's result for a call that changes the file system: -EROFS when it ended in a read-only mount, else rc. */
static int64_t writable(int64_t rc) { return rc < 0 ? rc : lx_mnt_write_ok(); }

/** @brief -EXDEV when two lookups ended in different mounts (rename and link do not cross mounts, even of one host file system). */
static int64_t same_mount(int64_t rc, uint64_t first)
{
    if (rc < 0 || !lx_mnt_active())
        return rc;
    return lx_mnt_last().id != first ? -L_EXDEV : 0;
}

int64_t lx_fd_guest_dir(int fd, char *out, size_t cap)
{
    int h = lx_host_fd(fd);
    if (h < 0)
        return -L_EBADF;
    char hp[PATH_CAP];
    int64_t rc = hio_fd_path(h, hp, sizeof hp);
    if (rc < 0)
        return rc;
    return lx_mnt_guest_name(hp, out, cap) ? 0 : -L_ENOENT;
}

static int64_t path_arg(uint64_t addr, char *buf)
{
    int64_t n = lx_cstr(addr, buf, PATH_CAP);
    return n < 0 ? n : 0;
}

static void epipe(int64_t r)
{
    if (r == -L_EPIPE)
        lx_signal_raise(L_SIGPIPE, L_SI_USER);
}

int64_t lx_fill_from_file(int host, uint64_t addr, uint64_t len, uint64_t off)
{
    uint8_t *base = rl_mem_base();
    uint64_t done = 0;
    while (done < len) {
        int64_t r = hio_pread(host, base + addr + done, len - done, off + done);
        if (r < 0)
            return r;
        if (r == 0)
            break;
        done += (uint64_t)r;
    }
    return 0;
}

/** @brief proc_view's answer when the path is not one it rewrites. */
#define PROC_HOST INT64_MIN

/**
 * @brief The thread count a guest sees in /proc/<self>/stat and status:
 * the host process also runs the Linux layer's signal and timer thread,
 * which is not the program's (CPython warns that a fork is unsafe when the
 * count is above one).
 */
static int proc_threads(void)
{
    /* openat runs under lx_big, which guards the count. */
    int n = lx.live;
    return n > 0 ? n : 1;
}

/** @brief Replaces the num_threads field (the 20th) of a /proc stat line in place; the new length. */
static size_t stat_threads(char *buf, size_t n, size_t cap, int threads)
{
    char *rp = NULL;
    for (size_t i = 0; i < n; i++)
        if (buf[i] == ')')
            rp = buf + i;
    if (!rp)
        return n;
    char *p = rp + 1;
    for (int field = 2; field < 19 && p < buf + n; field++) {
        p = memchr(p + 1, ' ', (size_t)(buf + n - p - 1));
        if (!p)
            return n;
    }
    char *start = p + 1, *end = memchr(start, ' ', (size_t)(buf + n - start));
    if (!end)
        return n;
    char num[16];
    int k = snprintf(num, sizeof num, "%d", threads);
    size_t tail = (size_t)(buf + n - end);
    if ((size_t)(start - buf) + (size_t)k + tail > cap)
        return n;
    memmove(start + k, end, tail);
    memcpy(start, num, (size_t)k);
    return (size_t)(start - buf) + (size_t)k + tail;
}

/** @brief Replaces the value of the Threads: line of a /proc status file in place; the new length. */
static size_t status_threads(char *buf, size_t n, size_t cap, int threads)
{
    buf[n < cap ? n : cap - 1] = 0;
    char *line = strstr(buf, "\nThreads:");
    if (!line)
        return n;
    char *start = line + 9;
    while (*start == '\t' || *start == ' ')
        start++;
    char *end = strchr(start, '\n');
    if (!end)
        return n;
    char num[16];
    int k = snprintf(num, sizeof num, "%d", threads);
    size_t tail = (size_t)(buf + n - end);
    if ((size_t)(start - buf) + (size_t)k + tail > cap)
        return n;
    memmove(start + k, end, tail);
    memcpy(start, num, (size_t)k);
    return (size_t)(start - buf) + (size_t)k + tail;
}

/**
 * @brief An open of the process's own /proc stat or status file (self,
 * thread-self or its pid), read-only: the host's file with the thread
 * count the guest's own, served from a pipe that holds the whole text. Any
 * other path gives PROC_HOST.
 */
/** @brief A read-only descriptor of the guest's own mount table as /proc/self/mountinfo (info) or /proc/self/mounts shows it: a fresh snapshot each open. */
static int64_t mount_view(bool info, uint32_t flags)
{
    size_t cap = 1 << 18;
    char *buf = malloc(cap);
    if (!buf)
        return -L_ENOMEM;
    size_t n = lx_mnt_render(buf, cap, info);
    int64_t h = hio_memfd("mountinfo", 0);
    if (h < 0) {
        free(buf);
        return h;
    }
    int64_t w = n ? hio_write((int)h, buf, n) : 0;
    free(buf);
    if (w != (int64_t)n || hio_lseek((int)h, 0, 0) < 0) {
        hio_close((int)h);
        return w < 0 ? w : -L_EIO;
    }
    return alloc_fd((int)h, 0, (flags & L_O_CLOEXEC) != 0);
}

static int64_t proc_aio_view(bool maximum, uint32_t flags)
{
    if (flags & L_O_DIRECTORY)
        return -L_ENOTDIR;
    if ((flags & (L_O_CREAT | L_O_EXCL)) == (L_O_CREAT | L_O_EXCL))
        return -L_EEXIST;
    if ((flags & L_O_ACCMODE) != L_O_RDONLY || (flags & L_O_TRUNC))
        return -L_EACCES;
    if (flags & L_O_PATH)
        return -L_EINVAL;
    int64_t value = lx_aio_usage(maximum);
    if (value < 0)
        return value;
    char buf[24];
    int len = snprintf(buf, sizeof buf, "%lld\n", (long long)value);
    int p[2];
    int64_t rc = hio_pipe(p);
    if (rc < 0)
        return rc;
    int64_t written = hio_write(p[1], buf, (size_t)len);
    hio_close(p[1]);
    if (written != len) {
        hio_close(p[0]);
        return written < 0 ? written : -L_EIO;
    }
    return alloc_fd(p[0], 0, (flags & L_O_CLOEXEC) != 0);
}

static int64_t proc_aio_at(int dir, const char *path, uint32_t flags)
{
    const char *name = strrchr(path, '/');
    name = name ? name + 1 : path;
    bool maximum = strcmp(name, "aio-max-nr") == 0;
    if (!maximum && strcmp(name, "aio-nr") != 0)
        return PROC_HOST;
    char full[PATH_CAP], norm[PATH_CAP];
    if (path[0] != '/') {
        int64_t n = dir == HIO_CWD ? hio_getcwd(full, sizeof full) : hio_fd_path(dir, full, sizeof full);
        if (n < 0)
            return PROC_HOST;
        size_t len = strlen(full), rest = strlen(path);
        if (len + 1 + rest >= sizeof full)
            return PROC_HOST;
        full[len++] = '/';
        memcpy(full + len, path, rest + 1);
        path = full;
    }
    if (!normalize(path, norm, sizeof norm) || strcmp(norm, maximum ? "/proc/sys/fs/aio-max-nr" : "/proc/sys/fs/aio-nr"))
        return PROC_HOST;
    return proc_aio_view(maximum, flags);
}

static const char *proc_own_rest(const char *norm)
{
    if (strncmp(norm, "/proc/", 6) != 0)
        return NULL;
    const char *rest = norm + 6;
    if (strncmp(rest, "self/", 5) == 0)
        return rest + 5;
    if (strncmp(rest, "thread-self/", 12) == 0)
        return rest + 12;
    char own[32];
    snprintf(own, sizeof own, "%d/", (int)lx.pid);
    return strncmp(rest, own, strlen(own)) == 0 ? rest + strlen(own) : NULL;
}

static int64_t proc_view(const char *path, uint32_t flags, lx_ns_token *ns)
{
    char norm[PATH_CAP];
    if (!normalize(path, norm, sizeof norm))
        return PROC_HOST;
    if (!strcmp(norm, "/proc/sys/fs/aio-nr"))
        return proc_aio_view(false, flags);
    if (!strcmp(norm, "/proc/sys/fs/aio-max-nr"))
        return proc_aio_view(true, flags);
    if ((flags & L_O_ACCMODE) != L_O_RDONLY)
        return PROC_HOST;
    if (!strcmp(norm, "/proc/mounts"))
        return (flags & L_O_PATH) ? -L_EINVAL : mount_view(false, flags);
    const char *rest = proc_own_rest(norm);
    if (!rest)
        return PROC_HOST;
    if (strcmp(rest, "ns/mnt") == 0) {
        if (!(flags & L_O_PATH)) {
            if (flags & L_O_NOFOLLOW)
                return -L_ELOOP;
            if (flags & L_O_DIRECTORY)
                return -L_ENOTDIR;
            if (flags & (L_O_CREAT | L_O_TRUNC))
                return -L_EACCES;
            return lx_mnt_ns_open_locked((flags & L_O_CLOEXEC) != 0);
        }
        ns->type = LX_NS_MOUNT;
    } else if (strcmp(rest, "ns/uts") == 0)
        ns->type = LX_NS_UTS;
    if (ns->type)
        ns->id = lx_ns_current_id(ns->type);
    if (!strcmp(rest, "mountinfo") || !strcmp(rest, "mounts"))
        return (flags & L_O_PATH) ? -L_EINVAL : mount_view(!strcmp(rest, "mountinfo"), flags);
    bool stat = strcmp(rest, "stat") == 0;
    if (!stat && strcmp(rest, "status") != 0)
        return PROC_HOST;
    if (flags & L_O_PATH)
        return -L_EINVAL;
    char host[32];
    snprintf(host, sizeof host, "/proc/self/%s", rest);
    int64_t h = hio_open(HIO_CWD, host, L_O_RDONLY, 0);
    if (h < 0)
        return h;
    char buf[8192];
    size_t n = 0;
    for (int64_t r; n < sizeof buf - 64 && (r = hio_read((int)h, buf + n, sizeof buf - 64 - n)) > 0;)
        n += (size_t)r;
    hio_close((int)h);
    int threads = proc_threads();
    n = stat ? stat_threads(buf, n, sizeof buf, threads) : status_threads(buf, n, sizeof buf, threads);
    int p[2];
    int64_t rc = hio_pipe(p);
    if (rc < 0)
        return rc;
    int64_t w = hio_write(p[1], buf, n);
    hio_close(p[1]);
    if (w != (int64_t)n) {
        hio_close(p[0]);
        return w < 0 ? w : -L_EIO;
    }
    return alloc_fd(p[0], 0, (flags & L_O_CLOEXEC) != 0);
}

static int64_t open_path(rl_ctx *c, int64_t dirfd, const char *path, uint32_t flags, uint32_t mode, const l_stat *expected);

static int64_t sys_openat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)mem;
    char path[PATH_CAP];
    int64_t rc = path_arg(a[1], path);
    return rc < 0 ? rc : open_path(c, (int64_t)(int32_t)a[0], path, (uint32_t)a[2], (uint32_t)a[3], NULL);
}

static int64_t open_str(rl_ctx *c, int64_t dirfd, const char *path, uint32_t flags, uint32_t mode, const l_stat *expected)
{
    io_scope *outer = current_io;
    current_io = NULL;
    lx_mutex_lock(&lx_big);
    int64_t r = open_path(c, dirfd, path, flags, mode, expected);
    lx_mutex_unlock(&lx_big);
    current_io = outer;
    return r;
}

int64_t lx_open_str(rl_ctx *c, int64_t dirfd, const char *path, uint32_t flags, uint32_t mode)
{
    return open_str(c, dirfd, path, flags, mode, NULL);
}

int64_t lx_reopen_path(rl_ctx *c, const char *path, uint32_t flags, uint64_t dev, uint64_t ino)
{
    const l_stat expected = { .st_dev = dev, .st_ino = ino };
    if ((flags & L_O_TMPFILE) == L_O_TMPFILE)
        return -L_EINVAL;
    int64_t rc = open_str(c, L_AT_FDCWD, path, flags & ~(uint32_t)(L_O_CREAT | L_O_EXCL), 0, &expected);
    return rc == -L_ENOENT ? -L_ESTALE : rc;
}

static int64_t checked_handle_stat(int fd, const l_stat *expected, l_stat *opened)
{
    int64_t rc = hio_fstat(fd, opened);
    if (rc < 0)
        return rc;
    return opened->st_dev == expected->st_dev && opened->st_ino == expected->st_ino ? 0 : -L_ESTALE;
}

static int64_t truncate_read_handle(int dir, const char *path, uint32_t flags, const l_stat *expected)
{
    uint32_t writer = L_O_WRONLY | L_O_NONBLOCK | L_O_CLOEXEC | (flags & L_O_NOFOLLOW);
    int64_t fd = hio_open(dir, path, writer, 0);
    if (fd < 0)
        return fd;
    l_stat opened;
    int64_t rc = checked_handle_stat((int)fd, expected, &opened);
    if (!rc)
        rc = hio_ftruncate((int)fd, 0);
    hio_close((int)fd);
    return rc;
}

static int64_t open_path(rl_ctx *c, int64_t dirfd, const char *path, uint32_t flags, uint32_t mode_arg, const l_stat *expected)
{
    int dir;
    const lx_fd *source = path[0] && path[0] != '/' && dirfd != L_AT_FDCWD ? lx_io_fd((int32_t)dirfd) : NULL;
    lx_fd_object *tree = tree_dir(source);
    bool from_tree = tree != NULL;
    int64_t rc = 0;
    if (from_tree)
        dir = HIO_CWD;
    else if ((rc = dir_arg(dirfd, path, &dir)) < 0)
        return rc;
    bool path_only = (flags & L_O_PATH) != 0;
    if (path_only)
        flags &= L_O_PATH | L_O_DIRECTORY | L_O_NOFOLLOW | L_O_CLOEXEC;
    uint32_t mode = mode_arg & ~lx.umask;
    const rl_linux_module *vm = from_tree ? NULL : module_at(path);
    if (vm) {
        if (expected)
            return -L_ESTALE;
        if (path_only)
            return -L_EINVAL;
        if ((flags & L_O_ACCMODE) != L_O_RDONLY || (flags & (L_O_CREAT | L_O_TRUNC)))
            return -L_EACCES;
        int64_t fd = alloc_fd(-1, 0, (flags & L_O_CLOEXEC) != 0);
        if (fd >= 0) {
            lx.fds[fd].virt = vm;
            if (vm->role == RL_LINUX_LIBRARY)
                lx.pending_lib = vm;
        }
        return fd;
    }
    if (!from_tree && vdir_exists(path) && !root_real(path)) {
        if (expected)
            return -L_ESTALE;
        if (path_only)
            return -L_EINVAL;
        if ((flags & L_O_ACCMODE) != L_O_RDONLY || (flags & (L_O_CREAT | L_O_TRUNC)))
            return -L_EISDIR;
        char norm[PATH_CAP];
        normalize(path, norm, sizeof norm);
        char *copy = strdup(norm);
        if (!copy)
            return -L_ENOMEM;
        int64_t fd = alloc_fd(-1, 0, (flags & L_O_CLOEXEC) != 0);
        if (fd < 0) {
            free(copy);
            return fd;
        }
        lx.fds[fd].vdir = copy;
        return fd;
    }
    int64_t miss;
    if (!from_tree && loader_miss(c, path, &miss))
        return miss;
    lx_ns_token ns = { 0 };
    int64_t synth = from_tree ? PROC_HOST : proc_view(path, flags, &ns);
    if (synth != PROC_HOST) {
        if (!expected || synth < 0)
            return synth;
        sys_close(c, NULL, (uint64_t[6]){ (uint64_t)synth });
        return -L_ESTALE;
    }
    char hp[PATH_CAP], relative[PATH_CAP];
    bool inside = false;
    bool follow = !(flags & L_O_NOFOLLOW) && (flags & (L_O_CREAT | L_O_EXCL)) != (L_O_CREAT | L_O_EXCL);
    rc = from_tree ? tree_walk(source, tree, path, hp, follow, relative, &inside) : host_path(path, hp, sizeof hp, follow);
    if (rc < 0)
        return rc;
    synth = proc_aio_at(dir, hp, flags);
    if (synth != PROC_HOST) {
        if (!expected || synth < 0)
            return synth;
        sys_close(c, NULL, (uint64_t[6]){ (uint64_t)synth });
        return -L_ESTALE;
    }
    if (!path_only && lx_mnt_dev_ok() < 0) {
        l_stat st;
        uint32_t t = hio_stat(dir, hp, (flags & L_O_NOFOLLOW) != 0, &st) == 0 ? (st.st_mode & L_S_IFMT) : 0;
        if (t == L_S_IFCHR || t == L_S_IFBLK)
            return -L_EACCES;
    }
    if (lx_mnt_write_ok() < 0) {
        l_stat st;
        bool exists = hio_stat(dir, hp, (flags & L_O_NOFOLLOW) != 0, &st) == 0;
        if ((flags & L_O_ACCMODE) != L_O_RDONLY || (flags & L_O_TRUNC) || ((flags & L_O_CREAT) && !exists))
            return exists && (flags & L_O_CREAT) && (flags & L_O_EXCL) ? -L_EEXIST : -L_EROFS;
    }
    if (expected) {
        l_stat before;
        rc = hio_stat(dir, hp, (flags & L_O_NOFOLLOW) != 0, &before);
        if (rc < 0)
            return rc;
        if (before.st_dev != expected->st_dev || before.st_ino != expected->st_ino)
            return -L_ESTALE;
    }
    bool truncate = expected && (flags & L_O_TRUNC);
    uint32_t opening = truncate ? flags & ~(uint32_t)L_O_TRUNC : flags;
    int64_t h = hio_open(dir, hp, opening, (flags & L_O_CREAT) ? mode : 0);
#if !defined(__linux__)
    if (h == -L_EINVAL && expected && path_only && !(flags & L_O_DIRECTORY))
        h = hfa_open_path(dir, hp, (flags & L_O_NOFOLLOW) != 0);
#endif
    if (h < 0)
        return h;
    if (expected) {
        l_stat opened;
        rc = checked_handle_stat((int)h, expected, &opened);
        if (!rc && truncate && (opened.st_mode & L_S_IFMT) == L_S_IFREG)
            rc = (flags & L_O_ACCMODE) == L_O_RDONLY ? truncate_read_handle(dir, hp, flags, expected) : hio_ftruncate((int)h, 0);
        if (rc < 0) {
            hio_close((int)h);
            return rc;
        }
    }
    lx_tree_anchor *anchor = NULL;
    l_stat st;
    if (inside && (rc = hio_fstat((int)h, &st)) < 0) {
        hio_close((int)h);
        return rc;
    }
    if (inside && (st.st_mode & L_S_IFMT) == L_S_IFDIR) {
        anchor = new_anchor(tree, relative);
        if (!anchor) {
            hio_close((int)h);
            return -L_ENOMEM;
        }
    }
    int64_t fd = alloc_fd((int)h, 0, (flags & L_O_CLOEXEC) != 0);
    if (anchor) {
        if (fd >= 0) {
            tree->refs++;
            lx.fds[fd].tree_anchor = anchor;
        } else {
            free(anchor);
        }
    }
    if (fd >= 0 && expected && path_only)
        lx.fds[fd].records = LX_RECORDS_OPATH;
    if (fd >= 0 && ns.type && hns_type((int)h) == ns.type && hns_own((int)h))
        lx.fds[fd].ns = ns;
    if (fd >= 0 && lx_mnt_active()) {
        lx_mnt_hit hit = lx_mnt_last();
        lx.fds[fd].mount_id = hit.id;
        lx.fds[fd].at_mount_root = hit.at_root;
    }
    return fd;
}

/** @brief close_range(2): closes the descriptors first to last, or with CLOSE_RANGE_CLOEXEC (4) marks them close-on-exec; CLOSE_RANGE_UNSHARE (2) returns EINVAL because independent per-thread descriptor tables are unsupported. */
static int64_t sys_close_range(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    uint32_t first = (uint32_t)a[0], last = (uint32_t)a[1], flags = (uint32_t)a[2];
    if ((flags & ~4u) || first > last)
        return -L_EINVAL;
    for (uint32_t fd = first; fd < LX_MAX_FDS && fd <= last; fd++) {
        if (!fd_open(&lx.fds[fd]))
            continue;
        if (flags & 4)
            lx.fds[fd].cloexec = true;
        else
            sys_close(c, mem, (uint64_t[6]){ fd });
    }
    return 0;
}

static int64_t sys_close(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int fd = (int)a[0];
    if (fd < 0 || fd >= LX_MAX_FDS)
        return -L_EBADF;
    lx_fd *slot = &lx.fds[fd];
    if (!fd_open(slot))
        return -L_EBADF;
    return drop_fd(fd);
}

/**
 * @brief Before a read that may block: waits for the descriptor to be
 * readable so that a signal can interrupt the wait. 0 to go on with the
 * read, or -ERESTARTSYS (a read on a pipe, terminal or socket is restarted
 * after a handler with SA_RESTART, signal(7)).
 */
/** @brief The descriptor's kind (lx_fd.kind), looked at once: 1 a regular file or directory, 3 a pipe or FIFO, 2 anything else. */
static uint8_t fd_kind(int fd, int h)
{
    lx_fd *f = lx_io_fd(fd);
    uint8_t kind = __atomic_load_n(&f->kind, __ATOMIC_RELAXED);
    if (kind == 0) {
        l_stat st;
        uint32_t t = hio_fstat(h, &st) == 0 ? st.st_mode & L_S_IFMT : 0;
        kind = (t == L_S_IFREG || t == L_S_IFDIR) ? 1 : t == L_S_IFIFO ? 3 : t == L_S_IFSOCK ? 4 : 2;
        __atomic_store_n(&f->kind, kind, __ATOMIC_RELAXED);
    }
    return kind;
}

static int64_t wait_readable(int fd, int h)
{
    if (fd_kind(fd, h) == 1)
        return 0;
    int64_t fl = hio_get_status_flags(h);
    if (fl >= 0 && (fl & L_O_NONBLOCK))
        return 0;
    return lx_wait(h, L_POLLIN, -1) == -L_EINTR ? -L_ERESTARTSYS : 0;
}

static int64_t virt_read(const rl_linux_module *m, uint8_t *dst, uint64_t n, uint64_t off)
{
    if (off >= m->file_size)
        return 0;
    if (n > m->file_size - off)
        n = m->file_size - off;
    memcpy(dst, m->file + off, n);
    return (int64_t)n;
}

/** @brief Puts what a read gave (n bytes at b) in the guest's order by the descriptor's records kind: a count, or inotify events. */
static void records_order(uint8_t records, uint8_t *b, uint64_t n)
{
    if (records == LX_RECORDS_U64) {
        for (uint64_t at = 0; at + 8 <= n; at += 8)
            lx_order(b + at, "q");
    } else if (records == LX_RECORDS_INOTIFY) {
        for (uint64_t at = 0; at + 16 <= n;) {
            uint32_t len;
            memcpy(&len, b + at + 12, 4);
            lx_order(b + at, "4w");
            at += 16 + (uint64_t)len;
        }
    }
}

static int64_t event_word(const lx_fd *file, uint64_t *word, bool write)
{
    if (file->timer)
        return write ? -L_EINVAL : lx_timerfd_read(file, word);
    bool delay = false;
    for (;;) {
        int64_t rc = write ? hio_write(file->host, word, 8) : hio_read(file->host, word, 8);
        if (rc != -L_EAGAIN)
            return rc;
        int64_t nonblock = hio_eventfd_get_nonblock(file->host);
        if (nonblock)
            return nonblock < 0 ? nonblock : rc;
        int64_t wait = delay ? lx_wait(-1, 0, 1000000) : lx_wait(file->host, write ? L_POLLOUT : L_POLLIN, -1);
        if (wait < 0)
            return wait == -L_EINTR ? -L_ERESTARTSYS : wait;
        delay = write && *word > 1 && !delay;
    }
}

static int64_t event_transfer(const lx_fd *file, uint64_t addr, uint64_t size, bool write)
{
    if (size < 8 || (write && size != 8))
        return -L_EINVAL;
    uint64_t word;
    if (write && !lx_get_u64(addr, &word))
        return -L_EFAULT;
    int64_t rc = event_word(file, &word, write);
    if (!write && rc == 8 && !lx_put_u64(addr, word))
        return -L_EFAULT;
    return rc;
}

static int64_t sys_read(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    const rl_linux_module *vm = lx_virt_fd((int)a[0]);
    if (vm) {
        uint64_t n = a[2] > 0x7ffff000u ? 0x7ffff000u : a[2];
        if (!lx_ok(a[1], n, RL_VM_W))
            return -L_EFAULT;
        lx_fd *file = lx_io_fd((int)a[0]);
        lx_mutex_lock(&lx_big);
        int64_t r = virt_read(vm, mem + lx_arch_untag(a[1]), n, file->virt_pos);
        file->virt_pos += (uint64_t)r;
        lx_mutex_unlock(&lx_big);
        return r;
    }
    int h = lx_host_fd((int)a[0]);
    if (h < 0)
        return -L_EBADF;
    uint64_t n = a[2];
    if (n > 0x7ffff000u)
        n = 0x7ffff000u;
    if (!lx_ok(a[1], n, RL_VM_W))
        return -L_EFAULT;
    if (lx_io_fd((int)a[0])->managed_eventfd || lx_io_fd((int)a[0])->timer)
        return event_transfer(lx_io_fd((int)a[0]), a[1], n, false);
    if (lx_io_fd((int)a[0])->records == LX_RECORDS_SIGNALFD)
        return lx_signalfd_read((int)a[0], h, a[1], n);
    if (lx_io_fd((int)a[0])->records == LX_RECORDS_PIDFD)
        return -L_EINVAL;
    if (lx_io_fd((int)a[0])->records == LX_RECORDS_OPATH)
        return -L_EBADF;
    int64_t w = wait_readable((int)a[0], h);
    if (w < 0)
        return w;
    int64_t r = hio_read(h, mem + lx_arch_untag(a[1]), n);
    if (r > 0 && lx_io_fd((int)a[0])->records == LX_RECORDS_FANOTIFY)
        lx_fanotify_events(mem + lx_arch_untag(a[1]), (uint64_t)r);
    if (r > 0)
        records_order(lx_io_fd((int)a[0])->records, mem + lx_arch_untag(a[1]), (uint64_t)r);
    return r;
}

/**
 * @brief A write that a signal can interrupt, as the kernel's: on a
 * blocking pipe the bytes go in pieces the pipe has room for (a write of
 * PIPE_BUF or less in one piece, so it stays atomic) after waiting until
 * it is writable; a signal before the first byte gives -ERESTARTSYS, after
 * some the count written. Other descriptors write as they are.
 */
static int64_t write_interruptible(int fd, int h, const uint8_t *buf, uint64_t n)
{
    uint8_t kind = n ? fd_kind(fd, h) : 0;
    if (kind == 4)
        return lx_sock_write(fd, h, buf, n);
    if (kind != 3)
        return hio_write(h, buf, n);
    int64_t fl = hio_get_status_flags(h);
    if (fl >= 0 && (fl & L_O_NONBLOCK))
        return hio_write(h, buf, n);
    uint64_t done = 0;
    for (;;) {
        if (lx_wait(h, L_POLLOUT, -1) == -L_EINTR)
            return done ? (int64_t)done : -L_ERESTARTSYS;
        uint64_t piece = n - done;
        if (n > 4096 && piece > 4096)
            piece = 4096;
        int64_t r = hio_write(h, buf + done, piece);
        if (r < 0)
            return done ? (int64_t)done : r;
        done += (uint64_t)r;
        if (done == n)
            return (int64_t)done;
    }
}

int64_t lx_fd_write(int fd, const uint8_t *buf, uint64_t n)
{
    int h = lx_host_fd(fd);
    if (h < 0)
        return -L_EBADF;
    int64_t r = write_interruptible(fd, h, buf, n);
    epipe(r);
    return r;
}

static int64_t sys_write(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    int h = lx_host_fd((int)a[0]);
    if (h < 0)
        return -L_EBADF;
    uint64_t n = a[2];
    if (n > 0x7ffff000u)
        n = 0x7ffff000u;
    if (!lx_ok(a[1], n, RL_VM_R))
        return -L_EFAULT;
    if (lx_io_fd((int)a[0])->records == LX_RECORDS_OPATH)
        return -L_EBADF;
    if (lx_io_fd((int)a[0])->records == LX_RECORDS_SIGNALFD || lx_io_fd((int)a[0])->records == LX_RECORDS_PIDFD)
        return -L_EINVAL;
    if (lx_io_fd((int)a[0])->managed_eventfd || lx_io_fd((int)a[0])->timer)
        return event_transfer(lx_io_fd((int)a[0]), a[1], n, true);
    if (lx_io_fd((int)a[0])->records == LX_RECORDS_U64 && n >= 8) {
        uint64_t v;
        memcpy(&v, mem + lx_arch_untag(a[1]), 8);
        v = lx_g64(v);
        return hio_write(h, &v, 8);
    }
    int64_t r = write_interruptible((int)a[0], h, mem + lx_arch_untag(a[1]), n);
    epipe(r);
    return r;
}

static int64_t sys_pread64(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    const rl_linux_module *vm = lx_virt_fd((int)a[0]);
    if (vm) {
        if ((int64_t)a[3] < 0)
            return -L_EINVAL;
        uint64_t n = a[2] > 0x7ffff000u ? 0x7ffff000u : a[2];
        if (!lx_ok(a[1], n, RL_VM_W))
            return -L_EFAULT;
        return virt_read(vm, mem + lx_arch_untag(a[1]), n, a[3]);
    }
    int h = lx_host_fd((int)a[0]);
    if (h < 0)
        return -L_EBADF;
    if ((int64_t)a[3] < 0)
        return -L_EINVAL;
    uint64_t n = a[2] > 0x7ffff000u ? 0x7ffff000u : a[2];
    if (!lx_ok(a[1], n, RL_VM_W))
        return -L_EFAULT;
    return hio_pread(h, mem + lx_arch_untag(a[1]), n, a[3]);
}

static int64_t sys_pwrite64(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    int h = lx_host_fd((int)a[0]);
    if (h < 0)
        return -L_EBADF;
    if ((int64_t)a[3] < 0)
        return -L_EINVAL;
    uint64_t n = a[2] > 0x7ffff000u ? 0x7ffff000u : a[2];
    if (!lx_ok(a[1], n, RL_VM_R))
        return -L_EFAULT;
    int64_t r = hio_pwrite(h, mem + lx_arch_untag(a[1]), n, a[3]);
    epipe(r);
    return r;
}

static int64_t iov_get(uint64_t addr, uint64_t cnt, uint64_t (*v)[2], uint64_t *total, uint32_t need)
{
    const uint64_t cap = UINT64_C(0x7ffff000);
    const uint64_t sign = lx_arch_word == 4 ? UINT64_C(1) << 31 : UINT64_C(1) << 63;
    if (cnt > IOV_MAX_COUNT)
        return -L_EINVAL;
    for (uint64_t i = 0; i < cnt; i++) {
        if (!lx_get_iov(addr, i, v[i]))
            return -L_EFAULT;
        if (v[i][1] & sign)
            return -L_EINVAL;
    }
    *total = 0;
    for (uint64_t i = 0; i < cnt; i++) {
        const uint64_t room = cap - *total;
        if (v[i][1] > room)
            v[i][1] = room;
        if (!v[i][1])
            v[i][0] = 0;
        if (!lx_ok(v[i][0], v[i][1], need))
            return -L_EFAULT;
        *total += v[i][1];
    }
    return 0;
}

static int64_t sys_readv(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    int h = lx_host_fd((int)a[0]);
    if (h < 0)
        return -L_EBADF;
    uint64_t v[IOV_MAX_COUNT][2], total;
    int64_t rc = iov_get(a[1], a[2], v, &total, RL_VM_W);
    if (rc < 0)
        return rc;
    const lx_fd *file = lx_io_fd((int)a[0]);
    if ((file->managed_eventfd || file->timer) && total) {
        if (total < 8)
            return -L_EINVAL;
        uint64_t word;
        rc = event_word(file, &word, false);
        if (rc != 8)
            return rc;
        word = lx_g64(word);
        uint64_t copied = 0;
        for (uint64_t i = 0; i < a[2] && copied < 8; i++) {
            uint64_t count = v[i][1] < 8 - copied ? v[i][1] : 8 - copied;
            if (count && !lx_put(v[i][0], (uint8_t *)&word + copied, count))
                return -L_EFAULT;
            copied += count;
        }
        return rc;
    }
    int64_t done = 0;
    for (uint64_t i = 0; i < a[2]; i++) {
        if (v[i][1] == 0)
            continue;
        if (!done) {
            int64_t w = wait_readable((int)a[0], h);
            if (w < 0)
                return w;
        }
        int64_t r = hio_read(h, mem + v[i][0], v[i][1]);
        if (r < 0)
            return done ? done : r;
        done += r;
        if ((uint64_t)r < v[i][1])
            break;
    }
    return done;
}

static int64_t sys_writev(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    int h = lx_host_fd((int)a[0]);
    if (h < 0)
        return -L_EBADF;
    uint64_t v[IOV_MAX_COUNT][2], total;
    int64_t rc = iov_get(a[1], a[2], v, &total, RL_VM_R);
    if (rc < 0)
        return rc;
    if (total == 0)
        return 0;
    const lx_fd *file = lx_io_fd((int)a[0]);
    if (file->timer)
        return -L_EINVAL;
    if (file->managed_eventfd) {
        int64_t done = 0;
        for (uint64_t i = 0; i < a[2]; i++) {
            if (!v[i][1])
                continue;
            rc = event_transfer(file, v[i][0], v[i][1], true);
            if (rc < 0)
                return done ? done : rc;
            done += rc;
        }
        return done;
    }
    uint8_t *buf = malloc(total);
    if (!buf)
        return -L_ENOMEM;
    uint64_t at = 0;
    for (uint64_t i = 0; i < a[2]; i++) {
        memcpy(buf + at, mem + v[i][0], v[i][1]);
        at += v[i][1];
    }
    int64_t r = write_interruptible((int)a[0], h, buf, total);
    free(buf);
    epipe(r);
    return r;
}

/**
 * @brief lseek(2) on a directory being read: positions count entries (the
 * d_off values getdents gives), so rewinddir, telldir and seekdir work; a
 * seek forward reads the entries it passes.
 */
static int64_t dir_seek(lx_fd *f, int64_t off, int whence)
{
    int64_t to = off;
    if (whence == 1) {
        if (__builtin_add_overflow((int64_t)f->virt_pos, off, &to))
            return -L_EINVAL;
    } else if (whence != 0) {
        return -L_EINVAL;
    }
    if (to < 0)
        return -L_EINVAL;
    if ((uint64_t)to < f->virt_pos || (f->has_stash && (uint64_t)to != f->virt_pos)) {
        hio_dir_rewind(f->dir);
        f->has_stash = false;
        f->virt_pos = 0;
    }
    while (f->virt_pos < (uint64_t)to) {
        if (!f->has_stash) {
            int64_t r = hio_dir_next(f->dir, f->stash_name, &f->stash_ino, &f->stash_type);
            if (r <= 0)
                break;
        }
        f->has_stash = false;
        f->virt_pos++;
    }
    f->virt_pos = (uint64_t)to;
    return to;
}

static int64_t sys_lseek(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    const rl_linux_module *vm = lx_virt_fd((int)a[0]);
    if (vm) {
        lx_fd *file = lx_io_fd((int)a[0]);
        lx_mutex_lock(&lx_big);
        int64_t base = a[2] == 0 ? 0 : a[2] == 1 ? (int64_t)file->virt_pos : a[2] == 2 ? (int64_t)vm->file_size : -1;
        int64_t at;
        if (base < 0 || __builtin_add_overflow(base, (int64_t)a[1], &at) || at < 0)
            at = -L_EINVAL;
        else
            file->virt_pos = (uint64_t)at;
        lx_mutex_unlock(&lx_big);
        return at;
    }
    int h = lx_host_fd((int)a[0]);
    if (h < 0)
        return -L_EBADF;
    lx_mutex_lock(&lx_big);
    lx_fd *slot = (int)a[0] >= 0 && (int)a[0] < LX_MAX_FDS ? &lx.fds[(int)a[0]] : NULL;
    if (slot && slot->dir) {
        int64_t r = dir_seek(slot, (int64_t)a[1], (int)a[2]);
        lx_mutex_unlock(&lx_big);
        return r;
    }
    lx_mutex_unlock(&lx_big);
    return hio_lseek(h, (int64_t)a[1], (int)a[2]);
}

int64_t lx_fstat(int fd, l_stat *st)
{
    const rl_linux_module *vm = lx_virt_fd(fd);
    if (vm) {
        virt_stat(vm, st);
        return 0;
    }
    if (lx_vdir_fd(fd)) {
        vdir_stat(st);
        return 0;
    }
    int h = lx_host_fd(fd);
    return h < 0 ? -L_EBADF : hio_fstat(h, st);
}

static int64_t sys_fstat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    l_stat st;
    int64_t rc = lx_fstat((int)a[0], &st);
    if (rc < 0)
        return rc;
    return lx_put_stat(a[1], &st) ? 0 : -L_EFAULT;
}

static int64_t stat_path(int64_t dirfd, const char *path, uint64_t flags, l_stat *st);

static int64_t stat_of(int64_t dirfd, uint64_t path_addr, uint64_t flags, l_stat *st)
{
    char path[PATH_CAP];
    int64_t rc = path_arg(path_addr, path);
    return rc < 0 ? rc : stat_path(dirfd, path, flags, st);
}

static int64_t stat_path(int64_t dirfd, const char *path, uint64_t flags, l_stat *st)
{
    int64_t rc;
    bool empty = !path[0] && (flags & L_AT_EMPTY_PATH);
    const lx_fd *file = (empty || (path[0] && path[0] != '/')) && (int32_t)dirfd != L_AT_FDCWD ? lx_io_fd((int32_t)dirfd) : NULL;
    lx_fd_object *tree = tree_dir(file);
    if (tree && !(empty && file->tree_anchor)) {
        char hp[PATH_CAP];
        bool follow = (flags & L_AT_SYMLINK_NOFOLLOW) == 0;
        rc = tree_walk(file, tree, empty ? "." : path, hp, follow, NULL, NULL);
        return rc < 0 ? rc : hio_stat(HIO_CWD, hp, !follow, st);
    }
    if (empty) {
        if ((int)dirfd == L_AT_FDCWD)
            return hio_stat(HIO_CWD, ".", false, st);
        const rl_linux_module *vm = lx_virt_fd((int)dirfd);
        if (vm) {
            virt_stat(vm, st);
            return 0;
        }
        if (lx_vdir_fd((int)dirfd)) {
            vdir_stat(st);
            return 0;
        }
        int h = lx_host_fd((int)dirfd);
        return h < 0 ? -L_EBADF : hio_fstat(h, st);
    }
    const rl_linux_module *vm = module_at(path);
    if (vm) {
        virt_stat(vm, st);
        return 0;
    }
    if (vdir_exists(path) && !root_real(path)) {
        vdir_stat(st);
        return 0;
    }
    int64_t miss;
    if (loader_miss(NULL, path, &miss) && miss != LX_PENDING)
        return miss;
    int dir;
    rc = dir_arg(dirfd, path, &dir);
    if (rc < 0)
        return rc;
    char hp[PATH_CAP];
    rc = host_path(path, hp, sizeof hp, !(flags & L_AT_SYMLINK_NOFOLLOW));
    if (rc < 0)
        return rc;
    return hio_stat(dir, hp, (flags & L_AT_SYMLINK_NOFOLLOW) != 0, st);
}

static int64_t sys_newfstatat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    l_stat st;
    int64_t rc = stat_of((int64_t)(int32_t)a[0], a[1], a[3], &st);
    if (rc < 0)
        return rc;
    return lx_put_stat(a[2], &st) ? 0 : -L_EFAULT;
}

static uint32_t dev_major(uint64_t d) { return (uint32_t)(((d >> 8) & 0xfff) | ((d >> 32) & ~0xfffull)); }
static uint32_t dev_minor(uint64_t d) { return (uint32_t)((d & 0xff) | ((d >> 12) & ~0xffull)); }

/** @brief The field layout of struct statx, 256 bytes: the header, four timestamps, the device numbers, the mount id and the spare words. */
#define STATX_LAYOUT "2wq3w2h4qq2wq2wq2wq2w4wq2w12q"

/** @brief statx's mount id bits: the old-style id, or the unique 64-bit one when it was asked for. */
enum {
    STATX_MNT_ID = 0x1000,
    STATX_MNT_ID_UNIQUE = 0x4000,
    STATX_NO_AUTOMOUNT = 0x800,
    STATX_SYNC_TYPE = 0x6000,
};
#define STATX_RESERVED UINT32_C(0x80000000)

static void put32(uint8_t *b, size_t o, uint32_t v) { memcpy(b + o, &v, 4); }
static void put64(uint8_t *b, size_t o, uint64_t v) { memcpy(b + o, &v, 8); }

static void statx_time(uint8_t *b, size_t o, int64_t sec, uint64_t nsec)
{
    put64(b, o, (uint64_t)sec);
    put32(b, o + 8, (uint32_t)nsec);
}

static int64_t sys_statx(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t flags = (uint32_t)a[2], request = (uint32_t)a[3];
    if ((request & STATX_RESERVED) || (flags & STATX_SYNC_TYPE) == STATX_SYNC_TYPE ||
        (flags & ~(uint32_t)(STATX_SYNC_TYPE | STATX_NO_AUTOMOUNT | L_AT_EMPTY_PATH | L_AT_SYMLINK_NOFOLLOW)))
        return -L_EINVAL;
    l_stat st;
    lx_mnt_hit hit = { 0 };
    lx_mnt_note(&hit);
    int64_t rc = stat_of((int64_t)(int32_t)a[0], a[1], flags, &st);
    if (rc < 0)
        return rc;
    if (lx_mnt_active()) {
        char p[2];
        int h = lx_host_fd((int)(int32_t)a[0]);
        if ((a[2] & L_AT_EMPTY_PATH) && (!a[1] || (lx_get(p, a[1], 1) && !p[0])) && h >= 0)
            lx_mnt_fd_hit(h, &hit);
        else
            hit = lx_mnt_last();
    }
    uint8_t x[256];
    memset(x, 0, sizeof x);
    uint32_t mask = 0x7ffu;
    if (!hit.id && (a[3] & (STATX_MNT_ID | STATX_MNT_ID_UNIQUE)))
        hit = (lx_mnt_hit){ .id = LX_MNT_ROOT_ID, .old = LX_MNT_ROOT_OLD };
    if (hit.id) {
        bool unique = ((uint32_t)a[3] & STATX_MNT_ID_UNIQUE) != 0;
        mask |= unique ? STATX_MNT_ID_UNIQUE : STATX_MNT_ID;
        put64(x, 144, unique ? hit.id : hit.old);
    }
    put32(x, 0, mask);
    put32(x, 4, (uint32_t)st.st_blksize);
    put32(x, 16, st.st_nlink);
    put32(x, 20, st.st_uid);
    put32(x, 24, st.st_gid);
    uint16_t mode = (uint16_t)st.st_mode;
    memcpy(x + 28, &mode, 2);
    put64(x, 32, st.st_ino);
    put64(x, 40, (uint64_t)st.st_size);
    put64(x, 48, (uint64_t)st.st_blocks);
    statx_time(x, 64, st.st_atime_sec, st.st_atime_ns);
    statx_time(x, 96, st.st_ctime_sec, st.st_ctime_ns);
    statx_time(x, 112, st.st_mtime_sec, st.st_mtime_ns);
    put32(x, 128, dev_major(st.st_rdev));
    put32(x, 132, dev_minor(st.st_rdev));
    put32(x, 136, dev_major(st.st_dev));
    put32(x, 140, dev_minor(st.st_dev));
    return lx_put_as(a[4], x, STATX_LAYOUT) ? 0 : -L_EFAULT;
}

static int64_t sys_ioctl(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int h = lx_host_fd((int)a[0]);
    if (h < 0)
        return -L_EBADF;
    if (lx_arch_word == 4 && !lx_guest_big && lx_alsa_request((uint32_t)a[1]))
        return lx_alsa_ioctl(h, mem, (uint32_t)a[1], a[2]);
    uint32_t type = (uint32_t)a[1] >> 8 & 0xFFu;
    if (lx_guest_big && (type == 'A' || type == 'U')) {
        rl_log(RL_LOG_WARN, "linux", "ioctl 0x%08x: ALSA requests of a big-endian guest are not translated (GAPS.md); ENOTTY",
               (uint32_t)a[1]);
        return -L_ENOTTY;
    }
    switch ((uint32_t)a[1]) {
    case L_TIOCGWINSZ: {
        uint16_t ws[4];
        int64_t rc = hio_winsize(h, ws);
        if (rc < 0)
            return rc;
        return lx_put_as(a[2], ws, "4h") ? 0 : -L_EFAULT;
    }
    case L_FIONREAD: {
        int32_t n;
        int64_t rc = hio_nread(h, &n);
        if (rc < 0)
            return rc;
        return lx_put_u32(a[2], (uint32_t)n) ? 0 : -L_EFAULT;
    }
    case L_FIONBIO: {
        uint32_t on;
        if (!lx_get_u32(a[2], &on))
            return -L_EFAULT;
        lx_fd *file = lx_io_fd((int)a[0]);
        if (file->managed_eventfd)
            return hio_eventfd_set_nonblock(h, on != 0);
        return hio_set_nonblock(h, on != 0);
    }
    default:
        return -L_ENOTTY;
    }
}

static int64_t sys_fcntl(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int fd = (int)a[0];
    lx_fd *file = lx_io_fd(fd);
    if (!file || (file->host < 0 && !file->object))
        return -L_EBADF;
    uint32_t cmd = (uint32_t)a[1];
    int h = file->host;
    if (h < 0 && cmd != L_F_DUPFD && cmd != L_F_DUPFD_CLOEXEC && cmd != L_F_GETFD && cmd != L_F_SETFD)
        return -L_EBADF;
    switch (cmd) {
    case L_F_DUPFD:
    case L_F_DUPFD_CLOEXEC: {
        if ((int64_t)a[2] < 0 || a[2] >= LX_MAX_FDS)
            return -L_EINVAL;
        if (file->object)
            return duplicate_object(file, (int)a[2], cmd == L_F_DUPFD_CLOEXEC);
        int64_t n = hio_dup(h, 0);
        if (n < 0)
            return n;
        uint8_t records = lx.fds[fd].records;
        int64_t g = alloc_fd((int)n, (int)a[2], (uint32_t)a[1] == L_F_DUPFD_CLOEXEC);
        if (g >= 0) {
            lx.fds[g].records = records;
            lx.fds[g].mount_id = lx.fds[fd].mount_id;
            lx.fds[g].at_mount_root = lx.fds[fd].at_mount_root;
            lx.fds[g].ns = lx.fds[fd].ns;
            lx.fds[g].managed_eventfd = lx.fds[fd].managed_eventfd;
            lx.fds[g].tree_anchor = retain_anchor(file->tree_anchor);
            lx.fds[g].timer = lx_timerfd_ref(lx.fds[fd].timer);
        }
        if (g >= 0 && records == LX_RECORDS_PIDFD)
            lx_pidfd_dup(h, (int)n);
        else if (g >= 0 && records == LX_RECORDS_SIGNALFD)
            lx_signalfd_dup(h, (int)n);
        return g;
    }
    case L_F_GETFD:
        return lx.fds[fd].cloexec ? L_FD_CLOEXEC : 0;
    case L_F_SETFD:
        lx.fds[fd].cloexec = (a[2] & L_FD_CLOEXEC) != 0;
        return 0;
    case L_F_GETFL: {
        if (lx.fds[fd].records == LX_RECORDS_OPATH)
            return L_O_PATH;
        int64_t f = hio_get_status_flags(h);
        if (f >= 0 && lx.fds[fd].timer)
            return (f & L_O_NONBLOCK) | L_O_RDWR;
        if (f >= 0 && lx.fds[fd].managed_eventfd) {
            int64_t nonblock = hio_eventfd_get_nonblock(h);
            if (nonblock < 0)
                return nonblock;
            return nonblock ? f | L_O_NONBLOCK : f & ~(int64_t)L_O_NONBLOCK;
        }
        if (f >= 0 && lx.fds[fd].records == LX_RECORDS_SIGNALFD && lx_signalfd_nonblock(h, -1) == 1)
            f |= L_O_NONBLOCK;
        return f < 0 || (f & L_O_PATH) ? f : (f | L_O_LARGEFILE);
    }
    case L_F_SETFL:
        if (lx.fds[fd].managed_eventfd) {
            int64_t rc = hio_set_status_flags(h, (uint32_t)a[2] | L_O_NONBLOCK);
            return rc < 0 ? rc : hio_eventfd_set_nonblock(h, ((uint32_t)a[2] & L_O_NONBLOCK) != 0);
        }
        if (lx.fds[fd].records == LX_RECORDS_SIGNALFD && lx_signalfd_nonblock(h, -1) == 1) {
            lx_signalfd_nonblock(h, ((uint32_t)a[2] & L_O_NONBLOCK) != 0);
            return hio_set_status_flags(h, (uint32_t)a[2] & ~(uint32_t)L_O_NONBLOCK);
        }
        return hio_set_status_flags(h, (uint32_t)a[2]);
    case 10:
    case 11:
        if (file->managed_eventfd)
            rl_report_unknown(0x4c584546445349ull, "linux", "eventfd guest F_SETSIG and F_GETSIG are unsupported");
        return -L_EINVAL;
    case 5:
    case 6:
    case 7:
    case 36:
    case 37:
    case 38:
        return lx_record_lock(h, (uint32_t)a[1], a[2]);
    case 1033:
        return hio_seals(h, true, (uint32_t)a[2]);
    case 1034:
        return hio_seals(h, false, 0);
    default:
        return -L_EINVAL;
    }
}

static int64_t sys_dup(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    const lx_fd *file = lx_io_fd((int)a[0]);
    if (file && file->object)
        return duplicate_object(file, 0, false);
    int h = file ? file->host : -1;
    if (h < 0)
        return -L_EBADF;
    int64_t n = hio_dup(h, 0);
    if (n < 0)
        return n;
    uint8_t records = lx.fds[(int)a[0]].records;
    int64_t g = alloc_fd((int)n, 0, false);
    if (g >= 0) {
        lx.fds[g].records = records;
        lx.fds[g].mount_id = lx.fds[(int)a[0]].mount_id;
        lx.fds[g].at_mount_root = lx.fds[(int)a[0]].at_mount_root;
        lx.fds[g].ns = lx.fds[(int)a[0]].ns;
        lx.fds[g].managed_eventfd = lx.fds[(int)a[0]].managed_eventfd;
        lx.fds[g].tree_anchor = retain_anchor(file->tree_anchor);
        lx.fds[g].timer = lx_timerfd_ref(lx.fds[(int)a[0]].timer);
    }
    if (g >= 0 && records == LX_RECORDS_PIDFD)
        lx_pidfd_dup(h, (int)n);
    else if (g >= 0 && records == LX_RECORDS_SIGNALFD)
        lx_signalfd_dup(h, (int)n);
    return g;
}

static int64_t sys_dup3(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int from = (int)a[0], to = (int)a[1];
    const lx_fd *file = lx_io_fd(from);
    if (!file || (file->host < 0 && !file->object))
        return -L_EBADF;
    if (from == to || (a[2] & ~(uint64_t)L_O_CLOEXEC))
        return -L_EINVAL;
    if (to < 0 || to >= LX_MAX_FDS)
        return -L_EBADF;
    bool cloexec = (a[2] & L_O_CLOEXEC) != 0;
    if (file->object) {
        file->object->refs++;
        if (fd_open(&lx.fds[to]))
            drop_fd(to);
        lx.fds[to] = (lx_fd){ .host = -1, .cloexec = cloexec, .object = file->object };
        return to;
    }
    int h = file->host;
    int64_t n = hio_dup(h, 0);
    if (n < 0)
        return n;
    if (fd_open(&lx.fds[to]))
        drop_fd(to);
    uint8_t records = lx.fds[from].records;
    lx.fds[to] = (lx_fd){ .host = (int)n, .cloexec = cloexec, .records = records,
                        .mount_id = lx.fds[from].mount_id, .at_mount_root = lx.fds[from].at_mount_root, .ns = lx.fds[from].ns,
                        .timer = lx_timerfd_ref(lx.fds[from].timer),
                        .managed_eventfd = lx.fds[from].managed_eventfd, .tree_anchor = retain_anchor(file->tree_anchor) };
    if (records == LX_RECORDS_PIDFD)
        lx_pidfd_dup(h, (int)n);
    else if (records == LX_RECORDS_SIGNALFD)
        lx_signalfd_dup(h, (int)n);
    return to;
}

int64_t lx_pipe_pair(uint64_t flags, uint32_t fds[2])
{
    if (flags & ~(uint64_t)(L_O_CLOEXEC | L_O_NONBLOCK))
        return -L_EINVAL;
    int p[2];
    int64_t rc = hio_pipe(p);
    if (rc < 0)
        return rc;
    if (flags & L_O_NONBLOCK) {
        rc = hio_set_nonblock(p[0], true);
        if (rc == 0)
            rc = hio_set_nonblock(p[1], true);
        if (rc < 0) {
            hio_close(p[0]);
            hio_close(p[1]);
            return rc;
        }
    }
    int64_t r = alloc_fd(p[0], 0, (flags & L_O_CLOEXEC) != 0);
    if (r < 0) {
        hio_close(p[1]);
        return r;
    }
    int64_t w = alloc_fd(p[1], 0, (flags & L_O_CLOEXEC) != 0);
    if (w < 0) {
        sys_close(NULL, NULL, (uint64_t[6]){ (uint64_t)r });
        return w;
    }
    lx_pipe_made(p[0], p[1]);
    fds[0] = (uint32_t)r;
    fds[1] = (uint32_t)w;
    return 0;
}

static int64_t sys_pipe2(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t fds[2];
    int64_t rc = lx_pipe_pair(a[1], fds);
    if (rc < 0)
        return rc;
    if (!lx_put_u32s(a[0], fds, 2)) {
        sys_close(NULL, NULL, (uint64_t[6]){ fds[0] });
        sys_close(NULL, NULL, (uint64_t[6]){ fds[1] });
        return -L_EFAULT;
    }
    return 0;
}

static int64_t sys_getcwd(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    char buf[PATH_CAP];
    int64_t n;
    if (lx_mnt_active() && lx_mnt_cwd(buf, sizeof buf)) {
        n = (int64_t)strlen(buf) + 1;
    } else {
        n = hio_getcwd(buf, sizeof buf);
        if (n < 0)
            return n;
        n = (int64_t)guest_name(buf, (size_t)n - 1) + 1;
    }
    if ((uint64_t)n > a[1])
        return -L_ERANGE;
    return lx_put(a[0], buf, (uint64_t)n) ? n : -L_EFAULT;
}

static int64_t sys_chdir(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    char path[PATH_CAP];
    int64_t rc = path_arg(a[0], path);
    char hp[PATH_CAP];
    if (rc == 0)
        rc = host_path(path, hp, sizeof hp, true);
    if (rc == 0)
        rc = hio_chdir(hp);
    if (rc == 0 && lx_mnt_active())
        mnt_chdir(path);
    return rc;
}

static int64_t mutation_path(int32_t fd, const char *path, int *dir, char host[PATH_CAP], bool unlinking)
{
    const lx_fd *file = path[0] && path[0] != '/' && fd != L_AT_FDCWD ? lx_io_fd(fd) : NULL;
    lx_fd_object *tree = tree_dir(file);
    if (tree) {
        *dir = HIO_CWD;
        int64_t rc = writable(tree_walk(file, tree, path, host, false, NULL, NULL));
        if (rc < 0 || !unlinking)
            return rc;
        if (lx_mnt_last().at_root)
            return -L_EBUSY;
        return 0;
    }
    int64_t rc = dir_arg(fd, path, dir);
    return rc < 0 ? rc : writable(host_path(path, host, PATH_CAP, false));
}

static int64_t sys_mkdirat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    char path[PATH_CAP];
    int64_t rc = path_arg(a[1], path);
    if (rc < 0)
        return rc;
    int dir;
    char hp[PATH_CAP];
    rc = mutation_path((int32_t)a[0], path, &dir, hp, false);
    return rc < 0 ? rc : hio_mkdir(dir, hp, (uint32_t)a[2] & ~lx.umask);
}

static int64_t sys_unlinkat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    char path[PATH_CAP];
    int64_t rc = path_arg(a[1], path);
    if (rc < 0)
        return rc;
    if (a[2] & ~(uint64_t)L_AT_REMOVEDIR)
        return -L_EINVAL;
    int dir;
    char hp[PATH_CAP];
    rc = mutation_path((int32_t)a[0], path, &dir, hp, true);
    return rc < 0 ? rc : hio_unlink(dir, hp, (a[2] & L_AT_REMOVEDIR) != 0);
}

static int64_t sys_symlinkat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    char target[PATH_CAP], path[PATH_CAP], hp[PATH_CAP];
    int64_t rc = path_arg(a[0], target);
    if (rc == 0)
        rc = path_arg(a[2], path);
    int dir;
    if (rc == 0)
        rc = dir_arg((int64_t)(int32_t)a[1], path, &dir);
    if (rc == 0)
        rc = writable(host_path(path, hp, sizeof hp, false));
    return rc < 0 ? rc : hio_symlink(target, dir, hp);
}

static int64_t sys_linkat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (a[4] & ~(uint64_t)0x400)
        return -L_EINVAL;
    char op[PATH_CAP], np[PATH_CAP], ho[PATH_CAP], hn[PATH_CAP];
    int64_t rc = path_arg(a[1], op);
    if (rc == 0)
        rc = path_arg(a[3], np);
    int od, nd;
    if (rc == 0)
        rc = dir_arg((int64_t)(int32_t)a[0], op, &od);
    if (rc == 0)
        rc = dir_arg((int64_t)(int32_t)a[2], np, &nd);
    if (rc == 0)
        rc = host_path(op, ho, sizeof ho, (a[4] & 0x400) != 0);
    uint64_t from = lx_mnt_last().id;
    if (rc == 0)
        rc = writable(host_path(np, hn, sizeof hn, false));
    rc = same_mount(rc, from);
    return rc < 0 ? rc : hio_link(od, ho, nd, hn, (a[4] & 0x400) != 0);
}

/** @brief mknodat(2): the type check comes first (a directory EPERM, an unknown type EINVAL), then named pipes, plain files, and device and socket nodes through the host. */
static int64_t sys_mknodat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t type = (uint32_t)a[2] & L_S_IFMT;
    if (type == L_S_IFDIR)
        return -L_EPERM;
    if (type != 0 && type != L_S_IFREG && type != L_S_IFIFO && type != L_S_IFCHR && type != L_S_IFBLK && type != L_S_IFSOCK)
        return -L_EINVAL;
    char path[PATH_CAP], hp[PATH_CAP];
    int64_t rc = path_arg(a[1], path);
    int dir;
    if (rc == 0)
        rc = dir_arg((int64_t)(int32_t)a[0], path, &dir);
    if (rc == 0)
        rc = writable(host_path(path, hp, sizeof hp, false));
    if (rc < 0)
        return rc;
    uint32_t mode = (uint32_t)a[2];
    uint32_t perm = mode & 07777 & ~lx.umask;
    switch (mode & L_S_IFMT) {
    case L_S_IFIFO:
        return hio_mkfifo(dir, hp, perm);
    case 0:
    case L_S_IFREG: {
        int64_t h = hio_open(dir, hp, L_O_CREAT | L_O_EXCL | L_O_WRONLY, perm);
        return h < 0 ? h : hio_close((int)h);
    }
    default: {
        uint32_t dev = (uint32_t)a[3];
        return hio_mknod(dir, hp, (mode & L_S_IFMT) | perm, (dev & 0xfff00) >> 8, (dev & 0xff) | ((dev >> 12) & 0xfff00));
    }
    }
}

/** @brief statfs answers for a file on a guest mount: the flags are the mount's (flags_by_mnt), and a tmpfs reports TMPFS_MAGIC whatever file system holds its backing. A path the table does not cover keeps the host's answer. */
static int64_t statfs_from_table(l_statfs *st, const lx_mnt_hit *hit)
{
    if (!lx_mnt_active() || !hit->id)
        return 0;
    st->f_flags = lx_mnt_st_flags(hit);
    if (hit->kind == LX_MNT_TMPFS)
        st->f_type = 0x01021994;
    return 0;
}

/** @brief The field layout of l_statfs, 120 bytes. */
#define STATFS_LAYOUT "7q2w7q"

int64_t lx_statfs_path(uint64_t addr, l_statfs *st)
{
    char path[PATH_CAP], hp[PATH_CAP];
    int64_t rc = path_arg(addr, path);
    if (rc == 0 && (module_at(path) || vdir_exists(path)) && !root_real(path))
        strcpy(path, "/");
    if (rc == 0)
        rc = host_path(path, hp, sizeof hp, true);
    if (rc < 0)
        return rc;
    lx_mnt_hit hit = lx_mnt_last();
    rc = hio_statfs(-1, hp, st);
    return rc < 0 ? rc : statfs_from_table(st, &hit);
}

int64_t lx_statfs_fd(int fd, l_statfs *st)
{
    int h = lx_host_fd(fd);
    if (h >= 0) {
        int64_t rc = hio_statfs(h, NULL, st);
        lx_mnt_hit hit;
        return rc < 0 || !lx_mnt_fd_hit(h, &hit) ? rc : statfs_from_table(st, &hit);
    }
    if (lx_virt_fd(fd) || lx_vdir_fd(fd))
        return hio_statfs(-1, "/", st);
    return -L_EBADF;
}

static int64_t sys_statfs(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    l_statfs st;
    int64_t rc = lx_statfs_path(a[0], &st);
    return rc < 0 ? rc : lx_put_as(a[1], &st, STATFS_LAYOUT) ? 0 : -L_EFAULT;
}

static int64_t sys_fstatfs(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    l_statfs st;
    int64_t rc = lx_statfs_fd((int)a[0], &st);
    return rc < 0 ? rc : lx_put_as(a[1], &st, STATFS_LAYOUT) ? 0 : -L_EFAULT;
}

static int64_t sys_renameat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    char op[PATH_CAP], np[PATH_CAP];
    int64_t rc = path_arg(a[1], op);
    if (rc < 0)
        return rc;
    rc = path_arg(a[3], np);
    if (rc < 0)
        return rc;
    int od, nd;
    rc = dir_arg((int64_t)(int32_t)a[0], op, &od);
    if (rc < 0)
        return rc;
    rc = dir_arg((int64_t)(int32_t)a[2], np, &nd);
    if (rc < 0)
        return rc;
    char ho[PATH_CAP], hn[PATH_CAP];
    rc = writable(host_path(op, ho, sizeof ho, false));
    uint64_t from = lx_mnt_last().id;
    if (rc == 0)
        rc = writable(host_path(np, hn, sizeof hn, false));
    rc = same_mount(rc, from);
    return rc < 0 ? rc : hio_rename(od, ho, nd, hn);
}

static int64_t sys_faccessat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    char path[PATH_CAP];
    int64_t rc = path_arg(a[1], path);
    if (rc < 0)
        return rc;
    if (a[2] & ~7ull)
        return -L_EINVAL;
    if (module_at(path) || (vdir_exists(path) && !root_real(path)))
        return (a[2] & 2) ? -L_EACCES : 0;
    int64_t miss;
    if (loader_miss(NULL, path, &miss) && miss != LX_PENDING)
        return miss;
    int dir;
    rc = dir_arg((int64_t)(int32_t)a[0], path, &dir);
    char hp[PATH_CAP];
    if (rc == 0)
        rc = host_path(path, hp, sizeof hp, true);
    return rc < 0 ? rc : hio_access(dir, hp, (uint32_t)a[2]);
}

static int64_t sys_readlinkat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int32_t size = (int32_t)a[3];
    if (size <= 0)
        return -L_EINVAL;
    char path[PATH_CAP], out[PATH_CAP];
    int64_t rc = path_arg(a[1], path);
    if (rc < 0)
        return rc;
    char norm[PATH_CAP];
    if (lx.prog && normalize(path, norm, sizeof norm) && strcmp(norm, "/proc/self/exe") == 0) {
        size_t n = strlen(lx.prog->exec_path);
        if (n > (size_t)size)
            n = (size_t)size;
        return lx_put(a[2], lx.prog->exec_path, n) ? (int64_t)n : -L_EFAULT;
    }
    int dir;
    rc = dir_arg((int64_t)(int32_t)a[0], path, &dir);
    if (rc < 0)
        return rc;
    char hp[PATH_CAP];
    rc = host_path(path, hp, sizeof hp, false);
    if (rc < 0)
        return rc;
    int64_t n = hio_readlink(dir, hp, out, sizeof out - 1);
    if (n < 0)
        return n;
    if (strncmp(path, "/proc/", 6) == 0) {
        out[n] = 0;
        n = (int64_t)guest_name(out, (size_t)n);
    }
    if (n > size)
        n = size;
    return lx_put(a[2], out, (uint64_t)n) ? n : -L_EFAULT;
}

static int64_t sys_ftruncate(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int h = lx_host_fd((int)a[0]);
    if (h < 0)
        return -L_EBADF;
    if ((int64_t)a[1] < 0)
        return -L_EINVAL;
    return hio_ftruncate(h, a[1]);
}

static int64_t sys_fsync(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int h = lx_host_fd((int)a[0]);
    return h < 0 ? -L_EBADF : hio_fsync(h);
}

static int64_t sys_fchmodat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    char path[PATH_CAP];
    int64_t rc = path_arg(a[1], path);
    if (rc < 0)
        return rc;
    int dir;
    rc = dir_arg((int64_t)(int32_t)a[0], path, &dir);
    char hp[PATH_CAP];
    if (rc == 0)
        rc = writable(host_path(path, hp, sizeof hp, true));
    return rc < 0 ? rc : hio_chmod(dir, hp, (uint32_t)a[2]);
}

static int64_t sys_utimensat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    char path[PATH_CAP];
    int64_t t[4] = { 0, 0x3fffffff, 0, 0x3fffffff };
    if (a[2]) {
        int64_t in[4];
        if (!lx_get_timespec2(a[2], in))
            return -L_EFAULT;
        memcpy(t, in, sizeof t);
        for (int i = 1; i < 4; i += 2)
            if (t[i] != 0x3fffffff && t[i] != 0x3ffffffe && (t[i] < 0 || t[i] >= 1000000000))
                return -L_EINVAL;
    }
    int dir;
    if (a[1]) {
        int64_t rc = path_arg(a[1], path);
        if (rc < 0)
            return rc;
        rc = dir_arg((int64_t)(int32_t)a[0], path, &dir);
        if (rc < 0)
            return rc;
        char hp[PATH_CAP];
        rc = writable(host_path(path, hp, sizeof hp, !(a[3] & L_AT_SYMLINK_NOFOLLOW)));
        if (rc < 0)
            return rc;
        return hio_utimens(dir, hp, t, (a[3] & L_AT_SYMLINK_NOFOLLOW) != 0);
    }
    int h = lx_host_fd((int)a[0]);
    if (h < 0)
        return -L_EBADF;
    return hio_utimens(h, "", t, false);
}

static int64_t sys_umask(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t old = lx.umask;
    lx.umask = (uint32_t)a[0] & 0777;
    hio_umask(lx.umask);
    return old;
}

/**
 * @brief Writes one directory entry as kind lays it out (LX_DIRENT64,
 * LX_DIRENT_OLD with the guest's long, LX_DIRENT_READDIR) at out + at, if
 * it fits in cap: its length, 0 when it does not fit, or -EOVERFLOW for an
 * inode the record's word cannot hold.
 */
static int64_t put_dirent(uint8_t *out, uint64_t at, uint64_t cap, int kind, uint64_t ino, uint64_t off, uint8_t type, const char *name)
{
    size_t len = strlen(name);
    uint64_t w = lx_arch_word, reclen, head;
    if (kind == LX_DIRENT64) {
        head = 19;
        reclen = (head + len + 1 + 7) & ~7ull;
    } else {
        if (w == 4 && ino > 0xffffffffull)
            return -L_EOVERFLOW;
        head = 2 * w + 2;
        reclen = kind == LX_DIRENT_OLD ? (head + len + 2 + w - 1) & ~(w - 1) : head + len + 1;
    }
    if (at + reclen > cap)
        return 0;
    uint8_t *p = out + at;
    memset(p, 0, reclen);
    uint16_t rl = (uint16_t)(kind == LX_DIRENT_READDIR ? len : reclen);
    if (w == 8 || kind == LX_DIRENT64) {
        memcpy(p, &ino, 8);
        memcpy(p + 8, &off, 8);
        memcpy(p + 16, &rl, 2);
        lx_order(p, "2qh");
    } else {
        uint32_t i32 = (uint32_t)ino, o32 = (uint32_t)off;
        memcpy(p, &i32, 4);
        memcpy(p + 4, &o32, 4);
        memcpy(p + 8, &rl, 2);
        lx_order(p, "2wh");
    }
    if (kind == LX_DIRENT64) {
        p[18] = type;
        memcpy(p + 19, name, len + 1);
    } else {
        memcpy(p + head, name, len + 1);
        if (kind == LX_DIRENT_OLD)
            p[reclen - 1] = type;
    }
    return (int64_t)reclen;
}

int64_t lx_getdents(int fd, uint64_t buf, uint64_t cap, int kind)
{
    uint8_t *mem = rl_mem_base();
    bool one = kind == LX_DIRENT_READDIR;
    if (lx_vdir_fd(fd)) {
        lx_fd *v = &lx.fds[fd];
        if (!lx_ok(buf, cap, RL_VM_W))
            return -L_EFAULT;
        uint8_t *out = mem + buf;
        uint64_t at = 0;
        char name[NAME_CAP];
        uint8_t type;
        while (vdir_entry(v->vdir, v->virt_pos, name, &type)) {
            int64_t r = put_dirent(out, at, cap, kind, 0x901 + v->virt_pos, v->virt_pos + 1, type, name);
            if (r < 0)
                return at ? (int64_t)at : r;
            if (r == 0) {
                if (at == 0)
                    return -L_EINVAL;
                break;
            }
            at += (uint64_t)r;
            v->virt_pos++;
            if (one)
                return 1;
        }
        return one ? 0 : (int64_t)at;
    }
    int h = lx_host_fd(fd);
    if (h < 0)
        return -L_EBADF;
    lx_fd *f = &lx.fds[fd];
    if (!f->dir) {
        l_stat st;
        int64_t rc = hio_fstat(h, &st);
        if (rc < 0)
            return rc;
        if ((st.st_mode & L_S_IFMT) != L_S_IFDIR)
            return -L_ENOTDIR;
        int64_t d = hio_dup(h, 0);
        if (d < 0)
            return d;
        f->dir = hio_dir_open((int)d);
        if (!f->dir) {
            hio_close((int)d);
            return -L_ENOMEM;
        }
    }
    if (!lx_ok(buf, cap, RL_VM_W))
        return -L_EFAULT;
    uint8_t *out = mem + buf;
    uint64_t at = 0;
    for (;;) {
        if (!f->has_stash) {
            int64_t r = hio_dir_next(f->dir, f->stash_name, &f->stash_ino, &f->stash_type);
            if (r < 0)
                return at ? (int64_t)at : r;
            if (r == 0)
                break;
            f->has_stash = true;
        }
        int64_t r = put_dirent(out, at, cap, kind, f->stash_ino, f->virt_pos + 1, f->stash_type, f->stash_name);
        if (r < 0)
            return at ? (int64_t)at : r;
        if (r == 0) {
            if (at == 0)
                return -L_EINVAL;
            break;
        }
        at += (uint64_t)r;
        f->has_stash = false;
        f->virt_pos++;
        if (one)
            return 1;
    }
    return one ? 0 : (int64_t)at;
}

static int64_t sys_getdents64(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return lx_getdents((int)a[0], a[1], a[2], LX_DIRENT64);
}

int64_t lx_stat_at(int64_t dirfd, uint64_t path_addr, uint64_t flags, l_stat *st) { return stat_of(dirfd, path_addr, flags, st); }

int64_t lx_stat_fd(int fd, l_stat *st)
{
    const rl_linux_module *vm = lx_virt_fd(fd);
    if (vm) {
        virt_stat(vm, st);
        return 0;
    }
    if (lx_vdir_fd(fd)) {
        vdir_stat(st);
        return 0;
    }
    int h = lx_host_fd(fd);
    return h < 0 ? -L_EBADF : hio_fstat(h, st);
}

/** @brief poll over the n pollfd entries at fds, with a timeout in nanoseconds (negative: none). */
static int64_t poll_run(uint64_t fds_addr, uint64_t n, int64_t timeout)
{
    struct {
        int32_t fd;
        int16_t events;
        int16_t revents;
    } p[LX_MAX_FDS];
    if (!lx_get(p, fds_addr, n * 8))
        return -L_EFAULT;
    lx_order_n(p, "w2h", n);
    int64_t end = timeout < 0 ? 0 : (int64_t)rl_clock_ns() + timeout;
    int64_t ready = 0;
    for (;;) {
        lx_signalfd_sync();
        int valid = 0, only = -1;
        ready = 0;
        for (uint64_t i = 0; i < n; i++) {
            p[i].revents = 0;
            if (p[i].fd < 0)
                continue;
            int h = lx_host_fd(p[i].fd);
            if (h < 0) {
                p[i].revents = L_POLLNVAL;
                ready++;
                continue;
            }
            int64_t r = hio_poll(h, (uint32_t)p[i].events, 0);
            if (r < 0)
                return r;
            p[i].revents = (int16_t)r;
            if (r)
                ready++;
            valid++;
            only = h;
        }
        int64_t left = timeout < 0 ? -1 : end - (int64_t)rl_clock_ns();
        if (ready || timeout == 0 || (timeout > 0 && left <= 0))
            break;
        int64_t w;
        if (valid == 1 && n == 1 && !lx_signalfd_active())
            w = lx_wait(only, (uint32_t)p[0].events, left);
        else
            w = lx_wait(-1, 0, left < 0 || left > 1000000 ? 1000000 : left);
        if (w == -L_EINTR)
            return -L_ERESTARTNOHAND;
        release_io(current_io);
    }
    lx_order_n(p, "w2h", n);
    if (!lx_put(fds_addr, p, n * 8))
        return -L_EFAULT;
    return ready;
}

static int64_t sys_ppoll(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (a[1] > LX_MAX_FDS)
        return -L_EINVAL;
    if (!a[2])
        return poll_run(a[0], a[1], -1);
    l_timespec ts;
    if (!lx_get_timespec(a[2], &ts))
        return -L_EFAULT;
    if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000)
        return -L_EINVAL;
    if (!ts.sec && !ts.nsec)
        return poll_run(a[0], a[1], 0);
    int64_t rc;
    do {
        const int64_t max_sec = INT32_MAX / 1000;
        int64_t timeout = ts.sec >= max_sec ? max_sec * 1000000000ll : ts.sec * 1000000000ll + ts.nsec;
        uint64_t start = rl_clock_ns();
        rc = poll_run(a[0], a[1], timeout);
        int64_t elapsed = (int64_t)(rl_clock_ns() - start);
        ts.sec -= elapsed / 1000000000;
        ts.nsec -= elapsed % 1000000000;
        if (ts.nsec < 0) {
            ts.nsec += 1000000000;
            ts.sec--;
        }
        if (ts.sec < 0)
            ts = (l_timespec){ 0, 0 };
    } while (rc == 0 && (ts.sec || ts.nsec));
    enum { STICKY_TIMEOUTS = 0x4000000 };
    if ((lx_personality() & STICKY_TIMEOUTS) || !lx_put_timespec(a[2], ts.sec, ts.nsec))
        return rc == -L_ERESTARTNOHAND ? -L_EINTR : rc;
    return rc;
}

/** @brief poll(2): the timeout is milliseconds, negative for none. */
static int64_t sys_poll(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (a[1] > LX_MAX_FDS)
        return -L_EINVAL;
    int32_t ms = (int32_t)a[2];
    return poll_run(a[0], a[1], ms < 0 ? -1 : (int64_t)ms * 1000000);
}

lx_sys_fn *lx_fs_call(uint32_t nr)
{
    /* coverage:region linux/syscalls-arm64 internal=NR_renameat,NR_poll_ms */
    switch (nr) {
    case NR_openat: return sys_openat;
    case NR_close: return sys_close;
    case NR_read: return sys_read;
    case NR_write: return sys_write;
    case NR_pread64: return sys_pread64;
    case NR_pwrite64: return sys_pwrite64;
    case NR_readv: return sys_readv;
    case NR_writev: return sys_writev;
    case NR_lseek: return sys_lseek;
    case NR_fstat: return sys_fstat;
    case NR_newfstatat: return sys_newfstatat;
    case NR_statx: return sys_statx;
    case NR_ioctl: return sys_ioctl;
    case NR_fcntl: return sys_fcntl;
    case NR_dup: return sys_dup;
    case NR_dup3: return sys_dup3;
    case NR_pipe2: return sys_pipe2;
    case NR_getcwd: return sys_getcwd;
    case NR_chdir: return sys_chdir;
    case NR_mkdirat: return sys_mkdirat;
    case NR_mknodat: return sys_mknodat;
    case NR_unlinkat: return sys_unlinkat;
    case NR_symlinkat: return sys_symlinkat;
    case NR_close_range: return sys_close_range;
    case NR_linkat: return sys_linkat;
    case NR_statfs: return sys_statfs;
    case NR_fstatfs: return sys_fstatfs;
    case NR_renameat: return sys_renameat;
    case NR_faccessat: return sys_faccessat;
    case NR_readlinkat: return sys_readlinkat;
    case NR_ftruncate: return sys_ftruncate;
    case NR_fsync:
    case NR_fdatasync: return sys_fsync;
    case NR_fchmodat: return sys_fchmodat;
    case NR_utimensat: return sys_utimensat;
    case NR_umask: return sys_umask;
    case NR_getdents64: return sys_getdents64;
    case NR_ppoll: return sys_ppoll;
    case NR_poll_ms: return sys_poll;
    default: return NULL;
    }
    /* coverage:end */
}
