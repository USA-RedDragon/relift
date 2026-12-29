/**
 * @file code.c
 * @brief Binding lifted code to RDRAM: every code run of the program starts
 * unchecked, with the entry check (the run layer's stub) in each of its
 * dispatch slots. The first entry into a run compares the FNV-1a hash of
 * its bytes in RDRAM with the hash it was lifted from; on a match the run's
 * functions take its slots. Several runs may be linked at one address (code
 * a game loads in turn); the check binds the one whose bytes are there now.
 * A run may also be listed a second time without the words at its ends
 * that only the sweep found (data a loader may not bring along); only the
 * functions that start inside the run that matched take slots.
 * A DMA into RDRAM (rl_n64_code_loaded, rl_n64_code_written) or an
 * instruction cache invalidation puts the stub back over the runs it
 * touches, so the next entry checks again. Nothing is interpreted: an entry
 * that no run matches is missed code.
 *
 * The boot code runs in SP memory at its kseg1 addresses (0xA4000000 up).
 * Its runs are bound the same way against the bytes of DMEM and IMEM, in
 * slots of their own: the dispatch table spans the kseg0 code only, and a
 * dispatch miss looks here (rl_n64_code_sp_slot). Any write to SP memory
 * (rl_n64_code_sp_written) puts the stub back over the runs it touches.
 */
#include "n64_int.h"

#include "crash.h"

#include <stdio.h>
#include <stdlib.h>

/** @brief The physical address of a kseg0 or kseg1 address. */
static uint32_t phys(uint64_t a) { return (uint32_t)a & 0x1FFFFFFFu; }

/** @brief SP memory in kseg1. */
#define SP_LO UINT64_C(0xFFFFFFFFA4000000)
#define SP_HI UINT64_C(0xFFFFFFFFA4002000)

static bool in_sp(uint64_t a) { return a >= SP_LO && a < SP_HI; }

static uint32_t *slot_owner(rl_n64 *m, uint64_t a)
{
    if (in_sp(a))
        return &m->code.sp_owners[(a - SP_LO) >> 2];
    if (a < m->code.owner_base)
        return NULL;
    uint64_t i = (a - m->code.owner_base) >> 2;
    return i < m->code.owner_count ? &m->code.owners[i] : NULL;
}

static void slot_set(rl_n64 *m, uint64_t a, rl_fn f, uint32_t owner)
{
    if (a & 3u)
        return;
    int rc = 0;
    if (in_sp(a))
        m->code.sp_slots[(a - SP_LO) >> 2] = f;
    else if (rl_startup_current())
        rc = rl_startup_set(rl_startup_current(), a, f);
    else
        rc = rl_dispatch_set(a, f);
    uint32_t *bound = slot_owner(m, a);
    if (bound && rc == 0)
        *bound = owner;
}

static rl_fn slot_find(rl_n64 *m, uint64_t a)
{
    if (in_sp(a))
        return (a & 3u) ? NULL : m->code.sp_slots[(a - SP_LO) >> 2];
    rl_startup *tx = rl_startup_current();
    return tx ? rl_startup_find(tx, a) : rl_dispatch_find(a);
}

rl_fn rl_n64_code_sp_slot(rl_n64 *m, uint64_t pc) { return in_sp(pc) ? slot_find(m, pc) : NULL; }

bool rl_n64_code_fetch_matches(const rl_n64 *m, uint32_t physical, uint32_t word, uint32_t slot, uint32_t len)
{
    return physical < m->rdram_size && len <= m->rdram_size - physical && rl_n64_rd32(m, physical) == word &&
           (len != 8u || rl_n64_rd32(m, physical + 4u) == slot);
}

rl_fn rl_n64_code_mapped(rl_n64 *m, uint64_t pc, uint64_t physical)
{
    if (pc >= 0x80000000u || (pc & 3u))
        return NULL;
    rl_fn fallback = NULL;
    for (uint32_t i = 0; i < m->code.count; i++) {
        const rl_n64_code *r = &m->code.code[i];
        if (!r->mapped_base || pc < r->link || pc - r->link >= r->len)
            continue;
        const rl_unit *u = m->code.units[r->unit];
        for (uint32_t k = 0; k < u->fn_count; k++) {
            const rl_fn_entry *e = &u->fns[k];
            uint64_t end = e->guest_addr + ((e->flags & RL_FN_RANGE) ? e->guest_size : 4u);
            if (pc >= e->guest_addr && pc < end && e->fn) {
                if (physical == r->mapped_base - 1u + pc - r->link)
                    return e->fn;
                fallback = e->fn;
            }
        }
    }
    return fallback;
}

int rl_n64_code_init(rl_n64 *m, const rl_unit *const *units, uint32_t unit_count, const rl_n64_code *code,
                     uint32_t count)
{
    const rl_cpu_desc *cpu = rl_core_cpu();
    if (!cpu || m->code.state)
        return -1;
    uint8_t *state = calloc(count ? count : 1, sizeof *state);
    uint32_t *sp_runs = calloc(count ? count : 1, sizeof *sp_runs);
    uint32_t *owners = NULL;
    if (!state || !sp_runs)
        goto reject;
    uint32_t sp_count = 0;
    uint64_t lo = UINT64_MAX, hi = 0;
    uint64_t owner_lo = UINT64_MAX, owner_hi = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (code[i].unit >= unit_count || (code[i].link & 3u))
            goto reject;
        if (code[i].mapped_base)
            continue;
        if (in_sp(code[i].link)) {
            if (code[i].link + code[i].len > SP_HI)
                goto reject;
            sp_runs[sp_count++] = i;
            continue;
        }
        if (code[i].link < lo)
            lo = code[i].link;
        if (code[i].link + code[i].len > hi)
            hi = code[i].link + code[i].len;
        if (code[i].load_reads && code[i].len) {
            if (code[i].link < owner_lo)
                owner_lo = code[i].link;
            if (code[i].link + code[i].len > owner_hi)
                owner_hi = code[i].link + code[i].len;
        }
    }
    uint64_t owner_words = owner_hi > owner_lo ? (owner_hi - owner_lo - 1) / 4u + 1 : 0;
    if (owner_words && (owner_words > SIZE_MAX / sizeof *owners ||
                        !(owners = calloc((size_t)owner_words, sizeof *owners))))
        goto reject;
    for (uint32_t k = 0; k < unit_count; k++) {
        const rl_unit *u = units[k];
        if (u->abi_version != RL_ABI_VERSION || u->ctx_size != cpu->ctx_size) {
            rl_log(RL_LOG_ERROR, "n64", "unit %s was built for another runtime", u->name ? u->name : "?");
            goto reject;
        }
    }
    rl_startup *tx = rl_startup_current();
    bool standalone = !tx;
    if (standalone)
        tx = rl_startup_begin();
    if (rl_startup_flat(tx, lo, hi, NULL, 0, unit_count ? units[0]->image_id : NULL) != 0 ||
        rl_startup_maps(tx, units, unit_count) != 0) {
        if (standalone)
            rl_startup_abort(tx);
        goto reject;
    }
    if (standalone && rl_startup_commit(tx) != 0)
        goto reject;
    m->code.units = units;
    m->code.unit_count = unit_count;
    m->code.code = code;
    m->code.count = count;
    m->code.state = state;
    m->code.sp_runs = sp_runs;
    m->code.sp_count = sp_count;
    m->code.owner_base = owner_lo;
    m->code.owner_count = owner_words;
    m->code.owners = owners;
    return 0;

reject:
    free(state);
    free(sp_runs);
    free(owners);
    return -1;
}

bool rl_n64_code_depends(rl_n64 *m, uint64_t pc, uint32_t reg)
{
    if (!m || (pc & 3u) || reg >= 64u)
        return false;
    const uint32_t *owner = slot_owner(m, pc);
    if (!owner || !*owner)
        return false;
    const rl_n64_code *r = &m->code.code[*owner - 1u];
    return (r->load_reads[(pc - r->link) >> 2] >> reg) & 1u;
}

void rl_n64_code_set_stub(rl_n64 *m, rl_fn entry_stub)
{
    m->code.stub = entry_stub;
    for (uint32_t i = 0; i < m->code.count; i++) {
        const rl_n64_code *r = &m->code.code[i];
        if (r->mapped_base)
            continue;
        for (uint32_t k = 0; k < r->len; k += 4)
            slot_set(m, r->link + k, entry_stub, 0);
        m->code.state[i] = CODE_OUT;
    }
}

static bool overlaps(const rl_n64_code *r, uint32_t pa, uint32_t len)
{
    uint32_t p = phys(r->link);
    return !r->mapped_base && p < pa + len && pa < p + r->len;
}

/** @brief Puts the stub back over run i. */
static void unbind(rl_n64 *m, uint32_t i)
{
    const rl_n64_code *r = &m->code.code[i];
    if (m->code.state[i] == CODE_LIVE)
        m->stats.invalidations++;
    m->code.state[i] = CODE_OUT;
    for (uint32_t k = 0; k < r->len; k += 4) {
        uint64_t a = r->link + k;
        if (m->code.stub)
            slot_set(m, a, m->code.stub, 0);
        else {
            uint32_t *owner = slot_owner(m, a);
            if (owner)
                *owner = 0;
        }
    }
}

void rl_n64_code_written(rl_n64 *m, uint32_t paddr, uint32_t len)
{
    if (!len)
        return;
    for (uint32_t i = 0; i < m->code.count; i++)
        if (m->code.state[i] != CODE_OUT && overlaps(&m->code.code[i], paddr, len))
            unbind(m, i);
}

void rl_n64_code_sp_written(rl_n64 *m, uint32_t offset, uint32_t len)
{
    for (uint32_t k = 0; k < m->code.sp_count; k++) {
        uint32_t i = m->code.sp_runs[k];
        if (m->code.state[i] != CODE_OUT && overlaps(&m->code.code[i], 0x04000000u + offset, len))
            unbind(m, i);
    }
}

void rl_n64_code_loaded(rl_n64 *m, uint32_t source, uint32_t offset, uint32_t dram, uint32_t len)
{
    if (!len)
        return;
    rl_n64_code_written(m, dram, len);
    for (uint32_t i = 0; i < m->code.count; i++) {
        const rl_n64_code *r = &m->code.code[i];
        uint32_t p = phys(r->link);
        if (!r->mapped_base && r->source == source && p >= dram && p + r->len <= dram + len && r->offset - offset == p - dram) {
            m->code.state[i] = CODE_LOADED;
            m->stats.binds++;
        }
    }
}

static uint64_t fnv(const uint8_t *b, uint32_t n)
{
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i < n; i++)
        h = (h ^ b[i]) * 0x100000001B3ull;
    return h;
}

/** @brief Whether run i's bytes are in RDRAM (SP memory for the boot code) now. */
static bool matches(rl_n64 *m, uint32_t i)
{
    const rl_n64_code *r = &m->code.code[i];
    uint32_t p = phys(r->link);
    if (in_sp(r->link))
        return fnv(m->spmem + (p & 0x1FFFu), r->len) == r->hash;
    if (p >= m->rdram_size || r->len > m->rdram_size - p)
        return false;
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t k = 0; k < r->len; k++)
        h = (h ^ rl_n64_rd8(m, p + k)) * 0x100000001B3ull;
    return h == r->hash;
}

static void bind(rl_n64 *m, uint32_t i)
{
    const rl_n64_code *r = &m->code.code[i];
    const rl_unit *u = m->code.units[r->unit];
    for (uint32_t j = 0; j < m->code.count; j++)
        if (j != i && m->code.state[j] == CODE_LIVE && overlaps(&m->code.code[j], phys(r->link), r->len))
            m->code.state[j] = CODE_OUT;
    uint64_t lo = r->link, hi = r->link + r->len;
    for (uint64_t a = lo; a < hi; a += 4)
        slot_set(m, a, NULL, 0);
    for (uint32_t k = 0; k < u->fn_count; k++) {
        const rl_fn_entry *e = &u->fns[k];
        if (e->guest_addr < lo || e->guest_addr >= hi)
            continue;
        uint64_t end = e->guest_addr + ((e->flags & RL_FN_RANGE) ? e->guest_size : 4u);
        for (uint64_t a = e->guest_addr; a < end && a < hi; a += 4)
            if (!slot_find(m, a))
                slot_set(m, a, e->fn, e->fn && r->load_reads ? i + 1u : 0);
    }
    for (uint64_t a = lo; a < hi; a += 4)
        if (!slot_find(m, a))
            slot_set(m, a, m->code.stub, 0);
    m->code.state[i] = CODE_LIVE;
}

rl_fn rl_n64_code_check(rl_n64 *m, uint64_t pc, char *why, size_t n)
{
    uint32_t p = phys(pc);
    int found = 0;
    for (int pass = 0; pass < 2; pass++)
        for (uint32_t i = 0; i < m->code.count; i++) {
            const rl_n64_code *r = &m->code.code[i];
            if (r->mapped_base || pc < r->link || pc >= r->link + r->len)
                continue;
            if ((pass == 0) != (m->code.state[i] == CODE_LOADED))
                continue;
            found++;
            if (!matches(m, i))
                continue;
            m->stats.checks++;
            bind(m, i);
            return slot_find(m, pc);
        }
    m->stats.mismatches++;
    if (found)
        snprintf(why, n, "the code at 0x%08x is not any of the %d lifted runs linked there (their hashes differ)", p,
                 found);
    else
        snprintf(why, n, "no lifted run is linked at 0x%08x", p);
    return NULL;
}
