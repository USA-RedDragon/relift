/** @file rdna_memory.inc
 * @brief Included by mem.c. Serial states are idle, issued and executing. */
#include "rdna_memory.h"

#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
static _Atomic uint64_t rdna_serial;

typedef struct {
    rl_rdna_span range;
    direct_alloc *alloc;
    uint64_t offset;
} rdna_mapping;

/** @brief ENTRY_STATE assumption (AMD 70648 p. 23), not confirmed on PS5:
 * SPI program low/high supply the entry address. Require both writes and verify all code bytes. */
static const char *rdna_program_pair(const rl_orbis_pm4 *p, uint32_t reg, rl_rdna_program code, rdna_mapping *m)
{
    rl_orbis_pm4_range sh = p->profile->ranges[RL_PM4_SH];
    if (sh.count < 2 || reg < sh.first || reg - sh.first > sh.count - 2 || !p->regs[RL_PM4_SH] ||
        !p->written[RL_PM4_SH] || !p->written[RL_PM4_SH][reg - sh.first] || !p->written[RL_PM4_SH][reg - sh.first + 1])
        return "RDNA program pair";
    uint64_t hi = rl_orbis_pm4_reg(p, reg + 1);
    uint64_t pc = (hi << 40) | ((uint64_t)rl_orbis_pm4_reg(p, reg) << 8);
    if (hi > 255 || !pc || !code.data || !code.bytes || code.bytes % 4 || code.bytes > 1024 * 1024)
        return "RDNA program extent";
    m->range = (rl_rdna_span){ pc, code.bytes };
    return NULL;
}

static const char *rdna_map_locked(rdna_mapping *m, bool target)
{
    uint64_t addr = m->range.addr, bytes = m->range.bytes;
    if (!addr || (addr & 3) || addr >= (UINT64_C(1) << 48) || bytes > (UINT64_C(1) << 48) - addr)
        return "RDNA range";
    uint64_t mask = g_vm.host_page - 1, start = addr & ~mask;
    uint64_t size = ((addr + bytes + mask) & ~mask) - start;
    rl_orbis_ps_read_span span;
    switch (ps_span_locked(start, size, &span, true)) {
    case RL_DIRECT_OK: break;
    case RL_DIRECT_CPU: return "RDNA CPU mapping";
    case RL_DIRECT_ALIAS: return "RDNA alias";
    case RL_DIRECT_AMM: return "RDNA AMM";
    case RL_DIRECT_OBSERVER: return "RDNA observer";
    case RL_DIRECT_RIGHTS: return "RDNA rights";
    case RL_DIRECT_NOT_DIRECT: return "RDNA non-direct mapping";
    default: return "RDNA mapping";
    }
    backing_interval inverse;
    rl_orbis_direct_run run;
    size_t count = 0;
    if (direct_identity_locked(start, size, &inverse, &run, 1, &count) != RL_DIRECT_OK || count != 1 ||
        run.addr != start || run.size != size || !run.gpu_only || run.perm != RL_VM_NONE ||
        run.offset != span.offset || (run.offset & mask) || run.lifetime != span.lifetime || run.view != span.view)
        return "RDNA inverse";
    uint32_t rw = RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    if ((run.protection != rw && (target || run.protection != RL_ORBIS_PROT_GPU_READ)) ||
        !image_gpu_access_locked(start, size, run.protection))
        return "RDNA rights";
    m->alloc = direct_view_at(addr)->alloc;
    m->offset = span.offset + (addr - start);
    return NULL;
}

static const char *rdna_verify_locked(const rdna_mapping *m, rl_rdna_program code, const char *mismatch)
{
    uint8_t chunk[4096];
    for (size_t at = 0; at < code.bytes;) {
        size_t n = code.bytes - at;
        if (n > sizeof chunk)
            n = sizeof chunk;
        if (!direct_gpu_copy(m->alloc, m->offset + at, chunk, NULL, n) ||
            memcmp(chunk, (const uint8_t *)code.data + at, n))
            return mismatch;
        at += n;
    }
    return NULL;
}

static const char *rdna_available_locked(void)
{
    if (rl_vkdev_lost())
        return "RDNA device lost";
    if (!g_ps5_space || !g_vm.host_page || g_cpu_rollback_failed || g_pixel_topology == UINT64_MAX)
        return "RDNA topology";
    if (g_pin.token || g_pin_waiters)
        return "RDNA pinned";
    if (!fragment_available_locked() || rl_shadow_on() || rl_pair_on() || atomic_load(&rl_fast_writer_active))
        return "RDNA observer";
    return NULL;
}

static const char *rdna_commit_locked(const rl_rdna_request *r, const rl_rdna_private *job, uint8_t *guest)
{
    if (rl_vkdev_read_begin(NULL, NULL))
        return "RDNA device lost";
    bool cancelled = atomic_load(r->cancelled) || rl_orbis_queue_cancelled();
    rl_vkdev_read_end();
    if (cancelled)
        return "RDNA cancelled";
    for (size_t at = 0; at < job->bytes;) {
        size_t start = at;
        while (at < job->bytes && memcmp(job->seed + at, job->pixels + at, 4))
            at += 4;
        if (at != start) {
            write_backstop_locked(r->color.image.address + start, at - start);
            memcpy(guest + start, job->pixels + start, at - start);
        } else {
            at += 4;
        }
    }
    return NULL;
}

static const char *rdna_locked(const rl_rdna_request *r, rdna_mapping *maps, rl_rdna_private *job,
                               rl_rdna_private_fn *execute, void *context)
{
    const char *why = rdna_available_locked();
    if (why)
        return why;
    if (atomic_load(r->cancelled) || rl_orbis_queue_cancelled())
        return "RDNA cancelled";
    unsigned target = r->count + 2;
    for (unsigned i = 0; i <= target; ++i) {
        rdna_mapping *m = maps + i;
        why = rdna_map_locked(m, i == target);
        if (why)
            return why;
        for (unsigned k = 0; k < i; ++k)
            if (m->alloc == maps[k].alloc && m->offset < maps[k].offset + maps[k].range.bytes &&
                maps[k].offset < m->offset + m->range.bytes)
                return "RDNA overlap";
    }
    if (!maps[target].alloc->delta_view)
        return "RDNA cold color";
    uint8_t *guest = maps[target].alloc->delta_view + maps[target].offset;
    why = rdna_verify_locked(maps, r->es, "RDNA ES code");
    if (!why)
        why = rdna_verify_locked(maps + 1, r->ps, "RDNA PS code");
    if (why)
        return why;
    uint8_t copies[RL_RDNA_INPUTS][64];
    for (unsigned i = 0; i < r->count; ++i) {
        const rdna_mapping *m = maps + i + 2;
        if (!direct_gpu_copy(m->alloc, m->offset, copies[i], NULL, m->range.bytes))
            return "RDNA input copy";
        job->inputs[i].data = copies[i];
        job->inputs[i].bytes = m->range.bytes;
    }
    uint8_t *seed = job->pixels + job->bytes;
    memcpy(seed, guest, job->bytes);
    job->seed = seed;
    memcpy(job->pixels, seed, job->bytes);
#ifdef RL_ORBIS_RDNA_DEBUG
    rdna_private_active = true;
#endif
    why = execute(context, job);
#ifdef RL_ORBIS_RDNA_DEBUG
    rdna_private_active = false;
#endif
    if (why)
        return why;
    why = rdna_available_locked();
    return why ? why : rdna_commit_locked(r, job, guest);
}

static const char *rdna_attempt(const rl_rdna_request *request, rl_rdna_private_fn *execute, void *context)
{
    if (!request || !execute || !request->cancelled || request->count > RL_RDNA_INPUTS)
        return "RDNA request";
    const rl_rdna_request snapshot = *request;
    const rl_rdna_request *r = &snapshot;
    const rl_orbis_pm4 *p = r->pm4;
    if (!p || p->profile != &rl_orbis_pm4_gfx10 || p->acb || p->mec_end || p->read != rl_orbis_agc_read ||
        p->write != rl_orbis_agc_write || p->fast_writer.epoch || p->isolated_draw)
        return "RDNA effective graphics only";
    if (ps_versions_held || !rl_orbis_versions_allowed())
        return "RDNA observers or nested lock";
    const rl_orbis_attachment *a = &r->color.image;
    if (r->color.format != RL_ORBIS_RGBA8 || pix1_linear_color(&r->color) || !a->address || (a->address & 255) ||
        !a->width || !a->height || a->width > 16384 || a->height > 16384 || a->pitch != a->width * 4 ||
        a->storage_rows != a->height || (uint64_t)a->pitch * a->height > 64 * 1024 * 1024)
        return "RDNA color";
    rdna_mapping maps[RL_RDNA_INPUTS + 3];
    const char *why = rdna_program_pair(p, 0x2cc8, r->es, maps);
    if (!why)
        why = rdna_program_pair(p, 0x2c08, r->ps, maps + 1);
    if (why)
        return why;
    for (unsigned i = 0; i < r->count; ++i) {
        size_t bytes = r->inputs[i].bytes;
        if (bytes < 4 || bytes > 64 || (bytes & (bytes - 1)))
            return "RDNA input extent";
        maps[i + 2].range = r->inputs[i];
    }
    rl_rdna_private job = { .count = r->count, .bytes = (size_t)a->pitch * a->height };
    maps[r->count + 2].range = (rl_rdna_span){ a->address, job.bytes };
    job.pixels = malloc(2 * job.bytes);
    if (!job.pixels)
        return "RDNA storage";
    pthread_mutex_lock(&g_lock);
    why = rdna_locked(r, maps, &job, execute, context);
    pthread_mutex_unlock(&g_lock);
    free(job.pixels);
    return why;
}
#endif

uint64_t rl_rdna_memory_issue(void)
{
#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
    uint64_t id = atomic_load(&rdna_serial);
    if (!(id % 3) && id <= UINT64_MAX - 3 &&
        atomic_compare_exchange_strong(&rdna_serial, &id, id + 1))
        return id + 1;
#endif
    return 0;
}

const char *rl_rdna_memory_draw(uint64_t ticket, const rl_rdna_request *request,
                                rl_rdna_private_fn *execute, void *context)
{
#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
    if (ticket % 3 != 1 || !atomic_compare_exchange_strong(&rdna_serial, &ticket, ticket + 1))
        return "RDNA spent";
    const char *why;
    int state;
    if (pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &state))
        why = "RDNA cancellation guard";
    else {
        why = rdna_attempt(request, execute, context);
        atomic_store(&rdna_serial, ticket + 2);
        pthread_setcancelstate(state, NULL);
        return why;
    }
    atomic_store(&rdna_serial, ticket + 2);
    return why;
#else
    (void)ticket;
    (void)request;
    (void)execute;
    (void)context;
    return "RDNA unsupported host";
#endif
}
