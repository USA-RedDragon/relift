/**
 * @file mnt.c
 * @brief The guest's mount table (mnt.h). It lives in memory shared with
 * every process the guest forks, so they see one mount namespace, as
 * Linux processes do. Entries map a guest mount point to a host backing:
 * the guest root (or host /), the host views (/proc, /dev, /sys, /tmp,
 * /run and proc, sysfs and cgroup2 mounts, always read-only in the guest's
 * view), a bind of another guest path, or a tmpfs, which is a private
 * directory under relift's per-program data directory. A spin lock guards
 * the table; it is held only for the table's own work, never across a host
 * call that can block for long.
 */
#include "mnt.h"
#include "abi.h"
#include "hostfs2.h"
#include "hostio.h"
#include "linux_priv.h"

#include "relift/settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    MNT_MAX = LX_MNT_MAX,
    MNT_PATH = 1024,
    MNT_STR = 256,
    FSTYPE_LEN = 32,
    PATH_CAP = 4096,
    MNT_REG = 1024,
    MS_REC = 1 << 14,
    MS_UNBINDABLE = 1 << 17,
    MS_PRIVATE = 1 << 18,
    MS_SLAVE = 1 << 19,
    MS_SHARED = 1 << 20,
    MS_PROPAGATION = MS_UNBINDABLE | MS_PRIVATE | MS_SLAVE | MS_SHARED,
    MNT_FLAGS = LX_MS_RDONLY | LX_MS_NOSUID | LX_MS_NODEV | LX_MS_NOEXEC | LX_MS_NOATIME | LX_MS_NODIRATIME | LX_MS_RELATIME | LX_MS_STRICTATIME,
    MNT_FORCE = 1,
    MNT_DETACH = 2,
    MNT_EXPIRE = 4,
    TMPFS_DEFAULT_MODE = 01777,
    L_ESTALE_ = 116,
};

/** @brief One mount. */
typedef struct mnt_ent {
    uint64_t id;
    uint64_t over;
    uint64_t parent;
    uint32_t old, parent_old;
    uint32_t sb;
    uint32_t flags;
    uint32_t prop;
    uint32_t peer;
    uint8_t used, kind, locked, expired, forced_ro;
    char point[MNT_PATH];
    char backing[MNT_PATH];
    char root[MNT_PATH];
    char fstype[FSTYPE_LEN];
    char source[MNT_STR];
} mnt_ent;

/** @brief One file system (superblock): its flags and its options as mountinfo shows them. */
typedef struct mnt_sb {
    uint32_t id;
    uint32_t flags;
    uint32_t reg;
    uint8_t tmpfs;
    char data[MNT_STR];
    char dir[MNT_PATH];
} mnt_sb;

/** @brief A detached clone retains an independent reference to the tmpfs backing. */
typedef struct mnt_clone_entry {
    uint64_t id;
    uint32_t old;
    mnt_ent entry;
    mnt_sb sb;
} mnt_clone_entry;

typedef struct mnt_clone {
    uint32_t count;
    mnt_clone_entry nodes[MNT_MAX];
} mnt_clone;

/** @brief The table, in memory shared across fork. */
typedef struct mnt_table {
    uint64_t identity;
    uint32_t on;
    uint32_t lock;
    uint32_t refs;
    int32_t owner;
    uint32_t next_sb;
    uint32_t next_peer;
    uint32_t count;
    uint8_t live[MNT_MAX];
    char tmpbase[MNT_PATH];
    mnt_ent e[MNT_MAX];
    mnt_sb s[MNT_MAX];
} mnt_table;

/** @brief How many mount tables use each tmpfs backing, shared by every process of the program (fork) whatever namespace it is in: a namespace copy shares its file systems, as the kernel's does, so a backing goes only when no table uses it. */
typedef struct mnt_registry {
    uint64_t next_table;
    uint64_t next_id;
    uint32_t next_old;
    uint32_t lock;
    uint32_t refs[MNT_REG];
} mnt_registry;

_Static_assert(sizeof(mnt_registry) <= HIO_AIO_LEDGER_OFFSET, "AIO ledger must not overlap mount registry");

uint32_t *lx_mnt_on;

static mnt_table *T;
static mnt_registry *R;
static int table_fd = -1, registry_fd = -1;
static char g_cwd[PATH_CAP];
static bool g_cwd_set;
static lx_mutex g_cwd_lock = LX_MUTEX_INIT;
static _Thread_local lx_mnt_hit g_last;

static void table_lock(mnt_table *table)
{
    while (__atomic_exchange_n(&table->lock, 1, __ATOMIC_ACQUIRE))
        hio_yield();
}

static void table_unlock(mnt_table *table) { __atomic_store_n(&table->lock, 0, __ATOMIC_RELEASE); }

static void lock(void) { table_lock(T); }

static bool g_dirty;

static void relist(void);

static void unlock(void)
{
    if (g_dirty) {
        relist();
        g_dirty = false;
    }
    table_unlock(T);
}

static void reg_lock(void)
{
    while (__atomic_exchange_n(&R->lock, 1, __ATOMIC_ACQUIRE))
        hio_yield();
}

static void reg_unlock(void) { __atomic_store_n(&R->lock, 0, __ATOMIC_RELEASE); }

/** @brief A registry slot for a new tmpfs backing, used by one table: its index from 1, or 0 when there is no registry or no free slot (the backing then belongs to that table alone). */
static uint32_t reg_new(void)
{
    if (!R)
        return 0;
    reg_lock();
    uint32_t slot = 0;
    for (uint32_t i = 1; i < MNT_REG && !slot; i++)
        if (!R->refs[i]) {
            R->refs[i] = 1;
            slot = i;
        }
    reg_unlock();
    return slot;
}

/** @brief One more table uses registry slot r. */
static void reg_ref(uint32_t r)
{
    if (!R || !r)
        return;
    reg_lock();
    R->refs[r]++;
    reg_unlock();
}

/** @brief One table no longer uses registry slot r: whether no table does, so the backing may go. A backing outside the registry is one table's alone. */
static bool reg_drop(uint32_t r)
{
    if (!R || !r)
        return true;
    reg_lock();
    bool last = R->refs[r] <= 1;
    R->refs[r] = last ? 0 : R->refs[r] - 1;
    reg_unlock();
    return last;
}

/** @brief Whether path p lies at or below mount point m (component-wise). */
static bool under(const char *m, const char *p)
{
    size_t n = strlen(m);
    if (n == 1)
        return p[0] == '/';
    return strncmp(m, p, n) == 0 && (p[n] == 0 || p[n] == '/');
}

/** @brief Whether path p lies strictly below m. */
static bool below(const char *m, const char *p) { return under(m, p) && strcmp(m, p) != 0; }

static bool copy(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap)
        return false;
    memcpy(dst, src, n + 1);
    return true;
}

/** @brief Removes the host tree at path (symbolic links themselves, never what they name). */
static void rm_tree(const char *path)
{
    int64_t fd = hio_open(HIO_CWD, path, L_O_RDONLY | L_O_DIRECTORY | L_O_NOFOLLOW, 0);
    if (fd < 0) {
        hio_unlink(HIO_CWD, path, false);
        return;
    }
    void *d = hio_dir_open((int)fd);
    if (!d) {
        hio_close((int)fd);
        return;
    }
    char name[256], child[PATH_CAP];
    uint64_t ino;
    uint8_t type;
    while (hio_dir_next(d, name, &ino, &type) > 0) {
        if (!strcmp(name, ".") || !strcmp(name, ".."))
            continue;
        if ((size_t)snprintf(child, sizeof child, "%s/%s", path, name) >= sizeof child)
            continue;
        if (type == L_DT_DIR)
            rm_tree(child);
        else
            hio_unlink(HIO_CWD, child, false);
    }
    hio_dir_close(d);
    hio_unlink(HIO_CWD, path, true);
}

/** @brief mkdir -p of an absolute host path, mode 0700. */
static int64_t mkdirs(const char *path)
{
    char p[PATH_CAP];
    if (!copy(p, sizeof p, path))
        return -L_ENAMETOOLONG;
    for (char *s = p + 1;; s++) {
        if (*s == '/' || *s == 0) {
            char c = *s;
            *s = 0;
            int64_t rc = hio_mkdir(HIO_CWD, p, 0700);
            if (rc < 0 && rc != -L_EEXIST)
                return rc;
            *s = c;
            if (!c)
                break;
        }
    }
    return 0;
}

/** @brief The tmpfs backings a run of the program left when it died: directories "<pid>-<n>" whose process is gone. */
static void sweep(void)
{
    int64_t fd = hio_open(HIO_CWD, T->tmpbase, L_O_RDONLY | L_O_DIRECTORY, 0);
    if (fd < 0)
        return;
    void *d = hio_dir_open((int)fd);
    if (!d) {
        hio_close((int)fd);
        return;
    }
    char name[256], child[PATH_CAP];
    uint64_t ino;
    uint8_t type;
    while (hio_dir_next(d, name, &ino, &type) > 0) {
        char *end;
        long pid = strtol(name, &end, 10);
        if (end == name || *end != '-' || pid <= 0)
            continue;
        if (pid != hio_pid() && !hio_pid_alive((int32_t)pid) && (size_t)snprintf(child, sizeof child, "%s/%s", T->tmpbase, name) < sizeof child)
            rm_tree(child);
    }
    hio_dir_close(d);
}

void lx_mnt_backings(int *table, int *registry)
{
    *table = table_fd;
    *registry = registry_fd;
}

bool lx_mnt_init(const char *program, int table, int registry)
{
    if (T)
        return table < 0;
    bool restore = table >= 0;
    T = hio_shared_alloc(sizeof *T, &table);
    if (!T)
        return false;
    R = hio_shared_registry(sizeof *R, &registry);
    if (!R) {
        hio_shared_free(T, sizeof *T);
        T = NULL;
        if (table >= 0)
            hio_close(table);
        return false;
    }
    table_fd = table;
    registry_fd = registry;
    lx_mnt_on = &T->on;
    if (restore)
        return true;
    T->identity = ++R->next_table;
    T->refs = 1;
    T->owner = hio_pid();
    R->next_id = LX_MNT_ROOT_ID;
    R->next_old = LX_MNT_ROOT_OLD;
    T->next_sb = 1;
    T->next_peer = 1;
    char base[PATH_CAP], name[64];
    size_t n = 0;
    for (const char *p = program && *program ? program : "program"; *p && n < sizeof name - 1; p++)
        name[n++] = (char)((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' ? *p : '_');
    name[n] = 0;
    if (rl_settings_local_user_dir(base, sizeof base, "relift"))
        snprintf(T->tmpbase, sizeof T->tmpbase, "%s/linux-mounts/%s", base, name);
    if (T->tmpbase[0])
        sweep();
    return true;
}

void lx_mnt_forked(void)
{
    if (T)
        __atomic_add_fetch(&T->refs, 1, __ATOMIC_ACQ_REL);
}

static bool drop_table(mnt_table *table)
{
    if (!table || __atomic_sub_fetch(&table->refs, 1, __ATOMIC_ACQ_REL) != 0)
        return false;
    table_lock(table);
    for (int i = 0; i < MNT_MAX; i++)
        if (table->s[i].id && table->s[i].tmpfs && table->s[i].dir[0]) {
            if (reg_drop(table->s[i].reg))
                rm_tree(table->s[i].dir);
            table->s[i].dir[0] = 0;
        }
    table_unlock(table);
    return true;
}

void lx_mnt_exit(void) { drop_table(T); }

void lx_mnt_ns_ref(void *data, bool acquire)
{
    mnt_table *table = data;
    if (acquire)
        __atomic_add_fetch(&table->refs, 1, __ATOMIC_ACQ_REL);
    else
        drop_table(table);
}

static void close_shared_namespace(void *data)
{
    drop_table(data);
    hio_shared_free(data, sizeof(mnt_table));
}

static void close_local_namespace(void *data)
{
    if (drop_table(data))
        hio_shared_free(data, sizeof(mnt_table));
}

int64_t lx_mnt_ns_open_locked(bool cloexec)
{
    if (!T)
        return -L_ENOMEM;
    int backing = -1;
    mnt_table *data = T;
    if (table_fd >= 0) {
        int64_t dup = hio_dup(table_fd, 0);
        if (dup < 0)
            return dup;
        backing = (int)dup;
        data = hio_shared_alloc(sizeof *data, &backing);
        if (!data) {
            hio_close(backing);
            return -L_ENOMEM;
        }
    }
    lx_mnt_ns_ref(data, true);
    return lx_fd_install_object_locked(LX_FD_MOUNT_NS, data, backing >= 0 ? close_shared_namespace : close_local_namespace,
                                       cloexec, backing, 0);
}

bool lx_mnt_ns_restore(int fd, int backing)
{
    void *data = hio_shared_alloc(sizeof(mnt_table), &backing);
    if (!data)
        return false;
    if (fd == LX_MAX_FDS) {
        close_shared_namespace(data);
        hio_close(backing);
        return true;
    }
    return lx_fd_install_object(LX_FD_MOUNT_NS, data, close_shared_namespace, false, backing, fd) == fd;
}

/** @brief Rebuilds the list of used entries the lookups scan. Under the lock. */
static void relist(void)
{
    uint32_t n = 0;
    for (int i = 0; i < MNT_MAX; i++)
        if (T->e[i].used)
            T->live[n++] = (uint8_t)i;
    T->count = n;
}

/** @brief The entry index of the topmost mount whose point is exactly p, or -1. Under the lock. */
static int top_at(const char *p)
{
    int best = -1;
    for (int i = 0; i < MNT_MAX; i++)
        if (T->e[i].used && !strcmp(T->e[i].point, p) && (best < 0 || T->e[i].over > T->e[best].over))
            best = i;
    return best;
}

/** @brief The entry index of the deepest, then topmost, mount covering p, or -1. Under the lock. */
static int covering(const char *p)
{
    int best = -1;
    size_t blen = 0;
    for (uint32_t k = 0; k < T->count; k++) {
        int i = T->live[k];
        mnt_ent *e = &T->e[i];
        if (!e->used || !under(e->point, p))
            continue;
        size_t n = strlen(e->point);
        if (best < 0 || n > blen || (n == blen && e->over > T->e[best].over)) {
            best = i;
            blen = n;
        }
    }
    return best;
}

static mnt_sb *table_sb(mnt_table *table, uint32_t id)
{
    for (int i = 0; i < MNT_MAX; i++)
        if (table->s[i].id == id)
            return &table->s[i];
    return NULL;
}

static mnt_sb *sb_of(uint32_t id) { return table_sb(T, id); }

static uint32_t effective(const mnt_ent *e)
{
    const mnt_sb *s = sb_of(e->sb);
    return e->flags | (s ? s->flags & LX_MS_RDONLY : 0) | (e->forced_ro ? LX_MS_RDONLY : 0);
}

static void assign_mount_id(uint64_t *id, uint32_t *old)
{
    reg_lock();
    *id = R->next_id++;
    *old = R->next_old++;
    reg_unlock();
}

static int free_slot(void)
{
    for (int i = 0; i < MNT_MAX; i++)
        if (!T->e[i].used)
            return i;
    return -1;
}

static mnt_sb *new_sb(void)
{
    for (int i = 0; i < MNT_MAX; i++)
        if (!T->s[i].id) {
            memset(&T->s[i], 0, sizeof T->s[i]);
            T->s[i].id = T->next_sb++;
            return &T->s[i];
        }
    return NULL;
}

/** @brief Adds a mount: the entry with its id, old id and parent filled, or NULL when the table is full. Under the lock. */
static mnt_ent *add(const char *point, uint8_t kind, const char *backing, uint32_t sb)
{
    int parent = covering(point);
    int slot = free_slot();
    if (slot < 0)
        return NULL;
    mnt_ent *e = &T->e[slot];
    memset(e, 0, sizeof *e);
    e->used = 1;
    g_dirty = true;
    T->live[T->count++] = (uint8_t)slot;
    e->kind = kind;
    assign_mount_id(&e->id, &e->old);
    e->over = e->id;
    e->parent = parent >= 0 ? T->e[parent].id : e->id;
    e->parent_old = parent >= 0 ? T->e[parent].old : 1;
    e->sb = sb;
    e->prop = MS_PRIVATE;
    copy(e->point, sizeof e->point, point);
    copy(e->backing, sizeof e->backing, backing);
    copy(e->root, sizeof e->root, "/");
    return e;
}

/** @brief Fills an empty table with its first mounts (the guest root, and under a guest root the host views) without turning it on. Under the lock. */
static void populate(void)
{
    bool empty = true;
    for (int i = 0; i < MNT_MAX && empty; i++)
        empty = !T->e[i].used;
    if (!empty)
        return;
    {
        const char *root = lx.root ? lx.root : "/";
        mnt_sb *s = new_sb();
        mnt_ent *e = s ? add("/", LX_MNT_ROOT, root, s->id) : NULL;
        if (e) {
            e->locked = 1;
            copy(e->fstype, sizeof e->fstype, "relift");
            copy(e->source, sizeof e->source, "relift");
        }
        static const char *const views[][2] = { { "/proc", "proc" }, { "/dev", "devtmpfs" }, { "/sys", "sysfs" }, { "/tmp", "tmpfs" }, { "/run", "tmpfs" } };
        for (size_t i = 0; lx.root && i < sizeof views / sizeof *views; i++) {
            mnt_sb *vs = new_sb();
            mnt_ent *v = vs ? add(views[i][0], LX_MNT_HOST, views[i][0], vs->id) : NULL;
            if (v) {
                v->locked = 1;
                copy(v->fstype, sizeof v->fstype, views[i][1]);
                copy(v->source, sizeof v->source, views[i][1]);
            }
        }
    }
}

int64_t lx_mnt_activate(void)
{
    if (!T)
        return -L_ENOMEM;
    if (__atomic_load_n(&T->on, __ATOMIC_ACQUIRE))
        return 0;
    char cwd[PATH_CAP];
    int64_t n = hio_getcwd(cwd, sizeof cwd);
    if (n > 0) {
        lx_guest_name(cwd, (size_t)n - 1);
        lx_mnt_set_cwd(cwd);
    }
    lock();
    populate();
    __atomic_store_n(&T->on, 1, __ATOMIC_RELEASE);
    unlock();
    return 0;
}

static int64_t map_entry(const mnt_ent *e, const char *guest, char *out, size_t cap, lx_mnt_hit *hit)
{
    *hit = (lx_mnt_hit){ .id = e->id, .old = e->old, .flags = effective(e), .kind = e->kind, .at_root = !strcmp(e->point, guest) };
    size_t plen = strlen(e->point);
    const char *rest = plen == 1 ? guest : guest + plen;
    bool host_root = e->backing[0] == '/' && !e->backing[1];
    if (host_root || (plen == 1 && guest[1] == 0))
        rest = host_root ? (rest[0] ? rest : "/") : "";
    size_t blen = host_root ? 0 : strlen(e->backing), rlen = strlen(rest);
    bool fits = blen + rlen < cap;
    if (fits) {
        memcpy(out, e->backing, blen);
        memcpy(out + blen, rest, rlen + 1);
    }
    return fits ? 0 : -L_ENAMETOOLONG;
}

int64_t lx_mnt_map(const char *guest, char *out, size_t cap, lx_mnt_hit *hit)
{
    lock();
    int i = covering(guest);
    int64_t rc;
    if (i >= 0) {
        rc = map_entry(&T->e[i], guest, out, cap, hit);
    } else {
        *hit = (lx_mnt_hit){ 0 };
        rc = copy(out, cap, guest) ? 0 : -L_ENAMETOOLONG;
    }
    unlock();
    return rc;
}

int64_t lx_mnt_map_from(uint64_t id, const char *path, char *out, size_t cap, lx_mnt_hit *hit)
{
    lock();
    const mnt_ent *entry = NULL;
    for (uint32_t i = 0; i < T->count; ++i) {
        const mnt_ent *e = &T->e[T->live[i]];
        if (e->id == id) {
            entry = e;
            break;
        }
    }
    if (!entry) {
        unlock();
        return -L_ENOENT;
    }
    char guest[PATH_CAP];
    const char *head = !strcmp(entry->point, "/") ? "" : entry->point;
    int n = snprintf(guest, sizeof guest, "%s%s", head, *head && !strcmp(path, "/") ? "" : path);
    if (n < 0 || (size_t)n >= sizeof guest) {
        unlock();
        return -L_ENAMETOOLONG;
    }
    for (uint32_t depth = 0; depth < T->count; ++depth) {
        const mnt_ent *child = NULL;
        size_t size = 0;
        for (uint32_t i = 0; i < T->count; ++i) {
            const mnt_ent *e = &T->e[T->live[i]];
            if (e == entry || e->parent != entry->id || !under(e->point, guest))
                continue;
            size_t len = strlen(e->point);
            if (!child || len < size || (len == size && e->over > child->over)) {
                child = e;
                size = len;
            }
        }
        if (!child)
            break;
        entry = child;
    }
    int64_t rc = map_entry(entry, guest, out, cap, hit);
    unlock();
    return rc;
}

bool lx_mnt_guest_name(const char *host, char *out, size_t cap)
{
    lock();
    int best = -1;
    size_t blen = 0;
    for (int i = 0; i < MNT_MAX; i++) {
        const mnt_ent *e = &T->e[i];
        if (!e->used || !under(e->backing, host))
            continue;
        size_t n = strlen(e->backing);
        if (best < 0 || n > blen || (n == blen && strlen(e->point) > strlen(T->e[best].point))) {
            best = i;
            blen = n;
        }
    }
    bool ok = false;
    if (best >= 0) {
        const mnt_ent *e = &T->e[best];
        const char *rest = blen == 1 ? host : host + blen;
        int w = strcmp(e->point, "/") ? snprintf(out, cap, "%s%s", e->point, rest) : snprintf(out, cap, "%s", rest[0] ? rest : "/");
        ok = w > 0 && (size_t)w < cap;
    }
    unlock();
    return ok;
}

bool lx_mnt_cwd(char *out, size_t cap)
{
    lx_mutex_lock(&g_cwd_lock);
    bool ok = g_cwd_set && copy(out, cap, g_cwd);
    lx_mutex_unlock(&g_cwd_lock);
    return ok;
}

void lx_mnt_set_cwd(const char *guest)
{
    lx_mutex_lock(&g_cwd_lock);
    g_cwd_set = copy(g_cwd, sizeof g_cwd, guest);
    lx_mutex_unlock(&g_cwd_lock);
}

lx_mnt_hit lx_mnt_last(void) { return g_last; }

void lx_mnt_note(const lx_mnt_hit *hit) { g_last = *hit; }

int64_t lx_mnt_write_ok(void)
{
    if (!lx_mnt_active())
        return 0;
    return (g_last.flags & LX_MS_RDONLY) ? -L_EROFS : 0;
}

int64_t lx_mnt_exec_ok(void) { return lx_mnt_active() && (g_last.flags & LX_MS_NOEXEC) ? -L_EACCES : 0; }

int64_t lx_mnt_dev_ok(void) { return lx_mnt_active() && (g_last.flags & LX_MS_NODEV) ? -L_EACCES : 0; }

bool lx_mnt_fd_hit(int h, lx_mnt_hit *hit)
{
    char host[PATH_CAP], guest[PATH_CAP], back[PATH_CAP];
    if (!lx_mnt_active() || h < 0 || hio_fd_path(h, host, sizeof host) < 0 || !lx_mnt_guest_name(host, guest, sizeof guest))
        return false;
    return lx_mnt_map(guest, back, sizeof back, hit) == 0 && hit->id != 0;
}

int64_t lx_mnt_st_flags(const lx_mnt_hit *hit)
{
    enum { ST_VALID = 0x20, ST_RELATIME = 4096 };
    uint32_t f = hit->flags;
    int64_t st = ST_VALID | (f & (LX_MS_RDONLY | LX_MS_NOSUID | LX_MS_NODEV | LX_MS_NOEXEC | LX_MS_NOATIME | LX_MS_NODIRATIME));
    return (f & (LX_MS_NOATIME | LX_MS_STRICTATIME)) ? st : st | ST_RELATIME;
}

/** @brief Mount liveness from the guest's cwd and files, with lx_big and the mount table locked. */
static bool busy(const mnt_ent *e, bool writers_only)
{
    char cwd[PATH_CAP];
    if (!writers_only && lx_mnt_cwd(cwd, sizeof cwd) && under(e->point, cwd))
        return true;
    return lx_fs_mount_busy(e->id, writers_only);
}

/** @brief Releases a file system when no mount uses it: a tmpfs's backing goes. Under the lock. */
static void sb_release(uint32_t sb)
{
    for (int i = 0; i < MNT_MAX; i++)
        if (T->e[i].used && T->e[i].sb == sb)
            return;
    mnt_sb *s = sb_of(sb);
    if (!s)
        return;
    if (s->tmpfs && s->dir[0] && reg_drop(s->reg))
        rm_tree(s->dir);
    memset(s, 0, sizeof *s);
}

int64_t lx_mnt_bind(const char *src, const char *dst, bool rec, bool dst_dir, bool src_dir)
{
    int64_t rc = lx_mnt_activate();
    if (rc < 0)
        return rc;
    if (dst_dir != src_dir)
        return -L_ENOTDIR;
    char backing[PATH_CAP];
    lx_mnt_hit hit;
    if ((rc = lx_mnt_map(src, backing, sizeof backing, &hit)) < 0)
        return rc;
    if (strlen(backing) >= MNT_PATH || strlen(dst) >= MNT_PATH)
        return -L_ENAMETOOLONG;
    lock();
    int si = covering(src);
    if (si < 0 || (T->e[si].prop & MS_UNBINDABLE)) {
        unlock();
        return -L_EINVAL;
    }
    mnt_ent from = T->e[si];
    mnt_ent *e = add(dst, from.kind == LX_MNT_ROOT ? LX_MNT_BIND : from.kind, backing, from.sb);
    if (!e) {
        unlock();
        return -L_ENOSPC;
    }
    e->flags = from.flags;
    e->forced_ro = from.forced_ro;
    copy(e->fstype, sizeof e->fstype, from.fstype);
    copy(e->source, sizeof e->source, from.source);
    size_t plen = strlen(from.point);
    const char *sub = plen == 1 ? src : src + plen;
    if (strcmp(from.root, "/"))
        snprintf(e->root, sizeof e->root, "%s%s", from.root, sub);
    else
        snprintf(e->root, sizeof e->root, "%s", sub[0] ? sub : "/");
    if (rec) {
        uint64_t limit = e->id;
        for (int i = 0; i < MNT_MAX; i++) {
            mnt_ent c = T->e[i];
            if (!c.used || c.id >= limit || !below(src, c.point) || (c.prop & MS_UNBINDABLE))
                continue;
            char point[MNT_PATH];
            if ((size_t)snprintf(point, sizeof point, "%s%s", strcmp(dst, "/") ? dst : "", c.point + strlen(src)) >= sizeof point)
                continue;
            mnt_ent *n = add(point, c.kind, c.backing, c.sb);
            if (!n)
                break;
            n->flags = c.flags;
            n->forced_ro = c.forced_ro;
            copy(n->fstype, sizeof n->fstype, c.fstype);
            copy(n->source, sizeof n->source, c.source);
            copy(n->root, sizeof n->root, c.root);
        }
    }
    unlock();
    return 0;
}

/** @brief Applies tmpfs options (size=, nr_inodes=, mode=, uid=, gid=) to s: -EINVAL for any other. */
static int64_t tmpfs_options(mnt_sb *s, const char *data, bool ramfs, uint32_t *mode)
{
    char opts[MNT_STR] = "", buf[MNT_STR];
    if (data && !copy(buf, sizeof buf, data))
        return -L_EINVAL;
    for (char *tok = data ? strtok(buf, ",") : NULL; tok; tok = strtok(NULL, ",")) {
        bool known = !strncmp(tok, "mode=", 5) || (!ramfs && (!strncmp(tok, "size=", 5) || !strncmp(tok, "nr_inodes=", 10) || !strncmp(tok, "uid=", 4) || !strncmp(tok, "gid=", 4) || !strncmp(tok, "nr_blocks=", 10)));
        if (!known) {
            if (ramfs)
                continue;
            return -L_EINVAL;
        }
        if (!strncmp(tok, "mode=", 5)) {
            char *end;
            unsigned long m = strtoul(tok + 5, &end, 8);
            if (*end || m > 07777)
                return -L_EINVAL;
            *mode = (uint32_t)m;
        }
        size_t used = strlen(opts);
        snprintf(opts + used, sizeof opts - used, ",%s", tok);
    }
    copy(s->data, sizeof s->data, opts);
    return 0;
}

/** @brief The file system types a user namespace's root may mount (FS_USERNS_MOUNT) that relift provides. */
static bool userns_type(const char *t)
{
    static const char *const ok[] = { "tmpfs", "ramfs", "proc", "sysfs", "cgroup2", "devpts", "mqueue" };
    for (size_t i = 0; i < sizeof ok / sizeof *ok; i++)
        if (!strcmp(t, ok[i]))
            return true;
    return false;
}

/** @brief Whether the host kernel, or relift, knows file system type t (get_fs_type). */
static bool known_type(const char *t)
{
    static const char *const ours[] = { "ext2", "ext3", "ext4", "xfs", "btrfs", "vfat", "exfat", "iso9660", "overlay", "fuse", "nfs", "squashfs", "binfmt_misc", "debugfs", "tracefs", "securityfs", "bpf", "cgroup", "hugetlbfs", "configfs", "pstore", "efivarfs", "autofs", "devtmpfs", "ntfs3", "f2fs", "erofs", "9p" };
    for (size_t i = 0; i < sizeof ours / sizeof *ours; i++)
        if (!strcmp(t, ours[i]))
            return true;
    return false;
}

int64_t lx_mnt_new(const char *fstype, const char *source, const char *dst, uint32_t flags, const char *data, uint64_t *attached_id)
{
    if (!fstype || !*fstype)
        return -L_EINVAL;
    if (strlen(fstype) >= FSTYPE_LEN)
        return -L_ENODEV;
    if (!userns_type(fstype))
        return known_type(fstype) ? -L_EPERM : -L_ENODEV;
    int64_t rc = lx_mnt_activate();
    if (rc < 0)
        return rc;
    if (strlen(dst) >= MNT_PATH)
        return -L_ENAMETOOLONG;
    bool tmp = !strcmp(fstype, "tmpfs") || !strcmp(fstype, "ramfs") || !strcmp(fstype, "devpts") || !strcmp(fstype, "mqueue");
    const char *view = !strcmp(fstype, "proc") ? "/proc" : !strcmp(fstype, "sysfs") ? "/sys" : !strcmp(fstype, "cgroup2") ? "/sys/fs/cgroup" : NULL;
    lock();
    mnt_sb *s = new_sb();
    if (!s) {
        unlock();
        return -L_ENOSPC;
    }
    uint32_t mode = TMPFS_DEFAULT_MODE;
    if (!strcmp(fstype, "tmpfs") || !strcmp(fstype, "ramfs")) {
        rc = tmpfs_options(s, data, !strcmp(fstype, "ramfs"), &mode);
        if (rc < 0) {
            memset(s, 0, sizeof *s);
            unlock();
            return rc;
        }
    } else if (!strcmp(fstype, "devpts") || !strcmp(fstype, "mqueue")) {
        mode = 0755;
    }
    char backing[PATH_CAP];
    if (tmp) {
        if (!T->tmpbase[0]) {
            memset(s, 0, sizeof *s);
            unlock();
            return -L_ENOMEM;
        }
        snprintf(backing, sizeof backing, "%s/%d-%u", T->tmpbase, (int)T->owner, s->id);
        s->tmpfs = 1;
        s->reg = reg_new();
        copy(s->dir, sizeof s->dir, backing);
    } else {
        copy(backing, sizeof backing, view);
    }
    s->flags = flags & LX_MS_RDONLY;
    unlock();
    if (tmp) {
        if ((rc = mkdirs(backing)) < 0 || (rc = hio_chmod(HIO_CWD, backing, mode)) < 0) {
            lock();
            rm_tree(backing);
            memset(s, 0, sizeof *s);
            unlock();
            return rc;
        }
    }
    lock();
    mnt_ent *e = add(dst, tmp ? LX_MNT_TMPFS : LX_MNT_HOST, backing, s->id);
    if (!e) {
        if (tmp)
            rm_tree(backing);
        memset(s, 0, sizeof *s);
        unlock();
        return -L_ENOSPC;
    }
    e->flags = flags & (MNT_FLAGS & ~(uint32_t)LX_MS_RDONLY);
    e->forced_ro = view != NULL;
    copy(e->fstype, sizeof e->fstype, fstype);
    copy(e->source, sizeof e->source, source && *source ? source : "none");
    if (attached_id)
        __atomic_store_n(attached_id, e->id, __ATOMIC_RELEASE);
    unlock();
    return 0;
}

int64_t lx_mnt_remount(const char *dst, uint32_t flags, bool bind, const char *data)
{
    int64_t rc = lx_mnt_activate();
    if (rc < 0)
        return rc;
    lock();
    int i = top_at(dst);
    if (i < 0) {
        unlock();
        return -L_EINVAL;
    }
    mnt_ent *e = &T->e[i];
    mnt_sb *s = sb_of(e->sb);
    bool want_ro = (flags & LX_MS_RDONLY) != 0;
    if (bind) {
        if (e->forced_ro && !want_ro) {
            unlock();
            return -L_EPERM;
        }
        if (want_ro && !(effective(e) & LX_MS_RDONLY) && busy(e, true)) {
            unlock();
            return -L_EBUSY;
        }
        e->flags = flags & MNT_FLAGS;
        unlock();
        return 0;
    }
    if (e->locked || !s || (e->forced_ro && !want_ro)) {
        unlock();
        return -L_EPERM;
    }
    if (s->tmpfs && (!strcmp(e->fstype, "tmpfs") || !strcmp(e->fstype, "ramfs"))) {
        uint32_t mode = 0;
        char keep[MNT_STR];
        copy(keep, sizeof keep, s->data);
        if ((rc = tmpfs_options(s, data, !strcmp(e->fstype, "ramfs"), &mode)) < 0) {
            copy(s->data, sizeof s->data, keep);
            unlock();
            return rc;
        }
        if (!data || !*data)
            copy(s->data, sizeof s->data, keep);
    }
    if (want_ro && !(s->flags & LX_MS_RDONLY)) {
        for (int k = 0; k < MNT_MAX; k++)
            if (T->e[k].used && T->e[k].sb == s->id && busy(&T->e[k], true)) {
                unlock();
                return -L_EBUSY;
            }
    }
    s->flags = (s->flags & ~(uint32_t)LX_MS_RDONLY) | (want_ro ? LX_MS_RDONLY : 0);
    e->flags = flags & MNT_FLAGS & ~(uint32_t)LX_MS_RDONLY;
    unlock();
    return 0;
}

static bool memory_fs(const char *type)
{
    return !strcmp(type, "tmpfs") || !strcmp(type, "ramfs");
}

int64_t lx_mnt_pick_memory_fs(const char *path, uint64_t *id, uint64_t *table)
{
    lock();
    int i = top_at(path);
    int64_t result = -L_EINVAL;
    if (i >= 0) {
        const mnt_ent *e = &T->e[i];
        if (e->locked || !memory_fs(e->fstype)) {
            result = -L_EPERM;
        } else {
            *id = e->id;
            *table = T->identity;
            result = 0;
        }
    }
    unlock();
    return result;
}

int64_t lx_mnt_reconfigure_memory_fs(uint64_t id, uint64_t table, int readonly)
{
    if (!T || T->identity != table)
        return -L_ESTALE_;
    lock();
    mnt_sb *s = NULL;
    for (int i = 0; i < MNT_MAX; i++) {
        const mnt_ent *e = &T->e[i];
        if (e->used && e->id == id && !e->locked && memory_fs(e->fstype)) {
            s = sb_of(e->sb);
            break;
        }
    }
    int64_t rc = -L_ESTALE_;
    if (s) {
        rc = 0;
        if (readonly > 0 && !(s->flags & LX_MS_RDONLY)) {
            for (int i = 0; i < MNT_MAX; i++) {
                if (T->e[i].used && T->e[i].sb == s->id && busy(&T->e[i], true)) {
                    rc = -L_EBUSY;
                    break;
                }
            }
            if (!rc)
                s->flags |= LX_MS_RDONLY;
        } else if (readonly == 0) {
            s->flags &= ~(uint32_t)LX_MS_RDONLY;
        }
    }
    unlock();
    return rc;
}

static int64_t set_basic_attrs(int i, uint32_t set, uint32_t clear)
{
    if (i < 0)
        return -L_EINVAL;
    mnt_ent *e = &T->e[i];
    if (e->locked)
        return -L_EPERM;
    if ((set & LX_MS_RDONLY) && !(effective(e) & LX_MS_RDONLY) && busy(e, true))
        return -L_EBUSY;
    e->flags = (e->flags & ~clear) | set;
    return 0;
}

int64_t lx_mnt_set_basic_attrs(const char *path, uint32_t set, uint32_t clear)
{
    lock();
    int64_t rc = set_basic_attrs(top_at(path), set, clear);
    unlock();
    return rc;
}

size_t lx_mnt_clone_size(void) { return sizeof(mnt_clone); }

static bool clone_backing(const mnt_ent *e, const mnt_sb *s)
{
    return s && s->tmpfs && s->reg && !e->locked && !(e->prop & MS_UNBINDABLE);
}

static bool clone_contains(const mnt_clone *clone, uint64_t id)
{
    for (uint32_t i = 0; i < clone->count; ++i)
        if (clone->nodes[i].entry.id == id)
            return true;
    return false;
}

static void clone_add(mnt_clone *clone, const mnt_ent *e, const mnt_sb *s, const char *point)
{
    mnt_clone_entry *node = &clone->nodes[clone->count++];
    assign_mount_id(&node->id, &node->old);
    node->entry = *e;
    node->sb = *s;
    copy(node->entry.point, sizeof node->entry.point, point);
    reg_ref(s->reg);
}

int64_t lx_mnt_clone_tree(const char *path, bool recursive, void *out)
{
    mnt_clone *clone = out;
    lock();
    int root = covering(path);
    const mnt_ent *e = root >= 0 ? &T->e[root] : NULL;
    const mnt_sb *s = e ? sb_of(e->sb) : NULL;
    if (!e || !clone_backing(e, s)) {
        unlock();
        return -L_EPERM;
    }
    mnt_ent origin = *e;
    size_t point_len = !strcmp(e->point, "/") ? 0 : strlen(e->point);
    const char *suffix = path + point_len;
    if (suffix[0] && strcmp(suffix, "/")) {
        int back_len = snprintf(origin.backing, sizeof origin.backing, "%s%s", e->backing, suffix);
        int root_len = snprintf(origin.root, sizeof origin.root, "%s%s", strcmp(e->root, "/") ? e->root : "", suffix);
        if (back_len < 0 || (size_t)back_len >= sizeof origin.backing || root_len < 0 || (size_t)root_len >= sizeof origin.root) {
            unlock();
            return -L_ENAMETOOLONG;
        }
    }
    clone_add(clone, &origin, s, "/");
    size_t prefix = !strcmp(path, "/") ? 0 : strlen(path);
    int64_t rc = 0;
    for (uint32_t todo = 0; recursive && todo < clone->count && !rc; ++todo) {
        uint64_t parent = clone->nodes[todo].entry.id;
        for (int i = 0; i < MNT_MAX; ++i) {
            const mnt_ent *child = &T->e[i];
            if (!child->used || child->parent != parent || !under(path, child->point) ||
                (child->prop & MS_UNBINDABLE) || clone_contains(clone, child->id))
                continue;
            const mnt_sb *sb = sb_of(child->sb);
            if (!clone_backing(child, sb)) {
                rc = -L_EPERM;
                break;
            }
            clone_add(clone, child, sb, child->point[prefix] ? child->point + prefix : "/");
        }
    }
    unlock();
    if (rc) {
        lx_mnt_clone_ref(clone, false);
        clone->count = 0;
    }
    return rc;
}

int64_t lx_mnt_new_detached(bool ramfs, uint32_t mode, uint32_t flags, void *out)
{
    int64_t rc = lx_mnt_activate();
    if (rc < 0)
        return rc;
    mnt_clone *clone = out;
    mnt_clone_entry node = { 0 };
    mnt_ent *e = &node.entry;
    mnt_sb *s = &node.sb;
    char base[MNT_PATH];
    lock();
    copy(base, sizeof base, T->tmpbase);
    int n = snprintf(s->dir, sizeof s->dir, "%s/%d-%u", base, (int)T->owner, T->next_sb++);
    unlock();
    if (!*base)
        return -L_ENOMEM;
    if (n < 0 || (size_t)n >= sizeof s->dir)
        return -L_ENAMETOOLONG;
    s->reg = reg_new();
    if (!s->reg)
        return -L_ENOSPC;
    rc = mkdirs(base);
    if (rc >= 0)
        rc = hio_mkdir(HIO_CWD, s->dir, 0700);
    if (rc < 0) {
        reg_drop(s->reg);
        return rc;
    }
    rc = hio_chmod(HIO_CWD, s->dir, mode);
    if (rc < 0) {
        reg_drop(s->reg);
        rm_tree(s->dir);
        return rc;
    }
    s->tmpfs = 1;
    if (mode != (ramfs ? 0755u : TMPFS_DEFAULT_MODE))
        snprintf(s->data, sizeof s->data, "mode=%o", mode);
    e->kind = LX_MNT_TMPFS;
    e->flags = flags;
    copy(e->point, sizeof e->point, "/");
    copy(e->root, sizeof e->root, "/");
    copy(e->backing, sizeof e->backing, s->dir);
    copy(e->fstype, sizeof e->fstype, ramfs ? "ramfs" : "tmpfs");
    copy(e->source, sizeof e->source, "none");
    assign_mount_id(&node.id, &node.old);
    clone->nodes[0] = node;
    clone->count = 1;
    return 0;
}

int64_t lx_mnt_clone_map(const void *data, const char *path, char *out, size_t cap, lx_mnt_hit *hit)
{
    const mnt_clone *clone = data;
    if (!clone->count)
        return -L_EINVAL;
    const mnt_clone_entry *best = &clone->nodes[0];
    size_t best_len = 1;
    for (uint32_t i = 1; i < clone->count; ++i) {
        const mnt_clone_entry *node = &clone->nodes[i];
        size_t len = strlen(node->entry.point);
        if (under(node->entry.point, path) &&
            (len > best_len || (len == best_len && node->entry.over > best->entry.over))) {
            best = node;
            best_len = len;
        }
    }
    const mnt_ent *e = &best->entry;
    *hit = (lx_mnt_hit){ .id = best->id, .old = best->old, .kind = e->kind, .at_root = !strcmp(e->point, path),
        .flags = e->flags | (best->sb.flags & LX_MS_RDONLY) | (e->forced_ro ? LX_MS_RDONLY : 0) };
    const char *suffix = best_len == 1 ? (path[1] ? path : "") : path + best_len;
    int n = snprintf(out, cap, "%s%s", e->backing, suffix);
    return n < 0 || (size_t)n >= cap ? -L_ENAMETOOLONG : 0;
}

static mnt_sb *sb_registry(uint32_t reg)
{
    for (int i = 0; i < MNT_MAX; ++i)
        if (T->s[i].id && T->s[i].reg == reg)
            return &T->s[i];
    return NULL;
}

int64_t lx_mnt_attach_clone(const void *data, const char *dst, uint64_t *attached_id)
{
    const mnt_clone *clone = data;
    size_t dst_len = strlen(dst);
    if (dst_len >= MNT_PATH)
        return -L_ENAMETOOLONG;
    lock();
    uint32_t slots = 0, superblocks = 0, needed = 0;
    for (int i = 0; i < MNT_MAX; ++i) {
        slots += !T->e[i].used;
        superblocks += !T->s[i].id;
    }
    if (!clone->count || clone->count > slots) {
        unlock();
        return -L_ENOSPC;
    }
    for (uint32_t i = 0; i < clone->count; ++i) {
        const mnt_clone_entry *node = &clone->nodes[i];
        if (i && strcmp(node->entry.point, "/") && dst_len + strlen(node->entry.point) >= MNT_PATH) {
            unlock();
            return -L_ENAMETOOLONG;
        }
        bool already = sb_registry(node->sb.reg) != NULL;
        for (uint32_t k = 0; k < i && !already; ++k)
            already = clone->nodes[k].sb.reg == node->sb.reg;
        needed += !already;
    }
    if (needed > superblocks) {
        unlock();
        return -L_ENOSPC;
    }
    mnt_ent *added[MNT_MAX];
    for (uint32_t i = 0; i < clone->count; ++i) {
        const mnt_clone_entry *node = &clone->nodes[i];
        const mnt_ent *from = &node->entry;
        mnt_sb *s = sb_registry(node->sb.reg);
        if (!s) {
            s = new_sb();
            uint32_t id = s->id;
            *s = node->sb;
            s->id = id;
            reg_ref(s->reg);
        }
        char point[MNT_PATH];
        if (!i || !strcmp(from->point, "/"))
            copy(point, sizeof point, dst);
        else
            snprintf(point, sizeof point, "%s%s", dst_len == 1 ? "" : dst, from->point);
        mnt_ent *e = add(point, from->kind, from->backing, s->id);
        added[i] = e;
        e->id = node->id;
        e->old = node->old;
        e->flags = from->flags;
        e->forced_ro = from->forced_ro;
        copy(e->root, sizeof e->root, from->root);
        copy(e->fstype, sizeof e->fstype, from->fstype);
        copy(e->source, sizeof e->source, from->source);
        for (uint32_t k = 0; i && k < i; ++k)
            if (clone->nodes[k].entry.id == from->parent) {
                e->parent = added[k]->id;
                e->parent_old = added[k]->old;
                break;
            }
    }
    __atomic_store_n(attached_id, added[0]->id, __ATOMIC_RELEASE);
    unlock();
    return 0;
}

void lx_mnt_clone_set_attrs(void *data, uint32_t set, uint32_t clear, bool recursive)
{
    mnt_clone *clone = data;
    for (uint32_t i = 0; i < clone->count && (recursive || i == 0); ++i) {
        mnt_ent *e = &clone->nodes[i].entry;
        e->flags = (e->flags & ~clear) | set;
    }
}

void lx_mnt_clone_ref(const void *data, bool acquire)
{
    const mnt_clone *clone = data;
    if (!clone)
        return;
    for (uint32_t i = 0; i < clone->count; ++i) {
        const mnt_sb *s = &clone->nodes[i].sb;
        if (acquire)
            reg_ref(s->reg);
        else if (reg_drop(s->reg))
            rm_tree(s->dir);
    }
}

int64_t lx_mnt_move(const char *src, const char *dst)
{
    int64_t rc = lx_mnt_activate();
    if (rc < 0)
        return rc;
    lock();
    int i = top_at(src);
    if (i < 0 || T->e[i].locked) {
        unlock();
        return -L_EINVAL;
    }
    if (under(src, dst)) {
        unlock();
        return -L_ELOOP;
    }
    size_t slen = strlen(src);
    for (int k = 0; k < MNT_MAX; k++) {
        mnt_ent *e = &T->e[k];
        if (!e->used || (k != i && !below(src, e->point)))
            continue;
        char point[MNT_PATH];
        if ((size_t)snprintf(point, sizeof point, "%s%s", strcmp(dst, "/") ? dst : "", e->point + slen) >= sizeof point) {
            unlock();
            return -L_ENAMETOOLONG;
        }
        copy(e->point, sizeof e->point, point[0] ? point : "/");
    }
    mnt_ent *m = &T->e[i];
    m->used = 0;
    int parent = covering(m->point);
    m->used = 1;
    m->parent = parent >= 0 ? T->e[parent].id : m->id;
    m->parent_old = parent >= 0 ? T->e[parent].old : 1;
    unlock();
    return 0;
}

int64_t lx_mnt_propagation(const char *dst, uint32_t flags)
{
    uint32_t type = flags & MS_PROPAGATION;
    if (!type || (type & (type - 1)))
        return -L_EINVAL;
    int64_t rc = lx_mnt_activate();
    if (rc < 0)
        return rc;
    lock();
    int i = top_at(dst);
    if (i < 0) {
        unlock();
        return -L_EINVAL;
    }
    uint32_t peer = type == MS_SHARED ? T->next_peer++ : 0;
    for (int k = 0; k < MNT_MAX; k++) {
        mnt_ent *e = &T->e[k];
        if (!e->used || !(k == i || ((flags & MS_REC) && below(dst, e->point))))
            continue;
        e->prop = type;
        e->peer = type == MS_SHARED ? (e->peer ? e->peer : peer) : 0;
    }
    unlock();
    return 0;
}

int64_t lx_mnt_umount(const char *dst, uint32_t flags)
{
    if ((flags & MNT_EXPIRE) && (flags & (MNT_FORCE | MNT_DETACH)))
        return -L_EINVAL;
    int64_t rc = lx_mnt_activate();
    if (rc < 0)
        return rc;
    lock();
    int i = top_at(dst);
    if (i < 0 || T->e[i].locked) {
        unlock();
        return -L_EINVAL;
    }
    mnt_ent *e = &T->e[i];
    bool children = false;
    for (int k = 0; k < MNT_MAX; k++)
        if (T->e[k].used && k != i && below(dst, T->e[k].point))
            children = true;
    if (flags & MNT_EXPIRE) {
        if (children || busy(e, false)) {
            unlock();
            return -L_EBUSY;
        }
        if (!e->expired) {
            e->expired = 1;
            unlock();
            return -L_EAGAIN;
        }
    }
    if (!(flags & MNT_DETACH) && (children || busy(e, false))) {
        unlock();
        return -L_EBUSY;
    }
    uint32_t sbs[MNT_MAX];
    int nsb = 0;
    for (int k = 0; k < MNT_MAX; k++) {
        mnt_ent *c = &T->e[k];
        if (!c->used || (k != i && !below(dst, c->point)))
            continue;
        sbs[nsb++] = c->sb;
        c->used = 0;
        g_dirty = true;
    }
    for (int k = 0; k < nsb; k++)
        sb_release(sbs[k]);
    unlock();
    return 0;
}

/** @brief Gives every entry a fresh id and old id, as a namespace copy (copy_tree) gives its mounts, and the parents the new ids. Under the lock. */
static void renumber(void)
{
    uint64_t was[MNT_MAX];
    for (int i = 0; i < MNT_MAX; i++)
        was[i] = T->e[i].used ? T->e[i].id : 0;
    for (int i = 0; i < MNT_MAX; i++) {
        mnt_ent *e = &T->e[i];
        if (!e->used)
            continue;
        assign_mount_id(&e->id, &e->old);
    }
    for (int i = 0; i < MNT_MAX; i++) {
        mnt_ent *e = &T->e[i];
        if (!e->used)
            continue;
        bool self = e->parent == was[i];
        for (int k = 0; k < MNT_MAX && !self; k++)
            if (was[k] && was[k] == e->parent) {
                e->parent = T->e[k].id;
                e->parent_old = T->e[k].old;
                break;
            }
        if (self) {
            e->parent = e->id;
            e->parent_old = 1;
        }
    }
}

typedef struct mnt_copy {
    mnt_table *table;
    int fd;
} mnt_copy;

void *lx_mnt_copy_new(void)
{
    mnt_copy *copy = T ? malloc(sizeof *copy) : NULL;
    if (!copy)
        return NULL;
    copy->fd = -1;
    copy->table = hio_shared_alloc(sizeof *T, &copy->fd);
    if (!copy->table) {
        free(copy);
        return NULL;
    }
    return copy;
}

void lx_mnt_copy_free(void *data)
{
    mnt_copy *copy = data;
    if (copy) {
        hio_shared_free(copy->table, sizeof *T);
        if (copy->fd >= 0)
            hio_close(copy->fd);
        free(copy);
    }
}

uint64_t lx_mnt_new_namespace_id(void)
{
    if (!R)
        return 0;
    reg_lock();
    uint64_t id = ++R->next_table;
    reg_unlock();
    return id;
}

uint64_t lx_mnt_namespace_id(void)
{
    return lx_mnt_query_id(NULL);
}

uint64_t lx_mnt_query_id(const void *data)
{
    const mnt_table *table = data ? data : T;
    return table ? __atomic_load_n(&table->identity, __ATOMIC_ACQUIRE) : 0;
}

bool lx_mnt_query_active(const void *data)
{
    const mnt_table *table = data ? data : T;
    return table && __atomic_load_n(&table->on, __ATOMIC_ACQUIRE);
}

int64_t lx_mnt_unshare(void *copy)
{
    if (!T)
        return -L_ENOMEM;
    if (__atomic_load_n(&T->refs, __ATOMIC_ACQUIRE) <= 1) {
        lx_mnt_copy_free(copy);
        lock();
        __atomic_store_n(&T->identity, lx_mnt_new_namespace_id(), __ATOMIC_RELEASE);
        renumber();
        unlock();
        return 0;
    }
    mnt_copy *next = copy ? copy : lx_mnt_copy_new();
    if (!next)
        return -L_ENOMEM;
    mnt_table *n = next->table;
    lock();
    memcpy(n, T, sizeof *n);
    for (int i = 0; i < MNT_MAX; i++)
        if (T->s[i].id && T->s[i].tmpfs && T->s[i].dir[0])
            reg_ref(T->s[i].reg);
    unlock();
    bool last = drop_table(T);
    n->lock = 0;
    n->refs = 1;
    n->owner = hio_pid();
    n->identity = lx_mnt_new_namespace_id();
    if (table_fd >= 0)
        hio_close(table_fd);
    if (table_fd >= 0 || last)
        hio_shared_free(T, sizeof *T);
    table_fd = next->fd;
    free(next);
    T = n;
    lx_mnt_on = &T->on;
    lock();
    renumber();
    unlock();
    return 0;
}

/** @brief The new point of mount point p when new_root becomes the root and the old root goes to put_old (a path under the new root, "" for the new root itself): what lay under new_root loses that prefix, everything else gains put_old's, and the old root lands on "/" when put_old is the new root. False when the result is too long. */
static bool pivoted(const char *p, const char *new_root, const char *put_old, char *out, size_t cap)
{
    size_t nl = strlen(new_root);
    int w;
    if (under(new_root, p))
        w = snprintf(out, cap, "%s", p[nl] ? p + nl : "/");
    else
        w = snprintf(out, cap, "%s%s", put_old, strcmp(p, "/") ? p : "");
    if (w == 0)
        w = snprintf(out, cap, "/");
    return w > 0 && (size_t)w < cap;
}

int64_t lx_mnt_pivot(const char *new_root, const char *put_old)
{
    int64_t rc = lx_mnt_activate();
    if (rc < 0)
        return rc;
    lock();
    int nm = covering(new_root), om = covering(put_old), rm = covering("/");
    if (nm < 0 || om < 0 || rm < 0) {
        unlock();
        return -L_EINVAL;
    }
    int np = -1, rp = -1;
    for (int i = 0; i < MNT_MAX; i++) {
        if (!T->e[i].used)
            continue;
        if (T->e[i].id == T->e[nm].parent && i != nm)
            np = i;
        if (T->e[i].id == T->e[rm].parent && i != rm)
            rp = i;
    }
    bool shared = T->e[om].prop == MS_SHARED || (np >= 0 && T->e[np].prop == MS_SHARED) || (rp >= 0 && T->e[rp].prop == MS_SHARED);
    rc = 0;
    if (shared || T->e[nm].locked)
        rc = -L_EINVAL;
    else if (nm == rm || om == rm)
        rc = -L_EBUSY;
    else if (strcmp(T->e[nm].point, new_root) || !under(new_root, put_old))
        rc = -L_EINVAL;
    if (rc < 0) {
        unlock();
        return rc;
    }
    char old_rel[MNT_PATH];
    if (!pivoted(put_old, new_root, "", old_rel, sizeof old_rel)) {
        unlock();
        return -L_ENAMETOOLONG;
    }
    const char *prefix = strcmp(old_rel, "/") ? old_rel : "";
    char points[MNT_MAX][MNT_PATH];
    for (int i = 0; i < MNT_MAX; i++)
        if (T->e[i].used && !pivoted(T->e[i].point, new_root, prefix, points[i], sizeof points[i])) {
            unlock();
            return -L_ENAMETOOLONG;
        }
    uint64_t top = 0;
    for (int i = 0; i < MNT_MAX; i++)
        if (T->e[i].used && T->e[i].over > top)
            top = T->e[i].over;
    for (int i = 0; i < MNT_MAX; i++) {
        if (!T->e[i].used)
            continue;
        if (!under(new_root, T->e[i].point))
            T->e[i].over += top;
        copy(T->e[i].point, sizeof T->e[i].point, points[i]);
    }
    if (T->e[rm].locked) {
        T->e[nm].locked = 1;
        T->e[rm].locked = 0;
    }
    for (int i = 0; i < MNT_MAX; i++) {
        mnt_ent *e = &T->e[i];
        if (!e->used)
            continue;
        if (i == nm) {
            e->parent = e->id;
            e->parent_old = 1;
            continue;
        }
        e->used = 0;
        int parent = covering(e->point);
        e->used = 1;
        e->parent = parent >= 0 ? T->e[parent].id : e->id;
        e->parent_old = parent >= 0 ? T->e[parent].old : 1;
    }
    g_dirty = true;
    unlock();
    lx_mutex_lock(&g_cwd_lock);
    char cwd[PATH_CAP];
    if (g_cwd_set && pivoted(g_cwd, new_root, prefix, cwd, sizeof cwd))
        copy(g_cwd, sizeof g_cwd, strcmp(g_cwd, "/") ? cwd : "/");
    lx_mutex_unlock(&g_cwd_lock);
    return 0;
}

/** @brief Appends s to buf with mountinfo's octal escapes for space, tab, newline and backslash. */
static size_t put_escaped(char *buf, size_t at, size_t cap, const char *s)
{
    for (; *s && at + 5 < cap; s++) {
        if (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\\')
            at += (size_t)snprintf(buf + at, cap - at, "\\%03o", (unsigned char)*s);
        else
            buf[at++] = *s;
    }
    buf[at < cap ? at : cap - 1] = 0;
    return at;
}

static size_t put(char *buf, size_t at, size_t cap, const char *fmt, const char *s)
{
    if (at >= cap)
        return at;
    int w = snprintf(buf + at, cap - at, fmt, s);
    return w < 0 ? at : at + (size_t)w;
}

/** @brief The per-mount options as mountinfo prints them. */
static void mount_opts(uint32_t f, char *o, size_t cap)
{
    snprintf(o, cap, "%s%s%s%s%s%s", (f & LX_MS_RDONLY) ? "ro" : "rw", (f & LX_MS_NOSUID) ? ",nosuid" : "", (f & LX_MS_NODEV) ? ",nodev" : "", (f & LX_MS_NOEXEC) ? ",noexec" : "",
             (f & LX_MS_NOATIME) ? ",noatime" : (f & LX_MS_STRICTATIME) ? "" : ",relatime", (f & LX_MS_NODIRATIME) ? ",nodiratime" : "");
}

static int table_id_slot(const mnt_table *table, uint64_t id)
{
    for (uint32_t k = 0; k < table->count; ++k) {
        int i = table->live[k];
        if (table->e[i].id == id)
            return i;
    }
    return -1;
}

int64_t lx_mnt_set_basic_attrs_by_id(uint64_t id, uint32_t set, uint32_t clear)
{
    lock();
    int64_t rc = set_basic_attrs(table_id_slot(T, id), set, clear);
    unlock();
    return rc;
}

static void inspect_entry(const mnt_ent *e, const mnt_sb *sb, uint32_t flags, lx_mnt_view *view)
{
    *view = (lx_mnt_view){ .id = e->id, .parent = e->parent, .old = e->old, .parent_old = e->parent_old,
                           .flags = flags, .sb_flags = sb ? sb->flags & LX_MS_RDONLY : 0,
                           .prop = e->prop, .peer = e->peer, .kind = e->kind };
    if (e->forced_ro)
        view->sb_flags |= LX_MS_RDONLY;
    snprintf(view->point, sizeof view->point, "%s", e->point);
    snprintf(view->root, sizeof view->root, "%s", e->root);
    snprintf(view->backing, sizeof view->backing, "%s", e->backing);
    snprintf(view->fstype, sizeof view->fstype, "%s", e->fstype);
    snprintf(view->source, sizeof view->source, "%s", e->source);
    mount_opts(view->flags, view->options, sizeof view->options);
}

bool lx_mnt_inspect(uint64_t id, lx_mnt_view *view)
{
    return lx_mnt_query_inspect(NULL, id, view);
}

bool lx_mnt_query_inspect(void *data, uint64_t id, lx_mnt_view *view)
{
    mnt_table *table = data ? data : T;
    table_lock(table);
    int slot = table_id_slot(table, id);
    if (slot >= 0) {
        const mnt_ent *e = &table->e[slot];
        const mnt_sb *sb = table_sb(table, e->sb);
        uint32_t flags = e->flags | (sb ? sb->flags & LX_MS_RDONLY : 0) | (e->forced_ro ? LX_MS_RDONLY : 0);
        inspect_entry(e, sb, flags, view);
    }
    table_unlock(table);
    return slot >= 0;
}

bool lx_mnt_clone_inspect(const void *data, lx_mnt_view *view)
{
    const mnt_clone *clone = data;
    if (!clone->count)
        return false;
    const mnt_clone_entry *node = &clone->nodes[0];
    const mnt_ent *e = &node->entry;
    uint32_t flags = e->flags | (node->sb.flags & LX_MS_RDONLY) | (e->forced_ro ? LX_MS_RDONLY : 0);
    inspect_entry(e, &node->sb, flags, view);
    view->id = view->parent = node->id;
    view->old = view->parent_old = node->old;
    view->peer = 0;
    view->prop = 1u << 18;
    return true;
}

int64_t lx_mnt_list(uint64_t parent, uint64_t cursor, bool reverse, uint64_t *ids, size_t limit)
{
    return lx_mnt_query_list(NULL, parent, cursor, reverse, ids, limit);
}

int64_t lx_mnt_query_list(void *data, uint64_t parent, uint64_t cursor, bool reverse, uint64_t *ids, size_t limit)
{
    mnt_table *table = data ? data : T;
    uint64_t matches[MNT_MAX];
    size_t n = 0;
    table_lock(table);
    int root = parent ? table_id_slot(table, parent) : -1;
    if (parent && root < 0) {
        table_unlock(table);
        return -L_ENOENT;
    }
    int parents[MNT_MAX];
    if (parent) {
        for (uint32_t k = 0; k < table->count; ++k) {
            int i = table->live[k];
            uint64_t up = table->e[i].parent;
            parents[i] = up == table->e[i].id ? -1 : table_id_slot(table, up);
        }
    }
    for (uint32_t k = 0; k < table->count; ++k) {
        int i = table->live[k];
        uint64_t id = table->e[i].id;
        if (i == root || (cursor && (reverse ? id >= cursor : id <= cursor)))
            continue;
        if (parent) {
            int p = parents[i];
            for (uint32_t depth = 0; p >= 0 && p != root && depth < table->count; ++depth)
                p = parents[p];
            if (p != root)
                continue;
        }
        size_t at = n++;
        while (at && (reverse ? id > matches[at - 1] : id < matches[at - 1])) {
            matches[at] = matches[at - 1];
            --at;
        }
        matches[at] = id;
    }
    table_unlock(table);
    n = n < limit ? n : limit;
    if (n)
        memcpy(ids, matches, n * sizeof(*ids));
    return (int64_t)n;
}

size_t lx_mnt_render(char *buf, size_t cap, bool info)
{
    size_t at = 0;
    buf[0] = 0;
    if (!T)
        return 0;
    lock();
    populate();
    int order[MNT_MAX], n = 0;
    for (int i = 0; i < MNT_MAX; i++)
        if (T->e[i].used)
            order[n++] = i;
    for (int a = 1; a < n; a++)
        for (int b = a; b > 0 && T->e[order[b]].id < T->e[order[b - 1]].id; b--) {
            int t = order[b];
            order[b] = order[b - 1];
            order[b - 1] = t;
        }
    for (int k = 0; k < n && at < cap; k++) {
        const mnt_ent *e = &T->e[order[k]];
        const mnt_sb *s = sb_of(e->sb);
        uint32_t f = effective(e);
        char opts[128], sup[MNT_STR + 8], line[64];
        mount_opts(f, opts, sizeof opts);
        snprintf(sup, sizeof sup, "%s%s", ((s ? s->flags : 0) & LX_MS_RDONLY) || e->forced_ro ? "ro" : "rw", s ? s->data : "");
        if (info) {
            snprintf(line, sizeof line, "%u %u 0:0 ", e->old, e->parent_old);
            at = put(buf, at, cap, "%s", line);
            at = put_escaped(buf, at, cap, e->root);
            at = put(buf, at, cap, "%s", " ");
            at = put_escaped(buf, at, cap, e->point);
            at = put(buf, at, cap, " %s", opts);
            if (e->prop == MS_SHARED) {
                snprintf(line, sizeof line, " shared:%u", e->peer);
                at = put(buf, at, cap, "%s", line);
            } else if (e->prop == MS_UNBINDABLE) {
                at = put(buf, at, cap, "%s", " unbindable");
            }
            at = put(buf, at, cap, " - %s ", e->fstype);
            at = put_escaped(buf, at, cap, e->source);
            at = put(buf, at, cap, " %s\n", sup);
        } else {
            at = put_escaped(buf, at, cap, e->source);
            at = put(buf, at, cap, "%s", " ");
            at = put_escaped(buf, at, cap, e->point);
            at = put(buf, at, cap, " %s", e->fstype);
            at = put(buf, at, cap, " %s", opts);
            at = put(buf, at, cap, "%s", s && s->data[0] ? s->data : "");
            at = put(buf, at, cap, "%s", " 0 0\n");
        }
    }
    unlock();
    return at < cap ? at : cap - 1;
}
