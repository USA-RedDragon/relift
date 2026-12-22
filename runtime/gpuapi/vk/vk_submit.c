/**
 * @file vk_submit.c
 * @brief Queue submits, with secondary command buffers submitted through a
 * primary.
 *
 */
#include "vkf.h"
#include <relift/finish.h>

#include <stdlib.h>

/** @brief A submission that ran primaries: the fence an empty submit after it on the same queue signals. */
typedef struct vkf_wsub {
    /** @brief The layer's fence. */
    VkFence fence;
    /** @brief Wrappers and retired entries that hold it. */
    uint32_t refs;
    /** @brief The empty submit that signals the fence was made. */
    bool sent;
    /** @brief The fence was seen signaled. */
    bool done;
    VkQueue untracked_queue;
    /** @brief Next in the device's list. */
    struct vkf_wsub *next;
} vkf_wsub;

/** @brief What the guest let go of while a submission may still run it: freed once every one of subs is done. */
typedef struct vkf_wdead {
    /** @brief A primary of the wrap pool to free, or NULL. */
    VkCommandBuffer primary;
    /** @brief Guest command buffers to free from pool (a secondary and its primary twin), or NULL. */
    VkCommandBuffer guest[2];
    /** @brief The guest pool of guest, or the pool to destroy. */
    VkCommandPool pool;
    /** @brief Destroy pool rather than free guest from it. */
    bool destroy_pool;
    bool pool_owns_guest;
    /** @brief The submissions to wait for, one reference each. */
    vkf_wsub **subs;
    /** @brief Number of subs. */
    uint32_t nsubs;
    /** @brief Next in the device's list. */
    struct vkf_wdead *next;
} vkf_wdead;

typedef struct vkf_wrap_queue {
    VkQueue queue;
    vkf_wsub *sub;
} vkf_wrap_queue;

/** @brief The primary that runs one secondary, or for a primary twin only the submissions that ran it. */
typedef struct vkf_wrapper {
    VkCommandBuffer primary;
    uint64_t gen;
    VkCommandPool pool;
    size_t nqueues, capacity;
    vkf_wrap_queue queues[];
} vkf_wrapper;

static vkf_wrapper *new_wrapper(const vkf_dev *d)
{
    size_t queues = d->host_queues;
    if (queues > (SIZE_MAX - sizeof(vkf_wrapper)) / sizeof(vkf_wrap_queue))
        rl_stop("vk", "queue wrapper size overflow");
    vkf_wrapper *w = calloc(1, sizeof *w + queues * sizeof(vkf_wrap_queue));
    if (!w)
        rl_stop("vk", "cannot allocate queue wrapper");
    w->capacity = queues;
    return w;
}

static bool sub_done(const vkf_fns *fns, VkDevice dev, vkf_wsub *u)
{
    if (!u)
        return true;
    if (u->sent && !u->done)
        u->done = VKF_FN(fns, vkGetFenceStatus)(dev, u->fence) == VK_SUCCESS;
    return u->done;
}

static void sub_put(vkf_wsub *u)
{
    if (u)
        u->refs--;
}

static void free_guest(const vkf_fns *fns, VkDevice dev, vkf_dev *d, vkf_wdead *e)
{
    for (int i = 0; i < 2; i++) {
        if (!e->guest[i])
            continue;
        vkf_decode_cb_reset(fns, dev, d, e->guest[i], true);
        if (!e->pool_owns_guest)
            VKF_FN(fns, vkFreeCommandBuffers)(dev, e->pool, 1, &e->guest[i]);
    }
}

static bool wrapper_idle(const vkf_fns *fns, VkDevice dev, const vkf_wrapper *w)
{
    for (size_t i = 0; i < w->nqueues; i++)
        if (!sub_done(fns, dev, w->queues[i].sub))
            return false;
    return true;
}

/** @brief Moves w's submissions into e. Wrap lock held. */
static void take_subs(vkf_wdead *e, vkf_wrapper *w)
{
    if (!w || !w->nqueues)
        return;
    vkf_wsub **subs = realloc(e->subs, (e->nsubs + w->nqueues) * sizeof *subs);
    if (!subs)
        rl_stop("vk", "cannot allocate retired submissions");
    e->subs = subs;
    for (size_t i = 0; i < w->nqueues; i++)
        e->subs[e->nsubs++] = w->queues[i].sub;
    w->nqueues = 0;
}

/** @brief Moves w's submissions into a new retired entry for primary and pool. Wrap lock held. */
static vkf_wdead *retire(vkf_dev *d, vkf_wrapper *w, VkCommandBuffer primary, VkCommandPool pool)
{
    vkf_wdead *e = calloc(1, sizeof *e);
    if (!e)
        rl_stop("vk", "cannot allocate retirement record");
    e->primary = primary;
    e->pool = pool;
    take_subs(e, w);
    e->next = d->wdead;
    d->wdead = e;
    return e;
}

/** @brief Frees what is retired and done and recycles the fences no one holds. Wrap lock held. */
static void reap(const vkf_fns *fns, VkDevice dev, vkf_dev *d)
{
    for (vkf_wdead **pe = &d->wdead; *pe;) {
        vkf_wdead *e = *pe;
        bool done = true;
        for (uint32_t i = 0; i < e->nsubs && done; i++)
            done = sub_done(fns, dev, e->subs[i]);
        if (!done) {
            pe = &e->next;
            continue;
        }
        *pe = e->next;
        if (e->primary)
            VKF_FN(fns, vkFreeCommandBuffers)(dev, d->wrap_pool, 1, &e->primary);
        if (e->destroy_pool)
            VKF_FN(fns, vkDestroyCommandPool)(dev, e->pool, NULL);
        else
            free_guest(fns, dev, d, e);
        for (uint32_t i = 0; i < e->nsubs; i++)
            sub_put(e->subs[i]);
        free(e->subs);
        free(e);
    }
    for (vkf_wsub **pu = &d->wsubs; *pu;) {
        vkf_wsub *u = *pu;
        if (u->refs || ((u->sent || u->untracked_queue) && !sub_done(fns, dev, u))) {
            pu = &u->next;
            continue;
        }
        *pu = u->next;
        if (!u->fence) {
            free(u);
            continue;
        }
        if (u->sent) {
            VkResult reset = vkf_device_result(d, VKF_FN(fns, vkResetFences)(dev, 1, &u->fence));
            if (reset != VK_SUCCESS) {
                rl_log(RL_LOG_WARN, "vk", "vkResetFences: discarding tracking fence %p after reset failed (%d)",
                       (void *)u->fence, (int)reset);
                VKF_FN(fns, vkDestroyFence)(dev, u->fence, NULL);
                free(u);
                continue;
            }
        }
        u->untracked_queue = NULL;
        u->sent = u->done = false;
        u->next = d->wsub_free;
        d->wsub_free = u;
    }
}

static vkf_wsub *sub_new(const vkf_fns *fns, VkDevice dev, vkf_dev *d, VkResult *result)
{
    vkf_wsub *u = d->wsub_free;
    if (u)
        d->wsub_free = u->next;
    else {
        u = calloc(1, sizeof *u);
        if (!u)
            rl_stop("vk", "cannot allocate submission record");
        VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        *result = vkf_device_result(d, VKF_FN(fns, vkCreateFence)(dev, &fci, NULL, &u->fence));
        if (*result != VK_SUCCESS)
            u->fence = NULL;
    }
    u->next = d->wsubs;
    d->wsubs = u;
    return u;
}

static VkResult prepare_backing(vkf_call *k, VkCommandBuffer *backing, bool primary)
{
    vkf_obj *o = k->obj;
    VkDevice dev = o->parent->host;
    vkf_dev *d = o->dev;
    uint64_t key = (uint64_t)(uintptr_t)*backing;
    pthread_mutex_lock(&d->wrap_lock);
    vkf_wrapper *w = key ? vkf_map_get(d->wraps, key) : NULL;
    VkResult r = VK_SUCCESS;
    if (!key || (w && !wrapper_idle(k->fns, dev, w))) {
        VkCommandBufferAllocateInfo ai = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = (VkCommandPool)(uintptr_t)o->pool,
            .level = primary ? VK_COMMAND_BUFFER_LEVEL_PRIMARY : VK_COMMAND_BUFFER_LEVEL_SECONDARY,
            .commandBufferCount = 1,
        };
        VkCommandBuffer fresh = NULL;
        r = VKF_FN(k->fns, vkAllocateCommandBuffers)(dev, &ai, &fresh);
        if (r == VK_SUCCESS) {
            if (w) {
                vkf_wdead *dead = retire(d, w, w->primary, w->pool);
                dead->guest[0] = *backing;
                vkf_map_put(d->wraps, key, NULL);
                free(w);
            }
            *backing = fresh;
        }
    }
    pthread_mutex_unlock(&d->wrap_lock);
    return r;
}

static uint64_t g_begins;

uint64_t vkh_vkBeginCommandBuffer(rl_ctx *restrict c, uint8_t *mem)
{
    vkf_call k;
    vkf_begin(&k, c, mem);
    VkCommandBuffer cb = vkf_first(&k, VKG_KIND_VkCommandBuffer, c->x[0]);
    if (!cb)
        return vkf_bad_handle(&k, VKG_vkBeginCommandBuffer, c->x[0]);
    VkCommandBufferBeginInfo *bi = vkg_ain_VkCommandBufferBeginInfo(&k, c->x[1], 1);
    vkf_obj *o = k.obj;
    if (o->secondary && bi) {
        bool primary = !bi->pInheritanceInfo && !(bi->flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT);
        bool switch_level = primary != o->as_primary;
        VkCommandBuffer backing = switch_level ? o->other : cb;
        VkResult r = prepare_backing(&k, &backing, primary);
        if (r != VK_SUCCESS) {
            c->x[0] = (uint32_t)vkf_result(&k, VKG_vkBeginCommandBuffer, r);
            return vkf_end(&k);
        }
        if (switch_level || backing != cb)
            vkf_obj_replace_host(o, backing, switch_level);
        o->as_primary = primary;
        cb = backing;
        o->gen = __atomic_add_fetch(&g_begins, 1, __ATOMIC_RELAXED);
        if (!o->as_primary && !bi->pInheritanceInfo) {
            VkCommandBufferInheritanceInfo *inh = vkf_alloc(&k, sizeof *inh);
            *inh = (VkCommandBufferInheritanceInfo){ .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO };
            bi->pInheritanceInfo = inh;
        }
    }
    o->begin_flags = bi ? bi->flags : 0;
    vkf_depth_cb_begin(o, bi);
    vkf_split_reset(o);
    if (bi && bi->pInheritanceInfo)
        vkf_depth_format_list(&k, o->dev, bi->pInheritanceInfo->pNext);
    vkf_decode_cb_reset(k.fns, o->parent->host, o->dev, cb, false);
    c->x[0] = (uint32_t)vkf_result(&k, VKG_vkBeginCommandBuffer, VKF_FN(k.fns, vkBeginCommandBuffer)(cb, bi));
    return vkf_end(&k);
}

/** @brief The secondaries one submit runs through primaries. */
typedef struct vkf_used {
    /** @brief Their host handles. */
    VkCommandBuffer *cb;
    /** @brief Number of cb, and room for. */
    uint32_t n, cap;
} vkf_used;

static void note_used(vkf_call *k, vkf_used *u, VkCommandBuffer cb)
{
    if (u->n == u->cap) {
        uint32_t cap = u->cap ? u->cap * 2 : 8;
        VkCommandBuffer *g = vkf_alloc(k, cap * sizeof *g);
        for (uint32_t i = 0; i < u->n; i++)
            g[i] = u->cb[i];
        u->cb = g;
        u->cap = cap;
    }
    u->cb[u->n++] = cb;
}

/** @brief Notes a primary twin a submit runs as it is, so that it is freed only once that submit is done. */
static void twin_used(vkf_call *k, vkf_dev *d, const vkf_obj *o, VkCommandBuffer cb, vkf_used *used)
{
    pthread_mutex_lock(&d->wrap_lock);
    vkf_wrapper *w = vkf_map_get(d->wraps, (uint64_t)(uintptr_t)cb);
    if (!w) {
        w = new_wrapper(d);
        w->pool = (VkCommandPool)(uintptr_t)o->pool;
        vkf_map_put(d->wraps, (uint64_t)(uintptr_t)cb, w);
    }
    note_used(k, used, cb);
    pthread_mutex_unlock(&d->wrap_lock);
}

static VkCommandBuffer wrapped(vkf_call *k, VkDevice dev, vkf_dev *d, VkCommandBuffer cb, vkf_used *used)
{
    vkf_obj *o = vkf_obj_find_host(VKG_KIND_VkCommandBuffer, cb);
    if (!o || !o->secondary)
        return cb;
    if (o->as_primary) {
        twin_used(k, d, o, cb, used);
        return cb;
    }
    if (o->begin_flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT) {
        if (rl_once(0x5345434F4E440000ull))
            rl_log(RL_LOG_WARN, "vk", "a secondary command buffer that continues a render pass was submitted");
        return cb;
    }
    VkCommandBuffer out = cb;
    pthread_mutex_lock(&d->wrap_lock);
    if (!d->wrap_pool) {
        VkCommandPoolCreateInfo pci = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        };
        if (VKF_FN(k->fns, vkCreateCommandPool)(dev, &pci, NULL, &d->wrap_pool) < 0)
            d->wrap_pool = NULL;
        else
            rl_log(RL_LOG_INFO, "vk", "the guest submits secondary command buffers; they run through primaries");
    }
    vkf_wrapper *w = d->wrap_pool ? vkf_map_get(d->wraps, (uint64_t)(uintptr_t)cb) : NULL;
    if (d->wrap_pool && !w) {
        w = new_wrapper(d);
        VkCommandBufferAllocateInfo ai = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = d->wrap_pool,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        if (VKF_FN(k->fns, vkAllocateCommandBuffers)(dev, &ai, &w->primary) < 0) {
            free(w);
            w = NULL;
        } else {
            w->pool = (VkCommandPool)(uintptr_t)o->pool;
            vkf_map_put(d->wraps, (uint64_t)(uintptr_t)cb, w);
        }
    }
    if (w && w->gen != o->gen && !wrapper_idle(k->fns, dev, w)) {
        VkCommandBufferAllocateInfo ai = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = d->wrap_pool,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        VkCommandBuffer fresh = NULL;
        if (VKF_FN(k->fns, vkAllocateCommandBuffers)(dev, &ai, &fresh) >= 0) {
            retire(d, w, w->primary, NULL);
            w->primary = fresh;
        }
    }
    if (w && w->gen != o->gen && wrapper_idle(k->fns, dev, w)) {
        VkCommandBufferBeginInfo bi = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = o->begin_flags & VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT,
        };
        VKF_FN(k->fns, vkResetCommandBuffer)(w->primary, 0);
        VKF_FN(k->fns, vkBeginCommandBuffer)(w->primary, &bi);
        VKF_FN(k->fns, vkCmdExecuteCommands)(w->primary, 1, &cb);
        if (VKF_FN(k->fns, vkEndCommandBuffer)(w->primary) >= 0)
            w->gen = o->gen;
    }
    if (w && w->gen == o->gen) {
        out = w->primary;
        note_used(k, used, cb);
    }
    pthread_mutex_unlock(&d->wrap_lock);
    return out;
}

/** @brief After a submit to q that ran the primaries of used: an empty submit signals a fence of the layer's when they are done. Queue lock held. */
static VkResult track(vkf_call *k, VkDevice dev, vkf_dev *d, VkQueue q, const vkf_used *used, const char *call)
{
    pthread_mutex_lock(&d->wrap_lock);
    reap(k->fns, dev, d);
    VkResult marker = VK_SUCCESS;
    const char *failure = "creating the tracking fence";
    vkf_wsub *u = used->n ? sub_new(k->fns, dev, d, &marker) : NULL;
    if (u && marker == VK_SUCCESS) {
        failure = "submitting the tracking marker";
        marker = vkf_device_result(d, VKF_FN(k->fns, vkQueueSubmit)(q, 0, NULL, u->fence));
        u->sent = marker == VK_SUCCESS;
    }
    if (u && !u->sent)
        u->untracked_queue = q;
    for (uint32_t i = 0; u && i < used->n; i++) {
        vkf_wrapper *w = vkf_map_get(d->wraps, (uint64_t)(uintptr_t)used->cb[i]);
        if (!w)
            continue;
        size_t slot = 0;
        while (slot < w->nqueues && w->queues[slot].queue != q)
            slot++;
        if (slot == w->nqueues) {
            if (slot == w->capacity) {
                rl_stop("vk", "wrapper submitted on a queue outside the device's queue set");
            }
            w->nqueues++;
        } else {
            if (w->queues[slot].sub == u)
                continue;
            sub_put(w->queues[slot].sub);
        }
        w->queues[slot] = (vkf_wrap_queue){q, u};
        u->refs++;
    }
    pthread_mutex_unlock(&d->wrap_lock);
    if (marker == VK_SUCCESS)
        return VK_SUCCESS;

    rl_log(RL_LOG_WARN, "vk", "%s: queue %p accepted work but %s failed (%d); waiting for completion",
           call, (void *)q, failure, (int)marker);
    vkf_wait_enter(k, 1);
    VkResult idle = vkf_device_result(d, VKF_FN(k->fns, vkQueueWaitIdle)(q));
    if (idle == VK_SUCCESS || idle == VK_ERROR_DEVICE_LOST) {
        pthread_mutex_lock(&d->wrap_lock);
        u->done = true;
        pthread_mutex_unlock(&d->wrap_lock);
    } else {
        rl_log(RL_LOG_WARN, "vk", "%s: queue %p wait failed (%d); retaining pending backing",
               call, (void *)q, (int)idle);
    }
    return idle == VK_ERROR_DEVICE_LOST || marker == VK_ERROR_DEVICE_LOST ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}

static const VkCommandBuffer *wrap_list(vkf_call *k, VkDevice dev, vkf_dev *d, const VkCommandBuffer *cbs, uint32_t n, vkf_used *used)
{
    VkCommandBuffer *out = NULL;
    for (uint32_t i = 0; i < n; i++) {
        VkCommandBuffer w = wrapped(k, dev, d, cbs[i], used);
        if (w != cbs[i] && !out) {
            out = vkf_alloc(k, n * sizeof *out);
            for (uint32_t j = 0; j < n; j++)
                out[j] = cbs[j];
        }
        if (out)
            out[i] = w;
    }
    return out ? out : cbs;
}

void vkf_sparse_enter(vkf_call *k)
{
    vkf_queue_enter(k);
    vkf_dev *d = k->obj->dev;
    if (!d->decoding)
        return;
    uint32_t count = (uint32_t)k->c->x[1];
    const VkBindSparseInfo *info = vkg_ain_VkBindSparseInfo(k, k->c->x[2], count);
    for (uint32_t i = 0; info && i < count; i++) {
        for (uint32_t j = 0; j < info[i].bufferBindCount; j++) {
            const VkSparseBufferMemoryBindInfo *buf = &info[i].pBufferBinds[j];
            for (uint32_t b = 0; b < buf->bindCount; b++) {
                const VkSparseMemoryBind *bind = &buf->pBinds[b];
                vkf_mem_gpu_write(d, (uint64_t)(uintptr_t)bind->memory, bind->memoryOffset, bind->size,
                                  (uint64_t)(uintptr_t)buf->buffer, false);
            }
        }
        for (uint32_t j = 0; j < info[i].imageOpaqueBindCount; j++) {
            const VkSparseImageOpaqueMemoryBindInfo *img = &info[i].pImageOpaqueBinds[j];
            for (uint32_t b = 0; b < img->bindCount; b++) {
                const VkSparseMemoryBind *bind = &img->pBinds[b];
                vkf_mem_gpu_write(d, (uint64_t)(uintptr_t)bind->memory, bind->memoryOffset, bind->size,
                                  (uint64_t)(uintptr_t)img->image, true);
            }
        }
        for (uint32_t j = 0; j < info[i].imageBindCount; j++) {
            const VkSparseImageMemoryBindInfo *img = &info[i].pImageBinds[j];
            for (uint32_t b = 0; b < img->bindCount; b++) {
                const VkSparseImageMemoryBind *bind = &img->pBinds[b];
                vkf_mem_gpu_write(d, (uint64_t)(uintptr_t)bind->memory, bind->memoryOffset, VK_WHOLE_SIZE,
                                  (uint64_t)(uintptr_t)img->image, true);
            }
        }
    }
}

static VkDevice queue_device(vkf_call *k) { return (VkDevice)k->obj->parent->host; }

uint64_t vkh_vkQueueSubmit(rl_ctx *restrict c, uint8_t *mem)
{
    vkf_call k;
    vkf_begin(&k, c, mem);
    VkQueue q = vkf_first(&k, VKG_KIND_VkQueue, c->x[0]);
    if (!q)
        return vkf_bad_handle(&k, VKG_vkQueueSubmit, c->x[0]);
    uint32_t n = (uint32_t)c->x[1];
    VkSubmitInfo *si = vkg_ain_VkSubmitInfo(&k, c->x[2], n);
    vkf_dev *d = k.obj->dev;
    for (uint32_t i = 0; d->decoding && si && i < n; i++) {
        const bool waits = si[i].waitSemaphoreCount != 0;
        VkResult ready = vkf_decode_uploads(&k, queue_device(&k), si[i].pCommandBuffers, si[i].commandBufferCount, waits, "vkQueueSubmit");
        if (ready != VK_SUCCESS) {
            c->x[0] = (uint32_t)vkf_result(&k, VKG_vkQueueSubmit, ready);
            return vkf_end(&k);
        }
    }
    vkf_used used = { 0 };
    if (__atomic_load_n(&d->secondaries, __ATOMIC_RELAXED))
        for (uint32_t i = 0; si && i < n; i++)
            si[i].pCommandBuffers =
                wrap_list(&k, queue_device(&k), d, si[i].pCommandBuffers, si[i].commandBufferCount, &used);
    vkf_queue_enter(&k);
    VkResult r = vkf_device_result(d, VKF_FN(k.fns, vkQueueSubmit)(q, n, si, (VkFence)(uintptr_t)c->x[3]));
    if (r >= 0 && (used.n || d->wdead))
        r = track(&k, queue_device(&k), d, q, &used, "vkQueueSubmit");
    if (r >= 0)
        vkf_settle(d, k.fns, q);
    vkf_queue_unlock(&k);
    vkf_wait_return(&k);
    c->x[0] = (uint32_t)vkf_result(&k, VKG_vkQueueSubmit, r);
    return vkf_end(&k);
}

uint64_t vkh_vkQueueSubmit2(rl_ctx *restrict c, uint8_t *mem)
{
    vkf_call k;
    vkf_begin(&k, c, mem);
    VkQueue q = vkf_first(&k, VKG_KIND_VkQueue, c->x[0]);
    if (!q)
        return vkf_bad_handle(&k, VKG_vkQueueSubmit2, c->x[0]);
    PFN_vkQueueSubmit2 fn = VKF_FN(k.fns, vkQueueSubmit2);
    if (!fn)
        return vkf_no_fn(&k, VKG_vkQueueSubmit2);
    uint32_t n = (uint32_t)c->x[1];
    VkSubmitInfo2 *si = vkg_ain_VkSubmitInfo2(&k, c->x[2], n);
    vkf_dev *d = k.obj->dev;
    for (uint32_t i = 0; d->decoding && si && i < n; i++) {
        const bool waits = si[i].waitSemaphoreInfoCount != 0;
        for (uint32_t j = 0; j < si[i].commandBufferInfoCount; j++) {
            VkResult ready = vkf_decode_uploads(&k, queue_device(&k), &si[i].pCommandBufferInfos[j].commandBuffer, 1, waits, "vkQueueSubmit2");
            if (ready != VK_SUCCESS) {
                c->x[0] = (uint32_t)vkf_result(&k, VKG_vkQueueSubmit2, ready);
                return vkf_end(&k);
            }
        }
    }
    vkf_used used = { 0 };
    if (__atomic_load_n(&d->secondaries, __ATOMIC_RELAXED))
        for (uint32_t i = 0; si && i < n; i++) {
            VkCommandBufferSubmitInfo *ci = (VkCommandBufferSubmitInfo *)si[i].pCommandBufferInfos;
            for (uint32_t j = 0; ci && j < si[i].commandBufferInfoCount; j++)
                ci[j].commandBuffer = wrapped(&k, queue_device(&k), d, ci[j].commandBuffer, &used);
        }
    vkf_queue_enter(&k);
    VkResult r = vkf_device_result(d, fn(q, n, si, (VkFence)(uintptr_t)c->x[3]));
    if (r >= 0 && (used.n || d->wdead))
        r = track(&k, queue_device(&k), d, q, &used, "vkQueueSubmit2");
    if (r >= 0)
        vkf_settle(d, k.fns, q);
    vkf_queue_unlock(&k);
    vkf_wait_return(&k);
    c->x[0] = (uint32_t)vkf_result(&k, VKG_vkQueueSubmit2, r);
    return vkf_end(&k);
}

bool vkf_wrap_drop(const vkf_fns *fns, void *dev, vkf_dev *d, void *secondary, void *twin, bool keep)
{
    __atomic_sub_fetch(&d->secondaries, 1, __ATOMIC_RELAXED);
    bool deferred = false;
    pthread_mutex_lock(&d->wrap_lock);
    void *cb[2] = { secondary, twin };
    vkf_wrapper *w[2] = { NULL, NULL };
    bool idle = true;
    for (int i = 0; i < 2; i++)
        if (cb[i] && (w[i] = vkf_map_get(d->wraps, (uint64_t)(uintptr_t)cb[i]))) {
            vkf_map_put(d->wraps, (uint64_t)(uintptr_t)cb[i], NULL);
            idle = idle && wrapper_idle(fns, (VkDevice)dev, w[i]);
        }
    if (idle)
        for (int i = 0; i < 2; i++) {
            if (w[i] && w[i]->primary)
                VKF_FN(fns, vkFreeCommandBuffers)((VkDevice)dev, d->wrap_pool, 1, &w[i]->primary);
            if (w[i])
                for (size_t j = 0; j < w[i]->nqueues; j++)
                    sub_put(w[i]->queues[j].sub);
        }
    else {
        vkf_wdead *e = retire(d, w[0], w[0] ? w[0]->primary : NULL, (w[0] ? w[0] : w[1])->pool);
        take_subs(e, w[1]);
        if (!keep) {
            e->guest[0] = (VkCommandBuffer)secondary;
            e->guest[1] = (VkCommandBuffer)twin;
        }
        deferred = !keep;
    }
    free(w[0]);
    free(w[1]);
    pthread_mutex_unlock(&d->wrap_lock);
    return deferred;
}

bool vkf_wrap_pool_destroy(const vkf_fns *fns, void *dev, vkf_dev *d, uint64_t pool)
{
    VkCommandPool p = (VkCommandPool)(uintptr_t)pool;
    pthread_mutex_lock(&d->wrap_lock);
    vkf_wdead *keep = NULL;
    uint32_t n = 0;
    for (vkf_wdead *e = d->wdead; e; e = e->next)
        if (!e->destroy_pool && e->pool == p)
            n += e->nsubs;
    if (n) {
        keep = retire(d, NULL, NULL, p);
        keep->destroy_pool = true;
        keep->subs = calloc(n, sizeof *keep->subs);
        if (!keep->subs)
            rl_stop("vk", "cannot allocate command pool submissions");
        for (vkf_wdead *e = d->wdead; e; e = e->next)
            if (e != keep && !e->destroy_pool && e->pool == p) {
                e->pool_owns_guest = true;
                for (uint32_t i = 0; i < e->nsubs; i++) {
                    keep->subs[keep->nsubs++] = e->subs[i];
                    e->subs[i]->refs++;
                }
            }
    }
    reap(fns, (VkDevice)dev, d);
    pthread_mutex_unlock(&d->wrap_lock);
    return keep != NULL;
}

static void free_one(uint64_t key, void *value, void *user)
{
    (void)key;
    (void)user;
    free(value);
}

void vkf_wrap_device_teardown(const vkf_fns *fns, void *dev, vkf_dev *d)
{
    for (vkf_wsub *u = d->wsubs; u; u = u->next) {
        if (u->done)
            continue;
        if (u->untracked_queue) {
            VkResult idle = vkf_device_result(d, VKF_FN(fns, vkQueueWaitIdle)(u->untracked_queue));
            if (idle != VK_SUCCESS && idle != VK_ERROR_DEVICE_LOST) {
                rl_stop("vk", "vkDestroyDevice: queue %p still has untracked work after wait failed (%d)",
                       (void *)u->untracked_queue, (int)idle);
            }
        } else if (u->sent)
            vkf_device_result(d, VKF_FN(fns, vkWaitForFences)((VkDevice)dev, 1, &u->fence, VK_TRUE, UINT64_MAX));
    }
    for (vkf_wdead *e = d->wdead; e;) {
        vkf_wdead *next = e->next;
        if (e->destroy_pool)
            VKF_FN(fns, vkDestroyCommandPool)((VkDevice)dev, e->pool, NULL);
        else
            free_guest(fns, (VkDevice)dev, d, e);
        free(e->subs);
        free(e);
        e = next;
    }
    d->wdead = NULL;
    for (int l = 0; l < 2; l++)
        for (vkf_wsub *u = l ? d->wsub_free : d->wsubs; u;) {
            vkf_wsub *next = u->next;
            if (u->fence)
                VKF_FN(fns, vkDestroyFence)((VkDevice)dev, u->fence, NULL);
            free(u);
            u = next;
        }
    d->wsubs = d->wsub_free = NULL;
    if (d->wrap_pool)
        VKF_FN(fns, vkDestroyCommandPool)((VkDevice)dev, d->wrap_pool, NULL);
    d->wrap_pool = NULL;
    vkf_map_each(d->wraps, free_one, NULL);
    vkf_map_free(d->wraps);
    d->wraps = NULL;
}
