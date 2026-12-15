/* Compiled only into the generated ELF descriptor. Metadata transitions
 * take the registry lock, never guest instructions or foreign callbacks. */
#include "core/embed/registry.h"

static int activate(embed_owner *a, unsigned depth, uint64_t pc, uint64_t args[8], uint8_t *data, size_t len,
                    uint64_t *result, embed_host caller)
{
    embed_image *im = &a->image;
    uint64_t stack = im->end + MAX_THREADS * SPACE + (depth ? MAX_THREADS + depth - 1 : a->slot) * (STACK + SPACE);
    struct rl_thread t = {.image = im, .stack = stack, .scratch = stack + STACK, .length = len, .caller = caller,
                          .tp = im->end + a->slot * SPACE, .tls_size = sizeof tls_template - 1};
    if (len) {
        args[0] = t.scratch;
        args[1] = len;
        memcpy(im->mem + t.scratch, data, len);
    }
    fesetenv(FE_DFL_ENV);
    int rc = enter(&t, pc, args, result);
    if (!rc && len)
        memcpy(data, im->mem + t.scratch, len);
    return rc;
}

static int invoke(INSTANCE *handle, uint64_t pc, uint64_t args[8], uint8_t *data, size_t len, uint64_t *result)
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
        rc = activate(a, a->depth - 1, pc, args, data, len, result, host);
        leave(a);
    }
    restore_host(&host);
    return rc;
}

static int hooks(embed_owner *a, const uint64_t *list, embed_host host)
{
    uint64_t ignored;
    for (; *list; ++list) {
        int rc = activate(a, 0, *list, (uint64_t[8]){0}, NULL, 0, &ignored, host);
        if (rc)
            return rc;
    }
    return SUCCESS;
}

PUBLIC int OPEN(const CONFIG *cfg, INSTANCE **out)
{
    if (!out || !cfg || cfg->size < sizeof(CONFIG) || cfg->version != 1)
        return ARGUMENT;
    *out = NULL;
    embed_host host = save_host();
    embed_owner *a = calloc(1, sizeof(*a));
    int rc = a ? bind(cfg, a->callbacks) : RESOURCE;
    if (!rc)
        rc = map_image(&a->image, segments, COUNT(segments), MAX_THREADS * SPACE + (MAX_DEPTH + MAX_THREADS) * (STACK + SPACE), units, COUNT(units), image_id,
                       sizeof(rl_ctx), RL_ARM64_CODE_SHIFT);
    if (!rc) {
        a->image.callbacks = a->callbacks;
        a->image.user = cfg->user;
        for (size_t i = 0; i < GATES; ++i)
            a->image.table[(GATE_BASE >> RL_ARM64_CODE_SHIFT) + i] = gate;
        pthread_mutex_lock(&registry);
        rc = attach(a);
        pthread_mutex_unlock(&registry);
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
    int rc = acquire(handle, &a, UNBIND);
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
