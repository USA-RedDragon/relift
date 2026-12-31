/** @file fast_writer.c
 * @brief Record successful creations and actual SH writes, not inferred binds. */
#include "fast_writer.h"
#include "orbis.h"
#include "pm4_shadow.h"
#include <pthread.h>
#include <string.h>

typedef struct {
    uint64_t generation, base, code, sh;
    uint32_t size, length;
    unsigned stage;
    bool overwritten, ambiguous;
} creation;

atomic_bool rl_fast_writer_active;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t serial, epoch;
static creation entries[RL_FAST_WRITER_LIMIT];
static unsigned used, watched;
static struct {
    uint64_t start, end;
} commands[RL_FAST_WRITER_LIMIT];
static const char *failure;

/** @brief A single isolated owner, never an observer of player queues. */
static struct {
    const rl_orbis_pm4 *owner;
    const char *pending_store;
    uint64_t addr, mapping;
    size_t count, next;
    uint32_t words[4096];
} guard;

static void reject_locked(const char *reason)
{
    if (guard.owner && !failure)
        failure = reason;
}

void rl_fast_writer_reject(const char *reason)
{
    pthread_mutex_lock(&lock);
    reject_locked(reason);
    pthread_mutex_unlock(&lock);
}

static void mapping_locked(void)
{
    if (guard.owner && guard.mapping != __atomic_load_n(&rl_orbis_vm()->map_gen, __ATOMIC_ACQUIRE))
        reject_locked("history remap");
}

bool rl_fast_writer_begin(void)
{
    pthread_mutex_lock(&lock);
    bool ok = !epoch && serial != UINT64_MAX;
    if (ok) {
        epoch = ++serial;
        atomic_store(&rl_fast_writer_active, true);
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

void rl_fast_writer_reset(void)
{
    pthread_mutex_lock(&lock);
    atomic_store(&rl_fast_writer_active, false);
    guard.owner = NULL;
    guard.pending_store = NULL;
    epoch = used = watched = 0;
    failure = NULL;
    pthread_mutex_unlock(&lock);
}

bool rl_fast_writer_attach(rl_orbis_pm4 *p)
{
    memset(&p->fast_writer, 0, sizeof p->fast_writer);
    pthread_mutex_lock(&lock);
    if (!failure && p->profile == &rl_orbis_pm4_gfx10 && !p->isolated_draw)
        p->fast_writer.epoch = epoch;
    pthread_mutex_unlock(&lock);
    return p->fast_writer.epoch != 0;
}

static bool touches(const creation *c, uint64_t addr, size_t bytes)
{
    return (addr <= c->base ? c->base - addr < bytes : addr - c->base < c->size) ||
           (addr <= c->code ? c->code - addr < bytes : addr - c->code < c->length);
}

const char *rl_fast_writer_guard(rl_orbis_pm4 *p, uint64_t addr, rl_fast_words stream, uint64_t mapping)
{
    if (!addr || (addr & 3) || !stream.data || stream.count < 13 || stream.count > 4096 ||
        addr > (UINT64_C(1) << 48) - 4 * stream.count || !mapping || mapping == UINT64_MAX)
        return "history stream extent";
    pthread_mutex_lock(&lock);
    const char *why = failure;
    if (!why && (!epoch || p->fast_writer.epoch != epoch || guard.owner || p->packets || p->fast_writer.guarded))
        why = "history session";
    if (!why)
        why = guard.pending_store;
    if (!why && (used != 1 || entries[0].stage != 2 || entries[0].overwritten || entries[0].ambiguous))
        why = "history creation";
    if (!why && mapping != __atomic_load_n(&rl_orbis_vm()->map_gen, __ATOMIC_ACQUIRE))
        why = "history remap";
    if (!why && rl_shadow_on())
        why = "history observer";
    if (!why && touches(entries, addr, 4 * stream.count))
        why = "history stream overlap";
    if (!why) {
        guard.owner = p;
        guard.addr = addr;
        guard.mapping = mapping;
        guard.count = stream.count;
        guard.next = 0;
        memcpy(guard.words, stream.data, 4 * stream.count);
        p->fast_writer.guarded = true;
    }
    pthread_mutex_unlock(&lock);
    return why;
}

const char *rl_fast_writer_finish(rl_orbis_pm4 *p, rl_fast_words stream)
{
    pthread_mutex_lock(&lock);
    const char *why = "history session";
    if (guard.owner == p) {
        mapping_locked();
        if (stream.count != guard.count || memcmp(stream.data, guard.words, 4 * guard.count))
            reject_locked("history command mutation");
        if (!p->fast_writer.sealed || guard.next != guard.count)
            reject_locked("history incomplete draw");
        why = failure;
        guard.owner = NULL;
        if (!failure)
            failure = "history spent";
    }
    pthread_mutex_unlock(&lock);
    return why;
}

void rl_fast_writer_overwrite(uint64_t addr, size_t bytes)
{
    rl_fast_writer_store(addr, bytes, NULL);
}

void rl_fast_writer_store(uint64_t addr, size_t bytes, const char *source)
{
    pthread_mutex_lock(&lock);
    /** The future command span is unknown until guard entry. Preserve the
     * first bypass even if an identical store precedes attachment. Keep
     * ordinary point receipts range-based and independent of this veto. */
    if (source && bytes && used && !failure) {
        if (guard.owner)
            reject_locked(source);
        else if (!guard.pending_store)
            guard.pending_store = source;
    }
    if (guard.owner && bytes && !failure) {
        mapping_locked();
        const creation *c = entries;
        if (bytes > UINT64_MAX - addr)
            reject_locked("history memory write");
        else if (addr < guard.addr + 4 * guard.count && addr + bytes > guard.addr)
            reject_locked("history command write");
        else if (addr < c->base + c->size && addr + bytes > c->base)
            reject_locked("history header write");
        else if (addr < c->code + c->length && addr + bytes > c->code)
            reject_locked("history program write");
        else
            reject_locked("history memory write");
    }
    if (epoch && !failure && bytes > UINT64_MAX - addr)
        failure = "FAST write overflow";
    for (unsigned i = 0; bytes && !failure && i < watched; ++i)
        if (addr < commands[i].end && commands[i].start < addr + bytes)
            failure = "FAST overwritten command";
    for (unsigned i = 0; bytes && i < used; ++i)
        if (touches(entries + i, addr, bytes))
            entries[i].overwritten = true;
    pthread_mutex_unlock(&lock);
}

void rl_fast_writer_stop(void)
{
    pthread_mutex_lock(&lock);
    if (epoch && !failure) {
        failure = "FAST untracked writer";
        used = 0;
    }
    pthread_mutex_unlock(&lock);
}

void rl_fast_writer_created(uint64_t base, uint32_t size, uint64_t code, uint32_t length,
                            uint64_t sh, unsigned stage)
{
    pthread_mutex_lock(&lock);
    reject_locked("history new creation");
    if (epoch && !failure) {
        if (used == RL_FAST_WRITER_LIMIT || serial == UINT64_MAX) {
            used = 0;
            failure = "FAST writer overflow";
        } else {
            creation c = { .generation = ++serial, .base = base, .code = code, .sh = sh,
                           .size = size, .length = length, .stage = stage };
            for (unsigned i = 0; i < used; ++i)
                if (touches(entries + i, base, size) || touches(entries + i, code, length))
                    entries[i].ambiguous = c.ambiguous = true;
            entries[used++] = c;
        }
    }
    pthread_mutex_unlock(&lock);
}

static const char *packet_locked(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    mapping_locked();
    if (failure)
        return failure;
    if (guard.owner != p || !epoch || p->fast_writer.epoch != epoch)
        return "history session";
    if (p->observe || p->observe_done || p->diagnose_draw || rl_shadow_on())
        return "history observer";
    if (p->worker || p->acb || p->mec_end || p->depth || p->hops || p->predicate_set ||
        p->read != rl_orbis_read || p->write != rl_orbis_write || p->isolated_draw)
        return "history queue";
    if (p->fast_writer.setters)
        return "history missing register write";
    size_t at = guard.next, n = (size_t)k->count + 1;
    if (p->fast_writer.sealed)
        return k->opcode == RL_PM4_DRAW_INDEX_AUTO ? "history second draw" : "history extra packet";
    if (k->addr != guard.addr + 4 * at || n > guard.count - at || k->header != guard.words[at] ||
        memcmp(k->body, guard.words + at + 1, 4 * k->count))
        return "history command mutation";
    const uint32_t *w = k->body;
    if (k->opcode == 0x24 || k->opcode == 0x25 || k->opcode == 0x2c || k->opcode == 0x38)
        return "history indirect draw";
    if (k->opcode == RL_PM4_DRAW_INDEX_AUTO) {
        if (k->header != 0xc0012d00 || n != 3 || w[0] != 3 || w[1] != 2 || at < 10)
            return "history unsupported draw";
        if (at + n != guard.count)
            return guard.words[at + n] == 0xc0012d00 ? "history second draw" : "history extra packet";
        p->fast_writer.sealed = true;
    } else if (at == 0 || at == 5) {
        if (k->header != (at ? 0xc0039f00u : 0xc0036300u) || n != 5 || w[2] != 0x80000000 ||
            w[3] != (at ? 6u : 4u))
            return "history table packet";
        uint64_t addr = (uint64_t)w[1] << 32 | w[0];
        const creation *c = entries;
        if ((!at && addr != c->sh) || addr < c->base || addr - c->base > c->size ||
            8 * w[3] > c->size - (addr - c->base))
            return "history table address";
    } else if ((k->header & 255) || n < 3 ||
               !((k->opcode == RL_PM4_SET_SH_REG && w[0] == 0x8c && n == 11) ||
                 k->opcode == RL_PM4_SET_CONTEXT_REG ||
                 (k->opcode == RL_PM4_SET_UCONFIG_REG && w[0] != 0x342))) {
        return "history unknown packet";
    }
    if (!p->fast_writer.sealed)
        p->fast_writer.setters = at < 10 ? w[3] : 1;
    guard.next += n;
    return NULL;
}

bool rl_fast_writer_packet(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (p->fast_writer.guarded) {
        pthread_mutex_lock(&lock);
        const char *why = packet_locked(p, k);
        if (why)
            reject_locked(why);
        pthread_mutex_unlock(&lock);
        return !why;
    }
    if (p->observe || p->observe_done || p->worker || p->acb || p->mec_end ||
        (k->opcode != RL_PM4_SET_SH_REG && k->opcode != 0x63 && k->opcode != RL_PM4_INDIRECT_BUFFER &&
         k->opcode != RL_PM4_SET_CONTEXT_REG && k->opcode != RL_PM4_SET_UCONFIG_REG &&
         k->opcode != 0x64 && k->opcode != 0x9f && k->opcode != RL_PM4_NOP))
        rl_fast_writer_stop();
    return true;
}

uint64_t rl_fast_writer_watch(uint64_t session, uint64_t addr, uint64_t dwords)
{
    pthread_mutex_lock(&lock);
    if (session == epoch && epoch && !failure && dwords) {
        if (dwords > (UINT64_MAX - addr) / 4) {
            failure = "FAST command overflow";
        } else {
            uint64_t end = addr + dwords * 4;
            unsigned i = 0;
            while (i < watched && (addr < commands[i].start || end > commands[i].end))
                ++i;
            if (i == RL_FAST_WRITER_LIMIT) {
                failure = "FAST command overflow";
            } else if (i == watched) {
                commands[i].start = addr;
                commands[i].end = end;
                ++watched;
            }
        }
    }
    uint64_t before = serial;
    pthread_mutex_unlock(&lock);
    return before;
}

void rl_fast_writer_table(rl_orbis_pm4 *p, uint32_t reg, uint64_t command, uint64_t source, uint64_t before)
{
    unsigned j = reg - RL_FAST_ES_LO;
    if (j > 1)
        return;
    p->fast_writer.word[j].command = command;
    p->fast_writer.word[j].source = source;
    pthread_mutex_lock(&lock);
    for (unsigned i = 0; i < used; ++i) {
        const creation *c = entries + i;
        if (c->stage == 2 && c->sh + 8 * j + 4 == source && c->generation <= before &&
            !c->ambiguous && !c->overwritten && p->fast_writer.epoch == epoch)
            p->fast_writer.word[j].generation = c->generation;
    }
    pthread_mutex_unlock(&lock);
}

void rl_fast_writer_set(rl_orbis_pm4 *p, uint32_t reg, uint32_t count, const rl_orbis_pm4_packet *packet)
{
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t offset = RL_FAST_ES_LO + i - reg;
        if (offset >= count)
            continue;
        memset(&p->fast_writer.word[i], 0, sizeof p->fast_writer.word[i]);
        if (packet) {
            p->fast_writer.word[i].direct = true;
            p->fast_writer.word[i].command = packet->addr;
            p->fast_writer.word[i].source = packet->addr + 8 + 4 * offset;
        }
    }
}

static const char *snapshot_locked(const rl_orbis_pm4 *p, rl_fast_creation *out)
{
    if (!epoch || p->fast_writer.epoch != epoch || p->profile != &rl_orbis_pm4_gfx10 || p->isolated_draw)
        return "FAST writer inactive";
    if (failure)
        return failure;
    uint32_t hi = rl_orbis_pm4_reg(p, RL_FAST_ES_LO + 1);
    uint64_t code = ((uint64_t)hi << 40) | ((uint64_t)rl_orbis_pm4_reg(p, RL_FAST_ES_LO) << 8);
    if (hi > 255 || !code)
        return "FAST writer address";
    for (unsigned i = 0; i < used; ++i) {
        const creation *c = entries + i;
        if (c->code != code || c->stage != 2)
            continue;
        if (c->ambiguous)
            return "FAST ambiguous creation";
        if (c->overwritten)
            return "FAST overwritten creation";
        for (unsigned j = 0; j < 2; ++j) {
            if (p->fast_writer.word[j].direct)
                return "FAST inline program writer";
            if (p->fast_writer.word[j].generation != c->generation ||
                p->fast_writer.word[j].source != c->sh + 8 * j + 4)
                return "FAST unknown program writer";
        }
        out->owners = 1;
        out->generation = c->generation;
        out->base = c->base;
        out->code = code;
        for (unsigned j = 0; j < 2; ++j) {
            out->writer[j].generation = p->fast_writer.word[j].generation;
            out->writer[j].source = p->fast_writer.word[j].source;
        }
        return NULL;
    }
    return "FAST missing creation";
}

const char *rl_fast_writer_snapshot(const rl_orbis_pm4 *p, rl_fast_creation *out)
{
    *out = (rl_fast_creation){ 0 };
    pthread_mutex_lock(&lock);
    mapping_locked();
    const char *why = snapshot_locked(p, out);
    pthread_mutex_unlock(&lock);
    return why;
}
