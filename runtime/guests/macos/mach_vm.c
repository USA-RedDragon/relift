/**
 * @file mach_vm.c
 * @brief The Mach VM layer on relift's guest space, as the Mac's kernel answers an ordinary process (oracle vm1.c,
 * vm2.c and vm3.c on Mac14,3, macOS 26.4.1, arm64 and x86_64 under Rosetta).
 *
 * relift's space (rl_vm) knows which pages are mapped and their current protection. The Mac's map entries also carry
 * a maximum protection, an inheritance, a user tag (VM_MAKE_TAG), a behavior, a purgeable state and the object they
 * map; this file keeps those in a table of page ranges beside the space. A mapped page the table does not cover reads
 * as the Mac's fresh private mapping: maximum VM_PROT_ALL, inheritance copy, no tag (the stack's VM_MEMORY_STACK).
 *
 * Shared memory (a named entry mapped again, a remap with copy FALSE) is real sharing where the host allows it: the
 * pages move into a host shared-memory object (rl_shm) mapped at both addresses, so a write through either is seen
 * through the other. Where it does not (an object offset other than 0, a host page larger than the guest page, a
 * host without shared memory), the second mapping gets a copy, the gap GAPS.md names.
 *
 * Residency is not knowable from relift's space, so every mapped page counts as resident and dirty: region info says
 * SM_PRIVATE with one reference and the region's pages resident where the Mac says SM_EMPTY for untouched memory,
 * and the page queries answer present, referenced and dirty.
 */
#include "mach_vm.h"
#include "mach_ipc.h"

#include <stdlib.h>
#include <string.h>

enum {
    PROT_ALL = 7,
    PROT_COPY = 0x10,
    INH_SHARE = 0,
    INH_COPY = 1,
    INH_NONE = 2,
    SM_COW = 1,
    SM_PRIVATE = 2,
    SM_EMPTY = 3,
    SM_TRUESHARED = 5,
    TAG_STACK = 30,
    TAG_SHARED_PMAP = 32,
    PURG_NONE = -1,
    PURG_VOLATILE = 1,
    PURG_EMPTY = 2,
    PURG_DENY = 3,
    PURG_ALL_MASKS = 0x13773,
    OBJECTS = 1024,
    ENTRIES = 1024,
    MAP_MEM_NAMED_CREATE = 0x20000,
    MAP_MEM_USE_DATA_ADDR = 0x100000,
    MAP_MEM_VM_COPY = 0x200000,
    FLAGS_ANYWHERE = 0x1,
    FLAGS_PURGABLE = 0x2,
    FLAGS_OVERWRITE = 0x4000,
    FLAGS_RETURN_DATA_ADDR = 0x100000,
    FLAGS_USER_ALLOCATE = 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x80 | 0x1000 | 0x2000 | 0x4000 | 0x70000 | 0x400000 |
                          (int32_t)0xff000000,
    FLAGS_USER_MAP = FLAGS_USER_ALLOCATE | 0x800000 | FLAGS_RETURN_DATA_ADDR,
    FLAGS_USER_REMAP = 0x1 | 0x8 | 0x4000 | FLAGS_RETURN_DATA_ADDR | 0x20 | 0x40,
    SYNC_ASYNCHRONOUS = 0x1,
    SYNC_SYNCHRONOUS = 0x2,
    SYNC_CONTIGUOUS = 0x20,
    MATTR_CACHE = 1,
    PAGE_PRESENT_REF_DIRTY = 0x1 | 0x4 | 0x8,
};

/** @brief The lowest address a fixed mapping may take: the Mac keeps the first 4 GiB of a 64-bit task out of its map
 * (oracle vm3.c: a fixed vm_map at 0x10000 is KERN_INVALID_ADDRESS). */
#define MAP_MIN 0x100000000ull

/** @brief The arm64 commpage's place in the map as mach_vm_region reports it: one 1 GiB entry with no access (the
 * commpage itself is nested, not an entry). Under Rosetta the commpage is no region at all. */
#define COMM_LO 0xfc0000000ull
#define COMM_HI 0x1000000000ull

/** @brief A range of pages and the Mach attributes of the map entry it is part of. obj is 0 for private memory, else
 * the shared object's index plus one, off the range's offset in its object. base names the private object (the
 * allocation the range came from), for the object id and the purgeable state they share. */
typedef struct vattr {
    uint64_t lo, hi, base, off;
    uint32_t obj;
    int32_t purg;
    uint8_t max, inh, tag, beh, shared;
} vattr;

/** @brief A memory object several mappings or named entries share: host shared memory, or for a host without it a
 * buffer only copies come from. */
typedef struct vobj {
    bool used, has_shm;
    rl_shm shm;
    uint8_t *bytes;
    uint64_t size;
} vobj;

/** @brief A named entry (mach_make_memory_entry): a window of an object and the protection it allows. dead is set
 * when its port's last send right goes (from the port space, under its own lock). */
typedef struct ventry {
    bool used;
    int dead;
    uint32_t obj;
    uint64_t off, size;
    uint32_t prot;
} ventry;

static vattr *g_a;
static uint32_t g_na, g_cap;
static vobj g_o[OBJECTS];
static ventry g_e[ENTRIES];
static int g_lock;

static void lock(void)
{
    while (__atomic_test_and_set(&g_lock, __ATOMIC_ACQUIRE))
        ;
}

static void unlock(void) { __atomic_clear(&g_lock, __ATOMIC_RELEASE); }

static uint64_t trunc_pg(uint64_t a) { return a & ~(MAC_PAGE - 1); }
static uint64_t round_pg(uint64_t a) { return (a + MAC_PAGE - 1) & ~(MAC_PAGE - 1); }
static bool round_overflows(uint64_t at, uint64_t size) { return size > UINT64_MAX - at || at + size > UINT64_MAX - (MAC_PAGE - 1); }
static uint64_t min64(uint64_t a, uint64_t b) { return a < b ? a : b; }

static uint32_t prot_of(uint32_t perm)
{
    return (perm & RL_VM_R ? 1u : 0) | (perm & RL_VM_W ? 2u : 0) | (perm & RL_VM_X ? 4u : 0);
}

static uint32_t hash32(uint64_t v)
{
    v ^= v >> 33;
    v *= 0xff51afd7ed558ccdull;
    v ^= v >> 33;
    return (uint32_t)v | 1u;
}

/** @brief Whether address a is in relift's space and mapped, the x86_64 commpage left out (Rosetta reports none). */
static bool is_mapped_block(const rl_vm_block *b)
{
#if defined(RL_MAC_X64)
    if (b->addr < MAC_COMMPAGE + MAC_PAGE && b->addr + b->size > MAC_COMMPAGE)
        return false;
#endif
    return b->tag || b->perm;
}

/** @brief The mapped block holding a, or the lowest one above it (from the block start when it holds a). */
static bool next_block(uint64_t a, rl_vm_block *out)
{
    const uint64_t top = 1ull << 47, span = 1ull << RL_SLOT_SHIFT;
    while (a < top) {
        if (!rl_vm_contains(&mac.vm, a, 1)) {
            if (!mac.vm.slot)
                return false;
            a = (a | (span - 1)) + 1;
            continue;
        }
        rl_vm_block b = rl_vm_query(&mac.vm, a);
        if (b.addr + b.size <= a)
            return false;
        if (is_mapped_block(&b)) {
            *out = b;
            return true;
        }
        a = b.addr + b.size;
    }
    return false;
}

/** @brief Whether every page of [lo, hi) is mapped. */
static bool all_mapped(uint64_t lo, uint64_t hi)
{
    while (lo < hi) {
        rl_vm_block b;
        if (!next_block(lo, &b) || b.addr > lo)
            return false;
        lo = b.addr + b.size;
    }
    return true;
}

/** @brief Whether any page of [lo, hi) is mapped. */
static bool any_mapped(uint64_t lo, uint64_t hi)
{
    rl_vm_block b;
    return lo < hi && next_block(lo, &b) && b.addr < hi;
}

static bool grow(void)
{
    if (g_na < g_cap)
        return true;
    uint32_t n = g_cap ? g_cap * 2 : 64;
    vattr *v = realloc(g_a, n * sizeof *v);
    if (!v)
        return false;
    g_a = v;
    g_cap = n;
    return true;
}

/** @brief The index of the first entry whose end lies above a. */
static uint32_t at_index(uint64_t a)
{
    uint32_t lo = 0, hi = g_na;
    while (lo < hi) {
        uint32_t m = (lo + hi) / 2;
        if (g_a[m].hi <= a)
            lo = m + 1;
        else
            hi = m;
    }
    return lo;
}

static vattr *at_find(uint64_t a)
{
    uint32_t i = at_index(a);
    return i < g_na && g_a[i].lo <= a ? &g_a[i] : NULL;
}

static void at_insert_at(uint32_t i, vattr v)
{
    if (!grow())
        return;
    memmove(&g_a[i + 1], &g_a[i], (g_na - i) * sizeof *g_a);
    g_a[i] = v;
    g_na++;
}

/** @brief Splits the entry holding a so that none straddles it. */
static void at_split(uint64_t a)
{
    uint32_t i = at_index(a);
    if (i >= g_na || g_a[i].lo >= a)
        return;
    vattr v = g_a[i];
    v.off += a - v.lo;
    v.lo = a;
    g_a[i].hi = a;
    at_insert_at(i + 1, v);
}

static void at_remove(uint64_t lo, uint64_t hi)
{
    at_split(lo);
    at_split(hi);
    uint32_t i = at_index(lo), j = i;
    while (j < g_na && g_a[j].lo < hi)
        j++;
    memmove(&g_a[i], &g_a[j], (g_na - j) * sizeof *g_a);
    g_na -= j - i;
}

static bool same_attrs(const vattr *a, const vattr *b)
{
    return a->hi == b->lo && a->base == b->base && a->obj == b->obj && a->off + (a->hi - a->lo) == b->off &&
           a->purg == b->purg && a->max == b->max && a->inh == b->inh && a->tag == b->tag && a->beh == b->beh &&
           a->shared == b->shared;
}

static void at_merge(void)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < g_na; i++) {
        if (n && same_attrs(&g_a[n - 1], &g_a[i]))
            g_a[n - 1].hi = g_a[i].hi;
        else
            g_a[n++] = g_a[i];
    }
    g_na = n;
}

static uint8_t default_tag(uint64_t a)
{
    return a >= MAC_STACK_TOP - MAC_STACK_SIZE && a < MAC_STACK_TOP ? TAG_STACK : 0;
}

static vattr fresh_attrs(uint64_t lo, uint64_t hi)
{
    return (vattr){ .lo = lo, .hi = hi, .base = lo, .purg = PURG_NONE, .max = PROT_ALL, .inh = INH_COPY, .tag = default_tag(lo) };
}

/** @brief Records attributes for [lo, hi) (replacing whatever the table held there). */
static void at_put(vattr v)
{
    at_remove(v.lo, v.hi);
    at_insert_at(at_index(v.lo), v);
    at_merge();
}

/** @brief Makes every mapped page of [lo, hi) covered by an entry (fresh attributes where none was) with entries
 * split at lo and hi, so the caller can change the entries inside. */
static void at_cover(uint64_t lo, uint64_t hi)
{
    for (uint64_t a = lo; a < hi;) {
        rl_vm_block b;
        if (!next_block(a, &b) || b.addr >= hi)
            break;
        uint64_t s = b.addr > a ? b.addr : a, e = min64(b.addr + b.size, hi);
        while (s < e) {
            uint32_t i = at_index(s);
            if (i < g_na && g_a[i].lo <= s) {
                s = g_a[i].hi;
                continue;
            }
            uint64_t gap_end = i < g_na && g_a[i].lo < e ? g_a[i].lo : e;
            at_insert_at(i, fresh_attrs(s, gap_end));
            s = gap_end;
        }
        a = e;
    }
    at_split(lo);
    at_split(hi);
}

/** @brief The attributes of mapped page a: its entry's, or a fresh mapping's. */
static vattr attrs_at(uint64_t a)
{
    vattr *v = at_find(a);
    if (v)
        return *v;
    rl_vm_block b = rl_vm_query(&mac.vm, a);
    return fresh_attrs(b.addr, b.addr + b.size);
}

static bool obj_referenced(uint32_t obj)
{
    for (uint32_t i = 0; i < g_na; i++)
        if (g_a[i].obj == obj)
            return true;
    for (uint32_t i = 0; i < ENTRIES; i++)
        if (g_e[i].used && g_e[i].obj == obj)
            return true;
    return false;
}

static void obj_free(uint32_t obj)
{
    vobj *o = &g_o[obj - 1];
    if (o->has_shm)
        rl_shm_destroy(&o->shm);
    free(o->bytes);
    memset(o, 0, sizeof *o);
}

/** @brief Frees the entries whose ports died and the objects nothing refers to any more. */
static void collect(void)
{
    for (uint32_t i = 0; i < ENTRIES; i++)
        if (g_e[i].used && __atomic_load_n(&g_e[i].dead, __ATOMIC_ACQUIRE))
            memset(&g_e[i], 0, sizeof g_e[i]);
    for (uint32_t i = 0; i < OBJECTS; i++)
        if (g_o[i].used && !obj_referenced(i + 1))
            obj_free(i + 1);
}

/** @brief A new object of size bytes (page rounded), zero filled: host shared memory where the host has it. */
static uint32_t obj_new(uint64_t size)
{
    for (uint32_t i = 0; i < OBJECTS; i++) {
        vobj *o = &g_o[i];
        if (o->used)
            continue;
        memset(o, 0, sizeof *o);
        o->size = round_pg(size);
        if (rl_shm_create(&o->shm, o->size) == 0) {
            o->has_shm = true;
        } else {
            o->bytes = calloc(1, (size_t)o->size);
            if (!o->bytes)
                return 0;
        }
        o->used = true;
        return i + 1;
    }
    return 0;
}

static uint8_t *obj_data(uint32_t obj) { return g_o[obj - 1].has_shm ? g_o[obj - 1].shm.host : g_o[obj - 1].bytes; }

/** @brief Unmaps every mapped page of [lo, hi) and drops its attributes. */
static void drop_range(uint64_t lo, uint64_t hi)
{
    for (uint64_t a = lo; a < hi;) {
        rl_vm_block b;
        if (!next_block(a, &b) || b.addr >= hi)
            break;
        uint64_t s = b.addr > a ? b.addr : a, e = min64(b.addr + b.size, hi);
        rl_vm_set(&mac.vm, s, e - s, RL_VM_NONE, 0, RL_VM_DISCARD);
        a = e;
    }
    at_remove(lo, hi);
}

/** @brief Maps len fresh zero pages with protection prot at *at: anywhere (with alignment mask), or at the page
 * holding *at, replacing what is there with OVERWRITE. */
static int32_t place(uint64_t *at, uint64_t len, uint64_t mask, int32_t flags, uint32_t prot)
{
    if (flags & FLAGS_ANYWHERE) {
        uint64_t a = mac_map_anon(0, len, mask, 1, prot);
        if (!a)
            return VMK_NO_SPACE;
        *at = a;
        return 0;
    }
    uint64_t a = trunc_pg(*at);
    if (len > UINT64_MAX - a)
        return VMK_INVALID_ARGUMENT;
    if (a < MAP_MIN)
        return VMK_INVALID_ADDRESS;
    if (any_mapped(a, a + len)) {
        if (!(flags & FLAGS_OVERWRITE))
            return VMK_NO_SPACE;
        drop_range(a, a + len);
    }
    if (mac_beyond_window(a, len) || rl_vm_set(&mac.vm, a, len, mac_vm_perm(prot), 1, RL_VM_FRESH) != 0)
        return VMK_NO_SPACE;
    *at = a;
    return 0;
}

int32_t mac_vm_allocate(uint64_t *at, uint64_t size, int32_t flags)
{
    if (flags & ~FLAGS_USER_ALLOCATE)
        return VMK_INVALID_ARGUMENT;
    if (!size) {
        *at = 0;
        return 0;
    }
    if (size > UINT64_MAX - (MAC_PAGE - 1))
        return VMK_INVALID_ARGUMENT;
    uint64_t len = round_pg(size);
    lock();
    collect();
    int32_t kr = place(at, len, 0, flags, 3);
    if (!kr) {
        vattr v = fresh_attrs(*at, *at + len);
        v.tag = (uint8_t)((uint32_t)flags >> 24);
        v.purg = flags & FLAGS_PURGABLE ? 0 : PURG_NONE;
        at_put(v);
    }
    unlock();
    return kr;
}

int32_t mac_vm_deallocate(uint64_t at, uint64_t size)
{
    if (round_overflows(at, size))
        return VMK_INVALID_ARGUMENT;
    if (!size)
        return 0;
    lock();
    drop_range(trunc_pg(at), round_pg(at + size));
    collect();
    unlock();
    return 0;
}

void mac_vm_forget(uint64_t at, uint64_t size)
{
    if (!size || round_overflows(at, size))
        return;
    lock();
    at_remove(trunc_pg(at), round_pg(at + size));
    collect();
    unlock();
}

void mac_vm_set_tag(uint64_t at, uint64_t size, uint32_t tag)
{
    if (!size || round_overflows(at, size))
        return;
    uint64_t lo = trunc_pg(at), hi = round_pg(at + size);
    lock();
    at_cover(lo, hi);
    for (uint32_t i = at_index(lo); i < g_na && g_a[i].lo < hi; i++)
        g_a[i].tag = (uint8_t)tag;
    at_merge();
    unlock();
}

void mac_vm_reset(void)
{
    lock();
    g_na = 0;
    memset(g_e, 0, sizeof g_e);
    for (uint32_t i = 0; i < OBJECTS; i++)
        if (g_o[i].used)
            obj_free(i + 1);
    unlock();
}

/** @brief Gives every mapped page of [lo, hi) back its private copy of the bytes it maps (VM_PROT_COPY, or the last
 * link to a shared object going). */
static void privatize(uint64_t lo, uint64_t hi)
{
    for (uint32_t i = at_index(lo); i < g_na && g_a[i].lo < hi; i++) {
        vattr *v = &g_a[i];
        if (!v->obj)
            continue;
        uint64_t n = v->hi - v->lo;
        uint8_t *tmp = malloc((size_t)n);
        if (!tmp)
            continue;
        rl_vm_block b = rl_vm_query(&mac.vm, v->lo);
        rl_vm_kernel_read(&mac.vm, tmp, v->lo, n);
        rl_vm_set(&mac.vm, v->lo, n, RL_VM_NONE, 0, RL_VM_DISCARD);
        rl_vm_set(&mac.vm, v->lo, n, b.perm, 1, RL_VM_FRESH);
        rl_vm_kernel_write(&mac.vm, v->lo, tmp, n);
        free(tmp);
        v->obj = 0;
        v->off = 0;
        v->shared = 0;
        v->base = v->lo;
    }
}

int32_t mac_vm_protect(uint64_t at, uint64_t size, bool set_max, int32_t prot)
{
    if (round_overflows(at, size) || ((uint32_t)prot & ~(uint32_t)(PROT_ALL | PROT_COPY)))
        return VMK_INVALID_ARGUMENT;
    if (!size)
        return 0;
    uint32_t p = (uint32_t)prot & PROT_ALL;
    uint64_t lo = trunc_pg(at), hi = round_pg(at + size);
    lock();
    int32_t kr = 0;
    if (!all_mapped(lo, hi))
        kr = VMK_INVALID_ADDRESS;
#if !defined(RL_MAC_X64)
    if (!kr && !set_max && (p & 6) == 6)
        kr = VMK_PROTECTION_FAILURE;
#endif
    if (!kr) {
        at_cover(lo, hi);
        for (uint32_t i = at_index(lo); i < g_na && g_a[i].lo < hi && !kr; i++)
            if (p & ~(uint32_t)g_a[i].max)
                kr = VMK_PROTECTION_FAILURE;
    }
    if (!kr && (prot & PROT_COPY))
        privatize(lo, hi);
    for (uint32_t i = at_index(lo); !kr && set_max && i < g_na && g_a[i].lo < hi; i++)
        g_a[i].max = (uint8_t)p;
    for (uint64_t a = lo; !kr && a < hi;) {
        rl_vm_block b = rl_vm_query(&mac.vm, a);
        uint64_t e = min64(b.addr + b.size, hi);
        uint32_t cur = set_max ? prot_of(b.perm) & p : p;
        if (rl_vm_set(&mac.vm, a, e - a, mac_vm_perm(cur), 1, RL_VM_KEEP) != 0)
            kr = VMK_NO_SPACE;
        a = e;
    }
    at_merge();
    unlock();
    return kr;
}

int32_t mac_vm_inherit(uint64_t at, uint64_t size, int32_t inheritance)
{
    if ((uint32_t)inheritance > INH_NONE || round_overflows(at, size))
        return VMK_INVALID_ARGUMENT;
    if (!size)
        return 0;
    uint64_t lo = trunc_pg(at), hi = round_pg(at + size);
    lock();
    at_cover(lo, hi);
    for (uint32_t i = at_index(lo); i < g_na && g_a[i].lo < hi; i++)
        g_a[i].inh = (uint8_t)inheritance;
    at_merge();
    unlock();
    return 0;
}

/**
 * @brief mach_vm_behavior_set: the access hints (default, random, sequential, reverse sequential) are kept and
 * reported; the others ask the kernel to act now or later and change nothing relift can see (the contents of
 * free and reusable pages are kept, which the Mac allows). VM_BEHAVIOR_PAGEOUT is a development kernel's and
 * VM_BEHAVIOR_ZERO answers KERN_PROTECTION_FAILURE on the Mac (oracle vm1.c, arm64).
 */
int32_t mac_vm_behavior_set(uint64_t at, uint64_t size, int32_t behavior)
{
    if (behavior < 0 || behavior > 12 || behavior == 11 || round_overflows(at, size))
        return VMK_INVALID_ARGUMENT;
    if (!size)
        return 0;
    uint64_t lo = trunc_pg(at), hi = round_pg(at + size);
    lock();
    int32_t kr = all_mapped(lo, hi) ? 0 : VMK_NO_SPACE;
    if (!kr && behavior == 12)
        kr = VMK_PROTECTION_FAILURE;
    if (!kr && behavior <= 3) {
        at_cover(lo, hi);
        for (uint32_t i = at_index(lo); i < g_na && g_a[i].lo < hi; i++)
            g_a[i].beh = (uint8_t)behavior;
        at_merge();
    }
    unlock();
    return kr;
}

/** @brief mach_vm_msync: anonymous memory has nothing to write back; a hole fails only with VM_SYNC_CONTIGUOUS. */
int32_t mac_vm_msync(uint64_t at, uint64_t size, int32_t flags)
{
    if ((flags & (SYNC_ASYNCHRONOUS | SYNC_SYNCHRONOUS)) == (SYNC_ASYNCHRONOUS | SYNC_SYNCHRONOUS) ||
        round_overflows(at, size))
        return VMK_INVALID_ARGUMENT;
    if (!size || !(flags & SYNC_CONTIGUOUS))
        return 0;
    lock();
    bool ok = all_mapped(trunc_pg(at), round_pg(at + size));
    unlock();
    return ok ? 0 : VMK_INVALID_ADDRESS;
}

/** @brief Zero fills the pages of every purgeable entry of object base (all purgeable volatile objects with base 0)
 * and marks them empty, as the Mac does when it purges. */
static void purge(uint64_t base, bool all_volatile)
{
    for (uint32_t i = 0; i < g_na; i++) {
        vattr *v = &g_a[i];
        if (v->purg == PURG_NONE || (all_volatile ? v->purg != PURG_VOLATILE : v->base != base))
            continue;
        rl_vm_block b = rl_vm_query(&mac.vm, v->lo);
        rl_vm_set(&mac.vm, v->lo, v->hi - v->lo, b.perm, 1, RL_VM_DISCARD);
        v->purg = PURG_EMPTY;
    }
}

/**
 * @brief mach_vm_purgable_control: the state of a purgeable object (VM_FLAGS_PURGABLE) is kept and reported. The
 * layer never purges on its own, so a volatile object keeps its contents until the program asks: setting
 * VM_PURGABLE_EMPTY and VM_PURGABLE_PURGE_ALL (every volatile object) zero the pages and leave them empty, as on
 * the Mac (oracle vm1.c). The new state's other bits (group, behavior, ordering) are accepted and not reported.
 */
int32_t mac_vm_purgable(uint64_t at, int32_t control, int32_t *state)
{
    if (control == 2) {
        lock();
        purge(0, true);
        at_merge();
        unlock();
        return 0;
    }
    if (control != 0 && control != 1)
        return VMK_INVALID_ARGUMENT;
    if (control == 0 && (((uint32_t)*state & ~(uint32_t)PURG_ALL_MASKS) || (*state & 3) == PURG_DENY))
        return VMK_INVALID_ARGUMENT;
    lock();
    int32_t kr = 0;
    vattr *v = NULL;
    rl_vm_block b;
    if (!next_block(trunc_pg(at), &b) || b.addr > trunc_pg(at))
        kr = VMK_INVALID_ADDRESS;
    else if (!(v = at_find(at)) || v->purg == PURG_NONE)
        kr = VMK_INVALID_ARGUMENT;
    if (!kr) {
        int32_t old = v->purg;
        if (control == 0) {
            int32_t now = *state & 3;
            uint64_t base = v->base;
            for (uint32_t i = 0; i < g_na; i++)
                if (g_a[i].base == base && g_a[i].purg != PURG_NONE)
                    g_a[i].purg = now;
            if (now == PURG_EMPTY)
                purge(base, false);
            at_merge();
        }
        *state = old;
    }
    unlock();
    return kr;
}

int32_t mac_vm_machine_attribute(uint64_t at, uint64_t size, int32_t attribute, int32_t *value)
{
    (void)value;
    if (round_overflows(at, size))
        return VMK_INVALID_ARGUMENT;
    if (attribute != MATTR_CACHE)
        return VMK_INVALID_ADDRESS;
    lock();
    bool ok = !size || all_mapped(trunc_pg(at), round_pg(at + size));
    unlock();
    return ok ? 0 : VMK_INVALID_ADDRESS;
}

/** @brief Maps len bytes of object obj from offset off at at (fresh, already placed) shared when the host can, else
 * as a copy; true when shared. */
static bool map_object(uint64_t at, uint64_t len, uint32_t obj, uint64_t off, uint32_t prot)
{
    vobj *o = &g_o[obj - 1];
    if (o->has_shm && off == 0 && len <= o->shm.size && rl_vm_map_shm(&mac.vm, at, len, &o->shm) == 0) {
        rl_vm_set(&mac.vm, at, len, mac_vm_perm(prot), 1, RL_VM_KEEP);
        return true;
    }
    rl_vm_set(&mac.vm, at, len, mac_vm_perm(prot), 1, RL_VM_KEEP);
    rl_vm_kernel_write(&mac.vm, at, obj_data(obj) + off, len);
    return false;
}

/** @brief Copies len bytes from src into the freshly placed at. */
static void copy_pages(uint64_t at, uint64_t src, uint64_t len)
{
    uint8_t buf[4096];
    for (uint64_t k = 0; k < len; k += sizeof buf) {
        uint64_t n = min64(sizeof buf, len - k);
        rl_vm_kernel_read(&mac.vm, buf, src + k, n);
        rl_vm_kernel_write(&mac.vm, at + k, buf, n);
    }
}

/**
 * @brief Makes [s, e) (mapped, not yet shared) the start of a new shared object: its bytes move into host shared
 * memory mapped where they were, each page keeping its protection. The object, or 0 when the host cannot (no shared
 * memory, or a host page larger than the range's alignment).
 */
static uint32_t share_range(uint64_t s, uint64_t e)
{
    vattr *v = at_find(s);
    if (v && v->obj && v->off == 0 && v->hi >= e)
        return v->obj;
    for (uint32_t i = at_index(s); i < g_na && g_a[i].lo < e; i++)
        if (g_a[i].obj)
            return 0;
    uint64_t hp = mac.vm.host_page;
    if ((s | e) & (hp - 1))
        return 0;
    uint32_t obj = obj_new(e - s);
    if (!obj)
        return 0;
    vobj *o = &g_o[obj - 1];
    if (!o->has_shm) {
        obj_free(obj);
        return 0;
    }
    rl_vm_kernel_read(&mac.vm, o->shm.host, s, e - s);
    uint32_t perm[64];
    uint64_t edge[65];
    uint32_t n = 0;
    for (uint64_t a = s; a < e && n < 64;) {
        rl_vm_block b = rl_vm_query(&mac.vm, a);
        edge[n] = a;
        perm[n++] = b.perm;
        a = min64(b.addr + b.size, e);
    }
    if (n == 64 || rl_vm_map_shm(&mac.vm, s, e - s, &o->shm) != 0) {
        obj_free(obj);
        return 0;
    }
    edge[n] = e;
    for (uint32_t i = 0; i < n; i++)
        rl_vm_set(&mac.vm, edge[i], edge[i + 1] - edge[i], perm[i], 1, RL_VM_KEEP);
    at_cover(s, e);
    for (uint32_t i = at_index(s); i < g_na && g_a[i].lo < e; i++) {
        g_a[i].obj = obj;
        g_a[i].off = g_a[i].lo - s;
    }
    at_merge();
    return obj;
}

int32_t mac_vm_map(uint64_t *at, uint64_t size, uint64_t mask, int32_t flags, int64_t entry, uint64_t off, bool copy,
                   int32_t cur, int32_t max, int32_t inheritance)
{
    if ((flags & ~FLAGS_USER_MAP) || (uint32_t)inheritance > INH_NONE || ((uint32_t)(cur | max) & ~(uint32_t)PROT_ALL))
        return VMK_INVALID_ARGUMENT;
    if (entry == MAC_VM_BAD_OBJECT)
        return VMK_INVALID_OBJECT;
    if (!size || size > UINT64_MAX - (MAC_PAGE - 1))
        return VMK_INVALID_ARGUMENT;
    uint64_t len = round_pg(size);
    cur &= max;
    lock();
    collect();
    ventry *e = NULL;
    int32_t kr = 0;
    if (entry >= 0) {
        e = entry < ENTRIES && g_e[entry].used ? &g_e[entry] : NULL;
        if (!e)
            kr = VMK_INVALID_OBJECT;
        else if (off > e->size || len > e->size - trunc_pg(off))
            kr = VMK_INVALID_ARGUMENT;
        else if ((uint32_t)(cur | max) & ~e->prot)
            kr = VMK_INVALID_RIGHT;
    }
    if (!kr)
        kr = place(at, len, mask, flags, (uint32_t)cur);
    if (!kr) {
        vattr v = fresh_attrs(*at, *at + len);
        v.max = (uint8_t)max;
        v.inh = (uint8_t)inheritance;
        v.tag = (uint8_t)((uint32_t)flags >> 24);
        if (!e && (flags & FLAGS_PURGABLE))
            v.purg = 0;
        if (e) {
            uint64_t o = e->off + trunc_pg(off);
            if (copy) {
                rl_vm_kernel_write(&mac.vm, *at, obj_data(e->obj) + o, len);
            } else if (map_object(*at, len, e->obj, o, (uint32_t)cur)) {
                v.obj = e->obj;
                v.off = o;
            }
        }
        at_put(v);
    }
    unlock();
    return kr;
}

int32_t mac_vm_remap(uint64_t *target, uint64_t size, uint64_t mask, int32_t flags, uint64_t src, bool copy,
                     int32_t *cur, int32_t *max, int32_t inheritance, bool fresh)
{
    if ((flags & ~FLAGS_USER_REMAP) || (uint32_t)inheritance > INH_NONE || !size || round_overflows(src, size))
        return VMK_INVALID_ARGUMENT;
    if (fresh && (((uint32_t)(*cur | *max) & ~(uint32_t)PROT_ALL) || (*cur & ~*max)))
        return VMK_INVALID_ARGUMENT;
    if (fresh && (*max & 6) == 6)
        return VMK_PROTECTION_FAILURE;
    uint64_t s = trunc_pg(src), e = round_pg(src + size), len = e - s;
    lock();
    collect();
    int32_t kr = all_mapped(s, e) ? 0 : VMK_INVALID_ADDRESS;
    vattr sa = { 0 };
    uint32_t scur = 0;
    if (!kr) {
        sa = attrs_at(s);
        scur = prot_of(rl_vm_query(&mac.vm, s).perm);
        if (fresh && !copy && (((uint32_t)*cur & ~scur) || ((uint32_t)*max & ~(uint32_t)sa.max)))
            kr = VMK_PROTECTION_FAILURE;
    }
    uint32_t pcur = fresh ? (uint32_t)*cur : scur, pmax = fresh ? (uint32_t)*max : sa.max;
    uint64_t at = *target;
    uint32_t obj = 0;
    if (!kr && !copy)
        obj = share_range(s, e);
    if (!kr)
        kr = place(&at, len, mask, flags, pcur);
    if (!kr) {
        vattr v = fresh_attrs(at, at + len);
        v.max = (uint8_t)pmax;
        v.inh = (uint8_t)inheritance;
        if (obj && map_object(at, len, obj, 0, pcur)) {
            v.obj = obj;
            v.shared = 1;
            for (uint32_t i = at_index(s); i < g_na && g_a[i].lo < e; i++)
                g_a[i].shared = 1;
        } else {
            copy_pages(at, s, len);
        }
        at_put(v);
        *target = at + (flags & FLAGS_RETURN_DATA_ADDR ? (src & (MAC_PAGE - 1)) : 0);
        *cur = (int32_t)pcur;
        *max = (int32_t)pmax;
    }
    collect();
    unlock();
    return kr;
}

int32_t mac_vm_read(uint64_t at, uint64_t size, uint64_t *copy)
{
    *copy = 0;
    if (!size)
        return 0;
    if (round_overflows(at, size) || !mac_user_span(at, size, RL_VM_R))
        return VMK_INVALID_ADDRESS;
    uint64_t c = mac_alloc(size, 3);
    if (!c)
        return VMK_NO_SPACE;
    copy_pages(c, at, size);
    *copy = c;
    return 0;
}

int32_t mac_vm_copy(uint64_t src, uint64_t size, uint64_t dst)
{
    if (!size)
        return 0;
    if (round_overflows(src, size) || round_overflows(dst, size) || !mac_user_span(src, size, RL_VM_R) ||
        !mac_user_span(dst, size, RL_VM_W))
        return VMK_INVALID_ADDRESS;
    uint8_t *tmp = malloc((size_t)size);
    if (!tmp)
        return VMK_NO_SPACE;
    rl_vm_kernel_read(&mac.vm, tmp, src, size);
    rl_vm_kernel_write(&mac.vm, dst, tmp, size);
    free(tmp);
    return 0;
}

/** @brief Fills r for the region holding a or above it (depth 0 shows the shared region as one submap). */
static bool region_of(uint64_t a, uint32_t depth, mac_vm_info *r)
{
    rl_vm_block b;
    if (!next_block(trunc_pg(a), &b))
        return false;
    memset(r, 0, sizeof *r);
#if !defined(RL_MAC_X64)
    if (b.addr >= COMM_LO && b.addr < COMM_HI) {
        *r = (mac_vm_info){ .addr = COMM_LO, .size = COMM_HI - COMM_LO, .inh = INH_COPY, .share_mode = SM_EMPTY };
        return true;
    }
#endif
    uint64_t clo = trunc_pg(mac.cache_base), chi = round_pg(mac.cache_base + mac.cache_size);
    bool in_cache = mac.cache_size && b.addr + b.size > clo && b.addr < chi;
    if (in_cache && depth == 0) {
        *r = (mac_vm_info){ .addr = clo, .size = chi - clo, .prot = 1, .max = 1, .inh = INH_SHARE, .tag = TAG_SHARED_PMAP,
                            .share_mode = SM_TRUESHARED, .ref_count = 1, .object_id = hash32(clo), .submap = true };
        return true;
    }
    uint64_t probe = b.addr > trunc_pg(a) ? b.addr : trunc_pg(a), s = b.addr, e = b.addr + b.size;
    uint32_t i = at_index(probe);
    vattr v;
    if (i < g_na && g_a[i].lo <= probe) {
        v = g_a[i];
        s = v.lo > s ? v.lo : s;
        e = min64(v.hi, e);
    } else {
        if (i > 0 && g_a[i - 1].hi > s)
            s = g_a[i - 1].hi;
        if (i < g_na && g_a[i].lo < e)
            e = g_a[i].lo;
        v = fresh_attrs(s, e);
    }
    uint64_t pages = (e - s) / MAC_PAGE;
    r->addr = s;
    r->size = e - s;
    r->prot = prot_of(b.perm);
    r->max = v.max;
    r->inh = v.inh;
    r->tag = v.tag;
    r->behavior = v.beh;
    r->offset = v.off + (s - v.lo);
    r->resident = r->dirtied = (uint32_t)pages;
    r->shared = v.shared;
    if (in_cache) {
        r->depth = 1;
        r->max = r->prot;
        r->share_mode = SM_COW;
        r->external_pager = true;
        r->ref_count = 1;
        r->object_id = hash32(s);
        r->dirtied = 0;
    } else if (v.obj) {
        uint32_t refs = 0;
        for (uint32_t k = 0; k < g_na; k++) {
            bool first = g_a[k].obj == v.obj;
            for (uint32_t j = 0; first && j < k; j++)
                first = !(g_a[j].obj == v.obj && g_a[j].base == g_a[k].base);
            refs += first;
        }
        for (uint32_t k = 0; k < ENTRIES; k++)
            refs += g_e[k].used && g_e[k].obj == v.obj && !g_e[k].dead;
        r->share_mode = SM_TRUESHARED;
        r->ref_count = refs;
        r->object_id = hash32(0x5348000000000000ull + v.obj);
    } else {
        r->share_mode = SM_PRIVATE;
        r->ref_count = 1;
        r->object_id = hash32(v.base);
    }
    return true;
}

int32_t mac_vm_region(uint64_t *at, uint32_t depth, mac_vm_info *out)
{
    lock();
    bool ok = region_of(*at, depth, out);
    unlock();
    if (!ok)
        return VMK_INVALID_ADDRESS;
    *at = out->addr;
    return 0;
}

int32_t mac_vm_page_query(uint64_t at, int32_t *disposition, int32_t *ref_count)
{
    lock();
    rl_vm_block b;
    bool m = next_block(trunc_pg(at), &b) && b.addr <= trunc_pg(at);
    unlock();
    *disposition = m ? PAGE_PRESENT_REF_DIRTY : 0;
    *ref_count = m ? 1 : 0;
    return 0;
}

int32_t mac_vm_page_info(uint64_t at, uint32_t out[8])
{
    memset(out, 0, 8 * sizeof *out);
    mac_vm_info r;
    lock();
    rl_vm_block b;
    bool m = next_block(trunc_pg(at), &b) && b.addr <= trunc_pg(at) && region_of(at, 1, &r);
    unlock();
    if (!m)
        return 0;
    uint64_t off = r.offset + (trunc_pg(at) - r.addr);
    out[0] = PAGE_PRESENT_REF_DIRTY;
    out[1] = 1;
    out[2] = r.object_id;
    out[4] = (uint32_t)off;
    out[5] = (uint32_t)(off >> 32);
    return 0;
}

int32_t mac_vm_page_range_query(uint64_t at, uint64_t size, uint64_t out, uint64_t *count)
{
    if (round_overflows(at, size))
        return VMK_INVALID_ARGUMENT;
    uint64_t lo = trunc_pg(at), pages = (round_pg(at + size) - lo) / MAC_PAGE, n = min64(*count, pages);
    for (uint64_t i = 0; i < n; i++) {
        int32_t d, ref;
        mac_vm_page_query(lo + i * MAC_PAGE, &d, &ref);
        if (!mac_copyout(out + 4 * i, &d, 4))
            return VMK_ABORTED;
    }
    *count = n;
    return 0;
}

int32_t mac_vm_make_entry(uint64_t *size, uint64_t off, int32_t permission, int64_t parent, uint32_t *entry)
{
    uint32_t flags = (uint32_t)permission & ~0xffu, prot = (uint32_t)permission & PROT_ALL;
    if (((uint32_t)permission >> 24) || parent == MAC_VM_BAD_OBJECT)
        return VMK_INVALID_ARGUMENT;
    if (!*size || round_overflows(off, *size))
        return VMK_INVALID_ARGUMENT;
    lock();
    collect();
    uint32_t slot = 0;
    while (slot < ENTRIES && g_e[slot].used)
        slot++;
    int32_t kr = slot < ENTRIES ? 0 : VMK_NO_SPACE;
    ventry n = { .used = true, .prot = prot };
    uint64_t s = trunc_pg(off), e = round_pg(off + *size);
    if (!kr && parent >= 0) {
        ventry *p = parent < ENTRIES && g_e[parent].used ? &g_e[parent] : NULL;
        if (!p)
            kr = VMK_INVALID_ARGUMENT;
        else if (e > p->size)
            kr = VMK_INVALID_ARGUMENT;
        else if (prot & ~p->prot)
            kr = VMK_PROTECTION_FAILURE;
        else {
            n.obj = p->obj;
            n.off = p->off + s;
            n.size = e - s;
        }
    } else if (!kr && (flags & MAP_MEM_NAMED_CREATE)) {
        n.obj = obj_new(*size);
        n.size = round_pg(*size);
        s = 0;
        if (!n.obj)
            kr = VMK_NO_SPACE;
    } else if (!kr) {
        mac_vm_info r;
        if (!all_mapped(s, s + MAC_PAGE) || !region_of(s, 1, &r) || r.addr > s)
            kr = VMK_INVALID_ADDRESS;
        else if (prot & ~r.prot)
            kr = VMK_PROTECTION_FAILURE;
        if (!kr) {
            uint64_t end = s;
            while (end < e) {
                rl_vm_block b;
                if (!next_block(end, &b) || b.addr > end)
                    break;
                end = min64(b.addr + b.size, e);
            }
            e = end;
            uint32_t obj = flags & MAP_MEM_VM_COPY ? 0 : share_range(s, e);
            if (!obj) {
                obj = obj_new(e - s);
                if (obj)
                    rl_vm_kernel_read(&mac.vm, obj_data(obj), s, e - s);
            }
            if (!obj)
                kr = VMK_NO_SPACE;
            n.obj = obj;
            n.size = e - s;
        }
    }
    if (!kr) {
        g_e[slot] = n;
        *entry = slot;
        *size = flags & MAP_MEM_USE_DATA_ADDR ? n.size - (off - s) : n.size;
    }
    unlock();
    return kr;
}

void mac_vm_entry_gone(uint64_t id)
{
    if (id < ENTRIES)
        __atomic_store_n(&g_e[id].dead, 1, __ATOMIC_RELEASE);
}

/**
 * @brief mach_vm_reallocate (arm64; an x86_64 task's 4 KiB map is refused, KERN_NOT_SUPPORTED, as under Rosetta):
 * the source's pages grow in place when the pages after them are free and the destination is not fixed, else
 * move to the destination with the rest zero filled, the source unmapped (or left zero filled with
 * VM_REALLOCATE_ZERO_FILL_SOURCE).
 */
int32_t mac_vm_reallocate(uint64_t src, uint64_t src_size, uint64_t *dst, uint64_t dst_size, uint64_t align_mask,
                          int32_t options, int32_t flags)
{
#if defined(RL_MAC_X64)
    (void)src;
    (void)src_size;
    (void)dst_size;
    (void)align_mask;
    (void)options;
    (void)flags;
    *dst = 0;
    return VMK_NOT_SUPPORTED;
#else
    bool anywhere = flags & FLAGS_ANYWHERE;
    if ((flags & ~(FLAGS_ANYWHERE | FLAGS_OVERWRITE | (int32_t)0xff000000)) || (options & ~1) || !dst_size ||
        (dst_size & (MAC_PAGE - 1)) || (!anywhere && (*dst & (MAC_PAGE - 1))) || !src_size ||
        ((src | src_size) & (MAC_PAGE - 1)) || round_overflows(src, src_size) || round_overflows(*dst, dst_size)) {
        *dst = 0;
        return VMK_INVALID_ARGUMENT;
    }
    if (!anywhere && (*dst & align_mask)) {
        *dst = 0;
        return VMK_INVALID_ADDRESS;
    }
    if (dst_size < src_size) {
        *dst = 0;
        return VMK_INVALID_ARGUMENT;
    }
    lock();
    int32_t kr = all_mapped(src, src + src_size) ? 0 : VMK_INVALID_ADDRESS;
    if (!kr && !anywhere && (flags & FLAGS_OVERWRITE) && *dst < src + src_size && src < *dst + dst_size)
        kr = VMK_INVALID_ADDRESS;
    vattr sa = { 0 };
    uint32_t cur = 0;
    if (!kr) {
        sa = attrs_at(src);
        cur = prot_of(rl_vm_query(&mac.vm, src).perm);
    }
    if (!kr && anywhere && dst_size == src_size && !(src & align_mask)) {
        *dst = src;
        unlock();
        return 0;
    }
    if (!kr && anywhere && !(src & align_mask) && !any_mapped(src + src_size, src + dst_size) &&
        !mac_beyond_window(src, dst_size) &&
        rl_vm_set(&mac.vm, src + src_size, dst_size - src_size, mac_vm_perm(cur), 1, RL_VM_FRESH) == 0) {
        vattr v = sa;
        v.lo = src + src_size;
        v.hi = src + dst_size;
        v.off = sa.off + (v.lo - sa.lo);
        at_put(v);
        if (src + dst_size + MAC_PAGE > mac.heap_next)
            mac.heap_next = src + dst_size + MAC_PAGE;
        *dst = src;
        unlock();
        return 0;
    }
    uint64_t at = *dst;
    if (!kr)
        kr = place(&at, dst_size, align_mask, flags, cur);
    if (!kr) {
        copy_pages(at, src, src_size);
        for (uint64_t p = src; p < src + src_size;) {
            rl_vm_block b = rl_vm_query(&mac.vm, p);
            uint64_t e = min64(b.addr + b.size, src + src_size);
            rl_vm_set(&mac.vm, at + (p - src), e - p, b.perm, 1, RL_VM_KEEP);
            p = e;
        }
        vattr v = sa;
        v.lo = at;
        v.hi = at + dst_size;
        v.base = at;
        v.off = 0;
        v.obj = 0;
        v.shared = 0;
        v.tag = (uint8_t)((uint32_t)flags >> 24);
        drop_range(src, src + src_size);
        if (options & 1)
            rl_vm_set(&mac.vm, src, src_size, mac_vm_perm(cur), 1, RL_VM_FRESH);
        at_put(v);
        *dst = at;
    } else {
        *dst = 0;
    }
    collect();
    unlock();
    return kr;
#endif
}

/** @brief The target every VM trap checks: the task's own port, else MACH_SEND_INVALID_DEST as the Mac answers. */
static bool self(uint64_t name) { return mac_ipc_is_self_task((uint32_t)name); }

uint64_t mac_t_vm_allocate(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (!self(a[0]))
        return MAC_SEND_INVALID_DEST;
    uint64_t at = 0;
    if (!mac_copyin(&at, a[1], 8))
        return VMK_MEMORY_ERROR;
    int32_t kr = mac_vm_allocate(&at, a[2], (int32_t)a[3]);
    if (!kr && !mac_copyout(a[1], &at, 8))
        return VMK_MEMORY_ERROR;
    return (uint32_t)kr;
}

uint64_t mac_t_vm_purgable_control(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (!self(a[0]))
        return MAC_SEND_INVALID_DEST;
    int32_t state = 0;
    if (!mac_copyin(&state, a[3], 4))
        return VMK_MEMORY_ERROR;
    int32_t kr = mac_vm_purgable(a[1], (int32_t)a[2], &state);
    if (!kr && !mac_copyout(a[3], &state, 4))
        return VMK_MEMORY_ERROR;
    return (uint32_t)kr;
}

uint64_t mac_t_vm_deallocate(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    return self(a[0]) ? (uint32_t)mac_vm_deallocate(a[1], a[2]) : MAC_SEND_INVALID_DEST;
}

uint64_t mac_t_vm_protect(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    return self(a[0]) ? (uint32_t)mac_vm_protect(a[1], a[2], a[3] != 0, (int32_t)a[4]) : MAC_SEND_INVALID_DEST;
}

/** @brief _kernelrpc_mach_vm_map_trap: anonymous memory with the current protection given, maximum VM_PROT_ALL and
 * inheritance copy, as the trap form maps it. */
uint64_t mac_t_vm_map(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (!self(a[0]))
        return MAC_SEND_INVALID_DEST;
    uint64_t at = 0;
    if (!mac_copyin(&at, a[1], 8))
        return VMK_MEMORY_ERROR;
    int32_t kr = mac_vm_map(&at, a[2], a[3], (int32_t)a[4], MAC_VM_NO_OBJECT, 0, false, (int32_t)a[5], PROT_ALL, INH_COPY);
    if (!kr && !mac_copyout(a[1], &at, 8))
        return VMK_MEMORY_ERROR;
    return (uint32_t)kr;
}
