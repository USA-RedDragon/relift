/**
 * @file sys_cred.c
 * @brief Credentials: the user and group ids (real, effective, saved,
 * file system), the supplementary groups and the capability sets of each
 * thread, with the kernel's rules for changing them (kernel/sys.c,
 * kernel/groups.c, kernel/capability.c, security/commoncap.c). A thread
 * starts with the host's credentials (hostcred_*.c); a change is checked
 * and kept here only. The host process keeps relift's own ids, so the
 * runtime's own files, devices and saves never depend on what the guest
 * set, and the host checks the guest's file access with relift's ids.
 */
#include "abi_i386.h"
#include "hostcred.h"
#include "linux_priv.h"
#include "gorder.h"
#include "sys_proc.h"

#include <stdlib.h>
#include <string.h>

enum { CAP_SETGID = 6, CAP_SETUID = 7, CAP_SETPCAP = 8 };
enum { CAP_V1 = 0x19980330u, CAP_V2 = 0x20071026u, CAP_V3 = 0x20080522u };
#define NO_ID 0xffffffffu

static lx_cred g_seed;
static bool g_seeded;

lx_capset lx_cap_all(void) { return (2ull << L_CAP_LAST_CAP) - 1; }

static lx_groups *groups_new(const uint32_t *g, uint32_t n)
{
    lx_groups *l = malloc(sizeof *l + (size_t)n * sizeof *g);
    if (!l)
        return NULL;
    l->refs = 1;
    l->n = n;
    if (n)
        memcpy(l->g, g, (size_t)n * sizeof *g);
    return l;
}

static void groups_ref(lx_groups *l)
{
    if (l)
        __atomic_add_fetch(&l->refs, 1, __ATOMIC_RELAXED);
}

static void groups_unref(lx_groups *l)
{
    if (l && __atomic_sub_fetch(&l->refs, 1, __ATOMIC_ACQ_REL) == 0)
        free(l);
}

static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static void start_cred(lx_cred *c)
{
    if (g_seeded) {
        *c = g_seed;
        groups_ref(c->groups);
        return;
    }
    memset(c, 0, sizeof *c);
    uint32_t u[3], g[3];
    hcred_ids(u, g);
    c->uid = u[0], c->euid = u[1], c->suid = u[2], c->fsuid = u[1];
    c->gid = g[0], c->egid = g[1], c->sgid = g[2], c->fsgid = g[1];
    uint32_t *list = malloc(LX_NGROUPS_MAX * sizeof *list);
    uint32_t n = list ? hcred_groups(list, LX_NGROUPS_MAX) : 0;
    if (n)
        qsort(list, n, sizeof *list, cmp_u32);
    c->groups = groups_new(list, n);
    free(list);
    c->bounding = lx_cap_all();
    uint64_t caps[3];
    if (hcred_caps(caps)) {
        c->inheritable = caps[0];
        c->permitted = caps[1];
        c->effective = caps[2];
    } else if (c->euid == 0) {
        c->permitted = c->effective = lx_cap_all();
    }
}

static lx_mutex g_px_lock = LX_MUTEX_INIT;

lx_px *lx_px_of(lx_thread *t)
{
    if (!__atomic_load_n(&t->px.ready, __ATOMIC_ACQUIRE)) {
        lx_mutex_lock(&g_px_lock);
        if (!t->px.ready) {
            start_cred(&t->px.cred);
            lx_sched_start(t, &t->px);
            __atomic_store_n(&t->px.ready, true, __ATOMIC_RELEASE);
        }
        lx_mutex_unlock(&g_px_lock);
    }
    return &t->px;
}

void lx_px_clone(lx_thread *child, lx_thread *parent)
{
    child->px = *lx_px_of(parent);
    lx_filter_ref(&child->px);
    child->px.robust_head = 0;
    child->px.robust_len = 0;
    lx_prctl_clone(&child->px);
    child->px.thread_keyring = 0;
    lx_sched_clone(&child->px);
    groups_ref(child->px.cred.groups);
}

lx_cred *lx_cred_cur(void) { return &lx_px_of(lx_cur())->cred; }

bool lx_cred_capable(int cap) { return (lx_cred_cur()->effective >> cap) & 1; }

uint32_t lx_cred_setfsid(bool group, uint32_t id)
{
    lx_cred *c = lx_cred_cur();
    uint32_t old = group ? c->fsgid : c->fsuid;
    if (id == NO_ID || id == old)
        return old;
    if (group) {
        if (id == c->gid || id == c->egid || id == c->sgid || lx_cred_capable(CAP_SETGID))
            c->fsgid = id;
    } else if (id == c->uid || id == c->euid || id == c->suid || lx_cred_capable(CAP_SETUID)) {
        c->fsuid = id;
        if (!(c->securebits & (1u << 2))) {
            const lx_capset fs = 0x1full | (1ull << 9) | (1ull << 27) | (1ull << 32);
            if (old == 0)
                c->effective &= ~fs;
            if (id == 0)
                c->effective |= c->permitted & fs;
        }
    }
    return old;
}

void lx_cred_seed(const uint32_t uid[3], const uint32_t gid[3], const uint32_t *groups, uint32_t ngroups, bool privileged)
{
    groups_unref(g_seed.groups);
    memset(&g_seed, 0, sizeof g_seed);
    g_seed.uid = uid[0], g_seed.euid = uid[1], g_seed.suid = uid[2], g_seed.fsuid = uid[1];
    g_seed.gid = gid[0], g_seed.egid = gid[1], g_seed.sgid = gid[2], g_seed.fsgid = gid[1];
    g_seed.groups = groups_new(groups, ngroups);
    g_seed.bounding = lx_cap_all();
    if (privileged)
        g_seed.permitted = g_seed.effective = lx_cap_all();
    g_seeded = true;
    lx_thread *t = lx_cur();
    if (t->px.ready)
        groups_unref(t->px.cred.groups);
    t->px.ready = false;
}

/** @brief cap_emulate_setxuid: what a change of the user ids does to the capabilities. */
static void fix_setuid(lx_cred *n, const lx_cred *o)
{
    if (o->securebits & (1u << 2))
        return;
    if ((o->uid == 0 || o->euid == 0 || o->suid == 0) && n->uid != 0 && n->euid != 0 && n->suid != 0) {
        if (!(n->securebits & (1u << 4)))
            n->permitted = n->effective = 0;
        n->ambient = 0;
    }
    if (o->euid == 0 && n->euid != 0)
        n->effective = 0;
    if (o->euid != 0 && n->euid == 0)
        n->effective = n->permitted;
}

static int64_t commit_uids(lx_cred *c, const lx_cred *n)
{
    lx_groups *g = c->groups;
    *c = *n;
    c->groups = g;
    return 0;
}

static int64_t commit_gids(lx_cred *c, const lx_cred *n)
{
    lx_groups *g = c->groups;
    *c = *n;
    c->groups = g;
    return 0;
}

static int64_t sys_setuid(rl_ctx *x, uint8_t *mem, const uint64_t a[6])
{
    (void)x;
    (void)mem;
    uint32_t id = (uint32_t)a[0];
    if (id == NO_ID)
        return -L_EINVAL;
    lx_cred *c = lx_cred_cur(), n = *c;
    if ((c->effective >> CAP_SETUID) & 1) {
        n.suid = n.uid = id;
    } else if (id != c->uid && id != c->suid) {
        return -L_EPERM;
    }
    n.fsuid = n.euid = id;
    fix_setuid(&n, c);
    return commit_uids(c, &n);
}

static int64_t sys_setreuid(rl_ctx *x, uint8_t *mem, const uint64_t a[6])
{
    (void)x;
    (void)mem;
    uint32_t r = (uint32_t)a[0], e = (uint32_t)a[1];
    lx_cred *c = lx_cred_cur(), n = *c;
    bool cap = (c->effective >> CAP_SETUID) & 1;
    if (r != NO_ID) {
        n.uid = r;
        if (r != c->uid && r != c->euid && !cap)
            return -L_EPERM;
    }
    if (e != NO_ID) {
        n.euid = e;
        if (e != c->uid && e != c->euid && e != c->suid && !cap)
            return -L_EPERM;
    }
    if (r != NO_ID || (e != NO_ID && e != c->uid))
        n.suid = n.euid;
    n.fsuid = n.euid;
    fix_setuid(&n, c);
    return commit_uids(c, &n);
}

static int64_t sys_setresuid(rl_ctx *x, uint8_t *mem, const uint64_t a[6])
{
    (void)x;
    (void)mem;
    uint32_t v[3] = { (uint32_t)a[0], (uint32_t)a[1], (uint32_t)a[2] };
    lx_cred *c = lx_cred_cur(), n = *c;
    if (!((c->effective >> CAP_SETUID) & 1))
        for (int i = 0; i < 3; i++)
            if (v[i] != NO_ID && v[i] != c->uid && v[i] != c->euid && v[i] != c->suid)
                return -L_EPERM;
    if (v[0] != NO_ID)
        n.uid = v[0];
    if (v[1] != NO_ID)
        n.euid = v[1];
    if (v[2] != NO_ID)
        n.suid = v[2];
    n.fsuid = n.euid;
    fix_setuid(&n, c);
    return commit_uids(c, &n);
}

static int64_t put_ids(const uint64_t a[6], const uint32_t v[3])
{
    for (int i = 0; i < 3; i++)
        if (!lx_put_u32(a[i], v[i]))
            return -L_EFAULT;
    return 0;
}

static int64_t sys_getresuid(rl_ctx *x, uint8_t *mem, const uint64_t a[6])
{
    (void)x;
    (void)mem;
    lx_cred *c = lx_cred_cur();
    return put_ids(a, (const uint32_t[3]){ c->uid, c->euid, c->suid });
}

static int64_t sys_getresgid(rl_ctx *x, uint8_t *mem, const uint64_t a[6])
{
    (void)x;
    (void)mem;
    lx_cred *c = lx_cred_cur();
    return put_ids(a, (const uint32_t[3]){ c->gid, c->egid, c->sgid });
}

static int64_t sys_setgid(rl_ctx *x, uint8_t *mem, const uint64_t a[6])
{
    (void)x;
    (void)mem;
    uint32_t id = (uint32_t)a[0];
    if (id == NO_ID)
        return -L_EINVAL;
    lx_cred *c = lx_cred_cur(), n = *c;
    if ((c->effective >> CAP_SETGID) & 1)
        n.gid = n.egid = n.sgid = n.fsgid = id;
    else if (id == c->gid || id == c->sgid)
        n.egid = n.fsgid = id;
    else
        return -L_EPERM;
    return commit_gids(c, &n);
}

static int64_t sys_setregid(rl_ctx *x, uint8_t *mem, const uint64_t a[6])
{
    (void)x;
    (void)mem;
    uint32_t r = (uint32_t)a[0], e = (uint32_t)a[1];
    lx_cred *c = lx_cred_cur(), n = *c;
    bool cap = (c->effective >> CAP_SETGID) & 1;
    if (r != NO_ID) {
        n.gid = r;
        if (r != c->gid && r != c->egid && !cap)
            return -L_EPERM;
    }
    if (e != NO_ID) {
        n.egid = e;
        if (e != c->gid && e != c->egid && e != c->sgid && !cap)
            return -L_EPERM;
    }
    if (r != NO_ID || (e != NO_ID && e != c->gid))
        n.sgid = n.egid;
    n.fsgid = n.egid;
    return commit_gids(c, &n);
}

static int64_t sys_setresgid(rl_ctx *x, uint8_t *mem, const uint64_t a[6])
{
    (void)x;
    (void)mem;
    uint32_t v[3] = { (uint32_t)a[0], (uint32_t)a[1], (uint32_t)a[2] };
    lx_cred *c = lx_cred_cur(), n = *c;
    if (!((c->effective >> CAP_SETGID) & 1))
        for (int i = 0; i < 3; i++)
            if (v[i] != NO_ID && v[i] != c->gid && v[i] != c->egid && v[i] != c->sgid)
                return -L_EPERM;
    if (v[0] != NO_ID)
        n.gid = v[0];
    if (v[1] != NO_ID)
        n.egid = v[1];
    if (v[2] != NO_ID)
        n.sgid = v[2];
    n.fsgid = n.egid;
    return commit_gids(c, &n);
}

static int64_t sys_getuid(rl_ctx *x, uint8_t *mem, const uint64_t a[6])
{
    (void)x;
    (void)mem;
    (void)a;
    return lx_cred_cur()->uid;
}

static int64_t sys_geteuid(rl_ctx *x, uint8_t *mem, const uint64_t a[6])
{
    (void)x;
    (void)mem;
    (void)a;
    return lx_cred_cur()->euid;
}

static int64_t sys_getgid(rl_ctx *x, uint8_t *mem, const uint64_t a[6])
{
    (void)x;
    (void)mem;
    (void)a;
    return lx_cred_cur()->gid;
}

static int64_t sys_getegid(rl_ctx *x, uint8_t *mem, const uint64_t a[6])
{
    (void)x;
    (void)mem;
    (void)a;
    return lx_cred_cur()->egid;
}

/** @brief getgroups(2) with an element size of 4, or 2 for the i386 16-bit call (ids above 65535 read as 65534). */
static int64_t getgroups_n(uint64_t size, uint64_t list, unsigned width)
{
    int32_t want = (int32_t)size;
    if (want < 0)
        return -L_EINVAL;
    lx_groups *g = lx_cred_cur()->groups;
    uint32_t n = g ? g->n : 0;
    if (want == 0)
        return n;
    if ((uint32_t)want < n)
        return -L_EINVAL;
    for (uint32_t i = 0; i < n; i++) {
        bool ok = width == 2 ? lx_put_u16(list + 2 * i, (uint16_t)(g->g[i] > 0xffff ? 65534 : g->g[i]))
                             : lx_put_u32(list + 4 * i, g->g[i]);
        if (!ok)
            return -L_EFAULT;
    }
    return n;
}

static int64_t setgroups_n(uint64_t size, uint64_t list, unsigned width)
{
    lx_cred *c = lx_cred_cur();
    if (!((c->effective >> CAP_SETGID) & 1))
        return -L_EPERM;
    uint32_t n = (uint32_t)size;
    if (n > LX_NGROUPS_MAX)
        return -L_EINVAL;
    uint32_t *v = malloc((n ? n : 1) * sizeof *v);
    if (!v)
        return -L_ENOMEM;
    for (uint32_t i = 0; i < n; i++) {
        uint16_t h;
        bool ok = width == 2 ? lx_get_u16(list + 2 * i, &h) : lx_get_u32(list + 4 * i, &v[i]);
        if (width == 2)
            v[i] = h == 0xffff ? NO_ID : h;
        if (!ok) {
            free(v);
            return -L_EFAULT;
        }
        if (v[i] == NO_ID) {
            free(v);
            return -L_EINVAL;
        }
    }
    qsort(v, n, sizeof *v, cmp_u32);
    lx_groups *l = groups_new(v, n);
    free(v);
    if (!l)
        return -L_ENOMEM;
    groups_unref(c->groups);
    c->groups = l;
    return 0;
}

static int64_t sys_getgroups(rl_ctx *x, uint8_t *mem, const uint64_t a[6])
{
    (void)x;
    (void)mem;
    return getgroups_n(a[0], a[1], 4);
}

static int64_t sys_setgroups(rl_ctx *x, uint8_t *mem, const uint64_t a[6])
{
    (void)x;
    (void)mem;
    return setgroups_n(a[0], a[1], 4);
}

/** @brief The header check of capget and capset (cap_validate_magic): the number of 32-bit words, or -EINVAL after writing the kernel's version. */
static int64_t cap_words(uint64_t head, uint32_t *ver)
{
    if (!lx_get_u32(head, ver))
        return -L_EFAULT;
    switch (*ver) {
    case CAP_V1: return 1;
    case CAP_V2:
    case CAP_V3: return 2;
    default:
        if (!lx_put_u32(head, CAP_V3))
            return -L_EFAULT;
        return -L_EINVAL;
    }
}

static lx_thread *thread_of(int32_t tid)
{
    for (lx_thread *t = lx.threads; t; t = t->next)
        if (t->tid == tid)
            return t;
    return NULL;
}

static int64_t sys_capget(rl_ctx *x, uint8_t *mem, const uint64_t a[6])
{
    (void)x;
    (void)mem;
    uint32_t ver;
    int64_t words = cap_words(a[0], &ver);
    if (!a[1])
        return words == -L_EFAULT ? -L_EFAULT : 0;
    if (words < 0)
        return words;
    uint32_t pid;
    if (!lx_get_u32(a[0] + 4, &pid))
        return -L_EFAULT;
    if ((int32_t)pid < 0)
        return -L_EINVAL;
    uint64_t c[3];
    if (pid == 0 || (int32_t)pid == lx_cur()->tid) {
        lx_cred *cr = lx_cred_cur();
        c[0] = cr->inheritable, c[1] = cr->permitted, c[2] = cr->effective;
    } else {
        lx_mutex_lock(&lx_big);
        lx_thread *t = thread_of((int32_t)pid);
        if (t) {
            lx_cred *cr = &lx_px_of(t)->cred;
            c[0] = cr->inheritable, c[1] = cr->permitted, c[2] = cr->effective;
        }
        lx_mutex_unlock(&lx_big);
        if (!t) {
            int64_t rc = hcred_proc_caps((int32_t)pid, c);
            if (rc < 0)
                return rc;
        }
    }
    uint32_t d[6];
    for (int64_t i = 0; i < words; i++) {
        d[3 * i] = (uint32_t)(c[2] >> (32 * i));
        d[3 * i + 1] = (uint32_t)(c[1] >> (32 * i));
        d[3 * i + 2] = (uint32_t)(c[0] >> (32 * i));
    }
    return lx_put_u32s(a[1], d, (size_t)words * 3) ? 0 : -L_EFAULT;
}

static int64_t sys_capset(rl_ctx *x, uint8_t *mem, const uint64_t a[6])
{
    (void)x;
    (void)mem;
    uint32_t ver;
    int64_t words = cap_words(a[0], &ver);
    if (words < 0)
        return words;
    uint32_t pid;
    if (!lx_get_u32(a[0] + 4, &pid))
        return -L_EFAULT;
    if (pid != 0 && (int32_t)pid != lx_cur()->tid)
        return -L_EPERM;
    uint32_t d[6] = { 0 };
    if (!lx_get_u32s(a[1], d, (size_t)words * 3))
        return -L_EFAULT;
    uint64_t eff = d[0] | (uint64_t)d[3] << 32, perm = d[1] | (uint64_t)d[4] << 32, inh = d[2] | (uint64_t)d[5] << 32;
    eff &= lx_cap_all(), perm &= lx_cap_all(), inh &= lx_cap_all();
    lx_cred *c = lx_cred_cur();
    if (!((c->effective >> CAP_SETPCAP) & 1) && (inh & ~(c->inheritable | c->permitted)))
        return -L_EPERM;
    if (inh & ~(c->inheritable | c->bounding))
        return -L_EPERM;
    if (perm & ~c->permitted)
        return -L_EPERM;
    if (eff & ~perm)
        return -L_EPERM;
    c->inheritable = inh, c->permitted = perm, c->effective = eff;
    c->ambient &= perm & inh;
    return 0;
}

lx_px_fn *lx_px_call(uint32_t nr)
{
    /// coverage:region linux/syscalls-arm64
    switch (nr) {
    case NR_getuid: return sys_getuid;
    case NR_geteuid: return sys_geteuid;
    case NR_getgid: return sys_getgid;
    case NR_getegid: return sys_getegid;
    case NR_getresuid: return sys_getresuid;
    case NR_getresgid: return sys_getresgid;
    case NR_setuid: return sys_setuid;
    case NR_setreuid: return sys_setreuid;
    case NR_setresuid: return sys_setresuid;
    case NR_setgid: return sys_setgid;
    case NR_setregid: return sys_setregid;
    case NR_setresgid: return sys_setresgid;
    case NR_getgroups: return sys_getgroups;
    case NR_setgroups: return sys_setgroups;
    case NR_capget: return sys_capget;
    case NR_capset: return sys_capset;
    default: return NULL;
    }
    /// coverage:end
}

void lx_px_end(lx_thread *t)
{
    lx_robust_exit(t);
    lx_filter_drop(&t->px);
    if (t->px.ready)
        groups_unref(t->px.cred.groups);
    t->px.ready = false;
}

static uint32_t wide(uint64_t v) { return (uint16_t)v == 0xffff ? NO_ID : (uint16_t)v; }

static uint16_t narrow(uint32_t v) { return v > 0xffff ? 65534 : (uint16_t)v; }

int64_t lx_i386_id16(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[6])
{
    uint64_t b[6] = { wide(a[0]), wide(a[1]), wide(a[2]), 0, 0, 0 };
    lx_cred *cr = lx_cred_cur();
    switch (nr) {
    case I386_getuid: return narrow(cr->uid);
    case I386_geteuid: return narrow(cr->euid);
    case I386_getgid: return narrow(cr->gid);
    case I386_getegid: return narrow(cr->egid);
    case I386_setuid: return sys_setuid(c, mem, b);
    case I386_setgid: return sys_setgid(c, mem, b);
    case I386_setreuid: return sys_setreuid(c, mem, b);
    case I386_setregid: return sys_setregid(c, mem, b);
    case I386_setresuid: return sys_setresuid(c, mem, b);
    case I386_setresgid: return sys_setresgid(c, mem, b);
    case I386_getgroups: return getgroups_n(a[0], a[1], 2);
    case I386_setgroups: return setgroups_n(a[0], a[1], 2);
    case I386_getresuid:
    case I386_getresgid: {
        uint32_t v[3] = { cr->uid, cr->euid, cr->suid };
        if (nr == I386_getresgid)
            v[0] = cr->gid, v[1] = cr->egid, v[2] = cr->sgid;
        for (int i = 0; i < 3; i++)
            if (!lx_put_u16(a[i], narrow(v[i])))
                return -L_EFAULT;
        return 0;
    }
    default: return -L_ENOSYS;
    }
}
