/** @file fast_writer.c
 * @brief Record successful creations and actual SH writes, not inferred binds. */
#include "fast_writer.h"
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

void rl_fast_writer_overwrite(uint64_t addr, size_t bytes)
{
    pthread_mutex_lock(&lock);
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

void rl_fast_writer_packet(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (p->observe || p->observe_done || p->worker || p->acb || p->mec_end ||
        (k->opcode != RL_PM4_SET_SH_REG && k->opcode != 0x63 && k->opcode != RL_PM4_INDIRECT_BUFFER &&
         k->opcode != RL_PM4_SET_CONTEXT_REG && k->opcode != RL_PM4_SET_UCONFIG_REG &&
         k->opcode != 0x64 && k->opcode != 0x9f && k->opcode != RL_PM4_NOP))
        rl_fast_writer_stop();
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
    const char *why = snapshot_locked(p, out);
    pthread_mutex_unlock(&lock);
    return why;
}
