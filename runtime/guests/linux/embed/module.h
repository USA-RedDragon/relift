/* Compiled only into the generated ELF descriptor, not into Linux programs. */
struct INSTANCE {
    embed_image image;
    embed_callback callbacks[GATES + 1];
    int active;
};

static int invoke(INSTANCE *a, uint64_t pc, uint64_t args[8], uint8_t *data, size_t len, uint64_t *result)
{
    if (!a || !result || len > SPACE || (len && !data))
        return ARGUMENT;
    uintptr_t p = (uintptr_t)data, r = (uintptr_t)result;
    if (len && (p > UINTPTR_MAX - len || (r < p + len && (r >= p || p - r < sizeof(*result)))))
        return ARGUMENT;
    if (__atomic_exchange_n(&a->active, 1, __ATOMIC_ACQUIRE))
        return BUSY;
    embed_image *im = &a->image;
    struct rl_thread t = {.image = im, .stack = im->end, .scratch = im->end + STACK, .length = len};
    if (len) {
        args[0] = t.scratch;
        args[1] = len;
        memcpy(im->mem + t.scratch, data, len);
    }
    int rc = enter(&t, pc, args, result);
    if (!rc && len)
        memcpy(data, im->mem + t.scratch, len);
    __atomic_store_n(&a->active, 0, __ATOMIC_RELEASE);
    return rc;
}

static void release_image(INSTANCE *a)
{
    free(a->image.table);
    free(a->image.mem);
    free(a);
}

static int hooks(INSTANCE *a, const uint64_t *list)
{
    uint64_t ignored;
    for (; *list; ++list) {
        int rc = invoke(a, *list, (uint64_t[8]){0}, NULL, 0, &ignored);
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
    INSTANCE *a = calloc(1, sizeof(*a));
    if (!a)
        return RESOURCE;
    int rc = bind(cfg, a->callbacks);
    if (!rc)
        rc = map_image(&a->image, segments, COUNT(segments), STACK + SPACE, units, COUNT(units), image_id,
                       sizeof(rl_ctx), RL_ARM64_CODE_SHIFT);
    if (!rc) {
        a->image.callbacks = a->callbacks;
        a->image.user = cfg->user;
        for (size_t i = 0; i < GATES; ++i)
            a->image.table[(GATE_BASE >> RL_ARM64_CODE_SHIFT) + i] = gate;
        rc = hooks(a, init);
    }
    if (rc)
        release_image(a);
    else
        *out = a;
    return rc;
}

PUBLIC int CLOSE(INSTANCE *a)
{
    if (!a)
        return ARGUMENT;
    if (__atomic_load_n(&a->active, __ATOMIC_ACQUIRE))
        return BUSY;
    int rc = hooks(a, fini);
    release_image(a);
    return rc;
}
