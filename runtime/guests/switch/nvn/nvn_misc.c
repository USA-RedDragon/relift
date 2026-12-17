#include "nvn_memory.h"
/**
 * @file nvn_misc.c
 * @brief NVN procs with little state: descriptor handles, timestamps,
 * events, and the queries of queues, pools and windows.
 */
#include <stdatomic.h>
#include "nvn_priv.h"

#include <pthread.h>
#include <stdlib.h>
#include "nvn_async.h"

/** Round to nearest sixteenth, ties upward. NVN1 adds the half in float, NVN2 in double. */
static uint8_t sample_coord(float f, bool first)
{
    if (!(f > 0.0f))
        return 0;
    if (f >= 0.9375f)
        return 15;
    return first ? (uint8_t)(f * 16.0f + 0.5f) : (uint8_t)((double)f * 16.0 + 0.5);
}

static uint64_t sample_locations(rl_ctx *c, const uint8_t *mem, bool set)
{
    uint32_t start = (uint32_t)c->x[1];
    int32_t count = (int32_t)c->x[2];
    if (count <= 0)
        return nvn_ret(c);
    if (start >= 16 || (uint32_t)count > 16 - start)
        return (uint64_t)rl_guest_fatal(c, "nvn", "invalid sample location range %u + %d", start, count);
    nvn_guest_view view = nvn_guest(mem);
    uint64_t offset = NVN_SAMPLE_LOCATIONS_OFFSET + start, data = c->x[3], addr;
    if (c->x[0] > UINT64_MAX - offset ||
        !nvn_guest_range(view, c->x[0] + offset, (uint32_t)count, &addr) ||
        !nvn_guest_range(view, data, (uint32_t)count * 2 * sizeof(float), &addr))
        return (uint64_t)rl_guest_fatal(c, "nvn", "sample locations outside guest memory");
    uint64_t state = c->x[0] + offset;
    bool first = nvn_generation() == 1;
    for (int32_t i = 0; i < count; i++) {
        float xy[2];
        uint64_t pair = data + i * sizeof xy;
        if (set) {
            memcpy(xy, mem + pair, sizeof xy);
            nvn_st8(view, state + i, sample_coord(xy[0], first) | (sample_coord(xy[1], first) << 4));
        } else {
            uint8_t packed = mem[state + i];
            xy[0] = (float)(packed & 15) / 16.0f;
            xy[1] = (float)(packed >> 4) / 16.0f;
            nvn_copy(view, pair, xy, sizeof xy);
        }
    }
    return nvn_ret(c);
}

uint64_t nvnh_nvnMultisampleStateSetSampleLocations(rl_ctx *c, const uint8_t *mem)
{
    return sample_locations(c, mem, true);
}

uint64_t nvnh_nvnMultisampleStateGetSampleLocations(rl_ctx *c, const uint8_t *mem)
{
    return sample_locations(c, mem, false);
}

/** @brief nvnDeviceGetSeparateTextureHandle(const NVNdevice *, int id): the id with the NVN1 mark, as the driver encodes it. */
uint64_t nvnh_nvnDeviceGetSeparateTextureHandle(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    c->x[0] = (uint64_t)(int64_t)(int32_t)c->x[1] | nvn_sampled_handle_mark();
    return nvn_ret(c);
}

/** @brief nvnDeviceGetSeparateSamplerHandle(const NVNdevice *, int id): id << 20, as the driver encodes it. */
uint64_t nvnh_nvnDeviceGetSeparateSamplerHandle(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    c->x[0] = (uint64_t)(int64_t)(int32_t)c->x[1] << 20;
    return nvn_ret(c);
}

/** @brief nvnDeviceGetTexelFetchHandle(const NVNdevice *, int id): the id with the NVN1 mark. */
uint64_t nvnh_nvnDeviceGetTexelFetchHandle(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    c->x[0] = (uint64_t)(int64_t)(int32_t)c->x[1] | nvn_sampled_handle_mark();
    return nvn_ret(c);
}

/** @brief nvnDeviceGetUniformBufferHandle(const NVNdevice *, NVNbufferAddress, size_t): the driver's packing (sdk 0x5f85b0). */
uint64_t nvnh_nvnDeviceGetUniformBufferHandle(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    uint64_t hi = (0x1e0000000000ull + (c->x[2] << 41)) & 0xffffe00000000000ull;
    c->x[0] = hi | c->x[1] >> 4;
    return nvn_ret(c);
}

/** @brief nvnDeviceGetCommandHandleMemorySize(const NVNdevice *, NVNcommandHandle): relift's handles hold no guest memory. */
uint64_t nvnh_nvnDeviceGetCommandHandleMemorySize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    c->x[0] = 0;
    return nvn_ret(c);
}

/** @brief nvnDeviceFinalizeCommandHandle(NVNdevice *, NVNcommandHandle). */
static void finalize_run(void *arg) { nvn_cmdset_free((uint64_t)(uintptr_t)arg); }

uint64_t nvnh_nvnDeviceFinalizeCommandHandle(rl_ctx *c, const uint8_t *mem)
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
uint64_t nvnh_nvnDeviceGetCurrentTimestampInNanoseconds(rl_ctx *c, const uint8_t *mem)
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
uint64_t nvnh_nvnDeviceGetTimestampInNanoseconds(rl_ctx *c, const uint8_t *mem)
{
    c->x[0] = c->x[1] ? nvn_gpu_ns(rl_ld64(mem, c->x[1] + 8)) : 0;
    return nvn_ret(c);
}

typedef struct nvn_event {
    nvn_obj o;
    uint64_t pool, offset, addr;
} nvn_event;

/** @brief nvnEventInitialize(NVNevent *, const NVNeventBuilder *): NVNboolean; the value is the u32 at the builder's pool and offset. */
uint64_t nvnh_nvnEventInitialize(rl_ctx *c, const uint8_t *mem)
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
uint64_t nvnh_nvnEventFinalize(rl_ctx *c, const uint8_t *mem)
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

/** @brief nvnEventGetValue(const NVNevent *): uint32_t. */
uint64_t nvnh_nvnEventGetValue(rl_ctx *c, const uint8_t *mem)
{
    nvn_event *e = event_of(c);
    if (!e)
        return RL_PENDING;
    /* event signals queued behind mirror landings (nvn_vk.c, land) are made before the guest reads the word */
    nvn_vk_land_event_read((const uint32_t *)(mem + e->addr));
    c->x[0] = __atomic_load_n((const uint32_t *)(mem + e->addr), __ATOMIC_ACQUIRE);
    return nvn_ret(c);
}

/** @brief NVNeventSignalMode: write the value, or add it. */
enum { EVENT_WRITE = 0, EVENT_ADD = 1 };

/** @brief nvnEventSignal(NVNevent *, NVNeventSignalMode, uint32_t value). */
typedef struct async_pump {
    rl_ctx *c;
    const uint8_t *mem;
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
static bool pump_posted(rl_ctx *c, const uint8_t *mem)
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

uint64_t nvnh_nvnEventSignal(rl_ctx *c, const uint8_t *mem)
{
    nvn_event *e = event_of(c);
    if (!e)
        return RL_PENDING;
    nvn_signal_word(nvn_guest(mem), e->addr, (uint32_t)c->x[2], (uint32_t)c->x[1] == EVENT_ADD, NVN_WRITE_CPU);
    /* The word is written now, as the console's CPU writes it; only the replay it releases moves to the worker. */
    nvn_capture_stats_take(mem);
    if (!pump_posted(c, mem)) {
        nvn_async_drain();
        nvn_vk_pump(c, mem);
    }
    return nvn_ret(c);
}

/** @brief nvnEventGetMemoryPool(const NVNevent *). */
uint64_t nvnh_nvnEventGetMemoryPool(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_event *e = event_of(c);
    if (!e)
        return RL_PENDING;
    c->x[0] = e->pool;
    return nvn_ret(c);
}

/** @brief nvnEventGetMemoryOffset(const NVNevent *). */
uint64_t nvnh_nvnEventGetMemoryOffset(rl_ctx *c, const uint8_t *mem)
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
uint64_t nvnh_nvnDeviceRegisterFastClearColor(rl_ctx *c, const uint8_t *mem)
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
uint64_t nvnh_nvnDeviceRegisterFastClearDepth(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    c->x[0] = 1;
    return nvn_ret(c);
}

/** @brief Returns from a proc that has no effect in relift's layer (void: x0 is not read). */
static uint64_t noop(const rl_ctx *c) { return nvn_ret(c); }

/**
 * @brief nvnCommandBufferSetStencilCullCriteria(NVNcommandBuffer *, ...). Does nothing:
 * the driver only appends one GPU method pair to the command memory, which relift never writes: it sets when the GPU may cull a tile early on the stencil value, which is an optimization of the order work is done in that the host's own early tests also take.
 */
uint64_t nvnh_nvnCommandBufferSetStencilCullCriteria(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    return noop(c);
}

/**
 * @brief nvnCommandBufferOverrideSubtileSize(NVNcommandBuffer *, ...). Does nothing:
 * the driver only appends one GPU method word to the command memory, which relift never writes: it sets the size of the GPU's binning subtiles, a layout the host GPU chooses for itself.
 */
uint64_t nvnh_nvnCommandBufferOverrideSubtileSize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    return noop(c);
}

/**
 * @brief nvnCommandBufferSetSubpixelPrecisionBias(NVNcommandBuffer *, int, int). Does nothing:
 * the driver only appends sixteen GPU method words to the command memory, which relift never writes: they bias the sub-pixel grid the GPU snaps vertices to, which a host rasterizer fixes for itself (a vertex may land one sub-pixel step away from the console's).
 */
uint64_t nvnh_nvnCommandBufferSetSubpixelPrecisionBias(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    return noop(c);
}

/**
 * @brief nvnCommandBufferDiscardColor(NVNcommandBuffer *, int). Does nothing:
 * the driver appends one GPU method word to the command memory, which relift never writes, unless its device flags it off (a byte of the device record); the call says the render target's contents are not needed afterward, so leaving them as they are is one of the values left undefined.
 */
uint64_t nvnh_nvnCommandBufferDiscardColor(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    return noop(c);
}

/**
 * @brief nvnCommandBufferDiscardDepthStencil(NVNcommandBuffer *). Does nothing:
 * the driver appends one GPU method word to the command memory, which relift never writes, unless its device flags it off (a byte of the device record); the call says the depth and stencil contents are not needed afterward, so leaving them as they are is one of the values left undefined.
 */
uint64_t nvnh_nvnCommandBufferDiscardDepthStencil(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    return noop(c);
}

/** @brief Procs that answer 0: no queue error, no command memory relift tracks, no attached debugger. */
uint64_t nvn_zero(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    c->x[0] = 0;
    return nvn_ret(c);
}

/** @brief nvnTextureGetTextureAddress(const NVNtexture *): the GPU address of its storage. */
uint64_t nvnh_nvnTextureGetTextureAddress(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_tex_desc dd;
    const nvn_tex_desc *d = nvn_texture_desc(c->x[0], &dd) ? &dd : NULL;
    c->x[0] = d ? nvn_pool_gpu(d->pool) + d->offset : 0;
    return nvn_ret(c);
}
