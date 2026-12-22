#ifndef RL_TEST_GL_CONTEXTS_H
#define RL_TEST_GL_CONTEXTS_H

struct test_gl_context {
    gaddr display, surface, context, config;
};

static uint32_t test_gl_read32(gaddr addr)
{
    uint32_t out;
    memcpy(&out, gp(addr), sizeof out);
    return out;
}

static gaddr test_gl_read_addr(gaddr addr)
{
    gaddr out;
    memcpy(&out, gp(addr), sizeof out);
    return out;
}

static bool test_gl_current(struct test_gl_context *ctx)
{
    enum { draw = 0x3059, config_id = 0x3028 };
    ctx->display = EGLC("eglGetCurrentDisplay");
    ctx->surface = EGLC("eglGetCurrentSurface", FLUSH_ARG(draw));
    ctx->context = EGLC("eglGetCurrentContext");
    gaddr id = galloc(4), result = galloc(sizeof(gaddr)), count = galloc(4);
    if (!ctx->display || !ctx->surface || !ctx->context ||
        !EGLC("eglQueryContext", FLUSH_ARG(ctx->display), FLUSH_ARG(ctx->context), FLUSH_ARG(config_id), FLUSH_ARG(id)))
        return false;
    int32_t attrs[] = {config_id, (int32_t)test_gl_read32(id), EGL_SURFACE_TYPE_, EGL_PBUFFER_BIT_, EGL_NONE_};
    gaddr a = galloc(sizeof attrs);
    memcpy(gp(a), attrs, sizeof attrs);
    if (!EGLC("eglChooseConfig", FLUSH_ARG(ctx->display), FLUSH_ARG(a), FLUSH_ARG(result), FLUSH_ARG(1), FLUSH_ARG(count)) ||
        !test_gl_read32(count))
        return false;
    ctx->config = test_gl_read_addr(result);
    return ctx->config != 0;
}

static gaddr test_gl_new_context(const struct test_gl_context *ctx, gaddr share)
{
    return EGLC("eglCreateContext", FLUSH_ARG(ctx->display), FLUSH_ARG(ctx->config), FLUSH_ARG(share), FLUSH_ARG(0));
}

static bool test_gl_make_current(const struct test_gl_context *ctx, gaddr current)
{
    return EGLC("eglMakeCurrent", FLUSH_ARG(ctx->display), FLUSH_ARG(ctx->surface), FLUSH_ARG(ctx->surface), FLUSH_ARG(current));
}

static bool test_gl_destroy(const struct test_gl_context *ctx, gaddr current)
{
    return EGLC("eglDestroyContext", FLUSH_ARG(ctx->display), FLUSH_ARG(current));
}

static gaddr test_gl_map(gaddr name, unsigned char value)
{
    enum { array = 0x8892, dynamic = 0x88e8, write = 2 };
    GLC("glBindBuffer", FLUSH_ARG(array), FLUSH_ARG(name));
    GLC("glBufferData", FLUSH_ARG(array), FLUSH_ARG(4), FLUSH_ARG(0), FLUSH_ARG(dynamic));
    gaddr mapped = GLC("glMapBufferRange", FLUSH_ARG(array), FLUSH_ARG(0), FLUSH_ARG(4), FLUSH_ARG(write));
    if (mapped)
        memset(gp(mapped), value, 4);
    return mapped;
}

static int separate_buffer_maps(void)
{
    enum { array = 0x8892, map_pointer = 0x88bd, name = 71 };
    struct test_gl_context gl = {0};
    if (!test_gl_current(&gl))
        return 1;
    gaddr separate = test_gl_new_context(&gl, 0), shared = test_gl_new_context(&gl, gl.context);
    gaddr a = test_gl_map(name, 0xfd);
    if (!separate || !shared || !a || !test_gl_make_current(&gl, separate))
        return 2;
    gaddr b = test_gl_map(name, 0x27), result = galloc(sizeof(gaddr));
    GLC("glGetBufferPointerv", FLUSH_ARG(array), FLUSH_ARG(map_pointer), FLUSH_ARG(result));
    gaddr seen_b = test_gl_read_addr(result);
    if (!b || a == b || !test_gl_make_current(&gl, shared))
        return 3;
    GLC("glBindBuffer", FLUSH_ARG(array), FLUSH_ARG(name));
    GLC("glGetBufferPointerv", FLUSH_ARG(array), FLUSH_ARG(map_pointer), FLUSH_ARG(result));
    gaddr seen_a = test_gl_read_addr(result);
    printf("buffer identities: independent %d, shared %d\n", seen_b == b, seen_a == a);
    if (seen_b != b || seen_a != a)
        return 4;
    if (!GLC("glUnmapBuffer", FLUSH_ARG(array)))
        return 5;
    GLC("glGetBufferSubData", FLUSH_ARG(array), FLUSH_ARG(0), FLUSH_ARG(4), FLUSH_ARG(result));
    if (test_gl_read32(result) != 0xfdfdfdfdu || !test_gl_make_current(&gl, separate) ||
        !GLC("glUnmapBuffer", FLUSH_ARG(array)))
        return 6;
    GLC("glGetBufferSubData", FLUSH_ARG(array), FLUSH_ARG(0), FLUSH_ARG(4), FLUSH_ARG(result));
    if (test_gl_read32(result) != 0x27272727u || GL0("glGetError") || !test_gl_make_current(&gl, gl.context) ||
        !test_gl_destroy(&gl, separate) || !test_gl_destroy(&gl, shared))
        return 7;
    return 0;
}

static int separate_debug_callbacks(void)
{
    enum { debug_sync = 0x8242, debug_output = 0x92e0, callback = 0x8244, userdata = 0x8245 };
    struct test_gl_context gl = {0};
    if (!test_gl_current(&gl))
        return 1;
    gaddr separate = test_gl_new_context(&gl, 0), fn = TEST_DEBUG_FN;
    if (!separate)
        return 2;
    gaddr a = galloc(8), b = galloc(8);
    GLC("glEnable", FLUSH_ARG(debug_sync));
    GLC("glEnable", FLUSH_ARG(debug_output));
    GLC("glDebugMessageCallback", FLUSH_ARG(fn), FLUSH_ARG(a));
    void (*get_pointer)(unsigned, void **) = TEST_DEBUG_HOST_GET;
    void *driver_a[2] = {0};
    get_pointer(callback, &driver_a[0]);
    get_pointer(userdata, &driver_a[1]);
    if (!driver_a[0] || !test_gl_make_current(&gl, separate))
        return 3;
    GLC("glEnable", FLUSH_ARG(debug_sync));
    GLC("glEnable", FLUSH_ARG(debug_output));
    GLC("glDebugMessageCallback", FLUSH_ARG(fn), FLUSH_ARG(b));
    pthread_t t;
    if (pthread_create(&t, NULL, driver_thread, driver_a) || pthread_join(t, NULL))
        return 4;
    GL0("glGetError");
    unsigned in_b = debug_seen;
    if (!test_gl_make_current(&gl, gl.context))
        return 5;
    GL0("glGetError");
    bool in_a = debug_seen == 1 && debug_last_user == a;
    printf("debug ownership: messages in other context %u, delivered with origin %d\n", in_b, in_a);
    GLC("glDebugMessageCallback", FLUSH_ARG(0), FLUSH_ARG(0));
    return in_b || !in_a || !test_gl_destroy(&gl, separate);
}

#endif
