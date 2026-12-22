/* Compiled only into an embedded product. Metadata transitions
 * take the registry lock, never guest instructions or foreign callbacks. */
#include "registry.h"
#ifndef EMBED_HEAP
#define EMBED_HEAP 0
#endif
#define RESERVED (MAX_THREADS * TLS_STRIDE + (MAX_DEPTH + MAX_THREADS) * (STACK + SPACE))

static struct rl_thread activation(embed_owner *a, unsigned depth, size_t len, embed_host caller)
{
    embed_image *im = &a->image;
    uint64_t stack = im->end + MAX_THREADS * TLS_STRIDE +
                     (depth ? MAX_THREADS + depth - 1 : a->slot) * (STACK + SPACE);
    struct rl_thread t = {.image = im, .stack = stack, .scratch = stack + STACK, .length = len, .caller = caller,
                          .tp = im->end + a->slot * TLS_STRIDE, .tls_size = sizeof tls_template - 1};
    return t;
}

static int activate(embed_owner *a, unsigned depth, uint64_t pc, uint64_t *args, uint8_t *data, size_t len,
                    uint64_t *result, embed_host caller)
{
    embed_image *im = &a->image;
    struct rl_thread t = activation(a, depth, len, caller);
    if (len) {
        args[0] = t.scratch;
        args[1] = len;
        memcpy(im->mem + t.scratch, data, len);
    }
    fesetenv(FE_DFL_ENV);
    int rc = enter(&t, pc, args, result);
#ifdef EMBED_VULKAN
    vk_publish(im->vk, im->mem);
#endif
    if (!rc && len)
        memcpy(data, im->mem + t.scratch, len);
    return rc;
}

#include EMBED_HOOKS

static int invoke(INSTANCE *handle, uint64_t pc, uint64_t *args, uint8_t *data, size_t len, uint64_t *result)
{
    if (!handle || !result || len > SPACE || (len && !data))
        return ARGUMENT;
    uintptr_t p = (uintptr_t)data, r = (uintptr_t)result;
    if (len && (p > UINTPTR_MAX - len || (r < p + len && (r >= p || p - r < sizeof(*result)))))
        return ARGUMENT;
    embed_host host = save_host();
    embed_owner *a = NULL;
    int rc = acquire(handle, &a, CALL);
    if (!rc) {
#ifdef EMBED_THREAD_EVENTS
        if (a->fresh[a->slot]) {
            a->fresh[a->slot] = 0;
            rc = notify(a, a->depth - 1, EMBED_THREAD_ATTACH, host);
        }
#endif
        if (!rc)
            rc = activate(a, a->depth - 1, pc, args, data, len, result, host);
#ifdef EMBED_THREAD_EVENTS
        if (rc == THREAD_EXIT) {
            /* An outer activation cannot unwind across a host callback. */
            if (a->depth != 1)
                rc = GUEST;
            else {
                int status = notify(a, 0, EMBED_THREAD_DETACH, host);
                if (status)
                    rc = status;
                registry_lock();
                a->attached[a->slot] = 0;
                --a->depth;
                registry_unlock();
                restore_host(&host);
                return rc;
            }
        }
#endif
        leave(a);
    }
    restore_host(&host);
    return rc;
}

PUBLIC int OPEN(const CONFIG *cfg, INSTANCE **out)
{
#ifdef EMBED_SYSV
    const unsigned version = 2;
#else
    const unsigned version = 1;
#endif
#ifdef EMBED_WIN64
    const size_t required = offsetof(CONFIG, drive_c);
#else
    const size_t required = sizeof(CONFIG);
#endif
    if (!out || !cfg || cfg->size < required || cfg->version != version)
        return ARGUMENT;
    *out = NULL;
    embed_host host = save_host();
    embed_owner *a = calloc(1, sizeof(*a));
    int rc = a ? bind(cfg, a->callbacks) : RESOURCE;
    if (!rc)
        rc = map_image(&a->image, segments, COUNT(segments), RESERVED + EMBED_HEAP, units, COUNT(units), image_id,
                       sizeof(rl_ctx), CODE_SHIFT);
    if (!rc) {
        a->image.heap_lo = a->image.heap_top = a->image.end + RESERVED;
        a->image.heap_hi = a->image.heap_lo + EMBED_HEAP;
        a->image.callbacks = a->callbacks;
        a->image.user = cfg->user;
#ifdef EMBED_WIN64
        if (cfg->size >= sizeof(CONFIG) && cfg->trust_file)
            a->image.trust_fd = 1 + open(cfg->trust_file, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        if (cfg->size >= offsetof(CONFIG, trust_file) && cfg->drive_c)
            rc = win_files_open(&a->image, cfg->drive_c);
#endif
#ifdef EMBED_SYSV
        a->image.fault = cfg->fault;
        rc = sysv_environment(&a->image, cfg->environment);
#endif
#ifdef EMBED_REDIRECTS
        EMBED_REDIRECTS(&a->image);
#endif
#ifdef EMBED_VULKAN
        if (!rc)
            rc = vk_open(&a->image, cfg->vk_get_instance_proc_addr, cfg->vk_get_device_proc_addr);
#endif
        for (size_t i = 0; !rc && i < GATES; ++i)
            a->image.table[(GATE_BASE >> CODE_SHIFT) + ((4 * i) >> CODE_SHIFT)] = gate;
        if (!rc) {
            registry_lock();
            rc = attach(a);
            a->fresh[a->slot] = 0;
            registry_unlock();
        }
        if (!rc)
            rc = hooks(a, init, host);
    }
    if (!rc)
        rc = publish(a, out);
    if (rc && a)
        release_image(a);
    restore_host(&host);
    return rc;
}

PUBLIC int DETACH(INSTANCE *handle)
{
    embed_host host = save_host();
    embed_owner *a = NULL;
    int rc = SUCCESS;
#ifdef EMBED_THREAD_EVENTS
    rc = acquire(handle, &a, CALL);
    if (!rc) {
        if (!a->fresh[a->slot])
            rc = notify(a, a->depth - 1, EMBED_THREAD_DETACH, host);
        leave(a);
    }
#endif
    if (!rc)
        rc = acquire(handle, &a, UNBIND);
    restore_host(&host);
    return rc;
}

PUBLIC int CLOSE(INSTANCE *handle)
{
    embed_host host = save_host();
    embed_owner *a = NULL;
    int rc = acquire(handle, &a, DRAIN);
    if (!rc) {
        rc = hooks(a, fini, host);
        release_image(a);
    }
    restore_host(&host);
    return rc;
}
#ifdef EMBED_VULKAN
PUBLIC uint64_t VK_DEVICE_TOKEN(INSTANCE *handle)
{
    embed_owner *a = NULL;
    if (acquire(handle, &a, CALL))
        return 0;
    embed_image *im = &a->image;
    embed_vk *vk = im->vk;
    if (!vk->device_token && vk_find(vk, VKG_KIND_VkDevice, vk->device)) {
        uint64_t slot = im->heap_top + (im->heap_top == vk->device ? 16 : 0);
        if (slot <= im->heap_hi && im->heap_hi - slot >= 16) {
            memcpy(im->mem + slot, &slot, sizeof slot);
            im->heap_top = slot + 16;
            vk->device_token = slot;
        }
    }
    uint64_t result = vk->device_token;
    leave(a);
    return result;
}

PUBLIC uint64_t VK_PROC(INSTANCE *handle, const char *name)
{
    embed_owner *a = NULL;
    uint64_t pc = 0;
    if (name && !acquire(handle, &a, CALL)) {
        for (uint32_t i = 0; i < vkg_name_count; ++i)
            if (!strcmp(vkg_names[i].name, name) && vkg_cmds[vkg_names[i].cmd].guest && vkg_thunks[vkg_names[i].cmd])
                pc = VK_BASE + 4 * (uint64_t)vkg_names[i].cmd;
        leave(a);
    }
    return pc;
}

PUBLIC int VK_RETIRE(INSTANCE *handle, uint64_t fence)
{
    embed_host host = save_host();
    embed_owner *a = NULL;
    int rc = acquire(handle, &a, CALL);
    if (!rc) {
        rc = vk_retire(&a->image, fence);
        leave(a);
    }
    restore_host(&host);
    return rc;
}

PUBLIC int VK_BIND(INSTANCE *handle, uint32_t type, uint64_t object)
{
    embed_host host = save_host();
    embed_owner *a = NULL;
    int rc = acquire(handle, &a, CALL);
    if (!rc) {
        rc = vk_bind(&a->image, type, object);
        leave(a);
    }
    restore_host(&host);
    return rc;
}
#endif
#if EMBED_HEAP
/* Host-owned guest buffers, for arguments a host passes by pointer. */
PUBLIC int GUEST_ALLOC(INSTANCE *handle, uint64_t size, uint64_t *guest)
{
    if (!guest)
        return ARGUMENT;
    embed_owner *a = NULL;
    int rc = acquire(handle, &a, CALL);
    if (!rc) {
        *guest = heap_alloc(&a->image, size ? size : 1);
        if (*guest)
            memset(a->image.mem + *guest, 0, size);
        else
            rc = RESOURCE;
        leave(a);
    }
    return rc;
}

PUBLIC void *GUEST_PTR(INSTANCE *handle, uint64_t guest, uint64_t size)
{
    embed_owner *a = NULL;
    void *p = NULL;
    if (!acquire(handle, &a, CALL)) {
        embed_image *im = &a->image;
        if (guest >= im->heap_lo && guest <= im->heap_top && size <= im->heap_top - guest) {
#ifdef EMBED_VULKAN
            p = vk_host_ptr(im, guest, size);
#else
            p = im->mem + guest;
#endif
        }
        for (size_t i = 0; !p && i < im->count; ++i)
            if (contains(im->regions[i].lo, im->regions[i].hi, guest, size))
                p = im->mem + guest;
        leave(a);
    }
    return p;
}

PUBLIC int GUEST_FREE(INSTANCE *handle, uint64_t guest)
{
    embed_owner *a = NULL;
    int rc = acquire(handle, &a, CALL);
    if (!rc) {
        embed_image *im = &a->image;
        if (!heap_release(im, guest))
            rc = ARGUMENT;
        leave(a);
    }
    return rc;
}
#endif