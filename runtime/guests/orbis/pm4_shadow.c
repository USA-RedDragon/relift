#include "pm4_shadow.h"
#include "pm4_pair.h"
#include "orbis_int.h"
#include "surface_gfx10.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

atomic_bool rl_shadow_enabled;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static rl_shadow_stats stats;
static bool reporting;
static const rl_orbis_pm4 *owner;
static rl_orbis_color color;
static uint64_t length, allocation, start;
enum { HISTORY = 1024 };
static rl_shadow_kind history[HISTORY];
static uint64_t completed, reported;
static const char *const names[SH_COUNT] = {
    "unknown", "command", "register", "indirect", "shader", "descriptor",
    "constant", "vertex", "index", "texture", "target", "depth",
    "stencil", "metadata", "store", "dma", "compute", "label",
    "write", "event", "release", "acquire", "sync", "wait",
    "rewind", "flip", "video", "hook", "failure", "end",
    "acb", "queue", "map", "attach", "amm", "reset",
    "free", "view", "chain", "range", "not_direct", "amm_owned",
    "no_id", "inconsistent", "capacity", "no_memory", "busy", "cpu",
    "rights", "alias", "fragmented", "observer", "backstop", "open", "scanout",
};

const char *rl_shadow_name(rl_shadow_kind kind)
{
    return names[kind];
}

void rl_shadow_enable(bool report)
{
    pthread_mutex_lock(&lock);
    reporting = report;
    atomic_store(&rl_shadow_enabled, true);
    pthread_mutex_unlock(&lock);
}

void rl_shadow_start(void)
{
    const char *s = getenv("RELIFT_ORBIS_SHADOW");
    if (s && !strcmp(s, "1"))
        rl_shadow_enable(true);
    s = getenv("RELIFT_ORBIS_PAIRS");
    if (s && !strcmp(s, "1"))
        rl_pair_enable(true);
}

rl_shadow_stats rl_shadow_get(void)
{
    pthread_mutex_lock(&lock);
    rl_shadow_stats result = stats;
    pthread_mutex_unlock(&lock);
    return result;
}

void rl_shadow_report(void)
{
    if (rl_pair_on())
        rl_pair_report();
    pthread_mutex_lock(&lock);
    if (!reporting) {
        pthread_mutex_unlock(&lock);
        return;
    }
    rl_shadow_stats copy = stats;
    rl_shadow_kind recent[HISTORY];
    uint64_t total = completed, first = reported;
    reported = total;
    uint64_t lost = total - first > HISTORY ? total - first - HISTORY : 0;
    first += lost;
    for (uint64_t i = first; i < total; ++i)
        recent[i - first] = history[i % HISTORY];
    pthread_mutex_unlock(&lock);
    if (lost)
        rl_log(RL_LOG_WARN, "orbis-shadow", "overwritten=%" PRIu64, lost);
    for (uint64_t i = first; i < total; ++i)
        rl_log(RL_LOG_WARN, "orbis-shadow", "producer=%" PRIu64 " first=%s", i + 1, names[recent[i - first]]);
    rl_log(RL_LOG_WARN, "orbis-shadow", "producers=%" PRIu64 " singles=%" PRIu64 " chains=%" PRIu64,
           copy.producers, copy.singles, copy.chains);
    for (unsigned i = 0; i < SH_COUNT; ++i)
        if (copy.events[i] || copy.first[i])
            rl_log(RL_LOG_WARN, "orbis-shadow", "%s first=%" PRIu64 " events=%" PRIu64 " reads=%" PRIu64 " writes=%" PRIu64,
                   names[i], copy.first[i], copy.events[i], copy.reads[i], copy.writes[i]);
}

static void close_span(rl_shadow_kind kind)
{
    if (!owner)
        return;
    stats.last = kind;
    history[completed++ % HISTORY] = kind;
    ++stats.first[kind];
    if (kind == SH_CHAIN)
        ++stats.chains;
    else
        ++stats.singles;
    owner = NULL;
}

void rl_shadow_record(rl_shadow_kind kind, uint64_t addr, uint64_t bytes, bool write, bool boundary)
{
    pthread_mutex_lock(&lock);
    if ((unsigned)kind >= SH_COUNT || (!boundary && bytes && bytes - 1 > UINT64_MAX - addr)) {
        kind = SH_UNKNOWN;
        boundary = true;
    }
    if (rl_pair_on())
        rl_pair_event(kind, addr, bytes, write, boundary);
    uint64_t base = color.image.address;
    bool hit = owner && bytes && (addr < base ? base - addr < bytes : addr - base < length);
    if (kind == SH_BACKSTOP && !hit) {
        pthread_mutex_unlock(&lock);
        return;
    }
    if (kind == SH_BACKSTOP)
        kind = SH_UNKNOWN;
    ++stats.events[kind];
    if (!boundary)
        ++(write ? stats.writes : stats.reads)[kind];
    if (boundary || hit || kind == SH_UNKNOWN)
        close_span(kind);
    pthread_mutex_unlock(&lock);
}

void rl_shadow_admit(const rl_orbis_pm4 *p, const rl_orbis_color *c, uint64_t bytes, rl_shadow_kind reason,
                     uint64_t lifetime, uint64_t offset)
{
    pthread_mutex_lock(&lock);
    close_span(SH_VIEW);
    ++stats.producers;
    owner = p;
    color = *c;
    length = bytes;
    allocation = lifetime;
    start = offset;
    if (reason != SH_OPEN)
        close_span(reason);
    pthread_mutex_unlock(&lock);
}

static bool candidate(const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, unsigned colors)
{
    const rl_orbis_color *c = d->color;
    const rl_orbis_attachment *a = &c->image;
    return !p->acb && !p->mec_end && p->profile == &rl_orbis_pm4_gfx10 && p->ordered_memory &&
           p->read == rl_orbis_agc_read && p->write == rl_orbis_agc_write && p->publish == rl_orbis_compute_publish &&
           colors == 1 && !d->depth.test && !d->depth.stencil_test && !d->depth.htile.pitch &&
           !c->extra_layers && !c->dcc_base && !c->dcc_bytes && c->format == RL_ORBIS_RGBA8 &&
           a->mode == RL_ORBIS_64KB_R_X && a->bytes_per_pixel == 4 && a->width && a->height &&
           a->pitch / 4 >= a->width && a->storage_rows >= a->height && !(a->pitch % 512) && !(a->storage_rows % 128);
}

void rl_shadow_produce(const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, unsigned colors)
{
    const rl_orbis_color *c = d->color;
    if (!candidate(p, d, colors)) {
        rl_shadow_kind reason = c->dcc_bytes || c->dcc_base || d->depth.htile.pitch ? SH_METADATA :
                                d->depth.test || d->depth.stencil_test ? SH_DEPTH : !colors ? SH_STORE : SH_VIEW;
        rl_shadow_admit(p, c, 0, reason, 0, 0);
        return;
    }
    rl_shadow_snapshot(p, c, (uint64_t)c->image.pitch * c->image.storage_rows);
}

void rl_shadow_match(const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, unsigned colors, uint64_t lifetime, uint64_t offset)
{
    const rl_orbis_color *c = d->color;
    const rl_orbis_attachment *a = &c->image, *b = &color.image;
    pthread_mutex_lock(&lock);
    bool same = owner == p && allocation && lifetime == allocation && offset == start && candidate(p, d, colors) &&
                a->address == b->address && a->width == b->width && a->height == b->height &&
                a->pitch == b->pitch && a->storage_rows == b->storage_rows && a->pipe_bank_xor == b->pipe_bank_xor &&
                c->srgb == color.srgb && c->swap_rb == color.swap_rb;
    close_span(same ? SH_CHAIN : SH_VIEW);
    pthread_mutex_unlock(&lock);
}
