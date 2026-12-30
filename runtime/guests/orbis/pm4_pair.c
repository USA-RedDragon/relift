#include "pm4_pair.h"
#include "surface_gfx10.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct rl_pair_job {
    rl_pair_result result;
    rl_pair_keys keys;
    uint64_t fail, sequence;
    bool matched, emit;
    uint8_t before[];
};

typedef struct pair_source {
    const rl_orbis_pm4 *owner;
    rl_orbis_color color;
    rl_pair_maps maps;
    rl_pair_keys keys;
    uint64_t fail, number;
    rl_pair_result gap;
    bool stale;
    uint8_t published[];
} pair_source;

static const char *const reasons[] = {
    "address",
    "extent",
    "pitch",
    "rows",
    "mode",
    "xor",
    "format",
    "srgb",
    "order",
    "layer",
    "metadata",
    "depth",
    "owner",
    "colors",
    "layout",
    "before",
    "after",
    "changed",
    "gap_keys",
    "partial",
    "cpu",
    "rights",
    "exec",
    "watch",
    "busy",
    "planes",
    "topology",
    "identity",
    "boundary",
    "overlap",
    "unknown",
    "fragmented",
    "serial",
    "mask",
    "scissor",
};

enum { REASONS = sizeof reasons / sizeof *reasons };
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
atomic_bool rl_pair_enabled;
static pair_source *source;
static bool reporting;
static _Thread_local bool target_keys;
static rl_pair_result last;
static uint64_t draws, pairs, possible, lost, sequence, failures[REASONS];

void rl_pair_enable(bool report)
{
    if (!rl_shadow_on())
        rl_shadow_enable(false);
    pthread_mutex_lock(&lock);
    if (!source)
        source = calloc(1, sizeof *source + rl_orbis_gfx10_dcc_bytes(16384, 16384));
    reporting = report;
    bool ready = source != NULL;
    atomic_store(&rl_pair_enabled, ready);
    pthread_mutex_unlock(&lock);
    if (!ready && report)
        rl_log(RL_LOG_WARN, "orbis-pair", "unavailable=no_memory");
}

rl_pair_result rl_pair_last(void)
{
    pthread_mutex_lock(&lock);
    rl_pair_result r = last;
    pthread_mutex_unlock(&lock);
    return r;
}

bool rl_pair_read_keys(const rl_orbis_pm4 *p, uint64_t addr, uint8_t *dst)
{
    target_keys = p->read == rl_orbis_agc_read;
    bool ok = rl_shadow_read(p, SH_METADATA, addr, dst, 4096);
    target_keys = false;
    return ok;
}

static bool intersects(const rl_pair_maps *maps, uint64_t addr, uint64_t size)
{
    for (unsigned i = 0; i < 2; i++) {
        for (unsigned k = 0; k < maps->plane[i].runs; k++) {
            const rl_orbis_direct_run *r = &maps->runs[i][k];
            if (addr < r->addr ? r->addr - addr < size : addr - r->addr < r->size)
                return true;
        }
    }
    return false;
}

void rl_pair_event(rl_shadow_kind kind, uint64_t addr, uint64_t bytes, bool write, bool boundary)
{
    if (target_keys && !write && (kind == SH_METADATA || kind == SH_BACKSTOP))
        return;
    pthread_mutex_lock(&lock);
    pair_source *s = source;
    if (kind == SH_END || kind == SH_FAILURE) {
        s->owner = NULL;
        sequence++;
    }
    if (s->owner) {
        rl_pair_result *r = &s->gap;
        if (kind == SH_MAP || kind == SH_ATTACH || kind == SH_AMM || kind == SH_RESET || kind == SH_FREE)
            s->stale = true;
        bool hit = bytes && intersects(&s->maps, addr, bytes);
        if (boundary || kind == SH_UNKNOWN || kind == SH_LABEL || kind == SH_COMPUTE || kind == SH_DMA ||
            (write && kind != SH_BACKSTOP)) {
            r->block[kind]++;
            r->fail |= PAIR_BOUNDARY;
        } else if (kind == SH_BACKSTOP && !hit) {
            pthread_mutex_unlock(&lock);
            return;
        } else if (!bytes || s->stale || (s->maps.fail & PAIR_IDENTITY)) {
            r->unknown[kind]++;
            r->fail |= PAIR_UNKNOWN;
        } else if (hit) {
            r->hit[kind]++;
            r->fail |= PAIR_OVERLAP;
        } else {
            r->disjoint[kind]++;
        }
    }
    pthread_mutex_unlock(&lock);
}

static uint64_t layout(const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, unsigned colors)
{
    const rl_orbis_color *c = d->color;
    const rl_orbis_attachment *a = &c->image;
    uint64_t fail = 0;
    if (p->acb || p->mec_end || p->profile != &rl_orbis_pm4_gfx10 || !p->ordered_memory ||
        p->read != rl_orbis_agc_read || p->write != rl_orbis_agc_write || p->publish != rl_orbis_compute_publish)
        fail |= PAIR_OWNER;
    if (colors != 1)
        fail |= PAIR_COLORS;
    if (d->depth.test || d->depth.stencil_test || d->depth.htile.pitch)
        fail |= PAIR_DEPTH;
    if (c->extra_layers)
        fail |= PAIR_LAYER;
    if (c->format != RL_ORBIS_RGBA8 || a->bytes_per_pixel != 4)
        fail |= PAIR_FORMAT;
    if (a->mode != RL_ORBIS_64KB_R_X)
        fail |= PAIR_MODE;
    if (!a->width || !a->height || a->pitch / 4 < a->width || a->storage_rows < a->height ||
        a->pitch % 512 || a->storage_rows % 128)
        fail |= PAIR_LAYOUT;
    if ((c->dcc_bytes || c->dcc_base) && (!c->dcc_base || (c->dcc_base & 4095) ||
        !c->dcc_bytes || c->dcc_bytes != rl_orbis_gfx10_dcc_bytes(a->width, a->height)))
        fail |= PAIR_METADATA;
    return fail;
}

static uint64_t compare_view(const rl_orbis_color *first, const rl_orbis_color *second)
{
    const rl_orbis_attachment *a = &first->image, *b = &second->image;
    uint64_t fail = 0;
    if (a->address != b->address)
        fail |= PAIR_ADDRESS;
    if (a->width != b->width || a->height != b->height)
        fail |= PAIR_EXTENT;
    if (a->pitch != b->pitch)
        fail |= PAIR_PITCH;
    if (a->storage_rows != b->storage_rows)
        fail |= PAIR_ROWS;
    if (a->pipe_bank_xor != b->pipe_bank_xor)
        fail |= PAIR_XOR;
    if (first->srgb != second->srgb)
        fail |= PAIR_SRGB;
    if (first->swap_rb != second->swap_rb)
        fail |= PAIR_ORDER;
    if (first->dcc_base != second->dcc_base || first->dcc_bytes != second->dcc_bytes)
        fail |= PAIR_METADATA;
    return fail;
}

static bool same_maps(const rl_pair_maps *a, const rl_pair_maps *b)
{
    for (unsigned i = 0; i < 2; i++) {
        if (a->plane[i].runs != b->plane[i].runs || a->plane[i].status != b->plane[i].status)
            return false;
        for (unsigned j = 0; j < a->plane[i].runs; j++) {
            const rl_orbis_direct_run *x = &a->runs[i][j], *y = &b->runs[i][j];
            if (x->addr != y->addr || x->size != y->size || x->lifetime != y->lifetime || x->offset != y->offset ||
                x->view != y->view || x->perm != y->perm || x->protection != y->protection || x->gpu_only != y->gpu_only)
                return false;
        }
    }
    return true;
}

static bool same_target(const pair_source *s, uint64_t addr)
{
    if (addr == s->color.image.address)
        return true;
    const rl_orbis_direct_run *base = NULL, *alias = NULL;
    for (unsigned i = 0; i < s->maps.plane[0].runs; i++) {
        const rl_orbis_direct_run *r = &s->maps.runs[0][i];
        if (r->addr == s->color.image.address)
            base = r;
        if (r->addr == addr)
            alias = r;
    }
    return base && alias && base->lifetime == alias->lifetime && base->offset == alias->offset;
}

static void load_locked(rl_pair_job *job, const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, const rl_pair_maps *maps)
{
    pair_source *s = source;
    job->sequence = ++sequence;
    const rl_orbis_color *c = d->color;
    job->matched = s->owner == p && same_target(s, c->image.address);
    s->owner = NULL;
    if (!job->matched)
        return;
    rl_pair_result *r = &job->result;
    *r = s->gap;
    r->producer = s->number;
    r->first = s->keys;
    r->payload = s->maps.plane[0];
    r->meta = s->maps.plane[1];
    r->next_payload = maps->plane[0];
    r->next_meta = maps->plane[1];
    r->fail |= s->fail | s->maps.fail | maps->fail | compare_view(&s->color, c);
    if (!same_maps(&s->maps, maps) || s->stale)
        r->fail |= PAIR_TOPOLOGY;
    r->joint = !s->maps.fail && !maps->fail && !(r->fail & PAIR_TOPOLOGY);
    if (s->color.dcc_bytes == c->dcc_bytes) {
        for (uint32_t i = 0; i < c->dcc_bytes; i++)
            r->gap_changed += s->published[i] != job->before[i];
        if (r->gap_changed)
            r->fail |= PAIR_GAP_KEYS;
    }
    r->mask = c->write_mask;
    r->blend = c->blend;
    const rl_orbis_raster *sc = &d->raster;
    r->full = !sc->left && !sc->top && sc->right == c->image.width && sc->bottom == c->image.height;
    if (!r->mask || r->mask > 15)
        r->fail |= PAIR_MASK;
    if (sc->left >= sc->right || sc->top >= sc->bottom || sc->right > c->image.width || sc->bottom > c->image.height)
        r->fail |= PAIR_SCISSOR;
}

void rl_pair_snapshot(rl_pair_job *job, const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, bool finish, const rl_pair_maps *maps)
{
    pthread_mutex_lock(&lock);
    if (!finish) {
        load_locked(job, p, d, maps);
        pthread_mutex_unlock(&lock);
        return;
    }
    pair_source *s = source;
    draws++;
    if (job->sequence != sequence) {
        lost++;
        s->owner = NULL;
        sequence++;
        pthread_mutex_unlock(&lock);
        return;
    }
    if (job->matched) {
        rl_pair_result *r = &job->result;
        r->consumer = draws;
        r->second = job->keys;
        r->fail |= job->fail;
        pairs++;
        possible += !r->fail;
        for (unsigned i = 0; i < REASONS; i++)
            failures[i] += (r->fail >> i) & 1;
        last = *r;
        job->emit = reporting;
    }
    s->owner = d->color->image.address ? p : NULL;
    s->number = draws;
    s->color = *d->color;
    s->keys = job->keys;
    s->fail = job->fail;
    s->stale = false;
    s->gap = (rl_pair_result){ 0 };
    s->maps.fail = maps->fail;
    for (unsigned i = 0; i < 2; i++) {
        s->maps.plane[i] = maps->plane[i];
        memcpy(s->maps.runs[i], maps->runs[i], maps->plane[i].runs * sizeof *maps->runs[i]);
    }
    memcpy(s->published, job->before, d->color->dcc_bytes);
    pthread_mutex_unlock(&lock);
}

rl_pair_job *rl_pair_load(const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, unsigned colors, const uint8_t *keys)
{
    uint32_t n = d->color->dcc_bytes;
    rl_pair_job *job = n <= rl_orbis_gfx10_dcc_bytes(16384, 16384) ? calloc(1, sizeof *job + n) : NULL;
    if (!job) {
        pthread_mutex_lock(&lock);
        source->owner = NULL;
        lost++;
        sequence++;
        pthread_mutex_unlock(&lock);
        return NULL;
    }
    job->fail = layout(p, d, colors);
    if (n)
        memcpy(job->before, keys, n);
    rl_pair_vm(job, p, d, false);
    return job;
}

static void classify_keys(rl_pair_job *job, const rl_orbis_color *c, const uint8_t *after)
{
    rl_pair_keys *k = &job->keys;
    const rl_orbis_attachment *a = &c->image;
    if (!c->dcc_bytes || (job->fail & (PAIR_METADATA | PAIR_FORMAT)))
        return;
    unsigned nonexpanded = 0;
    for (uint32_t i = 0; i < c->dcc_bytes; i++) {
        k->changed += job->before[i] != after[i];
        nonexpanded += job->before[i] != 255;
    }
    uint32_t page = 0;
    for (unsigned top = 0; top < a->height; top += 512) {
        for (unsigned left = 0; left < a->width; left += 512, page += 4096) {
            for (unsigned y = top; y < top + 512 && y < a->height; y += 8) {
                for (unsigned x = left; x < left + 512 && x < a->width; x += 8) {
                    unsigned at = page + rl_orbis_gfx10_key_offset(x, y, a->pipe_bank_xor);
                    unsigned value = job->before[at];
                    k->active++;
                    k->after_other += after[at] != 255;
                    if (value == 16)
                        k->origin++;
                    else if (!(value & 63))
                        k->constant++;
                    else if (value != 255)
                        k->other++;
                }
            }
        }
    }
    k->unused = c->dcc_bytes - k->active;
    k->unused_other = nonexpanded - k->origin - k->constant - k->other;
    if (k->origin || k->constant || k->other)
        job->fail |= PAIR_BEFORE;
    if (k->after_other)
        job->fail |= PAIR_AFTER;
    if (k->changed)
        job->fail |= PAIR_CHANGED;
    memcpy(job->before, after, c->dcc_bytes);
}

static void format_plane(char *out, size_t n, rl_pair_plane s)
{
    static const char *const status[] = { "ok", "range", "not_direct", "amm", "no_id", "inconsistent", "capacity" };
    const char *why = (unsigned)s.status < sizeof status / sizeof *status ? status[s.status] : "unknown";
    snprintf(out, n, "%s:%u/%u/%u/%u/%u/%u/%u", why, s.runs, s.duplicates, s.partial, s.cpu, s.rights, s.executable, s.watched);
}

static void format_keys(char *out, size_t n, rl_pair_keys k)
{
    snprintf(out, n, "%u/%u/%u/%u/%u/%u/%u/%u", k.active, k.origin, k.constant, k.other, k.after_other, k.changed,
             k.unused, k.unused_other);
}

static void log_pair(const rl_pair_result *r)
{
    char a[128], b[128], p[96], m[96], q[96], n[96], fail[512] = "", gap[4096] = "";
    format_keys(a, sizeof a, r->first);
    format_keys(b, sizeof b, r->second);
    format_plane(p, sizeof p, r->payload);
    format_plane(m, sizeof m, r->meta);
    format_plane(q, sizeof q, r->next_payload);
    format_plane(n, sizeof n, r->next_meta);
    for (unsigned i = 0; i < REASONS; i++) {
        if ((r->fail >> i) & 1) {
            size_t used = strlen(fail);
            snprintf(fail + used, sizeof fail - used, "%s%s", used ? "," : "", reasons[i]);
        }
    }
    for (unsigned i = 0; i < SH_COUNT; i++) {
        if (r->block[i] || r->hit[i] || r->unknown[i] || r->disjoint[i]) {
            size_t used = strlen(gap);
            snprintf(gap + used, sizeof gap - used, "%s%s:%u/%u/%u/%u", used ? "," : "", rl_shadow_name(i),
                     r->block[i], r->hit[i], r->unknown[i], r->disjoint[i]);
        }
    }
    rl_log(RL_LOG_WARN, "orbis-pair", "edge=%" PRIu64 ":%" PRIu64 " observed_possible=%u fail=%s "
           "proved_keys=%s,%s delta=%u proved_payload=%s,%s proved_meta=%s,%s observed_joint=%u pin=none "
           "observed_gap=%s load=1 samples=1 blend=%u mask=%u scissor=%s coverage=unknown",
           r->producer, r->consumer, !r->fail, *fail ? fail : "none", a, b, r->gap_changed, p, q, m, n,
           r->joint, *gap ? gap : "none", r->blend, r->mask, r->full ? "full" : "rect");
}

void rl_pair_finish(rl_pair_job *job, const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, unsigned colors, const uint8_t *keys)
{
    job->fail |= layout(p, d, colors);
    classify_keys(job, d->color, keys);
    rl_pair_vm(job, p, d, true);
    if (job->emit)
        log_pair(&job->result);
}

void rl_pair_report(void)
{
    uint64_t counts[REASONS];
    pthread_mutex_lock(&lock);
    bool emit = reporting;
    uint64_t total = draws, edges = pairs, ok = possible, dropped = lost;
    memcpy(counts, failures, sizeof counts);
    pthread_mutex_unlock(&lock);
    if (!emit)
        return;
    char failed[1536] = "";
    for (unsigned i = 0; i < REASONS; i++) {
        if (counts[i]) {
            size_t used = strlen(failed);
            snprintf(failed + used, sizeof failed - used, "%s%s:%" PRIu64, used ? "," : "", reasons[i], counts[i]);
        }
    }
    rl_log(RL_LOG_WARN, "orbis-pair", "draws=%" PRIu64 " pairs=%" PRIu64 " observed_possible=%" PRIu64
           " lost=%" PRIu64 " failed=%s proved=staged_keys,view,vm_snapshots observed=interval,joint no_lease=1",
           total, edges, ok, dropped, *failed ? failed : "none");
}
