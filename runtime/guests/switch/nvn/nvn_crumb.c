#include "nvn_memory.h"
/**
 * @file nvn_crumb.c
 * @brief GPU breadcrumbs: see nvn_crumb.h.
 *
 * The gpu.breadcrumbs setting (auto: AMD only; on; off) is the switch: with a
 * marker extension on the device every draw and dispatch costs two small buffer writes by the command processor and
 * a ring entry on the replay thread.
 */
#include "nvn_crumb.h"
#include "nvn_priv.h"
#include "vkdev.h"
#include <relift/settings.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void nvn_crumb_ring_init(nvn_crumb_ring *ring)
{
    memset(ring, 0, sizeof *ring);
    ring->next = 1;
}

uint64_t nvn_crumb_push(nvn_crumb_ring *ring, const nvn_crumb_entry *e)
{
    uint64_t m = ring->next++;
    nvn_crumb_entry *slot = &ring->entry[m % NVN_CRUMB_RING];
    *slot = *e;
    slot->marker = m;
    return m;
}

/** @brief The full marker number whose low 32 bits are low, the one at or just before latest. */
static uint64_t widen(uint64_t latest, uint32_t low) { return latest - (uint32_t)((uint32_t)latest - low); }

void nvn_crumb_text(const nvn_crumb_ring *ring, uint32_t started, uint32_t finished, char *out, size_t cap)
{
    if (!cap)
        return;
    out[0] = 0;
    if (ring->next <= 1)
        return;
    uint64_t latest = ring->next - 1;
    uint64_t s = widen(latest, started), f = widen(latest, finished);
    /* the device cannot have started what was never recorded; values like that are not markers */
    if (s > latest || f > latest || s <= f)
        return;
    uint64_t oldest = latest >= NVN_CRUMB_RING ? latest - NVN_CRUMB_RING + 1 : 1;
    uint64_t first = f + 1 < oldest ? oldest : f + 1;
    size_t at = (size_t)snprintf(out, cap, "\nGPU breadcrumbs: the device started draw %llu and finished draw %llu (%llu not finished)%s:",
                                 (unsigned long long)s, (unsigned long long)f, (unsigned long long)(s - f),
                                 first > f + 1 ? "; older draws are no longer kept" : "");
    uint32_t shown = 0;
    for (uint64_t m = first; m <= s && shown < NVN_CRUMB_REPORT && at < cap; m++, shown++) {
        const nvn_crumb_entry *e = &ring->entry[m % NVN_CRUMB_RING];
        const nvn_draw_crumb *d = &e->draw;
        if (e->marker != m)
            continue;
        at += (size_t)snprintf(out + at, cap - at,
                               "\n  marker=%llu%s batch=%llu %s vs=%.16s fs=%.16s pipe=0x%llx cmd pool=0x%llx start=0x%llx pos=%u "
                               "count=%u instances=%u first=%u base=%d instanceBase=%u args=0x%llx index=0x%llx "
                               "vertex=0x%llx+%llu",
                               (unsigned long long)m, m == f + 1 ? " (first not finished)" : "", (unsigned long long)e->batch,
                               e->kind == 'c' ? "dispatch" : e->kind == 'm' ? "mesh draw" : "draw", d->vs, d->fs,
                               (unsigned long long)d->pipe, (unsigned long long)e->cmd_pool, (unsigned long long)e->cmd_start,
                               e->cmd_pos, d->count, d->instances, d->first, d->base, d->instance_base,
                               (unsigned long long)d->args, (unsigned long long)d->index, (unsigned long long)d->vertex,
                               (unsigned long long)d->vertex_size);
    }
}

/* ---- the device side ---- */

enum { MODE_NONE, MODE_AMD, MODE_NV, MODE_TEST };

static struct {
    int mode;
    bool tried;
    uint32_t vendor;
    VkBuffer buf;
    VkDeviceMemory mem;
    /** @brief Word 0: the last marker the front end started; word 1: the last it finished. */
    volatile uint32_t *words;
    nvn_crumb_ring *ring;
    void (*get_checkpoints)(VkQueue, uint32_t *, void *);
    /** @brief The layer's next marker was last written; a lost device reads what is below. */
    uint64_t written;
} C;

#define STAGE_BOTTOM 0x2000u

/** @brief VkCheckpointDataNV. */
typedef struct {
    VkStructureType sType;
    void *pNext;
    uint32_t stage;
    void *pCheckpointMarker;
} checkpoint_data;
#define STYPE_CHECKPOINT_DATA_NV 1000206001

bool nvn_crumb_supported(void) { return g.crumb_extensions; }

bool nvn_crumb_on(void) { return C.mode != MODE_NONE; }

enum { CRUMBS_AUTO, CRUMBS_ON, CRUMBS_OFF };

bool nvn_crumb_wanted(uint32_t mode, uint32_t vendor)
{
    /* auto: on where the marker is native (AMD; measured +26 ns recording and ~58 ns of device time per draw on a
     * Radeon 890M); an NVIDIA driver pays about 0.2 us a draw for it, so there it takes gpu.breadcrumbs=on. */
    return mode == CRUMBS_ON || (mode == CRUMBS_AUTO && vendor == 0x1002);
}

static int forced = -1;

void nvn_crumb_test_force(int on) { forced = on; }

static bool switch_on(void)
{
    if (forced >= 0)
        return forced != 0;
    static rl_setting_cache cache;
    return nvn_crumb_wanted((uint32_t)rl_setting_cached("gpu.breadcrumbs", RL_SETTING_ENUM, &cache), C.vendor);
}

bool nvn_crumb_active(void) { return nvn_crumb_on() && switch_on(); }

void nvn_crumb_init(void)
{
    if (C.tried || C.mode == MODE_TEST)
        return;
    C.tried = true;
    VkPhysicalDeviceProperties dp;
    VK(vkGetPhysicalDeviceProperties)(g.phys, &dp);
    C.vendor = dp.vendorID;
    if (!g.buffer_marker && !g.checkpoints)
        return;
    if (!(C.ring = calloc(1, sizeof *C.ring)))
        return;
    nvn_crumb_ring_init(C.ring);
    if (g.buffer_marker && g.write_marker) {
        VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                   .size = 64,
                                   .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
        if (VK(vkCreateBuffer)(g.dev, &bci, NULL, &C.buf) != VK_SUCCESS)
            goto none;
        VkMemoryRequirements req;
        VK(vkGetBufferMemoryRequirements)(g.dev, C.buf, &req);
        /* host memory that is not device local: the CPU can read it after the device is gone */
        const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        int32_t t = nvn_vk_mem_type_outside(req.memoryTypeBits);
        if (t < 0 || (g.memprops.memoryTypes[t].propertyFlags & host) != host)
            t = nvn_vk_mem_type(req.memoryTypeBits, host);
        VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                     .allocationSize = req.size,
                                     .memoryTypeIndex = (uint32_t)t };
        void *map = NULL;
        if (t < 0 || VK(vkAllocateMemory)(g.dev, &mai, NULL, &C.mem) != VK_SUCCESS ||
            VK(vkBindBufferMemory)(g.dev, C.buf, C.mem, 0) != VK_SUCCESS ||
            VK(vkMapMemory)(g.dev, C.mem, 0, VK_WHOLE_SIZE, 0, &map) != VK_SUCCESS)
            goto none;
        C.words = map;
        C.words[0] = C.words[1] = 0;
        C.mode = MODE_AMD;
    } else if (g.checkpoints && g.set_checkpoint) {
        PFN_vkVoidFunction f = VK(vkGetDeviceProcAddr)(g.dev, "vkGetQueueCheckpointDataNV");
        memcpy(&C.get_checkpoints, &f, sizeof f);
        if (!C.get_checkpoints)
            goto none;
        C.mode = MODE_NV;
    }
    if (C.mode != MODE_NONE) {
        rl_log(RL_LOG_INFO, "nvn", "GPU breadcrumbs on (%s): one bottom-of-pipe marker per draw and dispatch",
               C.mode == MODE_AMD ? "VK_AMD_buffer_marker" : "VK_NV_device_diagnostic_checkpoints");
        return;
    }
none:
    free(C.ring);
    C.ring = NULL;
}

uint64_t nvn_crumb_before(const struct replay *r, char kind, const nvn_draw_crumb *draw)
{
    if (nvn_vk_range_worker()) {
        /* par_try checked the setting; don't initialize a setting cache here. */
        if (forced > 0 && nvn_crumb_on())
            NVN_OWNER("GPU draw breadcrumbs");
        return 0;
    }
    if (!nvn_crumb_active())
        return 0;
    nvn_crumb_entry e = { .batch = nvn_vk_submitted() + 1, .kind = kind, .draw = *draw };
    if (r) {
        if (r->s)
            e.cmd_pool = r->s->pool, e.cmd_start = r->s->start;
        e.cmd_pos = r->pos;
    }
    uint64_t m = nvn_crumb_push(C.ring, &e);
    C.written = m;
    return m;
}

void nvn_crumb_after(uint64_t marker)
{
    if (marker && NVN_OWNER("a breadcrumb marker"))
        return;
    if (!marker)
        return;
    if (C.mode == MODE_AMD)
        g.write_marker(g.cb, STAGE_BOTTOM, C.buf, 4, (uint32_t)marker);
    else if (C.mode == MODE_NV)
        g.set_checkpoint(g.cb, (const void *)(uintptr_t)marker);
}

void nvn_crumb_lost_text(char *out, size_t cap)
{
    if (cap)
        out[0] = 0;
    if (!C.ring || C.mode == MODE_NONE)
        return;
    uint32_t started = 0, finished = 0;
    /* Only the finished marker is written: the previous draw's bottom marker already bounds a draw's start, and the
     * draws recorded after it are the candidates. */
    started = (uint32_t)(C.ring->next - 1);
    if (C.mode == MODE_AMD || C.mode == MODE_TEST) {
        if (C.mode != MODE_TEST && rl_vkdev_read_begin(NULL, NULL) != RLVK_SUCCESS)
            return;
        finished = C.words[1];
        if (C.mode != MODE_TEST)
            rl_vkdev_read_end();
    } else if (C.mode == MODE_NV) {
        uint32_t n = 0;
        C.get_checkpoints(g.queue, &n, NULL);
        checkpoint_data *d = calloc(n + 1, sizeof *d);
        if (!d)
            return;
        for (uint32_t i = 0; i < n; i++)
            d[i].sType = (VkStructureType)STYPE_CHECKPOINT_DATA_NV;
        C.get_checkpoints(g.queue, &n, d);
        for (uint32_t i = 0; i < n; i++) {
            if (d[i].stage == STAGE_BOTTOM)
                finished = (uint32_t)(uintptr_t)d[i].pCheckpointMarker;
        }
        free(d);
    }
    nvn_crumb_text(C.ring, started, finished, out, cap);
}

void nvn_crumb_test_attach(volatile uint32_t *words)
{
    if (!words) {
        C.mode = MODE_NONE;
        C.words = NULL;
        return;
    }
    if (!C.ring)
        C.ring = calloc(1, sizeof *C.ring), nvn_crumb_ring_init(C.ring);
    C.words = words;
    C.mode = MODE_TEST;
}

void nvn_crumb_test_reset(void)
{
    if (C.ring)
        nvn_crumb_ring_init(C.ring);
}
