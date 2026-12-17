#include "nvn_memory.h"
/**
 * @file nvn_label.c
 * docgen:region overview
 * @brief Debug labels and object names for a capture tool (RenderDoc): with VK_EXT_debug_utils on (the core turns it
 * on only when a capture tool is in the process, rlvk_dev.debug_utils), each draw and dispatch the layer replays gets
 * a label that names the guest command (its command set and index in the set, as the game recorded it) and the
 * programs it runs, and each host image made for a guest texture or render target gets a name with its guest GPU
 * address, format and size. A capture then lists the draws as the game issued them and the images by the game's own
 * addresses. Without the extension every call returns at once.
 * docgen:end
 */
#include "nvn_vk.h"
#include "vkdev.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static struct {
    _Atomic bool on;
    PFN_vkCmdBeginDebugUtilsLabelEXT begin;
    PFN_vkCmdEndDebugUtilsLabelEXT end;
    VkCommandBuffer cb;
    replay *stream;
    unsigned depth, engine;
    PFN_vkCmdInsertDebugUtilsLabelEXT insert;
    PFN_vkSetDebugUtilsObjectNameEXT name;
    /** @brief The command being replayed: its set's number (counted from 1 per set replayed) and index in the set. */
    uint64_t set_seq;
    const void *set;
    uint32_t index;
    uint32_t op;
} L;

void nvn_label_init(const rlvk_dev *d)
{
    if (!d->debug_utils)
        return;
    L.insert = (PFN_vkCmdInsertDebugUtilsLabelEXT)d->gipa(d->instance, "vkCmdInsertDebugUtilsLabelEXT");
    L.name = (PFN_vkSetDebugUtilsObjectNameEXT)d->gipa(d->instance, "vkSetDebugUtilsObjectNameEXT");
    L.begin = (PFN_vkCmdBeginDebugUtilsLabelEXT)d->gipa(d->instance, "vkCmdBeginDebugUtilsLabelEXT");
    L.end = (PFN_vkCmdEndDebugUtilsLabelEXT)d->gipa(d->instance, "vkCmdEndDebugUtilsLabelEXT");
    L.on = L.insert && L.name && L.begin && L.end;
    nvn_vk_packet_observers_changed();
}

bool nvn_label_on(void) { return L.on; }

/** @brief Each submitted stream has independent stacks per engine and domain. Vulkan has only one stack,
 * so project the active subsequence in push order when the engine changes or a batch starts. */
typedef struct nvn_groups {
    struct nvn_groups *next;
    unsigned engine, domain;
    char text[];
} nvn_groups;

void nvn_label_close(void)
{
    if (L.depth)
        nvn_rec_drain();
    while (L.depth) {
        L.end(L.cb);
        L.depth--;
    }
    L.stream = NULL;
}

static void project(replay *r, VkCommandBuffer cb, unsigned engine)
{
    if (L.stream == r && L.engine == engine && L.cb == cb)
        return;
    nvn_label_close();
    L.stream = r;
    L.cb = cb;
    L.engine = engine;
    for (nvn_groups *p = r->groups; p; p = p->next) {
        if (p->engine && p->engine != engine)
            continue;
        VkDebugUtilsLabelEXT label = { .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, .pLabelName = p->text };
        L.begin(cb, &label);
        L.depth++;
    }
}

void nvn_label_event(replay *r, VkCommandBuffer cb, const nvn_cmd *e)
{
    unsigned domain = (unsigned)e->x[1], engine = (unsigned)e->x[3];
    const char *text = nvn_cmd_bytes(r->s, e->x[2]);
    if (!L.on || (!text && e->x[4] != NVN_POP))
        return;
    nvn_rec_drain();
    unsigned active = engine ? engine : (L.stream == r ? L.engine : NVN_GRAPHICS);
    if (e->x[4] == NVN_MARK) {
        project(r, cb, active);
        VkDebugUtilsLabelEXT label = { .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, .pLabelName = text };
        L.insert(cb, &label);
        return;
    }
    nvn_groups **last = NULL, **at = &r->groups;
    while (*at) {
        if ((*at)->domain == domain && (*at)->engine == engine)
            last = at;
        at = &(*at)->next;
    }
    if (e->x[4] == NVN_PUSH) {
        size_t len = strlen(text) + 1;
        nvn_groups *p = malloc(sizeof *p + len);
        if (!p)
            return;
        p->next = NULL;
        p->engine = engine;
        p->domain = domain;
        memcpy(p->text, text, len);
        *at = p;
        if (L.stream == r && L.cb == cb && L.engine == active) {
            VkDebugUtilsLabelEXT label = { .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, .pLabelName = text };
            L.begin(cb, &label);
            L.depth++;
            return;
        }
    } else if (last) {
        nvn_groups *p = *last;
        *last = p->next;
        free(p);
        if (L.stream == r && L.cb == cb && L.engine == active && !*last && L.depth) {
            L.end(cb);
            L.depth--;
            return;
        }
    } else
        return;
    nvn_label_close();
    project(r, cb, active);
}

void nvn_label_finish(replay *r)
{
    if (L.stream == r)
        nvn_label_close();
    while (r->groups) {
        nvn_groups *p = r->groups;
        r->groups = p->next;
        free(p);
    }
}

void nvn_label_command(const void *set, uint32_t index, uint32_t op)
{
    if (!L.on)
        return;
    if (set != L.set) {
        L.set = set;
        L.set_seq++;
    }
    L.index = index;
    L.op = op;
}

/** @brief The first 8 hex digits of a program key, or "-" for no program. */
static const char *short_key(const char *key, char out[9])
{
    if (!key)
        return "-";
    snprintf(out, 9, "%.8s", key);
    return out;
}

void nvn_label_draw(replay *r, VkCommandBuffer cb, const char *kind, const char *const keys[6])
{
    if (!L.on)
        return;
    static const char *const stage[6] = { "vs", "tcs", "tes", "gs", "fs", "cs" };
    char text[256], k[9];
    int o = snprintf(text, sizeof text, "%s set %llu cmd %u (%s)", kind, (unsigned long long)L.set_seq, L.index,
                     nvn_cmd_name(L.op));
    for (uint32_t s = 0; s < 6 && o > 0 && (size_t)o < sizeof text; s++)
        if (keys[s])
            o += snprintf(text + o, sizeof text - (size_t)o, " %s %s", stage[s], short_key(keys[s], k));
    VkDebugUtilsLabelEXT l = { .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, .pLabelName = text };
    nvn_rec_drain();
    project(r, cb, keys[5] ? NVN_COMPUTE : NVN_GRAPHICS);
    L.insert(cb, &l);
}

void nvn_label_object(VkObjectType type, uint64_t handle, const char *fmt, ...)
{
    if (!L.on || !handle)
        return;
    char text[192];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    VkDebugUtilsObjectNameInfoEXT n = { .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
                                        .objectType = type,
                                        .objectHandle = handle,
                                        .pObjectName = text };
    L.name(g.dev, &n);
}
/** @brief Labels survive until an image or sampler is materialized. Never retain a guest string pointer. */
static pthread_mutex_t names_lock = PTHREAD_MUTEX_INITIALIZER;

void nvn_label_apply(uint64_t addr, unsigned kind, VkObjectType type, uint64_t handle)
{
    nvn_obj *o = nvn_obj_acquire(addr, kind);
    if (!o)
        return;
    pthread_mutex_lock(&names_lock);
    if (o->label)
        nvn_label_object(type, handle, "%s", o->label);
    pthread_mutex_unlock(&names_lock);
    nvn_obj_release(o);
}

static uint64_t set_label(rl_ctx *c, const uint8_t *mem, unsigned kind)
{
    if (!L.on)
        return nvn_ret(c);
    uint64_t addr = c->x[0];
    const char *text = nvn_str(mem, c->x[1], 65536);
    if (!text)
        text = "";
    nvn_obj *o = nvn_obj_acquire(addr, kind);
    if (!o)
        return nvn_ret(c);
    pthread_mutex_lock(&names_lock);
    free(o->label);
    o->label = strdup(text);
    pthread_mutex_unlock(&names_lock);
    nvn_obj_release(o);
    /* Vulkan wants the named object externally synchronized, and the render worker destroys and replaces a pool's
     * buffer and memory when it moves to device memory, so every name goes out under the NVN lock with the handles
     * read inside it. */
    if (kind == NVN_DEVICE || kind == NVN_QUEUE || kind == NVN_BUFFER || kind == NVN_POOL)
        nvn_lock();
    if (kind == NVN_DEVICE)
        nvn_label_object(VK_OBJECT_TYPE_DEVICE, (uint64_t)g.dev, "%s", text);
    if (kind == NVN_QUEUE)
        nvn_label_object(VK_OBJECT_TYPE_QUEUE, (uint64_t)g.queue, "%s", text);
    if (kind == NVN_BUFFER || kind == NVN_POOL) {
        void *buf = NULL, *memory = NULL;
        nvn_label_backing(addr, kind, &buf, &memory);
        nvn_label_object(VK_OBJECT_TYPE_BUFFER, (uint64_t)buf, "%s", text);
        nvn_label_object(VK_OBJECT_TYPE_DEVICE_MEMORY, (uint64_t)memory, "%s", text);
    }
    if (kind == NVN_DEVICE || kind == NVN_QUEUE || kind == NVN_BUFFER || kind == NVN_POOL)
        nvn_unlock();
    if (kind == NVN_TEXTURE) {
        nvn_lock();
        nvn_tex_desc d;
        uint64_t storage = g.nimages && nvn_texture_desc(addr, &d) ? nvn_tex_storage(&d) : 0;
        for (uint32_t i = 0; storage && i < g.nimages; i++)
            if (g.images[i]->storage == storage)
                nvn_label_object(VK_OBJECT_TYPE_IMAGE, (uint64_t)g.images[i]->image, "%s", text);
        nvn_unlock();
    }
    return nvn_ret(c);
}

#define LABEL_PROC(name, kind) \
    uint64_t nvnh_nvn##name##SetDebugLabel(rl_ctx *c, const uint8_t *mem) { return set_label(c, mem, kind); }
LABEL_PROC(Device, NVN_DEVICE)
LABEL_PROC(Queue, NVN_QUEUE)
LABEL_PROC(MemoryPool, NVN_POOL)
LABEL_PROC(Buffer, NVN_BUFFER)
LABEL_PROC(Sampler, NVN_SAMPLER)
LABEL_PROC(Texture, NVN_TEXTURE)
LABEL_PROC(SamplerPool, NVN_SAMPLER_POOL)
LABEL_PROC(TexturePool, NVN_TEXTURE_POOL)
LABEL_PROC(Window, NVN_WINDOW)
LABEL_PROC(Sync, NVN_SYNC)
LABEL_PROC(CommandBuffer, NVN_CMDBUF)
LABEL_PROC(Program, NVN_PROGRAM)
#undef LABEL_PROC
