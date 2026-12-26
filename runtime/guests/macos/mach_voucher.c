/**
 * @file mach_voucher.c
 * @brief Mach vouchers as xnu-12377's ipc_voucher.c and its attribute managers answer an ordinary process (oracle
 * voucher1.c, voucher2.c and voucher3.c on Mac14,3, macOS 26.4.1, arm64 and x86_64 under Rosetta): a voucher is an
 * immutable set of attribute values, one per key, made from a recipe list by host_create_mach_voucher (trap 70, MIG
 * 222) and handed out as a send right to its kernel port (mach_port_kobject 37). Equal values are one voucher: making it
 * again gives another send right to the same port, under the same name. The port's last send right ends it.
 *
 * The keys the Mac serves a process: importance (2, IMPORTANCE_SELF makes "Importance for pid N"), bank (3,
 * BANK_CREATE makes " Bank Context for a pid N\n"; SEND_PREPROCESS of it makes another value with the same content, and
 * a voucher sent in a message comes out as the same voucher to a receiver that asks for it, oracle msgv.c), pthread priority (4, PTHPRIORITY_CREATE with a
 * 4-byte value, 0 for none) and the user data and test keys (7 and 8, USER_DATA_STORE with any bytes). COPY and REMOVE
 * work on every well-known key, COPY of all keys on MACH_VOUCHER_ATTR_KEY_ALL; SET_VALUE_HANDLE is
 * KERN_INVALID_CAPABILITY; anything else KERN_INVALID_ARGUMENT. Extraction (trap 72, MIG 5400 to 5402) answers each
 * manager's sizes as measured: a recipe header of 16 bytes, then importance needs a byte of room and returns as much of
 * its string as fits, bank and user data answer empty for no room and KERN_NO_SPACE below their size (500 bytes for bank), the
 * priority KERN_INVALID_VALUE for no room and KERN_NO_SPACE below 4. mach_voucher_attr_command (5403) answers the bank
 * key's commands; mach_voucher_debug_info (5404) is KERN_NOT_SUPPORTED, as on a release kernel.
 *
 * No value changes scheduling: on the Mac an ordinary process's thread keeps its QoS tier and priority when it adopts a
 * voucher with any importance, bank or pthread priority value, and a receiver gets none from a voucher a message
 * carries (oracle vsched1.c to vsched6.c); the priorities it shows come from its QoS class (mig_thread.c).
 */
#include "mhost.h"
#include "mig_req.h"

#include <stdio.h>
#include <stdlib.h>

#if defined(_WIN32)
#include <windows.h>
static SRWLOCK g_lock = SRWLOCK_INIT;
static void lock(void) { AcquireSRWLockExclusive(&g_lock); }
static void unlock(void) { ReleaseSRWLockExclusive(&g_lock); }
static void yield(void) { SwitchToThread(); }
#else
#include <pthread.h>
#include <sched.h>
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&g_lock); }
static void unlock(void) { pthread_mutex_unlock(&g_lock); }
static void yield(void) { sched_yield(); }
#endif

enum {
    KERN_NO_SPACE = 3,
    KERN_INVALID_ARGUMENT = 4,
    KERN_FAILURE = 5,
    KERN_RESOURCE_SHORTAGE = 6,
    KERN_MEMORY_ERROR = 10,
    KERN_INVALID_VALUE = 18,
    KERN_INVALID_CAPABILITY = 20,
    KERN_NOT_SUPPORTED = 46,
    KERN_INVALID_OBJECT = 29,
    MIG_ARRAY_TOO_LARGE = -307,
    SEND_INVALID_DEST = 0x10000003,
    RECIPE = 16,
    RECIPES_MAX = 5120,
    CONTENT_MAX = 4096,
    KEY_ATM = 1,
    KEY_IMPORTANCE = 2,
    KEY_BANK = 3,
    KEY_PTHPRIORITY = 4,
    KEY_USER_DATA = 7,
    KEY_TEST = 8,
    KEYS = 8,
    CMD_NOOP = 0,
    CMD_COPY = 1,
    CMD_REMOVE = 2,
    CMD_SET_VALUE_HANDLE = 3,
    CMD_AUTO_REDEEM = 4,
    CMD_SEND_PREPROCESS = 5,
    CMD_REDEEM = 10,
    CMD_IMPORTANCE_SELF = 200,
    CMD_USER_DATA_STORE = 211,
    CMD_BANK_NULL = 601,
    CMD_BANK_CREATE = 610,
    CMD_BANK_MODIFY_PERSONA = 611,
    CMD_PTHPRIORITY_NULL = 701,
    CMD_PTHPRIORITY_CREATE = 710,
    BANK_ROOM = 500,
    BANK_CREATED = 1,
    BANK_SENT = 2,
};

#define KEY_ALL 0xffffffffu

/** @brief One voucher's attribute values: importance, which bank value (created or send-preprocessed), the pthread
 * priority (0 for none), and the bytes stored for the user data and test keys. */
typedef struct vval {
    bool imp;
    uint8_t bank;
    uint32_t prio;
    uint32_t ulen[2];
    uint8_t *ud[2];
} vval;

/** @brief A voucher of the table: its values, its generation (the kernel object id carries it) and whether its port is
 * being made. */
typedef struct vch {
    bool used;
    bool pending;
    uint32_t gen;
    vval v;
} vch;

static vch *g_v;
static uint32_t g_nv;

static void val_free(vval *v)
{
    free(v->ud[0]);
    free(v->ud[1]);
    memset(v, 0, sizeof *v);
}

static bool val_copy(vval *to, const vval *from)
{
    vval n = *from;
    n.ud[0] = n.ud[1] = NULL;
    for (int i = 0; i < 2; i++)
        if (from->ulen[i] && !(n.ud[i] = malloc(from->ulen[i]))) {
            val_free(&n);
            return false;
        } else if (from->ulen[i]) {
            memcpy(n.ud[i], from->ud[i], from->ulen[i]);
        }
    val_free(to);
    *to = n;
    return true;
}

static bool val_same(const vval *a, const vval *b)
{
    if (a->imp != b->imp || a->bank != b->bank || a->prio != b->prio)
        return false;
    for (int i = 0; i < 2; i++)
        if (a->ulen[i] != b->ulen[i] || (a->ulen[i] && memcmp(a->ud[i], b->ud[i], a->ulen[i])))
            return false;
    return true;
}

static uint64_t kobj(uint32_t i) { return (uint64_t)i | (uint64_t)g_v[i].gen << 32; }

static vch *by_kobj(uint64_t id)
{
    uint32_t i = (uint32_t)id;
    return i < g_nv && g_v[i].used && g_v[i].gen == (uint32_t)(id >> 32) ? &g_v[i] : NULL;
}

void mac_voucher_gone(uint64_t id)
{
    lock();
    vch *e = by_kobj(id);
    if (e) {
        val_free(&e->v);
        e->used = false;
        e->gen++;
    }
    unlock();
}

void mac_voucher_forget(void)
{
    lock();
    for (uint32_t i = 0; i < g_nv; i++)
        val_free(&g_v[i].v);
    free(g_v);
    g_v = NULL;
    g_nv = 0;
    unlock();
}

/** @brief The values of the voucher the send right name denotes into *out; false when name is no voucher. */
static bool name_val(uint32_t name, vval *out)
{
    uint64_t id = 0;
    if (mac_ipc_kobject(name, &id) != MAC_KO_VOUCHER)
        return false;
    lock();
    vch *e = by_kobj(id);
    bool ok = e && val_copy(out, &e->v);
    unlock();
    return ok;
}

/** @brief A send right to the voucher holding the values v (consumed): the one that has them, or a new one. */
static int32_t intern(vval *v, mac_right *out)
{
    *out = (mac_right){ 0, 0 };
    for (;;) {
        lock();
        uint32_t i = 0, slot = g_nv;
        for (; i < g_nv; i++) {
            if (g_v[i].used && val_same(&g_v[i].v, v))
                break;
            if (!g_v[i].used && slot == g_nv)
                slot = i;
        }
        if (i < g_nv) {
            bool pending = g_v[i].pending;
            uint64_t id = kobj(i);
            unlock();
            if (!pending) {
                mac_right r = mac_ipc_kernel_find(MAC_KO_VOUCHER, id);
                if (r.port) {
                    val_free(v);
                    *out = r;
                    return 0;
                }
            }
            yield();
            continue;
        }
        if (slot == g_nv) {
            uint32_t n = g_nv ? g_nv * 2 : 16;
            vch *t = realloc(g_v, n * sizeof *t);
            if (!t) {
                unlock();
                val_free(v);
                return KERN_RESOURCE_SHORTAGE;
            }
            memset(t + g_nv, 0, (n - g_nv) * sizeof *t);
            g_v = t;
            g_nv = n;
        }
        vch *e = &g_v[slot];
        e->used = true;
        e->pending = true;
        e->v = *v;
        memset(v, 0, sizeof *v);
        uint64_t id = kobj(slot);
        unlock();
        uint32_t name = mac_ipc_kernel_send(MAC_KO_VOUCHER, id);
        mac_right r = { 0, 0 };
        if (name && mac_ipc_copyin(name, MAC_MSGT_MOVE_SEND, &r))
            r.port = 0;
        lock();
        e = &g_v[slot];
        e->pending = false;
        if (!r.port) {
            val_free(&e->v);
            e->used = false;
            e->gen++;
        }
        unlock();
        *out = r;
        return r.port ? 0 : KERN_RESOURCE_SHORTAGE;
    }
}

static uint32_t rd(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static bool set_ud(vval *w, int k, const uint8_t *c, uint32_t n)
{
    uint8_t *d = NULL;
    if (n && !(d = malloc(n)))
        return false;
    if (n)
        memcpy(d, c, n);
    free(w->ud[k]);
    w->ud[k] = d;
    w->ulen[k] = n;
    return true;
}

static void copy_key(vval *w, const vval *p, uint32_t key)
{
    switch (key) {
    case KEY_IMPORTANCE: w->imp = p->imp; break;
    case KEY_BANK: w->bank = p->bank; break;
    case KEY_PTHPRIORITY: w->prio = p->prio; break;
    case KEY_USER_DATA:
    case KEY_TEST: set_ud(w, key - KEY_USER_DATA, p->ud[key - KEY_USER_DATA], p->ulen[key - KEY_USER_DATA]); break;
    default: break;
    }
}

/** @brief One recipe command on the values being made (prev: the previous voucher's values, NULL for none). */
static int32_t exec(vval *w, uint32_t key, uint32_t cmd, const vval *prev, const uint8_t *c, uint32_t n)
{
    static const vval none;
    if (cmd == CMD_SET_VALUE_HANDLE)
        return KERN_INVALID_CAPABILITY;
    if (key == KEY_ALL) {
        if (n || (cmd != CMD_COPY && cmd != CMD_REMOVE))
            return KERN_INVALID_ARGUMENT;
        if (cmd == CMD_REMOVE)
            val_free(w);
        else if (prev && !val_copy(w, prev))
            return KERN_RESOURCE_SHORTAGE;
        return 0;
    }
    if (key == 0 || key > KEYS)
        return cmd == CMD_COPY && !n && !prev ? 0 : KERN_INVALID_ARGUMENT;
    if ((cmd == CMD_COPY || cmd == CMD_REMOVE) && !n) {
        if (cmd == CMD_REMOVE)
            copy_key(w, &none, key);
        else if (prev)
            copy_key(w, prev, key);
        return 0;
    }
    switch (key) {
    case KEY_IMPORTANCE:
        if (n || (cmd != CMD_REDEEM && cmd != CMD_IMPORTANCE_SELF))
            return KERN_INVALID_ARGUMENT;
        if (cmd == CMD_IMPORTANCE_SELF)
            w->imp = true;
        else if (prev)
            w->imp = prev->imp;
        return 0;
    case KEY_BANK:
        switch (cmd) {
        case CMD_AUTO_REDEEM:
        case CMD_BANK_MODIFY_PERSONA: w->bank = 0; return 0;
        case CMD_SEND_PREPROCESS:
            if (prev)
                w->bank = prev->bank ? BANK_SENT : 0;
            return 0;
        case CMD_REDEEM:
            if (prev)
                w->bank = prev->bank;
            return 0;
        case CMD_BANK_CREATE: w->bank = BANK_CREATED; return 0;
        default: return KERN_INVALID_ARGUMENT;
        }
    case KEY_PTHPRIORITY:
        if (cmd != CMD_PTHPRIORITY_CREATE || n != 4)
            return KERN_INVALID_ARGUMENT;
        w->prio = rd(c);
        return 0;
    case KEY_USER_DATA:
    case KEY_TEST:
        if (cmd == CMD_REDEEM) {
            if (prev)
                copy_key(w, prev, key);
            return 0;
        }
        if (cmd != CMD_USER_DATA_STORE)
            return KERN_INVALID_ARGUMENT;
        return set_ud(w, (int)key - KEY_USER_DATA, c, n) ? 0 : KERN_RESOURCE_SHORTAGE;
    default: return KERN_INVALID_ARGUMENT;
    }
}

int32_t mac_voucher_create(const uint8_t *r, uint32_t n, mac_right *out)
{
    *out = (mac_right){ 0, 0 };
    if (!n)
        return 0;
    vval w;
    memset(&w, 0, sizeof w);
    int32_t kr = 0;
    for (uint32_t used = 0; used < n && !kr;) {
        if (n - used < RECIPE) {
            kr = KERN_INVALID_ARGUMENT;
            break;
        }
        const uint8_t *h = r + used;
        uint32_t key = rd(h), cmd = rd(h + 4), pname = rd(h + 8), size = rd(h + 12);
        if (n - used - RECIPE < size) {
            kr = KERN_INVALID_ARGUMENT;
            break;
        }
        vval prev;
        memset(&prev, 0, sizeof prev);
        bool has_prev = pname != 0;
        if (has_prev && !name_val(pname, &prev)) {
            kr = KERN_INVALID_CAPABILITY;
            break;
        }
        kr = exec(&w, key, cmd, has_prev ? &prev : NULL, h + RECIPE, size);
        val_free(&prev);
        used += RECIPE + size;
    }
    if (kr) {
        val_free(&w);
        return kr;
    }
    return intern(&w, out);
}

/** @brief One manager's extract_content for key of the values v into out with room bytes: the content size into *n
 * and the recipe command into *cmd; KERN_SUCCESS with no content when v has no value for key. */
static int32_t content(const vval *v, uint32_t key, uint8_t *out, uint32_t room, uint32_t *n, uint32_t *cmd)
{
    char s[64];
    *n = 0;
    *cmd = CMD_NOOP;
    switch (key) {
    case KEY_IMPORTANCE:
        if (!v->imp)
            return 0;
        if (!room)
            return KERN_NO_SPACE;
        *n = (uint32_t)snprintf(s, sizeof s, "Importance for pid %u", (unsigned)mh_pid()) + 1;
        if (*n > room)
            *n = room;
        memcpy(out, s, *n);
        return 0;
    case KEY_BANK:
        if (!v->bank || !room)
            return 0;
        if (room < BANK_ROOM)
            return KERN_NO_SPACE;
        *n = (uint32_t)snprintf(s, sizeof s, " Bank Context for a pid %u\n", (unsigned)mh_pid()) + 1;
        memcpy(out, s, *n);
        *cmd = CMD_BANK_NULL;
        return 0;
    case KEY_PTHPRIORITY:
        if (!v->prio)
            return 0;
        if (!room)
            return KERN_INVALID_VALUE;
        if (room < 4)
            return KERN_NO_SPACE;
        memcpy(out, &v->prio, 4);
        *n = 4;
        *cmd = CMD_PTHPRIORITY_NULL;
        return 0;
    case KEY_USER_DATA:
    case KEY_TEST: {
        uint32_t k = key - KEY_USER_DATA;
        if (!v->ulen[k] || !room)
            return 0;
        if (room < v->ulen[k])
            return KERN_NO_SPACE;
        memcpy(out, v->ud[k], v->ulen[k]);
        *n = v->ulen[k];
        *cmd = CMD_USER_DATA_STORE;
        return 0;
    }
    default: return 0;
    }
}

static bool has_key(const vval *v, uint32_t key)
{
    switch (key) {
    case KEY_IMPORTANCE: return v->imp;
    case KEY_BANK: return v->bank != 0;
    case KEY_PTHPRIORITY: return v->prio != 0;
    case KEY_USER_DATA:
    case KEY_TEST: return v->ulen[key - KEY_USER_DATA] != 0;
    default: return false;
    }
}

/** @brief mach_voucher_extract_attr_recipe: key's recipe into out (room *size bytes); *size becomes its size. */
static int32_t recipe(const vval *v, uint32_t key, uint8_t *out, uint32_t *size)
{
    if (!has_key(v, key)) {
        *size = 0;
        return 0;
    }
    if (*size < RECIPE)
        return KERN_NO_SPACE;
    uint32_t n = 0, cmd = 0;
    int32_t kr = content(v, key, out + RECIPE, *size - RECIPE, &n, &cmd);
    if (kr)
        return kr;
    uint32_t h[4] = { key, cmd, 0, n };
    memcpy(out, h, sizeof h);
    *size = RECIPE + n;
    return 0;
}

/** @brief mach_voucher_extract_all_attr_recipes: every key's recipe in key order into out (room *size bytes). */
static int32_t all_recipes(const vval *v, uint8_t *out, uint32_t *size)
{
    uint32_t used = 0;
    for (uint32_t key = 1; key <= KEYS; key++) {
        if (!has_key(v, key))
            continue;
        uint32_t room = *size - used;
        if (room < RECIPE)
            return KERN_NO_SPACE;
        int32_t kr = recipe(v, key, out + used, &room);
        if (kr)
            return kr;
        used += room;
    }
    *size = used;
    return 0;
}

uint64_t mac_t_voucher_create(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (mac_ipc_kobject((uint32_t)a[0], NULL) != MAC_KO_HOST)
        return SEND_INVALID_DEST;
    int32_t size = (int32_t)a[2];
    if (size < 0)
        return KERN_INVALID_ARGUMENT;
    if (size > RECIPES_MAX)
        return (uint64_t)(int64_t)MIG_ARRAY_TOO_LARGE;
    uint8_t r[RECIPES_MAX];
    if (size && !mac_copyin(r, a[1], (uint64_t)size))
        return KERN_MEMORY_ERROR;
    mac_right v;
    int32_t kr = mac_voucher_create(r, (uint32_t)size, &v);
    if (kr)
        return (uint64_t)(uint32_t)kr;
    uint32_t name = mac_ipc_copyout(v);
    return mac_copyout(a[3], &name, 4) ? 0 : KERN_MEMORY_ERROR;
}

uint64_t mac_t_voucher_extract(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    uint32_t sz = 0;
    if (!mac_copyin(&sz, a[3], 4))
        return KERN_MEMORY_ERROR;
    if (sz > RECIPES_MAX)
        return (uint64_t)(int64_t)MIG_ARRAY_TOO_LARGE;
    vval v;
    memset(&v, 0, sizeof v);
    if (!name_val((uint32_t)a[0], &v))
        return SEND_INVALID_DEST;
    static _Thread_local uint8_t buf[RECIPES_MAX];
    int32_t kr = sz && !mac_copyin(buf, a[2], sz) ? KERN_MEMORY_ERROR : 0;
    if (!kr)
        kr = recipe(&v, (uint32_t)a[1], buf, &sz);
    val_free(&v);
    if (!kr && sz && !mac_copyout(a[2], buf, sz))
        kr = KERN_MEMORY_ERROR;
    if (!kr && !mac_copyout(a[3], &sz, 4))
        kr = KERN_MEMORY_ERROR;
    return (uint64_t)(uint32_t)kr;
}

/** @brief A reply of NDR, return code, a count and n bytes padded to 4 (the content and recipe replies). */
static uint32_t bytes_reply(req *q, const uint8_t *b, uint32_t n)
{
    uint32_t size = 40 + ((n + 3) & ~3u);
    head(q, size, false);
    put_ndr(q->b + HDR);
    wr32(q, BODY, 0);
    wr32(q, 36, n);
    memset(q->b + 40, 0, size - 40);
    if (n)
        memcpy(q->b + 40, b, n);
    return size;
}

static uint32_t clamp(uint32_t n, uint32_t max) { return n > max ? max : n; }

/** @brief mach_voucher_attr_command (5403) for key and command with out room: the bank manager's commands answer the
 * originator pid, the persona id (-1, none), 0 for adopt-any, the proximate pid and -1, and no persona token (its
 * room is 96 bytes); a voucher without a bank value answers KERN_INVALID_VALUE but for adopt-any. */
static int32_t attr_command(const vval *v, uint32_t key, uint32_t cmd, uint32_t room, uint32_t *w, uint32_t *n)
{
    *n = 0;
    if (key == KEY_PTHPRIORITY || key == KEY_USER_DATA || key == KEY_TEST)
        return KERN_FAILURE;
    if (key != KEY_BANK || cmd < 1 || cmd > 5)
        return KERN_INVALID_ARGUMENT;
    static const uint32_t need[6] = { 0, 4, 96, 4, 4, 8 };
    if (room < need[cmd])
        return KERN_NO_SPACE;
    if (cmd == 4) {
        w[0] = 0;
        *n = 4;
        return 0;
    }
    if (!v->bank)
        return KERN_INVALID_VALUE;
    switch (cmd) {
    case 1: w[0] = mh_pid(); *n = 4; return 0;
    case 2: return KERN_INVALID_OBJECT;
    case 3: w[0] = 0xffffffffu; *n = 4; return 0;
    default:
        w[0] = mh_pid();
        w[1] = 0xffffffffu;
        *n = 8;
        return 0;
    }
}

/// coverage: macos/mig 5400 5401 5402 5403 5404
uint32_t mac_mig_voucher(uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, mac_ko ko, uint64_t kid,
                         uint32_t *mr)
{
    req q;
    if ((*mr = req_begin(&q, buf, len, local, id, rcv)) != 0)
        return 0;
    uint32_t want = id == 5402 ? 36 : 40;
    if (id == 5403) {
        uint32_t in = len >= 44 ? rd32(&q, 40) : 0xffffffffu;
        want = in <= CONTENT_MAX ? 48 + ((in + 3) & ~3u) : 0;
    }
    if (!want || !simple_ok(&q, want))
        return fail(&q, MIG_BAD_ARGUMENTS);
    if (id == 5404)
        return ret_only(&q, KERN_NOT_SUPPORTED);
    vval v;
    memset(&v, 0, sizeof v);
    bool found = false;
    if (ko == MAC_KO_VOUCHER) {
        lock();
        vch *e = by_kobj(kid);
        found = e && val_copy(&v, &e->v);
        unlock();
    }
    if (!found)
        return ret_only(&q, KERN_INVALID_ARGUMENT);
    static _Thread_local uint8_t out[RECIPES_MAX];
    int32_t kr = 0;
    uint32_t n = 0;
    if (id == 5403) {
        uint32_t w[2] = { 0, 0 };
        kr = attr_command(&v, rd32(&q, BODY), rd32(&q, 36), clamp(rd32(&q, want - 4), CONTENT_MAX), w, &n);
        memcpy(out, w, sizeof w);
    } else if (id == 5402) {
        n = clamp(rd32(&q, BODY), RECIPES_MAX);
        kr = all_recipes(&v, out, &n);
    } else if (id == 5401) {
        n = clamp(rd32(&q, 36), CONTENT_MAX);
        kr = recipe(&v, rd32(&q, BODY), out, &n);
    } else {
        uint32_t cmd = 0;
        uint32_t key = rd32(&q, BODY);
        n = 0;
        kr = has_key(&v, key) ? content(&v, key, out, clamp(rd32(&q, 36), CONTENT_MAX), &n, &cmd) : 0;
    }
    val_free(&v);
    return kr ? ret_only(&q, kr) : bytes_reply(&q, out, n);
}

int32_t mac_voucher_take(uint32_t name, mac_right *out)
{
    *out = (mac_right){ 0, 0 };
    if (mac_ipc_kobject(name, NULL) != MAC_KO_VOUCHER)
        return -1;
    return mac_ipc_copyin(name, MAC_MSGT_COPY_SEND, out) ? -1 : 0;
}
