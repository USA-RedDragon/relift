/**
 * @file sys_keys.c
 * @brief Bounded, guest-only keyrings, serialized by lx_big.
 *
 * A host fork inherits a private snapshot of session and user rings, not a
 * shared backing store; child writes and revocations are not visible in its
 * parent or siblings. Thread and process roots are dropped in the child.
 * Host re-exec starts empty, including session and user rings. Named sessions
 * use this process's private store. Security labels, external types, request-key
 * upcalls and /proc views are not implemented. Unknown operations are not advertised.
 */
#include "sys_keys.h"

#include "gorder.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LX_KEY_LIMIT 1024
#define LINK_LIMIT 256
#define DESC_LIMIT 4096
#define PAYLOAD_LIMIT 32767
#define SEARCH_DEPTH 6
#define NS_PER_SECOND UINT64_C(1000000000)
#define GC_DELAY (300 * NS_PER_SECOND)

enum {
    LX_KEY_EDQUOT = 122, LX_KEY_ENOKEY = 126, LX_KEY_EEXPIRED = 127, LX_KEY_EREVOKED = 128,
    CAP_SYS_ADMIN = 21,
    LX_KEY_THREAD = -1, LX_KEY_PROCESS = -2, LX_KEY_SESSION = -3,
    LX_KEY_USER = -4, LX_KEY_USER_SESSION = -5,
    LX_KEY_GET_RING = 0, LX_KEY_JOIN = 1, LX_KEY_UPDATE = 2, LX_KEY_REVOKE = 3,
    LX_KEY_SETPERM = 5, LX_KEY_DESCRIBE = 6, LX_KEY_CLEAR = 7, LX_KEY_LINK = 8,
    LX_KEY_UNLINK = 9, LX_KEY_SEARCH = 10, LX_KEY_READ = 11, LX_KEY_SET_TIMEOUT = 15,
    LX_KEY_VIEW = 1, LX_KEY_CAN_READ = 2, LX_KEY_WRITE = 4, LX_KEY_CAN_SEARCH = 8,
    LX_KEY_CAN_LINK = 16, LX_KEY_SETATTR = 32, LX_KEY_PERMS = 63,
};

typedef enum { K_USER = 1, K_LOGON, K_RING } key_kind;

typedef struct key {
    int32_t id;
    key_kind kind;
    uint32_t uid, gid, perm;
    uint64_t expires, revoked_at;
    bool revoked, named_session;
    char *desc;
    size_t desc_len, len, nlinks;
    uint8_t *payload;
    struct key *links[LINK_LIMIT];
} key;

typedef struct {
    uint32_t uid;
    key *user, *session;
} user_rings;

typedef struct {
    lx_px *px;
    uint64_t now;
    key *roots[3];
    bool possessed[LX_KEY_LIMIT];
} key_access;

typedef struct {
    size_t n;
    bool seen[LX_KEY_LIMIT];
    struct { key *k; unsigned depth; } items[LX_KEY_LIMIT];
} key_walk;

static key keys[LX_KEY_LIMIT];
static user_rings users[LX_KEY_LIMIT / 2];
static key *process_ring;
static uint32_t next_id = 1;

static const char *kind_name(key_kind kind)
{
    switch (kind) {
    case K_USER: return "user";
    case K_LOGON: return "logon";
    case K_RING: return "keyring";
    }
    return "";
}

static int parse_kind(uint64_t addr, key_kind *out)
{
    char type[32];
    int64_t n = addr ? lx_cstr(addr, type, sizeof type) : -L_EFAULT;
    if (n <= 0)
        return n == 0 || n == -L_ENAMETOOLONG ? -L_EINVAL : (int)n;
    if (type[0] == '.')
        return -L_EPERM;
    for (key_kind kind = K_USER; kind <= K_RING; kind++) {
        if (strcmp(type, kind_name(kind)) == 0) {
            *out = kind;
            return 0;
        }
    }
    return -L_ENODEV;
}

static int description(uint64_t addr, char out[DESC_LIMIT])
{
    if (!addr)
        return -L_EINVAL;
    int64_t n = lx_cstr(addr, out, DESC_LIMIT);
    return n == 0 ? -L_EINVAL : (int)n;
}

static key *by_id(int32_t id)
{
    if (id > 0)
        for (size_t i = 0; i < LX_KEY_LIMIT; i++)
            if (keys[i].id == id)
                return &keys[i];
    return NULL;
}

static int state(const key *k, uint64_t now)
{
    if (k->revoked)
        return -LX_KEY_EREVOKED;
    return k->expires && now >= k->expires ? -LX_KEY_EEXPIRED : 0;
}

static void enqueue(key_walk *w, key *k, unsigned depth)
{
    if (!k || w->seen[k - keys])
        return;
    w->seen[k - keys] = true;
    w->items[w->n].k = k;
    w->items[w->n++].depth = depth;
}

static void clear_payload(key *k)
{
    if (k->payload) {
        volatile uint8_t *p = k->payload;
        for (size_t i = 0; i < k->len; i++)
            p[i] = 0;
        free(k->payload);
    }
    k->payload = NULL;
    k->len = 0;
}

static void drop(key *k)
{
    free(k->desc);
    clear_payload(k);
    *k = (key){0};
}

static void collect(uint64_t now)
{
    key_walk w = {0};
    enqueue(&w, process_ring, 0);
    for (lx_thread *t = lx.threads; t; t = t->next) {
        enqueue(&w, by_id(t->px.thread_keyring), 0);
        enqueue(&w, by_id(t->px.session_keyring), 0);
    }
    for (size_t i = 0; i < sizeof users / sizeof *users; i++) {
        enqueue(&w, users[i].user, 0);
        enqueue(&w, users[i].session, 0);
    }
    for (size_t i = 0; i < w.n; i++) {
        key *k = w.items[i].k;
        size_t retained = 0;
        for (size_t j = 0; j < k->nlinks; j++) {
            key *child = k->links[j];
            uint64_t dead = child->revoked ? child->revoked_at : child->expires;
            if ((child->revoked || dead) && now >= dead && now - dead >= GC_DELAY)
                continue;
            k->links[retained++] = child;
            enqueue(&w, child, 0);
        }
        k->nlinks = retained;
    }
    for (size_t i = 0; i < LX_KEY_LIMIT; i++)
        if (keys[i].id && !w.seen[i])
            drop(&keys[i]);
}

void lx_keys_init(void)
{
    for (size_t i = 0; i < LX_KEY_LIMIT; i++)
        if (keys[i].id)
            drop(&keys[i]);
    memset(users, 0, sizeof users);
    process_ring = NULL;
    next_id = 1;
}

void lx_keys_thread_end(lx_thread *t)
{
    lx_mutex_lock(&lx_big);
    if (t->px.thread_keyring || t->px.session_keyring) {
        t->px.thread_keyring = 0;
        t->px.session_keyring = 0;
        collect(rl_clock_ns());
    }
    lx_mutex_unlock(&lx_big);
}

void lx_keys_fork_child(void)
{
    lx_cur()->px.thread_keyring = 0;
    process_ring = NULL;
    collect(rl_clock_ns());
}

static int quota(uint32_t uid, size_t added_keys, size_t added_bytes)
{
    size_t num = added_keys, bytes = added_bytes;
    for (size_t i = 0; i < LX_KEY_LIMIT; i++) {
        const key *k = &keys[i];
        if (k->id && k->uid == uid) {
            num++;
            bytes += k->desc_len + k->len + k->nlinks * 4;
        }
    }
    size_t count_limit = uid ? 200 : 1000000;
    size_t byte_limit = uid ? 20000 : 25000000;
    return num > count_limit || bytes > byte_limit ? -LX_KEY_EDQUOT : 0;
}

static int allocate(key **out, key_kind kind, const char *desc, uint32_t uid, uint32_t gid)
{
    size_t len = strlen(desc) + 1;
    int rc = quota(uid, 1, len);
    if (rc)
        return rc;
    size_t i = 0;
    while (i < LX_KEY_LIMIT && keys[i].id)
        i++;
    if (i == LX_KEY_LIMIT || next_id > INT32_MAX)
        return -LX_KEY_EDQUOT;
    char *name = malloc(len);
    if (!name)
        return -L_ENOMEM;
    memcpy(name, desc, len);
    unsigned pos = kind == K_LOGON ? LX_KEY_PERMS & ~LX_KEY_CAN_READ : LX_KEY_PERMS;
    unsigned own = kind == K_RING ? LX_KEY_VIEW | LX_KEY_CAN_READ : LX_KEY_VIEW;
    keys[i] = (key){ .id = (int32_t)next_id++, .kind = kind, .uid = uid, .gid = gid,
                     .perm = (pos << 24) | (own << 16), .desc = name, .desc_len = len };
    *out = &keys[i];
    return 0;
}

static unsigned perms(const lx_cred *c, const key *k, bool possessed)
{
    bool group = c->fsgid == k->gid;
    if (!group && c->fsuid != k->uid && c->groups && (k->perm & 0x00003f00u)) {
        uint32_t lo = 0, hi = c->groups->n;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;
            if (c->groups->g[mid] < k->gid)
                lo = mid + 1;
            else
                hi = mid;
        }
        group = lo < c->groups->n && c->groups->g[lo] == k->gid;
    }
    unsigned shift = c->fsuid == k->uid ? 16 : group ? 8 : 0;
    return ((k->perm >> shift) | (possessed ? k->perm >> 24 : 0)) & LX_KEY_PERMS;
}

static bool allows(const key_access *access, const key *k, unsigned mask)
{
    return (perms(&access->px->cred, k, access->possessed[k - keys]) & mask) != 0;
}

static user_rings *user_slot(uint32_t uid)
{
    user_rings *empty = NULL;
    for (size_t i = 0; i < sizeof users / sizeof *users; i++) {
        if (users[i].user && users[i].uid == uid)
            return &users[i];
        if (!users[i].user && !empty)
            empty = &users[i];
    }
    return empty;
}

static void possess_from(key_access *access, key *const *roots, size_t nroots)
{
    const lx_cred *c = &access->px->cred;
    key_walk w = {0};
    for (size_t i = 0; i < nroots; i++) {
        key *root = roots[i];
        if (root) {
            access->possessed[root - keys] = true;
            if (!state(root, access->now))
                enqueue(&w, root, 0);
        }
    }
    for (size_t i = 0; i < w.n; i++) {
        key *k = w.items[i].k;
        unsigned depth = w.items[i].depth;
        if (depth >= SEARCH_DEPTH || !(perms(c, k, true) & LX_KEY_CAN_SEARCH))
            continue;
        for (size_t j = 0; j < k->nlinks; j++) {
            key *child = k->links[j];
            if (!(perms(c, child, true) & LX_KEY_CAN_SEARCH))
                continue;
            access->possessed[child - keys] = true;
            if (child->kind == K_RING && !state(child, access->now))
                enqueue(&w, child, depth + 1);
        }
    }
}

static void possession(key_access *access)
{
    user_rings *u = user_slot(access->px->cred.uid);
    key *session = by_id(access->px->session_keyring);
    access->roots[0] = by_id(access->px->thread_keyring);
    access->roots[1] = process_ring;
    access->roots[2] = session ? session : u ? u->session : NULL;
    memset(access->possessed, 0, sizeof access->possessed);
    possess_from(access, access->roots, 3);
}

static int resolve(key_access *access, int32_t id, bool create, key **out)
{
    const lx_cred *c = &access->px->cred;
    key *k = NULL;
    int rc;
    if (id == LX_KEY_THREAD || id == LX_KEY_PROCESS) {
        k = id == LX_KEY_THREAD ? by_id(access->px->thread_keyring) : process_ring;
        if (!k && create) {
            rc = allocate(&k, K_RING, id == LX_KEY_THREAD ? "_tid" : "_pid", c->fsuid, c->fsgid);
            if (rc)
                return rc;
            if (id == LX_KEY_THREAD)
                access->px->thread_keyring = k->id;
            else
                process_ring = k;
            possession(access);
        }
    } else if (id == LX_KEY_SESSION && access->px->session_keyring) {
        k = by_id(access->px->session_keyring);
    } else if (id == LX_KEY_USER || id == LX_KEY_USER_SESSION || id == LX_KEY_SESSION) {
        user_rings *u = user_slot(c->uid);
        if (!u)
            return -LX_KEY_EDQUOT;
        if (!u->user) {
            char name[32];
            snprintf(name, sizeof name, "_uid.%u", (unsigned)c->uid);
            rc = allocate(&u->user, K_RING, name, c->uid, c->fsgid);
            if (rc)
                return rc;
            u->uid = c->uid;
            u->user->perm |= (LX_KEY_CAN_SEARCH | LX_KEY_CAN_LINK) << 16;
        }
        if (!u->session) {
            char name[32];
            snprintf(name, sizeof name, "_uid_ses.%u", (unsigned)c->uid);
            rc = quota(c->uid, 1, strlen(name) + 1 + 4);
            if (!rc)
                rc = allocate(&u->session, K_RING, name, c->uid, c->fsgid);
            if (rc)
                return rc;
            u->session->links[u->session->nlinks++] = u->user;
            u->session->perm |= (LX_KEY_CAN_SEARCH | LX_KEY_CAN_LINK) << 16;
        }
        k = id == LX_KEY_USER ? u->user : u->session;
        if (!access->px->session_keyring && access->roots[2] != u->session) {
            access->roots[2] = u->session;
            possess_from(access, &u->session, 1);
        }
        possess_from(access, &k, 1);
    } else {
        k = by_id(id);
    }
    if (!k)
        return -LX_KEY_ENOKEY;
    *out = k;
    return 0;
}

static int use_key(key_access *access, int32_t id, bool create, unsigned mask, bool ring, key **out)
{
    key *k;
    int rc = resolve(access, id, create, &k);
    if (rc)
        return rc;
    if (!allows(access, k, mask))
        return -L_EACCES;
    rc = state(k, access->now);
    if (rc)
        return rc;
    if (ring && k->kind != K_RING)
        return -L_ENOTDIR;
    *out = k;
    return 0;
}

static size_t link_slot(const key *ring, key_kind kind, const char *desc)
{
    for (size_t i = 0; i < ring->nlinks; i++)
        if (ring->links[i]->kind == kind && strcmp(ring->links[i]->desc, desc) == 0)
            return i;
    return ring->nlinks;
}

static int room_for_link(const key *ring, size_t slot)
{
    if (slot < ring->nlinks)
        return 0;
    if (ring->nlinks == LINK_LIMIT)
        return -L_EMLINK;
    return quota(ring->uid, 0, 4);
}

static int link_key(key *ring, key *k)
{
    if (k->kind == K_RING) {
        key_walk w = {0};
        enqueue(&w, k, 0);
        for (size_t i = 0; i < w.n; i++) {
            key *p = w.items[i].k;
            if (p == ring)
                return -L_EDEADLK;
            for (size_t j = 0; j < p->nlinks; j++)
                if (p->links[j]->kind == K_RING)
                    enqueue(&w, p->links[j], 0);
        }
    }
    size_t slot = link_slot(ring, k->kind, k->desc);
    int rc = room_for_link(ring, slot);
    if (rc)
        return rc;
    if (slot == ring->nlinks)
        ring->nlinks++;
    ring->links[slot] = k;
    return 0;
}

static key *search(key_access *access, key *root, key_kind kind, const char *desc)
{
    key_walk w = {0};
    if (root && !state(root, access->now) && allows(access, root, LX_KEY_CAN_SEARCH))
        enqueue(&w, root, 0);
    for (size_t i = 0; i < w.n; i++) {
        key *ring = w.items[i].k;
        unsigned depth = w.items[i].depth;
        if (ring->kind == kind && strcmp(ring->desc, desc) == 0)
            return ring;
        if (depth >= SEARCH_DEPTH)
            continue;
        for (size_t j = 0; j < ring->nlinks; j++) {
            key *k = ring->links[j];
            if (state(k, access->now) || !allows(access, k, LX_KEY_CAN_SEARCH))
                continue;
            if (k->kind == kind && strcmp(k->desc, desc) == 0)
                return k;
            if (k->kind == K_RING)
                enqueue(&w, k, depth + 1);
        }
    }
    return NULL;
}

static int set_payload(key *k, uint64_t addr, uint64_t n)
{
    if (k->kind == K_RING)
        return -L_ENOTSUP;
    if (!n || n > PAYLOAD_LIMIT)
        return -L_EINVAL;
    int rc = n > k->len ? quota(k->uid, 0, (size_t)n - k->len) : 0;
    if (rc)
        return rc;
    uint8_t *data = malloc((size_t)n);
    if (!data)
        return -L_ENOMEM;
    if (!addr || !lx_get(data, addr, n)) {
        free(data);
        return -L_EFAULT;
    }
    clear_payload(k);
    k->payload = data;
    k->len = (size_t)n;
    return 0;
}

static int64_t add(key_access *access, const uint64_t a[6])
{
    key_kind kind;
    char desc[DESC_LIMIT];
    int rc = parse_kind(a[0], &kind);
    if (rc)
        return rc;
    rc = description(a[1], desc);
    if (rc < 0)
        return rc;
    if (desc[0] == '.' && kind == K_RING)
        return -L_EPERM;
    if (kind == K_LOGON) {
        const char *colon = strchr(desc, ':');
        if (!colon || colon == desc)
            return -L_EINVAL;
    }
    if (kind == K_RING ? a[3] != 0 : a[3] == 0 || a[3] > PAYLOAD_LIMIT)
        return -L_EINVAL;
    key *ring;
    rc = use_key(access, (int32_t)a[4], true, LX_KEY_WRITE, true, &ring);
    if (rc)
        return rc;
    size_t slot = link_slot(ring, kind, desc);
    key *k = slot < ring->nlinks ? ring->links[slot] : NULL;
    if (kind != K_RING && k && !state(k, access->now)) {
        if (!allows(access, k, LX_KEY_WRITE))
            return -L_EACCES;
        rc = set_payload(k, a[2], a[3]);
        return rc ? rc : k->id;
    }
    rc = room_for_link(ring, slot);
    if (rc)
        return rc;
    const lx_cred *c = &access->px->cred;
    size_t link_charge = slot == ring->nlinks && ring->uid == c->fsuid ? 4 : 0;
    rc = quota(c->fsuid, 1, strlen(desc) + 1 + (size_t)a[3] + link_charge);
    if (rc)
        return rc;
    rc = allocate(&k, kind, desc, c->fsuid, c->fsgid);
    if (rc)
        return rc;
    if (kind != K_RING) {
        rc = set_payload(k, a[2], a[3]);
        if (rc) {
            drop(k);
            return rc;
        }
    }
    if (slot == ring->nlinks)
        ring->nlinks++;
    ring->links[slot] = k;
    return k->id;
}

static int64_t requested(key_access *access, const uint64_t a[6])
{
    key_kind kind;
    char desc[DESC_LIMIT];
    int rc = parse_kind(a[0], &kind);
    if (rc)
        return rc;
    if (a[2]) {
        rc = (int)lx_cstr(a[2], desc, sizeof desc);
        if (rc < 0)
            return rc;
    }
    rc = description(a[1], desc);
    if (rc < 0)
        return rc;
    key *dst = NULL;
    if ((int32_t)a[3]) {
        rc = use_key(access, (int32_t)a[3], true, LX_KEY_WRITE, true, &dst);
        if (rc)
            return rc;
    }
    for (size_t i = 0; i < 3; i++) {
        key *k = search(access, access->roots[i], kind, desc);
        if (!k)
            continue;
        if (dst) {
            if (!allows(access, k, LX_KEY_CAN_LINK))
                return -L_EACCES;
            rc = link_key(dst, k);
            if (rc)
                return rc;
        }
        return k->id;
    }
    return -LX_KEY_ENOKEY;
}

static int64_t read_key(key_access *access, const uint64_t a[6])
{
    key *k;
    int rc = use_key(access, (int32_t)a[1], false, LX_KEY_CAN_READ, false, &k);
    if (rc) {
        if (rc == -L_EACCES && resolve(access, (int32_t)a[1], false, &k) == 0 &&
            k->kind == K_LOGON && allows(access, k, LX_KEY_VIEW | LX_KEY_CAN_SEARCH)) {
            rc = state(k, access->now);
            return rc ? rc : -L_ENOTSUP;
        }
        return rc;
    }
    if (k->kind == K_LOGON)
        return -L_ENOTSUP;
    if (k->kind == K_USER) {
        if (a[2] && a[3] >= k->len && k->len && !lx_put(a[2], k->payload, k->len))
            return -L_EFAULT;
        return (int64_t)k->len;
    }
    size_t bytes = k->nlinks * 4;
    if (a[2] && a[3] >= bytes && bytes) {
        if (a[3] % 4)
            return -L_EINVAL;
        uint32_t ids[LINK_LIMIT];
        for (size_t i = 0; i < k->nlinks; i++)
            ids[i] = (uint32_t)k->links[i]->id;
        if (!lx_put_u32s(a[2], ids, k->nlinks))
            return -L_EFAULT;
    }
    return (int64_t)bytes;
}

static int64_t join_session(key_access *access, uint64_t address)
{
    lx_px *px = access->px;
    const lx_cred *c = &px->cred;
    key *ring = NULL;
    if (address) {
        char name[DESC_LIMIT];
        int rc = description(address, name);
        if (rc < 0)
            return rc == -L_ENAMETOOLONG ? -L_EINVAL : rc;
        if (name[0] == '.')
            return -L_EPERM;
        for (size_t i = 0; i < LX_KEY_LIMIT; i++) {
            key *k = &keys[i];
            if (k->named_session && (!ring || k->id < ring->id) && !state(k, access->now) &&
                strcmp(k->desc, name) == 0 && (perms(c, k, false) & LX_KEY_CAN_SEARCH))
                ring = k;
        }
        if (ring && ring->id == px->session_keyring)
            return 0;
        if (!ring) {
            rc = allocate(&ring, K_RING, name, c->uid, c->gid);
            if (rc)
                return rc;
            ring->named_session = true;
            ring->perm |= LX_KEY_CAN_LINK << 16;
        }
    } else {
        int rc = allocate(&ring, K_RING, "_ses", c->fsuid, c->fsgid);
        if (rc)
            return rc;
    }
    px->session_keyring = ring->id;
    return ring->id;
}

static int64_t control(key_access *access, const uint64_t a[6])
{
    key *k, *ring;
    int rc;
    int32_t id = (int32_t)a[1];
    switch ((uint32_t)a[0]) {
    case LX_KEY_GET_RING:
        rc = use_key(access, id, a[2] != 0, LX_KEY_CAN_SEARCH, true, &k);
        return rc ? rc : k->id;
    case LX_KEY_JOIN: return join_session(access, a[1]);
    case LX_KEY_READ:
        return read_key(access, a);
    case LX_KEY_DESCRIBE: {
        rc = use_key(access, id, false, LX_KEY_VIEW, false, &k);
        if (rc)
            return rc;
        char buf[DESC_LIMIT + 64];
        int n = snprintf(buf, sizeof buf, "%s;%u;%u;%08x;%s", kind_name(k->kind),
                         (unsigned)k->uid, (unsigned)k->gid, (unsigned)k->perm, k->desc);
        if (n < 0 || (size_t)n >= sizeof buf)
            return -L_EOVERFLOW;
        size_t len = (size_t)n + 1;
        return a[2] && a[3] >= len && !lx_put(a[2], buf, len) ? -L_EFAULT : (int64_t)len;
    }
    case LX_KEY_UPDATE:
        rc = use_key(access, id, false, LX_KEY_WRITE, false, &k);
        return rc ? rc : set_payload(k, a[2], a[3]);
    case LX_KEY_REVOKE:
        rc = use_key(access, id, false, LX_KEY_WRITE | LX_KEY_SETATTR, false, &k);
        if (rc)
            return rc == -LX_KEY_EREVOKED ? 0 : rc;
        k->revoked = true;
        k->revoked_at = access->now;
        k->nlinks = 0;
        clear_payload(k);
        return 0;
    case LX_KEY_SETPERM:
        if ((uint32_t)a[2] & ~UINT32_C(0x3f3f3f3f))
            return -L_EINVAL;
        rc = use_key(access, id, false, LX_KEY_SETATTR, false, &k);
        if (rc)
            return rc;
        if (access->px->cred.fsuid != k->uid && !lx_cred_capable(CAP_SYS_ADMIN))
            return -L_EACCES;
        k->perm = (uint32_t)a[2];
        return 0;
    case LX_KEY_SET_TIMEOUT: {
        rc = use_key(access, id, false, LX_KEY_SETATTR, false, &k);
        if (rc)
            return rc;
        uint64_t ns = (uint32_t)a[2] * NS_PER_SECOND;
        k->expires = !ns ? 0 : UINT64_MAX - access->now < ns ? UINT64_MAX : access->now + ns;
        return 0;
    }
    case LX_KEY_CLEAR:
        rc = use_key(access, id, true, LX_KEY_WRITE, true, &ring);
        if (!rc)
            ring->nlinks = 0;
        return rc;
    case LX_KEY_LINK:
        rc = use_key(access, (int32_t)a[2], true, LX_KEY_WRITE, true, &ring);
        if (rc)
            return rc;
        rc = use_key(access, id, false, LX_KEY_CAN_LINK, false, &k);
        return rc ? rc : link_key(ring, k);
    case LX_KEY_UNLINK:
        rc = use_key(access, (int32_t)a[2], false, LX_KEY_WRITE, true, &ring);
        if (rc)
            return rc;
        rc = resolve(access, id, false, &k);
        if (rc)
            return rc;
        for (size_t i = 0; i < ring->nlinks; i++) {
            if (ring->links[i] != k)
                continue;
            ring->nlinks--;
            memmove(&ring->links[i], &ring->links[i + 1], (ring->nlinks - i) * sizeof *ring->links);
            return 0;
        }
        return -L_ENOENT;
    case LX_KEY_SEARCH: {
        key_kind kind;
        char desc[DESC_LIMIT];
        rc = parse_kind(a[2], &kind);
        if (rc)
            return rc;
        rc = description(a[3], desc);
        if (rc < 0)
            return rc;
        rc = use_key(access, id, false, LX_KEY_CAN_SEARCH, true, &ring);
        if (rc)
            return rc;
        k = search(access, ring, kind, desc);
        if (!k)
            return -LX_KEY_ENOKEY;
        if ((int32_t)a[4]) {
            if (!allows(access, k, LX_KEY_CAN_LINK))
                return -L_EACCES;
            rc = use_key(access, (int32_t)a[4], true, LX_KEY_WRITE, true, &ring);
            if (rc)
                return rc;
            rc = link_key(ring, k);
            if (rc)
                return rc;
        }
        return k->id;
    }
    default:
        return -L_ENOTSUP;
    }
}

static int64_t dispatch(const uint64_t a[6], uint32_t nr)
{
    key_access access = { .px = lx_px_of(lx_cur()), .now = rl_clock_ns() };
    lx_mutex_lock(&lx_big);
    collect(access.now);
    possession(&access);
    int64_t rc = nr == NR_add_key ? add(&access, a) :
                 nr == NR_request_key ? requested(&access, a) : control(&access, a);
    collect(access.now);
    lx_mutex_unlock(&lx_big);
    return rc;
}

static int64_t sys_add(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return dispatch(a, NR_add_key);
}

static int64_t sys_request(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return dispatch(a, NR_request_key);
}

static int64_t sys_keyctl(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return dispatch(a, NR_keyctl);
}

lx_sys_fn *lx_keys_call(uint32_t nr)
{
    /// coverage:region linux/syscalls-arm64
    switch (nr) {
    case NR_add_key: return sys_add;
    case NR_request_key: return sys_request;
    case NR_keyctl: return sys_keyctl;
    default: return NULL;
    }
    /// coverage:end
}
