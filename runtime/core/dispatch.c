/**
 * @file dispatch.c
 * @brief Unit registration, the flat dispatch table keyed by guest address
 * (one slot per code granule of the CPU), the shipped-build miss path and the
 * bad-resume report of docs/abi.md sections 5 to 7, and the registration of
 * hot-loaded units (devload.c).
 */
#include "core.h"
#include <relift/finish.h>
#include "crash.h"
#include "number.h"
#include "gdbstub.h"
#include "../host/code_threads.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint64_t rl_counted_insns;
uint32_t *rl_code_win;

typedef struct host_set host_set;
typedef struct pad_set pad_set;
typedef struct {
    rl_fn *table, *kept, *cold;
    uint64_t lo, count, kept_lo, kept_count;
    uint8_t image[RL_IMAGE_ID_BYTES];
    bool have_image;
    int forced;
    uint32_t *windows;
    rl_fn cold_first;
    const rl_code_map *const *maps;
    uint32_t map_count;
    host_set *hosts;
    pad_set *pads;
} dispatch;

typedef struct action {
    void (*publish)(void *);
    void (*discard)(void *);
    void *data;
    struct action *next;
} action;

typedef struct {
    uint64_t first, count;
    rl_fn fn;
    bool replace;
} slot_write;

struct rl_startup {
    dispatch state;
    rl_fn_index *index;
    action *first, *last;
    slot_write *writes;
    size_t used, capacity;
    bool failed, image_staged;
};

static dispatch live;
static _Thread_local rl_startup *owner;
static bool locked, publishing;

static void lock_registry(void)
{
    while (__atomic_test_and_set(&locked, __ATOMIC_ACQUIRE))
        ;
}

static void unlock_registry(void) { __atomic_clear(&locked, __ATOMIC_RELEASE); }

void rl_startup_read_barrier(void)
{
    while (__atomic_load_n(&publishing, __ATOMIC_ACQUIRE))
        ;
}

static uint64_t index_of(const dispatch *d, uint64_t a)
{
    return d->windows ? rl_code_index_in(d->windows, a) : a;
}

static uint64_t cx(uint64_t a) { return index_of(&live, a); }

rl_startup *rl_startup_current(void) { return owner; }

int rl_startup_reject(rl_startup *tx)
{
    if (tx && tx == owner)
        tx->failed = true;
    return -1;
}

static rl_fn *copy_slots(rl_fn *src, uint64_t count)
{
    if (!src)
        return NULL;
    rl_fn *copy = malloc(count * sizeof *copy);
    if (copy)
        memcpy(copy, src, count * sizeof *copy);
    return copy;
}

static void apply_slots(rl_fn *table, slot_write w)
{
    for (uint64_t i = w.first; i < w.first + w.count; i++)
        if (w.replace || !__atomic_load_n(&table[i], __ATOMIC_ACQUIRE))
            __atomic_store_n(&table[i], w.fn, __ATOMIC_RELEASE);
}

static void replay(rl_startup *tx, rl_fn *table)
{
    for (size_t i = 0; i < tx->used; i++)
        apply_slots(table, tx->writes[i]);
    tx->used = 0;
}

static int stage_slots(rl_startup *tx, slot_write w)
{
    if (tx->state.table != live.table) {
        apply_slots(tx->state.table, w);
        return 0;
    }
    if (tx->used == tx->capacity) {
        if (tx->capacity > SIZE_MAX / 2 / sizeof *tx->writes)
            return rl_startup_reject(tx);
        size_t cap = tx->capacity ? tx->capacity * 2 : 16;
        slot_write *writes = realloc(tx->writes, cap * sizeof *writes);
        if (!writes)
            return rl_startup_reject(tx);
        tx->writes = writes;
        tx->capacity = cap;
    }
    tx->writes[tx->used++] = w;
    return 0;
}

static int materialize(rl_startup *tx)
{
    dispatch *d = &tx->state;
    if (d->table && d->table == live.table) {
        rl_fn *copy = copy_slots(d->table, d->count);
        if (!copy)
            return rl_startup_reject(tx);
        replay(tx, copy);
        d->table = copy;
    }
    return 0;
}

static rl_startup *begin(bool replace)
{
    if (!rl_fn_writer_begin())
        return NULL;
    rl_startup *tx = calloc(1, sizeof *tx);
    if (!tx) {
        rl_fn_writer_end();
        return NULL;
    }
    owner = tx;
    if (replace) {
        tx->index = rl_fn_index_empty();
        if (!tx->index) {
            rl_startup_abort(tx);
            return NULL;
        }
        return tx;
    }
    tx->state = live;
    return tx;
}

rl_startup *rl_startup_begin(void) { return begin(false); }
rl_startup *rl_startup_replace(void) { return begin(true); }

int rl_startup_defer(rl_startup *tx, void (*publish)(void *), void (*discard)(void *), void *data)
{
    if (!tx || tx != owner || tx->failed)
        return -1;
    action *a = malloc(sizeof *a);
    if (!a)
        return rl_startup_reject(tx);
    *a = (action){publish, discard, data, NULL};
    if (tx->last)
        tx->last->next = a;
    else
        tx->first = a;
    tx->last = a;
    return 0;
}

static void finish(rl_startup *tx, bool aborting)
{
    while (tx->first) {
        action *a = tx->first;
        tx->first = a->next;
        if (aborting && a->discard)
            a->discard(a->data);
        free(a);
    }
    free(tx->writes);
    if (tx->state.table != live.table)
        free(tx->state.table);
    if (tx->state.kept != live.kept)
        free(tx->state.kept);
    if (tx->state.cold != live.cold)
        free(tx->state.cold);
    if (tx->state.windows != live.windows)
        free(tx->state.windows);
    if (tx->state.hosts != live.hosts)
        free(tx->state.hosts);
    if (tx->state.pads != live.pads)
        free(tx->state.pads);
    owner = NULL;
    rl_fn_writer_end();
    rl_fn_index_release(tx->index);
    free(tx);
}

void rl_startup_abort(rl_startup *tx)
{
    if (tx && tx == owner)
        finish(tx, true);
}

int rl_startup_commit(rl_startup *tx)
{
    if (!tx || tx != owner || tx->failed) {
        rl_startup_abort(tx);
        return -1;
    }
    lock_registry();
    __atomic_store_n(&publishing, true, __ATOMIC_RELEASE);
    dispatch old = live;
    live = tx->state;
    if (old.table == live.table) {
        replay(tx, live.table);
    } else if (old.table && old.lo == live.lo && old.count == live.count) {
        for (uint64_t i = 0; i < live.count; i++)
            if (__atomic_load_n(&old.table[i], __ATOMIC_RELAXED) != live.table[i])
                __atomic_store_n(&old.table[i], live.table[i], __ATOMIC_RELEASE);
        rl_fn *copy = live.table;
        live.table = old.table;
        old.table = copy;
    }
    rl_code_win = live.windows;
    tx->state = old;
    for (action *a = tx->first; a; a = a->next)
        if (a->publish)
            a->publish(a->data);
    if (tx->index)
        tx->index = rl_fn_index_exchange(tx->index);
    __atomic_store_n(&publishing, false, __ATOMIC_RELEASE);
    unlock_registry();
    finish(tx, false);
    return 0;
}

int rl_startup_maps(rl_startup *tx, const rl_unit *const *units, uint32_t count)
{
    if (!tx || tx != owner || tx->failed || rl_fn_index_stage(&tx->index, units, count) != 0)
        return rl_startup_reject(tx);
    return 0;
}

/** @brief One wrapped override entry: guest [lo, hi) runs fn. */
typedef struct host_ent {
    uint64_t lo;
    uint64_t hi;
    rl_fn fn;
} host_ent;

/** @brief The wrapped override entries, sorted by lo; replaced whole on a change, so readers need no lock. */
struct host_set {
    uint32_t n;
    host_ent e[];
};

static rl_fn g_host_wrap;


void rl_dispatch_set_host_wrap(rl_fn wrap) { g_host_wrap = wrap; }

rl_fn rl_dispatch_host_fn(uint64_t a)
{
    lock_registry();
    const host_set *s = live.hosts;
    if (!s) {
        unlock_registry();
        return NULL;
    }
    uint32_t lo = 0, hi = s->n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (s->e[mid].lo <= a)
            lo = mid + 1;
        else
            hi = mid;
    }
    rl_fn fn = lo && a < s->e[lo - 1].hi ? s->e[lo - 1].fn : NULL;
    unlock_registry();
    return fn;
}

/** @brief Whether e is host code that replaces guest code: an override that is not lifted code (RL_FN_LIFTED). */
static bool host_entry(const rl_fn_entry *e) { return (e->flags & (RL_FN_OVERRIDE | RL_FN_LIFTED)) == RL_FN_OVERRIDE; }

static int host_ent_cmp(const void *x, const void *y)
{
    const host_ent *a = x, *b = y;
    return a->lo < b->lo ? -1 : a->lo > b->lo;
}

static int hosts_prepare(const dispatch *d, const rl_unit *const *units, uint32_t count, host_set **out)
{
    *out = NULL;
    if (!g_host_wrap)
        return 0;
    uint32_t add = 0;
    for (uint32_t k = 0; k < count; k++)
        for (uint32_t i = 0; i < units[k]->fn_count; i++)
            add += host_entry(&units[k]->fns[i]);
    if (!add)
        return 0;
    const host_set *old = d->hosts;
    uint32_t n = old ? old->n : 0;
    host_ent *fresh = malloc(add * sizeof *fresh);
    host_set *s = malloc(sizeof *s + ((size_t)n + add) * sizeof s->e[0]);
    if (!fresh || !s) {
        free(fresh);
        free(s);
        rl_log(RL_LOG_ERROR, "dispatch", "no memory to wrap %u host functions", add);
        return -1;
    }
    uint32_t m = 0;
    for (uint32_t k = 0; k < count; k++)
        for (uint32_t i = 0; i < units[k]->fn_count; i++) {
            const rl_fn_entry *e = &units[k]->fns[i];
            if (host_entry(e)) {
                uint64_t size = (e->flags & RL_FN_RANGE) && e->guest_size ? e->guest_size : 1;
                fresh[m++] = (host_ent){ e->guest_addr, e->guest_addr + size, e->fn };
            }
        }
    /* A stable sort keeps the later of two entries at one address last, and the merge below keeps the last. */
    for (uint32_t i = 1; i < m; i++)
        for (uint32_t j = i; j > 0 && host_ent_cmp(&fresh[j - 1], &fresh[j]) > 0; j--) {
            host_ent t = fresh[j];
            fresh[j] = fresh[j - 1];
            fresh[j - 1] = t;
        }
    uint32_t a = 0, b = 0, at = 0;
    while (a < n || b < m) {
        host_ent e = b >= m || (a < n && old->e[a].lo <= fresh[b].lo) ? old->e[a++] : fresh[b++];
        if (at && s->e[at - 1].lo == e.lo)
            s->e[at - 1] = e;
        else
            s->e[at++] = e;
    }
    free(fresh);
    s->n = at;
    *out = s;
    return 0;
}

/** @brief One pad entry: guest address a enters fn. */
typedef struct pad_ent {
    uint64_t a;
    uint64_t seq;
    rl_fn fn;
} pad_ent;

/** @brief The registered pad entries, sorted by a; replaced whole on a change. */
struct pad_set {
    uint32_t n;
    pad_ent e[];
};

static int pad_ent_cmp(const void *x, const void *y)
{
    const pad_ent *a = x, *b = y;
    if (a->a != b->a)
        return a->a < b->a ? -1 : 1;
    return a->seq < b->seq ? -1 : a->seq > b->seq;
}

static int pads_prepare(const dispatch *d, const rl_unit *const *units, uint32_t count, pad_set **out)
{
    *out = NULL;
    uint64_t add = 0;
    for (uint32_t k = 0; k < count; k++)
        add += units[k]->pad_count;
    if (!add)
        return 0;
    const pad_set *old = d->pads;
    uint64_t n = old ? old->n : 0;
    if (n + add > UINT32_MAX)
        return -1;
    pad_set *s = malloc(sizeof *s + (size_t)(n + add) * sizeof s->e[0]);
    if (!s) {
        rl_log(RL_LOG_ERROR, "dispatch", "no memory for %llu pad entries", (unsigned long long)add);
        return -1;
    }
    uint64_t m = 0;
    for (; m < n; m++)
        s->e[m] = (pad_ent){ old->e[m].a, m, old->e[m].fn };
    for (uint32_t k = 0; k < count; k++)
        for (uint32_t i = 0; i < units[k]->pad_count; i++, m++)
            s->e[m] = (pad_ent){ units[k]->pads[i].guest_addr, m, units[k]->pads[i].fn };
    qsort(s->e, (size_t)m, sizeof s->e[0], pad_ent_cmp);
    uint32_t at = 0;
    for (uint64_t i = 0; i < m; i++) {
        if (at && s->e[at - 1].a == s->e[i].a)
            s->e[at - 1] = s->e[i];
        else
            s->e[at++] = s->e[i];
    }
    s->n = at;
    *out = s;
    return 0;
}

static void pads_take(dispatch *d, pad_set *pads)
{
    if (!pads)
        return;
    if (d->pads != live.pads)
        free(d->pads);
    d->pads = pads;
}

rl_fn rl_dispatch_pad_entry(uint64_t a)
{
    lock_registry();
    const pad_set *s = live.pads;
    rl_fn fn = NULL;
    if (s) {
        uint32_t lo = 0, hi = s->n;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;
            if (s->e[mid].a < a)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo < s->n && s->e[lo].a == a)
            fn = s->e[lo].fn;
    }
    unlock_registry();
    return fn;
}

rl_fn rl_unwind_entry(rl_ctx *c, uint64_t sp, rl_fn pad_resume)
{
    rl_pending *p = &rl_common(c)->pend;
    if (p->kind != RL_PEND_UNWIND || p->sp != sp)
        return NULL;
    rl_fn f = rl_dispatch_find_ctx(c, p->pc);
    if (f && f == pad_resume)
        f = rl_dispatch_pad_entry(p->pc);
    return f == pad_resume ? NULL : f;
}

/** @brief The function the slots of entry e get: the wrapper for an override while one is set, else its own. */
static rl_fn slot_fn(const rl_fn_entry *e) { return host_entry(e) && g_host_wrap ? g_host_wrap : e->fn; }

/**
 * @brief RELIFT_FORCE_MISS: empties the dispatch slots of the listed guest
 * addresses (hex, comma separated) when the first context takes its view of
 * the table, after every static unit and code map is registered, so a test
 * reaches the miss path of a shipped build at a chosen target. The first
 * caller does it (an atomic flag); every other returns at once.
 */
static void force_misses(dispatch *d)
{
    const rl_cpu_desc *cpu = rl_core_cpu();
    const char *e = getenv("RELIFT_FORCE_MISS");
    if (!e || !d->table || !cpu || __atomic_exchange_n(&d->forced, 1, __ATOMIC_ACQ_REL))
        return;
    size_t len = strlen(e);
    char *list = malloc(len + 1);
    if (!list) {
        fprintf(stderr, "RELIFT_FORCE_MISS: out of memory\n");
        exit(2);
    }
    memcpy(list, e, len + 1);
    char *p = list;
    for (;;) {
        char *comma = strchr(p, ',');
        if (comma)
            *comma = '\0';
        uint64_t a;
        char error[128];
        if (!rl_number_u64("RELIFT_FORCE_MISS", p, 16, 0, UINT64_MAX, &a, error, sizeof error)) {
            fprintf(stderr, "%s\n", error);
            free(list);
            exit(2);
        }
        if (!comma)
            break;
        p = comma + 1;
    }
    for (p = list; p < list + len + 1; p += strlen(p) + 1) {
        uint64_t a;
        char error[128];
        if (!rl_number_u64("RELIFT_FORCE_MISS", p, 16, 0, UINT64_MAX, &a, error, sizeof error)) {
            fprintf(stderr, "%s\n", error);
            free(list);
            exit(2);
        }
        uint64_t x = index_of(d, a);
        if (x != UINT64_MAX && x >= d->lo && !(a & ((1ull << cpu->code_shift) - 1)) && ((x - d->lo) >> cpu->code_shift) < d->count) {
            __atomic_store_n(&d->table[(x - d->lo) >> cpu->code_shift], NULL, __ATOMIC_RELEASE);
            rl_log(RL_LOG_WARN, "dispatch", "RELIFT_FORCE_MISS: no function at 0x%llx", (unsigned long long)a);
        } else {
            fprintf(stderr, "RELIFT_FORCE_MISS: no dispatch slot for %s\n", p);
        }
    }
    free(list);
}

void rl_dispatch_view(rl_ctx *c)
{
    dispatch *d = owner ? &owner->state : &live;
    if (!owner)
        lock_registry();
    if (!owner || !getenv("RELIFT_FORCE_MISS") || materialize(owner) == 0)
        force_misses(d);
    rl_ctx_common *k = rl_common(c);
    k->disp_table = d->lo == live.lo && d->count == live.count ? live.table : d->table;
    k->disp_lo = d->lo;
    k->disp_count = d->count;
    if (!owner)
        unlock_registry();
}

static rl_fn find_slot(const dispatch *d, uint64_t a)
{
    const rl_cpu_desc *cpu = rl_core_cpu();
    uint64_t x = index_of(d, a);
    if (!d->table || !cpu || x == UINT64_MAX || x < d->lo || (a & ((1ull << cpu->code_shift) - 1)))
        return NULL;
    uint64_t i = (x - d->lo) >> cpu->code_shift;
    return i < d->count ? __atomic_load_n(&d->table[i], __ATOMIC_ACQUIRE) : NULL;
}

rl_fn rl_dispatch_find(uint64_t a)
{
    rl_code_bind(1);
    lock_registry();
    rl_fn fn = find_slot(&live, a);
    unlock_registry();
    return fn;
}

rl_fn rl_startup_find(rl_startup *tx, uint64_t a)
{
    if (!tx || tx != owner || tx->failed || !rl_core_cpu())
        return NULL;
    const dispatch *d = &tx->state;
    uint32_t sh = rl_core_cpu()->code_shift;
    uint64_t x = index_of(d, a);
    if (x == UINT64_MAX || x < d->lo || (a & ((1ull << sh) - 1)))
        return NULL;
    uint64_t i = (x - d->lo) >> sh;
    rl_fn fn = find_slot(d, a);
    for (size_t k = 0; k < tx->used; k++) {
        slot_write w = tx->writes[k];
        if (i >= w.first && i - w.first < w.count && (!fn || w.replace))
            fn = w.fn;
    }
    return fn;
}

void rl_dispatch_own(rl_ctx *c, rl_fn *table, uint64_t lo, uint64_t count)
{
    rl_ctx_common *k = rl_common(c);
    k->disp_table = table;
    k->disp_lo = lo;
    k->disp_count = count;
    if (k->thread)
        k->thread->own_view = true;
}

rl_fn rl_dispatch_find_ctx(rl_ctx *c, uint64_t a)
{
    rl_code_bind(1);
    const rl_ctx_common *k = rl_common(c);
    const rl_cpu_desc *cpu = rl_core_cpu();
    if (!k->thread || !k->thread->own_view || !cpu)
        return rl_dispatch_find(a);
    uint64_t x = cx(a);
    if (!k->disp_table || x == UINT64_MAX || x < k->disp_lo || (a & ((1ull << cpu->code_shift) - 1)))
        return NULL;
    uint64_t i = (x - k->disp_lo) >> cpu->code_shift;
    return i < k->disp_count ? __atomic_load_n(&k->disp_table[i], __ATOMIC_ACQUIRE) : NULL;
}

const uint8_t *rl_dispatch_image(void)
{
    static _Thread_local uint8_t image[RL_IMAGE_ID_BYTES];
    lock_registry();
    bool have = live.have_image;
    if (have)
        memcpy(image, live.image, sizeof image);
    unlock_registry();
    return have ? image : NULL;
}

static void set_image(dispatch *d, const uint8_t *id)
{
    if (id) {
        memcpy(d->image, id, RL_IMAGE_ID_BYTES);
        d->have_image = true;
    }
}

void rl_dispatch_set_image(const uint8_t *id)
{
    lock_registry();
    set_image(&live, id);
    unlock_registry();
}

static bool image_zero(const uint8_t *id)
{
    for (uint32_t i = 0; i < RL_IMAGE_ID_BYTES; i++)
        if (id[i])
            return false;
    return true;
}

void rl_units_reset(void)
{
    rl_fn_maps_reset();
    free(live.table);
    free(live.kept);
    free(live.cold);
    free(live.windows);
    free(live.hosts);
    free(live.pads);
    live = (dispatch){0};
    rl_code_win = NULL;
}

/** @brief Whether the guest declares write marks and unit u's code may not set them (enum rl_unit_flags). */
static bool unit_unmarked(const rl_unit *u)
{
    const rl_guest_desc *g = rl_core_guest();
    return g && g->write_marks && !(u->flags & (RL_UNIT_WRITE_MARKS | RL_UNIT_HOST));
}

static bool pads_ok(const rl_cpu_desc *cpu, const rl_unit *u, char *why, size_t n)
{
    const char *name = u->name ? u->name : "?";
    if (u->pad_count && !u->pads) {
        if (why)
            snprintf(why, n, "unit %s: %u pad entries and no table", name, u->pad_count);
        else
            rl_log(RL_LOG_ERROR, "dispatch", "unit %s: %u pad entries and no table", name, u->pad_count);
        return false;
    }
    for (uint32_t i = 0; i < u->pad_count; i++) {
        const rl_fn_entry *e = &u->pads[i];
        if (!e->fn || (e->guest_addr & ((1ull << cpu->code_shift) - 1)) || (i && u->pads[i - 1].guest_addr >= e->guest_addr)) {
            if (why)
                snprintf(why, n, "unit %s: pad entry 0x%llx is misaligned, unsorted or has no function", name,
                         (unsigned long long)e->guest_addr);
            else
                rl_log(RL_LOG_ERROR, "dispatch", "unit %s: pad entry 0x%llx is misaligned, unsorted or has no function",
                       name, (unsigned long long)e->guest_addr);
            return false;
        }
    }
    return true;
}

static bool unit_ok(const rl_cpu_desc *cpu, const rl_unit *u)
{
    if (u->abi_version != RL_ABI_VERSION || u->ctx_size != cpu->ctx_size) {
        rl_log(RL_LOG_ERROR, "dispatch", "unit %s refused: abi %u ctx %u, runtime abi %u ctx %u",
               u->name ? u->name : "?", u->abi_version, u->ctx_size, RL_ABI_VERSION, cpu->ctx_size);
        return false;
    }
    if (unit_unmarked(u)) {
        rl_log(RL_LOG_ERROR, "dispatch",
               "unit %s refused: its lifted code sets no write marks, which this runtime needs to see the guest's "
               "writes; rebuild the game with this relift",
               u->name ? u->name : "?");
        return false;
    }
    for (uint32_t i = 0; i < u->fn_count; i++)
        if (u->fns[i].guest_addr & ((1ull << cpu->code_shift) - 1)) {
            rl_log(RL_LOG_ERROR, "dispatch", "unit %s: misaligned entry 0x%llx", u->name ? u->name : "?",
                   (unsigned long long)u->fns[i].guest_addr);
            return false;
        }
    return pads_ok(cpu, u, NULL, 0);
}

typedef struct {
    rl_fn *table;
    uint64_t lo, count;
} table_growth;

static int prepare_growth(dispatch *d, uint64_t lo, uint64_t hi, table_growth *next)
{
    *next = (table_growth){0};
    uint32_t sh = rl_core_cpu()->code_shift;
    if (d->table) {
        if (d->lo < lo)
            lo = d->lo;
        if (d->lo + (d->count << sh) > hi)
            hi = d->lo + (d->count << sh);
        if (lo == d->lo && hi == d->lo + (d->count << sh))
            return 0;
    }
    if (lo >= hi)
        return 0;
    if (d->cold)
        return -1;
    uint64_t n = (hi - lo) >> sh;
    if (n > SIZE_MAX / sizeof(rl_fn))
        return -1;
    rl_fn *t = calloc((size_t)n, sizeof *t);
    if (!t)
        return -1;
    if (d->table)
        memcpy(t + ((d->lo - lo) >> sh), d->table, d->count * sizeof *t);
    *next = (table_growth){ t, lo, n };
    return 0;
}

static void take_growth(rl_startup *tx, table_growth next)
{
    if (!next.table)
        return;
    dispatch *d = &tx->state;
    if (tx->used)
        replay(tx, next.table + ((d->lo - next.lo) >> rl_core_cpu()->code_shift));
    if (d->table != live.table)
        free(d->table);
    d->table = next.table;
    d->lo = next.lo;
    d->count = next.count;
}

static int set_slot(dispatch *d, rl_startup *tx, uint64_t a, rl_fn fn)
{
    const rl_cpu_desc *cpu = rl_core_cpu();
    uint64_t x = index_of(d, a);
    if (!d->table || !cpu || x == UINT64_MAX || x < d->lo || (a & ((1ull << cpu->code_shift) - 1)))
        return -1;
    uint64_t i = (x - d->lo) >> cpu->code_shift;
    if (i >= d->count)
        return -1;
    if (tx)
        return stage_slots(tx, (slot_write){i, 1, fn, true});
    __atomic_store_n(&d->table[i], fn, __ATOMIC_RELEASE);
    return 0;
}

int rl_dispatch_set(uint64_t a, rl_fn fn)
{
    lock_registry();
    int rc = set_slot(&live, NULL, a, fn);
    unlock_registry();
    return rc;
}

int rl_startup_set(rl_startup *tx, uint64_t a, rl_fn fn)
{
    if (!tx || tx != owner || tx->failed || set_slot(&tx->state, tx, a, fn) != 0)
        return rl_startup_reject(tx);
    return 0;
}

/** @brief Slots the keeps have read, for the tests that check a keep costs its range, not the table. */
static uint64_t g_keep_scanned;

uint64_t rl_dispatch_keep_scanned(void) { return __atomic_load_n(&g_keep_scanned, __ATOMIC_RELAXED); }

static int kept_fit(dispatch *d)
{
    if (d->kept_count == d->count && d->kept_lo == d->lo && d->kept)
        return 0;
    rl_fn *k = calloc(d->count, sizeof *k);
    if (!k)
        return -1;
    if (d->kept) {
        for (uint64_t i = 0; i < d->kept_count; i++) {
            uint64_t a = d->kept_lo + (i << rl_core_cpu()->code_shift);
            if (a >= d->lo && ((a - d->lo) >> rl_core_cpu()->code_shift) < d->count)
                k[(a - d->lo) >> rl_core_cpu()->code_shift] = d->kept[i];
        }
    }
    free(d->kept);
    d->kept = k;
    d->kept_lo = d->lo;
    d->kept_count = d->count;
    return 0;
}

static bool slots_of(const dispatch *d, uint64_t lo, uint64_t size, uint64_t *first, uint64_t *end);

static int prepare_keep(dispatch *d)
{
    if (owner && owner->used && materialize(owner) != 0)
        return -1;
    if (owner && d->kept && d->kept == live.kept) {
        d->kept = copy_slots(live.kept, live.kept_count);
        if (!d->kept)
            return rl_startup_reject(owner);
    }
    return d->table && kept_fit(d) != 0 ? rl_startup_reject(owner) : 0;
}

int rl_dispatch_keep_range(uint64_t lo, uint64_t size)
{
    dispatch *d = owner ? &owner->state : &live;
    if (prepare_keep(d) != 0)
        return -1;
    if (!d->table)
        return 0;
    uint64_t a, b;
    if (!slots_of(d, lo, size, &a, &b))
        return 0;
    for (uint64_t i = a; i < b; i++) {
        rl_fn f = __atomic_load_n(&d->table[i], __ATOMIC_ACQUIRE);
        if (f)
            d->kept[i] = f;
    }
    __atomic_add_fetch(&g_keep_scanned, b - a, __ATOMIC_RELAXED);
    return 0;
}

int rl_dispatch_keep(void)
{
    dispatch *d = owner ? &owner->state : &live;
    if (prepare_keep(d) != 0)
        return -1;
    if (!d->table)
        return 0;
    for (uint64_t i = 0; i < d->count; i++) {
        rl_fn f = __atomic_load_n(&d->table[i], __ATOMIC_ACQUIRE);
        if (f)
            d->kept[i] = f;
    }
    __atomic_add_fetch(&g_keep_scanned, d->count, __ATOMIC_RELAXED);
    return 0;
}

/** @brief The slot range of guest [lo, lo+size) in the table, clipped; false when none. */
static bool slots_of(const dispatch *d, uint64_t lo, uint64_t size, uint64_t *first, uint64_t *end)
{
    const rl_cpu_desc *cpu = rl_core_cpu();
    if (!d->table || !cpu || !size)
        return false;
    uint32_t sh = cpu->code_shift;
    if (d->windows) {
        /* Under code windows a range is taken only whole inside one run of windows. */
        uint64_t x = index_of(d, lo), y = index_of(d, lo + size - 1);
        if (x == UINT64_MAX || y == UINT64_MAX || y - x != size - 1)
            return false;
        lo = x;
    }
    uint64_t top = d->lo + (d->count << sh), hi = lo + size;
    if (hi <= d->lo || lo >= top)
        return false;
    *first = lo > d->lo ? (lo - d->lo) >> sh : 0;
    *end = hi < top ? (hi - d->lo + (1ull << sh) - 1) >> sh : d->count;
    return true;
}

void rl_dispatch_drop(uint64_t lo, uint64_t size)
{
    uint64_t a, b;
    if (!slots_of(&live, lo, size, &a, &b))
        return;
    /* A slot filled after the range was kept (a hot load) is kept as it goes, so a restore gives it back. */
    bool keep = live.kept && live.kept_lo == live.lo && live.kept_count == live.count;
    for (uint64_t i = a; i < b; i++) {
        rl_fn f = __atomic_exchange_n(&live.table[i], NULL, __ATOMIC_ACQ_REL);
        if (f && keep)
            live.kept[i] = f;
    }
}

void rl_dispatch_restore(uint64_t lo, uint64_t size)
{
    uint64_t a, b;
    if (!live.kept || live.kept_lo != live.lo || live.kept_count != live.count || !slots_of(&live, lo, size, &a, &b))
        return;
    for (uint64_t i = a; i < b; i++)
        if (live.kept[i])
            __atomic_store_n(&live.table[i], live.kept[i], __ATOMIC_RELEASE);
}

int rl_dispatch_reserve_with_maps(uint64_t lo, uint64_t hi, const rl_unit *const *units, uint32_t count)
{
    rl_startup *tx = rl_startup_begin();
    if (rl_code_win && hi > lo) {
        uint64_t x = cx(lo), y = cx(hi - 1);
        if (x == UINT64_MAX || y == UINT64_MAX || y < x) {
            rl_startup_abort(tx);
            return -1;
        }
        lo = x;
        hi = y + 1;
    }
    if (rl_startup_flat(tx, lo, hi, NULL, 0, NULL) || rl_startup_maps(tx, units, count)) {
        rl_startup_abort(tx);
        return -1;
    }
    return rl_startup_commit(tx);
}

int rl_dispatch_reserve(uint64_t lo, uint64_t hi)
{
    return rl_dispatch_reserve_with_maps(lo, hi, NULL, 0);
}

static int u64_cmp(const void *x, const void *y)
{
    uint64_t a = *(const uint64_t *)x, b = *(const uint64_t *)y;
    return a < b ? -1 : a > b;
}

static int prepare_windows(const uint64_t *ranges, uint32_t count, uint32_t **windows, uint32_t *window_count)
{
    const uint64_t top = 1ull << RL_CODE_WIN_BITS;
    uint64_t n = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint64_t lo = ranges[2 * i], hi = ranges[2 * i + 1];
        if (hi > top || lo >= hi) {
            rl_log(RL_LOG_ERROR, "dispatch", "code window range 0x%llx..0x%llx is empty or above 2^%u", (unsigned long long)lo,
                   (unsigned long long)hi, RL_CODE_WIN_BITS);
            return -1;
        }
        n += ((hi - 1) >> RL_CODE_WIN_SHIFT) - (lo >> RL_CODE_WIN_SHIFT) + 1;
    }
    uint64_t *w = malloc((n ? n : 1) * sizeof *w);
    uint32_t *map = calloc((size_t)1 << (RL_CODE_WIN_BITS - RL_CODE_WIN_SHIFT), sizeof *map);
    if (!w || !map) {
        free(w);
        free(map);
        return -1;
    }
    uint64_t m = 0;
    for (uint32_t i = 0; i < count; i++)
        for (uint64_t k = ranges[2 * i] >> RL_CODE_WIN_SHIFT; k <= (ranges[2 * i + 1] - 1) >> RL_CODE_WIN_SHIFT; k++)
            w[m++] = k;
    qsort(w, m, sizeof *w, u64_cmp);
    uint32_t u = 0;
    for (uint64_t i = 0; i < m; i++)
        if (!u || w[u - 1] != w[i])
            w[u++] = w[i];
    for (uint32_t i = 0; i < u; i++)
        map[w[i]] = i + 1;
    free(w);
    *windows = map;
    *window_count = u;
    return 0;
}

static int units_register(rl_startup *tx, const rl_unit *const *units, uint32_t count, uint32_t *windows, uint64_t lo, uint64_t hi,
                          const uint8_t *image_id)
{
    if (!tx || tx != owner || tx->failed)
        return rl_startup_reject(tx);
    dispatch *d = &tx->state;
    const rl_cpu_desc *cpu = rl_core_cpu();
    if (!cpu) {
        rl_log(RL_LOG_ERROR, "dispatch", "units registered before rl_core_init");
        return rl_startup_reject(tx);
    }
    uint32_t sh = cpu->code_shift;
    uint64_t gran = 1ull << sh;
    const uint32_t *map = windows ? windows : d->windows;
    if ((count && !units) || (image_id && tx->image_staged && memcmp(d->image, image_id, RL_IMAGE_ID_BYTES)))
        return rl_startup_reject(tx);
    const uint8_t *expected_image = image_id ? image_id : (d->have_image ? d->image : NULL);
    for (uint32_t k = 0; k < count; k++) {
        if (!units[k] || (units[k]->fn_count && !units[k]->fns) || !unit_ok(cpu, units[k]))
            return rl_startup_reject(tx);
        if (!image_zero(units[k]->image_id)) {
            if (expected_image && memcmp(expected_image, units[k]->image_id, RL_IMAGE_ID_BYTES)) {
                rl_log(RL_LOG_ERROR, "dispatch", "unit %s refused: lifted from a different image set",
                       units[k]->name ? units[k]->name : "?");
                return rl_startup_reject(tx);
            }
            expected_image = units[k]->image_id;
        }
        for (uint32_t i = 0; i < units[k]->fn_count; i++) {
            const rl_fn_entry *e = &units[k]->fns[i];
            uint64_t span = (e->flags & RL_FN_RANGE) && e->guest_size > gran ? e->guest_size : gran;
            uint64_t a = map ? rl_code_index_in(map, e->guest_addr) : e->guest_addr;
            uint64_t last = e->guest_addr + span - 1;
            if (a == UINT64_MAX || (map && rl_code_index_in(map, last) != a + span - 1)) {
                rl_log(RL_LOG_ERROR, "dispatch", "unit %s: entry 0x%llx lies outside the code windows",
                       units[k]->name ? units[k]->name : "?", (unsigned long long)e->guest_addr);
                return rl_startup_reject(tx);
            }
            if (a > UINT64_MAX - span || a + span > UINT64_MAX - (gran - 1))
                return rl_startup_reject(tx);
            uint64_t end = (a + span + gran - 1) & ~(gran - 1);
            if (a < lo)
                lo = a;
            if (end > hi)
                hi = end;
        }
    }
    table_growth next;
    host_set *hosts;
    pad_set *pads;
    if (prepare_growth(d, lo, hi, &next) != 0)
        return rl_startup_reject(tx);
    if (hosts_prepare(d, units, count, &hosts) != 0) {
        free(next.table);
        return rl_startup_reject(tx);
    }
    if (pads_prepare(d, units, count, &pads) != 0) {
        free(hosts);
        free(next.table);
        return rl_startup_reject(tx);
    }
    if (rl_startup_maps(tx, units, count) != 0) {
        for (uint32_t k = 0; k < count; k++)
            if (units[k]->map_count && rl_fn_maps_check(units[k]->maps, units[k]->map_count) != 0)
                rl_log(RL_LOG_ERROR, "dispatch", "unit %s: a function map is malformed", units[k]->name ? units[k]->name : "?");
        free(pads);
        free(hosts);
        free(next.table);
        return rl_startup_reject(tx);
    }
    take_growth(tx, next);
    if (windows)
        d->windows = windows;
    if (image_id || (expected_image && expected_image != d->image))
        tx->image_staged = true;
    set_image(d, image_id);
    if (hosts) {
        if (d->hosts != live.hosts)
            free(d->hosts);
        d->hosts = hosts;
    }
    pads_take(d, pads);
    for (uint32_t k = 0; k < count; k++) {
        if (!d->have_image && !image_zero(units[k]->image_id)) {
            memcpy(d->image, units[k]->image_id, RL_IMAGE_ID_BYTES);
            d->have_image = true;
        }
        for (uint32_t i = 0; i < units[k]->fn_count; i++) {
            const rl_fn_entry *e = &units[k]->fns[i];
            uint64_t n = (e->flags & RL_FN_RANGE) ? (e->guest_size + gran - 1) >> sh : 1;
            uint64_t first = (index_of(d, e->guest_addr) - d->lo) >> sh;
            if (stage_slots(tx, (slot_write){first, n ? n : 1, slot_fn(e), (e->flags & RL_FN_OVERRIDE) != 0}) != 0)
                return -1;
        }
    }
    return 0;
}

int rl_startup_units(rl_startup *tx, const rl_unit *const *units, uint32_t count)
{
    return units_register(tx, units, count, NULL, UINT64_MAX, 0, NULL);
}

int rl_startup_flat(rl_startup *tx, uint64_t lo, uint64_t hi, const rl_unit *const *units, uint32_t count,
                           const uint8_t *image_id)
{
    const rl_cpu_desc *cpu = rl_core_cpu();
    if (!tx || tx != owner || !cpu || (tx->state.windows && (count || image_id)))
        return rl_startup_reject(tx);
    if (hi <= lo)
        return units_register(tx, units, count, NULL, UINT64_MAX, 0, image_id);
    uint64_t mask = (1ull << cpu->code_shift) - 1;
    if (hi > UINT64_MAX - mask)
        return rl_startup_reject(tx);
    return units_register(tx, units, count, NULL, lo & ~mask, (hi + mask) & ~mask, image_id);
}

int rl_startup_windows(rl_startup *tx, const uint64_t *ranges, uint32_t range_count, const rl_unit *const *units,
                              uint32_t unit_count, const uint8_t *image_id)
{
    if (!tx || tx != owner || !rl_core_cpu() || (range_count && !ranges) || tx->state.table || tx->state.windows) {
        rl_log(RL_LOG_ERROR, "dispatch", "code windows are declared once, after rl_core_init and before any code");
        return rl_startup_reject(tx);
    }
    uint32_t *map, window_count;
    if (prepare_windows(ranges, range_count, &map, &window_count) != 0)
        return rl_startup_reject(tx);
    if (units_register(tx, units, unit_count, map, 0, (uint64_t)window_count << RL_CODE_WIN_SHIFT, image_id) != 0) {
        free(map);
        return rl_startup_reject(tx);
    }
    rl_log(RL_LOG_DEBUG, "dispatch", "%u code windows of %u KiB", window_count, 1u << (RL_CODE_WIN_SHIFT - 10));
    return 0;
}

int rl_units_register(const rl_unit *const *units, uint32_t count)
{
    rl_startup *tx = rl_startup_begin();
    rl_startup_units(tx, units, count);
    return rl_startup_commit(tx);
}

int rl_units_register_flat(uint64_t lo, uint64_t hi, const rl_unit *const *units, uint32_t count, const uint8_t *id)
{
    rl_startup *tx = rl_startup_begin();
    rl_startup_flat(tx, lo, hi, units, count, id);
    return rl_startup_commit(tx);
}

int rl_units_register_windows(const uint64_t *ranges, uint32_t n, const rl_unit *const *units, uint32_t count,
                              const uint8_t *id)
{
    rl_startup *tx = rl_startup_begin();
    rl_startup_windows(tx, ranges, n, units, count, id);
    return rl_startup_commit(tx);
}

int rl_dispatch_windows(const uint64_t *ranges, uint32_t count)
{
    return rl_units_register_windows(ranges, count, NULL, 0, NULL);
}

static int stage_hot(rl_startup *tx, const rl_unit *u, char *why, size_t n)
{
    const rl_cpu_desc *cpu = rl_core_cpu();
    const char *name = u && u->name ? u->name : "?";
    if (!u || !cpu) {
        snprintf(why, n, "no unit");
        return -1;
    }
    if (u->abi_version != RL_ABI_VERSION || u->ctx_size != cpu->ctx_size) {
        snprintf(why, n, "unit %s built for ABI version %u and a %u-byte context, the runtime has %u and %u", name,
                 u->abi_version, u->ctx_size, RL_ABI_VERSION, cpu->ctx_size);
        return -1;
    }
    if (!live.have_image || memcmp(u->image_id, live.image, RL_IMAGE_ID_BYTES)) {
        snprintf(why, n, "unit %s was lifted from a different image set", name);
        return -1;
    }
    if (unit_unmarked(u)) {
        snprintf(why, n, "unit %s sets no write marks, which this runtime needs; rebuild it with this relift", name);
        return -1;
    }
    uint32_t sh = cpu->code_shift;
    for (uint32_t i = 0; i < u->fn_count; i++) {
        uint64_t a = cx(u->fns[i].guest_addr);
        if (!u->fns[i].fn || a == UINT64_MAX || a < live.lo || ((a - live.lo) >> sh) >= live.count || (a & ((1ull << sh) - 1))) {
            snprintf(why, n, "unit %s: entry 0x%llx is outside the code range or misaligned", name, (unsigned long long)a);
            return -1;
        }
        if (i && u->fns[i - 1].guest_addr >= u->fns[i].guest_addr) {
            snprintf(why, n, "unit %s: entries are not sorted at 0x%llx", name, (unsigned long long)a);
            return -1;
        }
    }
    if (!pads_ok(cpu, u, why, n))
        return -1;
    host_set *hosts;
    if (hosts_prepare(&tx->state, &u, 1, &hosts) != 0) {
        snprintf(why, n, "unit %s: no memory to wrap its host functions", name);
        return -1;
    }
    if (hosts)
        tx->state.hosts = hosts;
    pad_set *pads;
    if (pads_prepare(&tx->state, &u, 1, &pads) != 0) {
        snprintf(why, n, "unit %s: no memory for its pad entries", name);
        return -1;
    }
    pads_take(&tx->state, pads);
    if (rl_startup_maps(tx, &u, 1) != 0) {
        snprintf(why, n, "unit %s: cannot register function maps", name);
        return -1;
    }
    for (uint32_t i = 0; i < u->fn_count; i++) {
        const rl_fn_entry *e = &u->fns[i];
        uint64_t first = (cx(e->guest_addr) - live.lo) >> sh;
        if (stage_slots(tx, (slot_write){first, 1, slot_fn(e), (e->flags & RL_FN_OVERRIDE) != 0}) != 0) {
            snprintf(why, n, "unit %s: no memory for dispatch slots", name);
            return -1;
        }
    }
    return 0;
}

int rl_unit_add(const rl_unit *u, char *why, size_t n)
{
    rl_startup *tx = rl_startup_begin();
    if (!tx) {
        snprintf(why, n, "registry busy or no memory for unit registration");
        return -1;
    }
    if (stage_hot(tx, u, why, n) != 0) {
        rl_startup_abort(tx);
        return -1;
    }
    return rl_startup_commit(tx);
}

/* The entry of u at guest address a, walking u's sorted entries from *k. */
static const rl_fn_entry *entry_at(const rl_unit *u, uint32_t *k, uint64_t a)
{
    while (*k < u->fn_count && u->fns[*k].guest_addr < a)
        (*k)++;
    return *k < u->fn_count && u->fns[*k].guest_addr == a ? &u->fns[*k] : NULL;
}

static const char *class_name(unsigned cls)
{
    switch (cls) {
    case RL_CODE_TRAP:
        return "trap";
    case RL_CODE_HOT:
        return "hot";
    case RL_CODE_COLD:
        return "cold";
    default:
        return "unknown";
    }
}

/* Checks map m against its units and the table; with fill, stores cold_first. */
static int code_map_walk(rl_startup *tx, dispatch *d, const rl_code_map *m, rl_fn cold_first, bool fill)
{
    uint32_t sh = rl_core_cpu()->code_shift;
    const char *name = m->module ? m->module : "?";
    if (m->version != RL_CODE_MAP_VERSION || !m->hot || !m->cold || !m->pages || !m->patterns) {
        rl_log(RL_LOG_ERROR, "dispatch", "code map of %s: version %u or its tables are wrong", name, m->version);
        return rl_startup_reject(tx);
    }
    uint64_t span = (uint64_t)m->page_count * RL_CODE_PAGE_SLOTS;
    if (m->lo < d->lo || (m->lo & ((1ull << sh) - 1)) || ((m->lo - d->lo) >> sh) + span > d->count) {
        rl_log(RL_LOG_ERROR, "dispatch", "code map of %s at 0x%llx is outside the dispatch table", name,
               (unsigned long long)m->lo);
        return rl_startup_reject(tx);
    }
    uint32_t kh = 0;
    uint64_t bad = 0, first = 0;
    unsigned first_cls = 0;
    bool first_hot = false, first_full = false;
    uint64_t base = (m->lo - d->lo) >> sh;
    for (uint32_t p = 0; p < m->page_count; p++) {
        if (m->pages[p] >= m->pattern_count) {
            rl_log(RL_LOG_ERROR, "dispatch", "code map of %s: page %u names pattern %u of %u", name, p, m->pages[p],
                   m->pattern_count);
            return rl_startup_reject(tx);
        }
        const uint8_t *pat = m->patterns + (size_t)m->pages[p] * RL_CODE_PAGE_BYTES;
        for (uint32_t s = 0; s < RL_CODE_PAGE_SLOTS; s++) {
            uint64_t i = (uint64_t)p * RL_CODE_PAGE_SLOTS + s;
            uint64_t a = m->lo + (i << sh);
            unsigned cls = (pat[s / 4] >> (2 * (s % 4))) & 3u;
            const rl_fn_entry *h = entry_at(m->hot, &kh, a);
            rl_fn *slot = &d->table[base + i];
            if (fill) {
                if (cls == RL_CODE_COLD && cold_first) {
                    d->cold[base + i] = *slot;
                    *slot = cold_first;
                }
                continue;
            }
            bool ok = cls == RL_CODE_HOT    ? h && *slot
                      : cls == RL_CODE_COLD ? !h && *slot
                      : cls == RL_CODE_TRAP ? !h && !*slot
                                            : false;
            if (!ok && !bad++) {
                first = a;
                first_cls = cls;
                first_hot = h != NULL;
                first_full = *slot != NULL;
            }
        }
    }
    if (bad) {
        rl_log(RL_LOG_ERROR, "dispatch",
               "code map of %s: %llu slots disagree with its units, the first at 0x%llx (class %s, hot entry %s, slot %s)",
               name, (unsigned long long)bad, (unsigned long long)first, class_name(first_cls), first_hot ? "yes" : "no",
               first_full ? "set" : "empty");
        return rl_startup_reject(tx);
    }
    return 0;
}

int rl_startup_code_maps(rl_startup *tx, const rl_code_map *const *maps, uint32_t count, rl_fn cold_first)
{
    if (!tx || tx != owner || tx->failed)
        return rl_startup_reject(tx);
    dispatch *d = &tx->state;
    if (!rl_core_cpu() || !d->table) {
        rl_log(RL_LOG_ERROR, "dispatch", "code maps registered before the units");
        return rl_startup_reject(tx);
    }
    if (d->windows && count) {
        rl_log(RL_LOG_ERROR, "dispatch", "code maps are not taken under code windows yet");
        return rl_startup_reject(tx);
    }
    if (count && !maps)
        return rl_startup_reject(tx);
    if (count && (tx->used || cold_first) && materialize(tx) != 0)
        return -1;
    for (uint32_t k = 0; k < count; k++)
        if (!maps[k] || code_map_walk(tx, d, maps[k], cold_first, false) != 0)
            return rl_startup_reject(tx);
    if (cold_first && count) {
        if (d->cold != live.cold)
            free(d->cold);
        d->cold = calloc(d->count, sizeof *d->cold);
        if (!d->cold)
            return rl_startup_reject(tx);
        d->cold_first = cold_first;
    }
    for (uint32_t k = 0; k < count; k++)
        code_map_walk(tx, d, maps[k], cold_first, true);
    d->maps = maps;
    d->map_count = count;
    return 0;
}

int rl_code_maps_register(const rl_code_map *const *maps, uint32_t count, rl_fn cold_first)
{
    rl_startup *tx = rl_startup_begin();
    rl_startup_code_maps(tx, maps, count, cold_first);
    return rl_startup_commit(tx);
}

static int code_class(uint64_t a, const char **module)
{
    const rl_cpu_desc *cpu = rl_core_cpu();
    if (!cpu)
        return -1;
    for (uint32_t k = 0; k < live.map_count; k++) {
        const rl_code_map *m = live.maps[k];
        if (a < m->lo)
            continue;
        uint64_t i = (a - m->lo) >> cpu->code_shift;
        if (i >= (uint64_t)m->page_count * RL_CODE_PAGE_SLOTS)
            continue;
        uint32_t p = (uint32_t)(i / RL_CODE_PAGE_SLOTS), s = (uint32_t)(i % RL_CODE_PAGE_SLOTS);
        if (m->pages[p] >= m->pattern_count)
            return -1;
        const uint8_t *pat = m->patterns + (size_t)m->pages[p] * RL_CODE_PAGE_BYTES;
        if (module)
            *module = m->module;
        return (pat[s / 4] >> (2 * (s % 4))) & 3;
    }
    return -1;
}

int rl_code_class(uint64_t a, const char **module)
{
    lock_registry();
    int cls = code_class(a, module);
    unlock_registry();
    return cls;
}

rl_fn rl_core_cold(uint64_t target)
{
    const rl_cpu_desc *cpu = rl_core_cpu();
    uint64_t x = cx(target);
    if (!live.cold || !cpu || x == UINT64_MAX || x < live.lo)
        return NULL;
    uint64_t i = (x - live.lo) >> cpu->code_shift;
    if (i >= live.count || !live.cold[i])
        return NULL;
    rl_fn f = live.cold[i];
    rl_fn expect = live.cold_first;
    if (__atomic_compare_exchange_n(&live.table[i], &expect, f, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        const char *mod = "?";
        uint64_t off = target;
        for (uint32_t k = 0; k < live.map_count; k++) {
            const rl_code_map *m = live.maps[k];
            if (target >= m->lo && ((target - m->lo) >> cpu->code_shift) < (uint64_t)m->page_count * RL_CODE_PAGE_SLOTS) {
                mod = m->module ? m->module : "?";
                off = target - m->lo;
            }
        }
        rl_log(RL_LOG_INFO, "cold", "first entry to cold code at 0x%llx (%s+0x%llx)", (unsigned long long)target, mod,
               (unsigned long long)off);
    }
    return f;
}

rl_miss_info rl_core_miss_classify(rl_ctx *c, uint64_t target, uintptr_t host_ret)
{
    const rl_cpu_desc *cpu = rl_core_cpu();
    rl_miss_info m = { target, RL_SITE_NONE, RL_MISS_ENTRY, 0 };
    rl_fn_hit h;
    if (host_ret && rl_fn_find_host(host_ret - 1, &h)) {
        m.reason = RL_MISS_CALL;
        m.host_ret = host_ret;
        if (cpu && cpu->call_site)
            m.site = cpu->call_site(c);
    }
    return m;
}

int rl_core_miss_at(rl_ctx *c, uint8_t *mem, const rl_miss_info *m)
{
    (void)mem;
    char what[160];
    if (rl_code_class(m->target, NULL) == RL_CODE_TRAP) {
        snprintf(what, sizeof what, "guest 0x%llx holds no instruction (padding or data)",
                 (unsigned long long)m->target);
        rl_report_stop(c, "no instruction", what, m, NULL, 0);
    } else {
        snprintf(what, sizeof what, "no function at guest 0x%llx", (unsigned long long)m->target);
        rl_report_stop(c, "missed code", what, m, NULL, 0);
    }
    return rl_pend_exit_process(c, RL_EXIT_SOFTWARE);
}

int rl_core_miss(rl_ctx *c, uint8_t *mem, uint64_t target, uintptr_t host_ret)
{
    rl_code_bind(1);
    const rl_cpu_desc *cpu = rl_core_cpu();
    if (cpu && cpu->miss_lookup && !host_ret) {
        rl_fn f = cpu->miss_lookup(c, target);
        if (f)
            return (int)f(c, mem);
    }
    rl_miss_info m = rl_core_miss_classify(c, target, host_ret);
    return rl_core_miss_at(c, mem, &m);
}

_Noreturn void rl_bad_resume(rl_ctx *c, uint8_t *mem, uint64_t fn_guest_addr)
{
    (void)mem;
    rl_miss_info m = { rl_common(c)->pend.pc, RL_SITE_NONE, RL_MISS_RESUME, 0 };
    char what[160];
    snprintf(what, sizeof what, "landing pad 0x%llx has no case in function 0x%llx",
             (unsigned long long)rl_common(c)->pend.pc, (unsigned long long)fn_guest_addr);
    rl_report_stop(c, "bad resume", what, &m, NULL, 0);
    rl_process_exit(RL_EXIT_SOFTWARE);
    rl_finish_exit(RL_EXIT_SOFTWARE);
}