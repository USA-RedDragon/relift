/**
 * @file nvn_misc.c
 * @brief NVN procs with little state: descriptor handles, timestamps,
 * events, and the queries of queues, pools and windows.
 */
#include <stdatomic.h>
#include "nvn_priv.h"

#include <pthread.h>
#include "nvn_async.h"

/** @brief nvnDeviceGetSeparateTextureHandle(const NVNdevice *, int id): the id with the NVN1 mark, as the driver encodes it. */
uint64_t nvnh_nvnDeviceGetSeparateTextureHandle(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = (uint64_t)(int64_t)(int32_t)c->x[1] | nvn_sampled_handle_mark();
    return nvn_ret(c);
}

/** @brief nvnDeviceGetSeparateSamplerHandle(const NVNdevice *, int id): id << 20, as the driver encodes it. */
uint64_t nvnh_nvnDeviceGetSeparateSamplerHandle(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = (uint64_t)(int64_t)(int32_t)c->x[1] << 20;
    return nvn_ret(c);
}

/** @brief nvnDeviceGetTexelFetchHandle(const NVNdevice *, int id): the id with the NVN1 mark. */
uint64_t nvnh_nvnDeviceGetTexelFetchHandle(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = (uint64_t)(int64_t)(int32_t)c->x[1] | nvn_sampled_handle_mark();
    return nvn_ret(c);
}

/** @brief nvnDeviceGetUniformBufferHandle(const NVNdevice *, NVNbufferAddress, size_t): the driver's packing (sdk 0x5f85b0). */
uint64_t nvnh_nvnDeviceGetUniformBufferHandle(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint64_t hi = (0x1e0000000000ull + (c->x[2] << 41)) & 0xffffe00000000000ull;
    c->x[0] = hi | c->x[1] >> 4;
    return nvn_ret(c);
}

/** @brief nvnDeviceGetCommandHandleMemorySize(const NVNdevice *, NVNcommandHandle): relift's handles hold no guest memory. */
uint64_t nvnh_nvnDeviceGetCommandHandleMemorySize(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = 0;
    return nvn_ret(c);
}

/** @brief nvnDeviceFinalizeCommandHandle(NVNdevice *, NVNcommandHandle). */
static void finalize_run(void *arg) { nvn_cmdset_free((uint64_t)(uintptr_t)arg); }

uint64_t nvnh_nvnDeviceFinalizeCommandHandle(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    /* A set the game finalizes may still be queued for the replay worker: it is freed behind it. */
    if (nvn_async_enabled() && nvn_async_post_at("nvnDeviceFinalizeCommandHandle", finalize_run, (void *)(uintptr_t)c->x[1]))
        return nvn_ret(c);
    nvn_async_drain();
    nvn_cmdset_free(c->x[1]);
    return nvn_ret(c);
}

/** @brief nvnDeviceGetCurrentTimestampInNanoseconds(const NVNdevice *). */
uint64_t nvnh_nvnDeviceGetCurrentTimestampInNanoseconds(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = rl_guest_clock_ns();
    return nvn_ret(c);
}

/**
 * @brief nvnDeviceGetTimestampInNanoseconds(const NVNdevice *, const NVNcounterData *): the counter's timestamp in
 * nanoseconds. A counter report holds it in GPU ticks of the 19.2 MHz timer, as the console's GPU writes it (a game
 * may read the word itself), so it is converted here.
 */
uint64_t nvnh_nvnDeviceGetTimestampInNanoseconds(rl_ctx *c, uint8_t *mem)
{
    c->x[0] = c->x[1] ? nvn_gpu_ns(rl_ld64(mem, c->x[1] + 8)) : 0;
    return nvn_ret(c);
}

typedef struct nvn_event {
    nvn_obj o;
    uint64_t pool, offset, addr;
} nvn_event;

/** @brief nvnEventInitialize(NVNevent *, const NVNeventBuilder *): NVNboolean; the value is the u32 at the builder's pool and offset. */
uint64_t nvnh_nvnEventInitialize(rl_ctx *c, uint8_t *mem)
{
    uint64_t ev = c->x[0], builder = c->x[1], pool = 0, offset = 0;
    int rc = nvn_driver_call(c, mem, "nvnEventBuilderGetMemoryPool", &builder, 1, &pool);
    if (rc == RL_OK)
        rc = nvn_driver_call(c, mem, "nvnEventBuilderGetMemoryOffset", &builder, 1, &offset);
    if (rc != RL_OK)
        return (uint64_t)rc;
    uint64_t base = nvn_pool_memory(pool, NULL);
    if (!base)
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnEventInitialize: pool 0x%llx is not a memory pool",
                                        (unsigned long long)pool);
    nvn_event *e = (nvn_event *)nvn_obj_new(ev, NVN_EVENT, sizeof *e);
    if (e) {
        e->pool = pool;
        e->offset = offset;
        e->addr = base + offset;
    }
    c->x[0] = nvn_obj_publish((nvn_obj *)e) != NULL;
    return nvn_ret(c);
}

uint64_t nvn_event_word(uint64_t event)
{
    nvn_event *e = (nvn_event *)nvn_obj_get(event, NVN_EVENT);
    return e ? e->addr : 0;
}

/** @brief nvnEventFinalize(NVNevent *). */
uint64_t nvnh_nvnEventFinalize(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_obj_free(nvn_obj_get(c->x[0], NVN_EVENT));
    return nvn_ret(c);
}

static nvn_event *event_of(rl_ctx *c)
{
    nvn_event *e = (nvn_event *)nvn_obj_get(c->x[0], NVN_EVENT);
    if (!e)
        rl_guest_fatal(c, "nvn", "event proc on 0x%llx, not an event", (unsigned long long)c->x[0]);
    return e;
}

/**
 * @brief The values events will hold once the replay worker runs the submits queued for it: a submit's command-buffer
 * signals (write mode), noted when it is queued and dropped once it has run. The game polls an event the GPU signals
 * at the end of its frame's work; read from memory, the poll held the game until the render thread had recorded and
 * run that frame (the reference answers it at once and holds the present instead).
 */
#define PROMISES 64u
static struct {
    pthread_mutex_t lock;
    struct {
        uint64_t addr, seq;
        uint32_t value;
    } v[PROMISES];
    uint32_t n;
} promised = { .lock = PTHREAD_MUTEX_INITIALIZER };

/**
 * @brief RELIFT_NVN_EVENT_STATS=1: per event word, the signals queued submits promised (writes and adds), the game's
 * polls of it and how many a promise answered; logged every 4096 polls. Up to 8 words, racy counts.
 */
static struct {
    uint64_t addr, writes, adds, polls, answered, cpu;
} ev_stat[8];

static void ev_note(uint64_t addr, int what)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_EVENT_STATS");
        on = e && *e == '1';
    }
    if (!on)
        return;
    static uint64_t polls;
    for (int i = 0; i < 8; i++) {
        if (!ev_stat[i].addr)
            ev_stat[i].addr = addr;
        if (ev_stat[i].addr != addr)
            continue;
        uint64_t *f = what == 0 ? &ev_stat[i].writes : what == 1 ? &ev_stat[i].adds : what == 2 ? &ev_stat[i].polls
                      : what == 3 ? &ev_stat[i].answered : &ev_stat[i].cpu;
        __atomic_fetch_add(f, 1, __ATOMIC_RELAXED);
        break;
    }
    if (what == 2 && (__atomic_add_fetch(&polls, 1, __ATOMIC_RELAXED) & 4095) == 0)
        for (int i = 0; i < 8 && ev_stat[i].addr; i++)
            rl_log(RL_LOG_INFO, "nvn",
                   "event word 0x%llx: %llu queued writes, %llu queued adds, %llu CPU signals, %llu polls, %llu answered ahead",
                   (unsigned long long)ev_stat[i].addr, (unsigned long long)ev_stat[i].writes,
                   (unsigned long long)ev_stat[i].adds, (unsigned long long)ev_stat[i].cpu,
                   (unsigned long long)ev_stat[i].polls, (unsigned long long)ev_stat[i].answered);
}

void nvn_event_promise(uint64_t addr, uint32_t value, bool add, uint32_t now, uint64_t seq)
{
    ev_note(addr, add ? 1 : 0);
    pthread_mutex_lock(&promised.lock);
    uint32_t i = 0;
    while (i < promised.n && promised.v[i].addr != addr)
        i++;
    /* an add counts from the value the signals queued before it leave, else from the word as it is now */
    if (add)
        value += i < promised.n ? promised.v[i].value : now;
    if (i == promised.n && promised.n < PROMISES)
        promised.n++;
    if (i < promised.n) {
        promised.v[i].addr = addr;
        promised.v[i].value = value;
        promised.v[i].seq = seq;
    }
    pthread_mutex_unlock(&promised.lock);
}

void nvn_event_promises_ran(uint64_t seq)
{
    pthread_mutex_lock(&promised.lock);
    for (uint32_t i = 0; i < promised.n;)
        if (promised.v[i].seq <= seq)
            promised.v[i] = promised.v[--promised.n];
        else
            i++;
    pthread_mutex_unlock(&promised.lock);
}

static bool promise_of(uint64_t addr, uint32_t *value)
{
    bool has = false;
    pthread_mutex_lock(&promised.lock);
    for (uint32_t i = 0; i < promised.n && !has; i++)
        if (promised.v[i].addr == addr) {
            *value = promised.v[i].value;
            has = true;
        }
    pthread_mutex_unlock(&promised.lock);
    return has;
}

/** @brief nvnEventGetValue(const NVNevent *): uint32_t. */
uint64_t nvnh_nvnEventGetValue(rl_ctx *c, uint8_t *mem)
{
    nvn_event *e = event_of(c);
    if (!e)
        return RL_PENDING;
    static int ahead = -1;
    static int8_t is_ab = -1;
    uint32_t v;
    ev_note(e->addr, 2);
    if (nvn_flag("RELIFT_NVN_EVENT_AHEAD", &ahead, &is_ab) && promise_of(e->addr, &v)) {
        ev_note(e->addr, 3);
        __atomic_fetch_add(&nvn_ab_engaged, 1, __ATOMIC_RELAXED);
        c->x[0] = v;
        return nvn_ret(c);
    }
    c->x[0] = __atomic_load_n((uint32_t *)(void *)(mem + e->addr), __ATOMIC_ACQUIRE);
    return nvn_ret(c);
}

/** @brief NVNeventSignalMode: write the value, or add it. */
enum { EVENT_WRITE = 0, EVENT_ADD = 1 };

/** @brief nvnEventSignal(NVNevent *, NVNeventSignalMode, uint32_t value). */
typedef struct async_pump {
    rl_ctx *c;
    uint8_t *mem;
} async_pump;

/** @brief Pumps posted by nvnEventSignal that the worker has not run yet (nvn_event_pumps_pending). */
static _Atomic uint32_t pumps_pending;

uint32_t nvn_event_pumps_pending(void) { return atomic_load(&pumps_pending); }

typedef struct pump_item {
    nvn_async_fn run;
    void *arg;
} pump_item;

static void pump_item_run(void *arg)
{
    pump_item *p = arg;
    p->run(p->arg);
    atomic_fetch_sub(&pumps_pending, 1);
    free(p);
}

bool nvn_event_post(nvn_async_fn run, void *arg)
{
    pump_item *p = malloc(sizeof *p);
    if (!p)
        return false;
    *p = (pump_item){ run, arg };
    atomic_fetch_add(&pumps_pending, 1);
    if (nvn_async_post_at("nvnEventSignal", pump_item_run, p))
        return true;
    atomic_fetch_sub(&pumps_pending, 1);
    free(p);
    return false;
}

static void async_pump_run(void *arg)
{
    async_pump *a = arg;
    nvn_vk_pump(a->c, a->mem);
    free(a->c);
    free(a);
}

/**
 * @brief With the replay worker on, the replay a signal lets go runs on the worker, behind the items before it, as the
 * console's GPU goes on by itself; false when it could not be posted (the caller pumps on its own thread).
 * Off by default (one scene ran 5x slower with it, cause not yet named); RELIFT_NVN_ASYNC_EVENTS=1 turns it on.
 */
static bool pump_posted(rl_ctx *c, uint8_t *mem)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_ASYNC_EVENTS");
        on = e && *e == '1';
    }
    if (!(on || nvn_render_thread_on()) || !nvn_async_enabled())
        return false;
    async_pump *a = malloc(sizeof *a);
    if (!a)
        return false;
    a->c = nvn_async_snapshot(c);
    a->mem = mem;
    if (a->c && nvn_event_post(async_pump_run, a))
        return true;
    free(a->c);
    free(a);
    return false;
}

uint64_t nvnh_nvnEventSignal(rl_ctx *c, uint8_t *mem)
{
    nvn_event *e = event_of(c);
    if (!e)
        return RL_PENDING;
    uint32_t *p = (uint32_t *)(void *)(mem + e->addr);
    ev_note(e->addr, 4);
    if ((uint32_t)c->x[1] == EVENT_ADD)
        __atomic_add_fetch(p, (uint32_t)c->x[2], __ATOMIC_RELEASE);
    else
        __atomic_store_n(p, (uint32_t)c->x[2], __ATOMIC_RELEASE);
    /* The word is written now, as the console's CPU writes it; only the replay it releases moves to the worker. */
    nvn_capture_stats_take(mem);
    if (!pump_posted(c, mem)) {
        nvn_async_drain();
        nvn_vk_pump(c, mem);
    }
    return nvn_ret(c);
}

/** @brief nvnEventGetMemoryPool(const NVNevent *). */
uint64_t nvnh_nvnEventGetMemoryPool(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_event *e = event_of(c);
    if (!e)
        return RL_PENDING;
    c->x[0] = e->pool;
    return nvn_ret(c);
}

/** @brief nvnEventGetMemoryOffset(const NVNevent *). */
uint64_t nvnh_nvnEventGetMemoryOffset(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_event *e = event_of(c);
    if (!e)
        return RL_PENDING;
    c->x[0] = e->offset;
    return nvn_ret(c);
}

/** @brief NVNformats with integer channels, which the SDK driver's format table marks as having no float fast clear. */
static const uint64_t int_formats[3] = { 0x4001b19b19b19b18ull, 0x01b1840000000000ull, 0x600000000ull };

/**
 * @brief nvnDeviceRegisterFastClearColor(NVNdevice *, const float *color, NVNformat): NVNboolean. A fast clear
 * color only lets the GPU compress clears; relift's clears do not depend on it. The driver refuses formats with
 * integer channels and accepts the rest while its table has room; relift's table never fills.
 */
uint64_t nvnh_nvnDeviceRegisterFastClearColor(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t f = (uint32_t)c->x[2];
    c->x[0] = f < 192 && !(int_formats[f / 64] >> (f % 64) & 1);
    return nvn_ret(c);
}

/**
 * @brief nvnDeviceRegisterFastClearDepth(NVNdevice *, float depth): NVNboolean. As for a fast clear color, the value
 * only lets the GPU compress depth clears, which relift's clears do not depend on. The driver adds the value to the
 * device's hardware table of clear values and answers whether it had room (NVN1 and NVN2 drivers read: true while the
 * table has an entry free, whatever the value); relift's table never fills.
 */
uint64_t nvnh_nvnDeviceRegisterFastClearDepth(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = 1;
    return nvn_ret(c);
}

/** @brief Returns from a proc that has no effect in relift's layer (void: x0 is not read). */
static uint64_t noop(const rl_ctx *c) { return nvn_ret(c); }

/**
 * @brief nvnCommandBufferSetColorReductionEnable(NVNcommandBuffer *, NVNboolean). Does nothing:
 * the driver only appends one GPU method word to the command memory, which relift never writes, and color reduction is a GPU bandwidth optimization of render target writes that a host render target does not have; a full-precision target is within what the optimization may produce (inferred, see .work/s2-console-questions.md).
 */
uint64_t nvnh_nvnCommandBufferSetColorReductionEnable(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return noop(c);
}

/**
 * @brief nvnCommandBufferSetColorReductionThresholds(NVNcommandBuffer *, ...). Does nothing:
 * the driver only appends two GPU method words to the command memory, which relift never writes: the thresholds of the color reduction that nvnCommandBufferSetColorReductionEnable switches, which a host render target does not have.
 */
uint64_t nvnh_nvnCommandBufferSetColorReductionThresholds(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return noop(c);
}

/**
 * @brief nvnCommandBufferSetStencilCullCriteria(NVNcommandBuffer *, ...). Does nothing:
 * the driver only appends one GPU method pair to the command memory, which relift never writes: it sets when the GPU may cull a tile early on the stencil value, which is an optimization of the order work is done in that the host's own early tests also take.
 */
uint64_t nvnh_nvnCommandBufferSetStencilCullCriteria(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return noop(c);
}

/**
 * @brief nvnCommandBufferOverrideSubtileSize(NVNcommandBuffer *, ...). Does nothing:
 * the driver only appends one GPU method word to the command memory, which relift never writes: it sets the size of the GPU's binning subtiles, a layout the host GPU chooses for itself.
 */
uint64_t nvnh_nvnCommandBufferOverrideSubtileSize(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return noop(c);
}

/**
 * @brief nvnCommandBufferSetSubpixelPrecisionBias(NVNcommandBuffer *, int, int). Does nothing:
 * the driver only appends sixteen GPU method words to the command memory, which relift never writes: they bias the sub-pixel grid the GPU snaps vertices to, which a host rasterizer fixes for itself (a vertex may land one sub-pixel step away from the console's).
 */
uint64_t nvnh_nvnCommandBufferSetSubpixelPrecisionBias(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return noop(c);
}

/**
 * @brief nvnCommandBufferDiscardColor(NVNcommandBuffer *, int). Does nothing:
 * the driver appends one GPU method word to the command memory, which relift never writes, unless its device flags it off (a byte of the device record); the call says the render target's contents are not needed afterward, so leaving them as they are is one of the values left undefined.
 */
uint64_t nvnh_nvnCommandBufferDiscardColor(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return noop(c);
}

/**
 * @brief nvnCommandBufferDiscardDepthStencil(NVNcommandBuffer *). Does nothing:
 * the driver appends one GPU method word to the command memory, which relift never writes, unless its device flags it off (a byte of the device record); the call says the depth and stencil contents are not needed afterward, so leaving them as they are is one of the values left undefined.
 */
uint64_t nvnh_nvnCommandBufferDiscardDepthStencil(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return noop(c);
}

/** @brief Procs that answer 0: no queue error, no command memory relift tracks, no attached debugger. */
uint64_t nvn_zero(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = 0;
    return nvn_ret(c);
}

/** @brief nvnTextureGetTextureAddress(const NVNtexture *): the GPU address of its storage. */
uint64_t nvnh_nvnTextureGetTextureAddress(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_tex_desc dd;
    const nvn_tex_desc *d = nvn_texture_desc(c->x[0], &dd) ? &dd : NULL;
    c->x[0] = d ? nvn_pool_gpu(d->pool) + d->offset : 0;
    return nvn_ret(c);
}
