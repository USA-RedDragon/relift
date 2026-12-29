/**
 * @file ipcns.c
 * @brief The shared IPC namespace of ipcns.h: opening and mapping the
 * namespace file, the two-level lock, the change counter waiters sleep on,
 * the heap, id allocation as ipc_addid does it (cyclic indexes, a sequence
 * number that grows when an index is reused), ipcperms, and the sweep that
 * every lock runs: the SEM_UNDO adjustments of a process that no longer
 * lives are applied as exit_sem would have, its attaches, waiters and
 * notifications dropped, so a guest killed by any signal leaves the
 * namespace as the kernel's would be.
 */
#include "ipcns.h"
#include "compat.h"
#include "hostmisc.h"
#include "lxmisc.h"

#include <stdio.h>
#include <string.h>

#define NS_MAGIC 0x52494331u
#define GRAN 16u

/** @brief A heap block's header, one granule: its size in granules and, while free, the next free block. */
typedef struct hblk {
    uint32_t size;
    uint32_t next;
    uint32_t pad[2];
} hblk;

static lx_mutex g_lock = LX_MUTEX_INIT;
static ipc_ns *g_ns;
static int g_fd = -1;
static char g_dir[4096];
static uint64_t g_tok;
static int32_t g_tok_pid;
static bool g_dirty;

static size_t head_bytes(void) { return (sizeof(ipc_ns) + 4095) / 4096 * 4096; }

#define MSG_EXTENSION_BYTES ((NS_MSGMNI - NS_MSG_INLINE) * sizeof(ns_msq))

ns_msq *ns_msg_at(ipc_ns *ns, uint32_t idx)
{
    if (idx < NS_MSG_INLINE)
        return &ns->msq[idx];
    ns_msq *extra = (ns_msq *)(void *)((uint8_t *)ns + head_bytes() + NS_HEAP_BYTES);
    return &extra[idx - NS_MSG_INLINE];
}

static uint8_t *heap(void) { return (uint8_t *)g_ns + head_bytes(); }

static hblk *blk(uint32_t g) { return (hblk *)(heap() + (size_t)g * GRAN); }

void *ns_ptr(uint32_t off) { return heap() + (size_t)off * GRAN; }

const char *ns_dir(void) { return g_dir; }

int32_t ns_pid(void) { return hio_pid(); }

uint64_t ns_token(void)
{
    if (!g_tok || g_tok_pid != hio_pid()) {
        uint64_t t = (uint64_t)hio_realtime_ns() ^ ((uint64_t)(uint32_t)hio_pid() << 32) ^ (rl_clock_ns() * 0x9e3779b97f4a7c15ull) ^
                     (uint64_t)(uintptr_t)&g_tok;
        g_tok = t ? t : 1;
        g_tok_pid = hio_pid();
    }
    return g_tok;
}

int64_t ns_now(void) { return hio_realtime_ns() / 1000000000; }

uint32_t ns_alloc(uint64_t n)
{
    if (n > NS_HEAP_BYTES)
        return 0;
    uint32_t need = 1 + (uint32_t)((n + GRAN - 1) / GRAN);
    uint32_t prev = 0;
    for (uint32_t cur = g_ns->heap_free; cur; prev = cur, cur = blk(cur)->next) {
        hblk *b = blk(cur);
        if (b->size < need)
            continue;
        uint32_t next = b->next;
        if (b->size - need >= 2) {
            uint32_t rest = cur + need;
            blk(rest)->size = b->size - need;
            blk(rest)->next = next;
            next = rest;
            b->size = need;
        }
        if (prev)
            blk(prev)->next = next;
        else
            g_ns->heap_free = next;
        b->next = 0;
        memset(ns_ptr(cur + 1), 0, (size_t)(b->size - 1) * GRAN);
        return cur + 1;
    }
    return 0;
}

void ns_free(uint32_t off)
{
    if (!off)
        return;
    uint32_t g = off - 1;
    uint32_t prev = 0, next = g_ns->heap_free;
    while (next && next < g) {
        prev = next;
        next = blk(next)->next;
    }
    hblk *b = blk(g);
    if (next && g + b->size == next) {
        b->size += blk(next)->size;
        b->next = blk(next)->next;
    } else {
        b->next = next;
    }
    if (prev && prev + blk(prev)->size == g) {
        blk(prev)->size += b->size;
        blk(prev)->next = b->next;
    } else if (prev) {
        blk(prev)->next = g;
    } else {
        g_ns->heap_free = g;
    }
}

/** @brief Makes a fresh namespace in the zeroed file: empty tables, one free heap block. */
static void ns_init(void)
{
    memset(g_ns, 0, sizeof *g_ns);
    memset(ns_msg_at(g_ns, NS_MSG_INLINE), 0, MSG_EXTENSION_BYTES);
    for (int k = 0; k < 3; k++)
        g_ns->ids[k].last_idx = -1;
    g_ns->size = (uint32_t)sizeof *g_ns;
    blk(1)->size = NS_HEAP_BYTES / GRAN - 1;
    blk(1)->next = 0;
    g_ns->heap_free = 1;
    g_ns->magic = NS_MAGIC;
}

/** @brief Opens and maps the namespace file on first use: 0 or -errno. */
static int64_t ns_open(void)
{
    if (g_ns)
        return 0;
    int64_t r = hmx_ipc_dir(g_dir, sizeof g_dir);
    if (r < 0)
        return r;
    char path[4200];
    snprintf(path, sizeof path, "%s/ns-1", g_dir);
    void *base = NULL;
    int fd = -1;
    r = hmx_ns_map(path, head_bytes() + NS_HEAP_BYTES + MSG_EXTENSION_BYTES, &fd, &base);
    if (r < 0)
        return r;
    g_fd = fd;
    g_ns = base;
    return 0;
}

/** @brief Records this process image in the namespace's process table. */
static void register_proc(void)
{
    int32_t me = hio_pid();
    uint64_t tok = ns_token();
    int32_t free_slot = -1;
    for (int i = 0; i < NS_PROCMAX; i++) {
        if (g_ns->proc[i].pid == me) {
            g_ns->proc[i].token = tok;
            return;
        }
        if (!g_ns->proc[i].pid && free_slot < 0)
            free_slot = i;
    }
    if (free_slot >= 0) {
        g_ns->proc[free_slot].pid = me;
        g_ns->proc[free_slot].token = tok;
    }
}

/** @brief The liveness of the pids one sweep looked at. */
typedef struct live_cache {
    int n;
    int32_t pid[32];
    bool alive[32];
} live_cache;

static bool alive(live_cache *lc, int32_t pid)
{
    if (pid == hio_pid())
        return true;
    for (int i = 0; i < lc->n; i++)
        if (lc->pid[i] == pid)
            return lc->alive[i];
    bool a = hio_kill(pid, 0) != -L_ESRCH;
    if (lc->n < 32) {
        lc->pid[lc->n] = pid;
        lc->alive[lc->n] = a;
        lc->n++;
    }
    return a;
}

/** @brief The token the process table holds for pid, 0 when it has none. */
static uint64_t proc_token(int32_t pid)
{
    for (int i = 0; i < NS_PROCMAX; i++)
        if (g_ns->proc[i].pid == pid)
            return g_ns->proc[i].token;
    return 0;
}

/** @brief Whether a record of image (pid, token) belongs to an image that is gone: the pid died, or it now runs another image. */
static bool image_gone(live_cache *lc, int32_t pid, uint64_t token)
{
    if (!alive(lc, pid))
        return true;
    uint64_t t = proc_token(pid);
    return t && t != token;
}

/** @brief Drops what processes that no longer live, and images an execve replaced, left in the namespace. */
static void sweep(void)
{
    live_cache lc = { 0 };
    for (int i = 0; i < NS_UNDOMAX; i++)
        if (g_ns->undo[i].pid && !alive(&lc, g_ns->undo[i].pid))
            ns_undo_apply_pid(g_ns->undo[i].pid);
    for (int i = 0; i < NS_ATTMAX; i++) {
        ns_att *a = &g_ns->att[i];
        if (a->pid && image_gone(&lc, a->pid, a->token))
            ns_att_drop_pid(a->pid, false, a->token);
    }
    for (int i = 0; i < NS_WAITMAX; i++)
        if (g_ns->wait[i].pid && !alive(&lc, g_ns->wait[i].pid)) {
            g_ns->wait[i].pid = 0;
            g_dirty = true;
        }
    for (int i = 0; i < NS_OUTMAX; i++)
        if (g_ns->out[i].pid && image_gone(&lc, g_ns->out[i].pid, g_ns->out[i].token))
            memset(&g_ns->out[i], 0, sizeof g_ns->out[i]);
    for (int i = 0; i < NS_MQMAX; i++) {
        ns_mq *q = &g_ns->mq[i];
        if (q->used && q->notify_pid && image_gone(&lc, q->notify_pid, q->notify_token))
            q->notify_pid = 0;
    }
    for (int i = 0; i < NS_PROCMAX; i++)
        if (g_ns->proc[i].pid && !alive(&lc, g_ns->proc[i].pid))
            g_ns->proc[i].pid = 0;
}

ipc_ns *ns_lock(int64_t *err)
{
    lx_mutex_lock(&g_lock);
    int64_t r = ns_open();
    if (r < 0) {
        lx_mutex_unlock(&g_lock);
        *err = r;
        return NULL;
    }
    hmx_ns_lock(g_fd, true);
    if (g_ns->magic != NS_MAGIC)
        ns_init();
    register_proc();
    sweep();
    return g_ns;
}

void ns_unlock(void)
{
    bool d = g_dirty;
    g_dirty = false;
    if (d)
        __atomic_add_fetch(&g_ns->change, 1, __ATOMIC_RELEASE);
    hmx_ns_lock(g_fd, false);
    lx_mutex_unlock(&g_lock);
    if (d)
        hmx_ns_wake(&g_ns->change);
}

void ns_changed(void) { g_dirty = true; }

/** @brief Whether the namespace was opened by this process (nothing to do at exit or exec otherwise). */
bool ns_opened(void) { return g_ns != NULL; }

void ns_fork_child(void)
{
    static const lx_mutex fresh = LX_MUTEX_INIT;
    g_lock = fresh;
    g_dirty = false;
}

uint32_t ns_change_now(void) { return __atomic_load_n(&g_ns->change, __ATOMIC_ACQUIRE); }

int64_t ns_wait(uint32_t seen, int64_t deadline, bool realtime)
{
    for (;;) {
        if (__atomic_load_n(&g_ns->change, __ATOMIC_ACQUIRE) != seen)
            return 0;
        if (lx_signal_ready())
            return -L_EINTR;
        int64_t slice = 2000000;
        if (deadline >= 0) {
            int64_t now = realtime ? hio_realtime_ns() : (int64_t)rl_clock_ns();
            if (now >= deadline)
                return -L_ETIMEDOUT;
            if (deadline - now < slice)
                slice = deadline - now;
        }
        hmx_ns_wait(&g_ns->change, seen, slice);
    }
}

uint32_t ns_cap(int kind) { return kind == NS_MSG ? NS_MSGMNI : kind == NS_SEM ? NS_SEMMNI : NS_SHMMNI; }

ns_perm *ns_perm_at(int kind, uint32_t idx)
{
    if (idx >= ns_cap(kind))
        return NULL;
    switch (kind) {
    case NS_MSG: return &ns_msg_at(g_ns, idx)->p;
    case NS_SEM: return &g_ns->sem[idx].p;
    default: return &g_ns->shm[idx].p;
    }
}

int32_t ns_find_key(int kind, int32_t key)
{
    for (uint32_t i = 0; i < ns_cap(kind); i++) {
        ns_perm *p = ns_perm_at(kind, i);
        if (p->used && p->key == key)
            return (int32_t)i;
    }
    return -1;
}

int64_t ns_obtain(int kind, int32_t id)
{
    if (id < 0)
        return -L_EINVAL;
    uint32_t idx = (uint32_t)id % NS_SEQ_MULT;
    ns_perm *p = ns_perm_at(kind, idx);
    if (!p || !p->used || p->seq != (uint32_t)id / NS_SEQ_MULT)
        return -L_EINVAL;
    return idx;
}

int32_t ns_id(int kind, uint32_t idx) { return (int32_t)(ns_perm_at(kind, idx)->seq * NS_SEQ_MULT + idx); }

int64_t ns_add(int kind, int32_t key, uint32_t mode)
{
    ns_ids *ids = &g_ns->ids[kind];
    uint32_t cap = ns_cap(kind);
    if (ids->in_use >= cap)
        return -L_ENOSPC;
    uint32_t max = ids->in_use * 3 / 2;
    if (max < 64)
        max = 64;
    if (max > cap)
        max = cap;
    int32_t idx = -1;
    uint32_t start = ids->next < max ? ids->next : 0;
    for (uint32_t n = 0; n < max && idx < 0; n++) {
        uint32_t i = (start + n) % max;
        if (!ns_perm_at(kind, i)->used)
            idx = (int32_t)i;
    }
    if (idx < 0)
        return -L_ENOSPC;
    if (idx <= ids->last_idx) {
        ids->seq++;
        if (ids->seq >= NS_SEQ_MAX)
            ids->seq = 0;
    }
    ids->last_idx = idx;
    ids->next = (uint32_t)idx + 1;
    ids->in_use++;
    ns_perm *p = ns_perm_at(kind, (uint32_t)idx);
    const lx_cred *cr = lx_cred_cur();
    p->key = key;
    p->uid = p->cuid = cr->euid;
    p->gid = p->cgid = cr->egid;
    p->mode = mode;
    p->seq = ids->seq;
    p->used = 1;
    return idx;
}

void ns_remove(int kind, uint32_t idx)
{
    ns_perm *p = ns_perm_at(kind, idx);
    if (p && p->used) {
        p->used = 0;
        g_ns->ids[kind].in_use--;
        g_dirty = true;
    }
}

int32_t ns_max_idx(int kind)
{
    int32_t m = -1;
    for (uint32_t i = 0; i < ns_cap(kind); i++)
        if (ns_perm_at(kind, i)->used)
            m = (int32_t)i;
    return m;
}

/** @brief in_group_p for credentials cr. */
static bool in_group(const lx_cred *cr, uint32_t gid)
{
    if (gid == cr->fsgid)
        return true;
    for (uint32_t i = 0; cr->groups && i < cr->groups->n; i++)
        if (cr->groups->g[i] == gid)
            return true;
    return false;
}

bool ns_perms_ok(const ns_perm *p, uint32_t flag)
{
    const lx_cred *cr = lx_cred_cur();
    uint32_t requested = (flag >> 6) | (flag >> 3) | flag;
    uint32_t granted = p->mode;
    if (cr->euid == p->cuid || cr->euid == p->uid)
        granted >>= 6;
    else if (in_group(cr, p->cgid) || in_group(cr, p->gid))
        granted >>= 3;
    return !((requested & ~granted & 7) && !lx_cred_capable(15));
}

bool ns_owner_ok(const ns_perm *p)
{
    const lx_cred *cr = lx_cred_cur();
    return lx_cred_capable(21) || cr->euid == p->cuid || cr->euid == p->uid;
}

void ns_undo_drop_set(int32_t semid)
{
    for (int i = 0; i < NS_UNDOMAX; i++)
        if (g_ns->undo[i].pid && g_ns->undo[i].semid == semid) {
            ns_free(g_ns->undo[i].adj);
            memset(&g_ns->undo[i], 0, sizeof g_ns->undo[i]);
        }
}

void ns_undo_apply_pid(int32_t pid)
{
    for (int i = 0; i < NS_UNDOMAX; i++) {
        ns_undo *u = &g_ns->undo[i];
        if (u->pid != pid)
            continue;
        int64_t idx = ns_obtain(NS_SEM, u->semid);
        if (idx >= 0) {
            ns_sema *s = &g_ns->sem[idx];
            ns_semval *v = ns_ptr(s->vals);
            const int16_t *adj = ns_ptr(u->adj);
            for (uint32_t k = 0; k < u->nsems && k < s->nsems; k++) {
                if (!adj[k])
                    continue;
                int32_t nv = v[k].val + adj[k];
                if (nv < 0)
                    nv = 0;
                if (nv > NS_SEMVMX)
                    nv = NS_SEMVMX;
                v[k].val = nv;
                v[k].pid = pid;
            }
            s->otime = ns_now();
        }
        ns_free(u->adj);
        memset(u, 0, sizeof *u);
        g_dirty = true;
    }
}

void ns_shm_destroy(uint32_t idx)
{
    char path[4200];
    snprintf(path, sizeof path, "%s/shm-%u", g_dir, g_ns->shm[idx].serial);
    hio_unlink(HIO_CWD, path, false);
    ns_remove(NS_SHM, idx);
}

void ns_shm_maybe_destroy(uint32_t idx)
{
    ns_shm *s = &g_ns->shm[idx];
    if (s->p.used && (s->p.mode & 01000) && s->nattch == 0)
        ns_shm_destroy(idx);
}

void ns_att_drop_pid(int32_t pid, bool all, uint64_t token)
{
    for (int i = 0; i < NS_ATTMAX; i++) {
        ns_att *a = &g_ns->att[i];
        if (a->pid != pid || (!all && a->token != token))
            continue;
        int64_t idx = ns_obtain(NS_SHM, a->shmid);
        if (idx >= 0) {
            ns_shm *s = &g_ns->shm[idx];
            s->nattch = s->nattch > a->count ? s->nattch - a->count : 0;
            s->dtime = ns_now();
            s->lpid = pid;
            ns_shm_maybe_destroy((uint32_t)idx);
        }
        memset(a, 0, sizeof *a);
        g_dirty = true;
    }
}

int32_t ns_waiter_add(uint32_t kind, uint32_t idx, uint32_t num)
{
    for (int i = 0; i < NS_WAITMAX; i++)
        if (!g_ns->wait[i].pid) {
            ns_waiter *w = &g_ns->wait[i];
            w->pid = hio_pid();
            w->tid = lx_cur() ? lx_cur()->tid : 0;
            w->kind = kind;
            w->idx = idx;
            w->num = num;
            return i;
        }
    return -1;
}

void ns_waiter_del(int32_t w)
{
    if (w >= 0)
        g_ns->wait[w].pid = 0;
}

bool ns_in_group(uint32_t gid) { return in_group(lx_cred_cur(), gid); }

ipc_ns *ns_lock_held(void) { return g_ns; }

void ns_sleep(uint32_t seen, int64_t ns) { hmx_ns_wait(&g_ns->change, seen, ns); }

void ns_waiter_set(int32_t w, uint32_t kind, uint32_t num)
{
    if (w >= 0) {
        g_ns->wait[w].kind = kind;
        g_ns->wait[w].num = num;
    }
}
