/**
 * @file gl_hand.c
 * @brief Hand-written GL pieces: buffer offsets and buffer mapping.
 *
 * A pointer argument of a vertex array, index or pixel command is a buffer
 * offset while a buffer is bound to its target, and a client pointer
 * otherwise; only the GL state tells which, so tg64_gl_offset asks it.
 *
 * Buffer mapping: the host maps a buffer in
 * its own memory, outside the guest window, so glMapBuffer gives the guest
 * a copy in guest memory (filled from the mapping unless the access is
 * write-only), glUnmapBuffer writes the copy back (unless read-only) and
 * frees it, and glGetBufferPointerv answers with the copy's address.
 */
#include "tg64.h"
#include "../gl/debug_state.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

/** @brief A GL pointer argument: a buffer offset while a buffer is bound to binding, else a guest pointer. */
const void *tg64_gl_offset(tg64_call *k, uint64_t g, uint32_t binding);
/** @brief A pointer GL gives back: a guest address, or a buffer offset as it is. */
uint64_t tg64_gl_unptr(tg64_call *k, const void *h, const char *fn);

/** @brief The GL constants these thunks use. */
enum {
    TG_GL_READ_ONLY = 0x88B8,
    TG_GL_WRITE_ONLY = 0x88B9,
    TG_GL_BUFFER_SIZE = 0x8764,
    TG_GL_BUFFER_MAP_POINTER = 0x88BD,
    TG_GL_MAP_READ_BIT = 0x1,
    TG_GL_MAP_WRITE_BIT = 0x2,
    TG_GL_MAP_FLUSH_EXPLICIT_BIT = 0x10,
    TG_GL_MAP_PERSISTENT_BIT = 0x40,
    TG_GL_MAP_COHERENT_BIT = 0x80,
    TG_GL_DEBUG_CALLBACK_FUNCTION = 0x8244,
    TG_GL_DEBUG_CALLBACK_USER_PARAM = 0x8245,
};

void tg64_gl_context_create(tg_gl_api api, void *display, void *context, void *share)
{
    if (!gl_register_context(api, display, context, share))
        tg64_fail("GL context creation", "could not register the share group");
}

void tg64_gl_context_bind(tg_gl_api api, void *display, void *context)
{
    if (!gl_bind_context(api, display, context))
        tg64_fail("GL context binding", "could not retain the current context");
}

void tg64_gl_context_destroy(tg_gl_api api, void *display, void *context)
{
    gl_destroy_context(api, display, context);
}

void tg64_gl_context_terminate(tg_gl_api api, void *display)
{
    gl_terminate_contexts(api, display);
}

/** @brief One mapped buffer: the guest's copy of a host mapping. */
typedef struct tg64_gl_map {
    const gl_share_group *group;
    /** @brief The buffer object name, 0 for a free entry. */
    uint32_t name;
    /** @brief The access, as glMapBufferRange's bits. */
    uint32_t access;
    /** @brief The host mapping (of the mapped range). */
    uint8_t *host;
    /** @brief The guest copy. */
    uint64_t guest;
    /** @brief Its size. */
    uint64_t size;
} tg64_gl_map;

static tg64_gl_map *tg64_gl_maps;
static size_t tg64_gl_map_count;
static pthread_mutex_t tg64_gl_lock = PTHREAD_MUTEX_INITIALIZER;

/** @brief The host GL function name. */
static void *tg64_gl_fn(const char *name)
{
    void *f = tg64_dlsym("libGL.so.1", name, "glXGetProcAddressARB");
    if (!f)
        tg64_fail(name, "missing in the host library libGL.so.1");
    return f;
}

/** @brief The binding query of a buffer target, or 0 for an unknown target. */
static uint32_t tg64_gl_binding(uint32_t target)
{
    switch (target) {
    case 0x8892: return 0x8894; /* ARRAY_BUFFER */
    case 0x8893: return 0x8895; /* ELEMENT_ARRAY_BUFFER */
    case 0x88EB: return 0x88ED; /* PIXEL_PACK_BUFFER */
    case 0x88EC: return 0x88EF; /* PIXEL_UNPACK_BUFFER */
    case 0x8F36: return 0x8F36; /* COPY_READ_BUFFER */
    case 0x8F37: return 0x8F37; /* COPY_WRITE_BUFFER */
    case 0x8C2A: return 0x8C2A; /* TEXTURE_BUFFER */
    case 0x8A11: return 0x8A28; /* UNIFORM_BUFFER */
    case 0x8C8E: return 0x8C8F; /* TRANSFORM_FEEDBACK_BUFFER */
    case 0x8F3F: return 0x8F43; /* DRAW_INDIRECT_BUFFER */
    case 0x90EE: return 0x90EF; /* DISPATCH_INDIRECT_BUFFER */
    case 0x90D2: return 0x90D3; /* SHADER_STORAGE_BUFFER */
    case 0x92C0: return 0x92C1; /* ATOMIC_COUNTER_BUFFER */
    case 0x9192: return 0x9193; /* QUERY_BUFFER */
    case 0x80EE: return 0x80EF; /* PARAMETER_BUFFER */
    default: return 0;
    }
}

/** @brief The buffer bound to target; 0 for none. */
static uint32_t tg64_gl_bound(uint32_t target, const char *fn)
{
    uint32_t b = tg64_gl_binding(target);
    if (!b)
        tg64_fail(fn, "a buffer target the thunks do not know");
    int v = 0;
    ((void (*)(unsigned, int *))tg64_gl_fn("glGetIntegerv"))(b, &v);
    return (uint32_t)v;
}

const void *tg64_gl_offset(tg64_call *k, uint64_t g, uint32_t binding)
{
    int v = 0;
    ((void (*)(unsigned, int *))tg64_gl_fn("glGetIntegerv"))(binding, &v);
    return v ? (const void *)(uintptr_t)g : tg64_ptr(k, g);
}

uint64_t tg64_gl_unptr(tg64_call *k, const void *h, const char *fn)
{
    uintptr_t d = (uintptr_t)h - (uintptr_t)k->mem;
    if ((uintptr_t)h >= (uintptr_t)k->mem && d < ((uint64_t)1 << 47))
        return d;
    if ((uintptr_t)h <= UINT32_MAX)
        return (uintptr_t)h;
    tg64_fail(fn, "GL gave a pointer outside guest memory");
}

static tg64_gl_map *tg64_gl_find(const gl_share_group *group, uint32_t name)
{
    for (size_t i = 0; i < tg64_gl_map_count; i++)
        if (tg64_gl_maps[i].group == group && tg64_gl_maps[i].name == name)
            return &tg64_gl_maps[i];
    return NULL;
}

static const gl_share_group *tg64_gl_group(void)
{
    const gl_context *ctx = gl_active_context();
    return ctx ? ctx->group : NULL;
}

static void gl_retire_group(const gl_share_group *group)
{
    pthread_mutex_lock(&tg64_gl_lock);
    for (size_t i = 0; i < tg64_gl_map_count; i++) {
        tg64_gl_map *m = &tg64_gl_maps[i];
        if (m->group == group) {
            tg64_guest_free(m->guest, m->size ? (size_t)m->size : 1);
            *m = (tg64_gl_map){0};
        }
    }
    pthread_mutex_unlock(&tg64_gl_lock);
}

static void *tg64_gl_live_map(uint32_t object, const char *getter)
{
    void *p = NULL;
    ((void (*)(unsigned, unsigned, void **))tg64_gl_fn(getter))(object, TG_GL_BUFFER_MAP_POINTER, &p);
    return p;
}

/** @brief glMapBuffer's access as glMapBufferRange's bits. */
static uint32_t tg64_gl_bits(uint32_t access)
{
    return access == TG_GL_READ_ONLY    ? TG_GL_MAP_READ_BIT
           : access == TG_GL_WRITE_ONLY ? TG_GL_MAP_WRITE_BIT
                                        : TG_GL_MAP_READ_BIT | TG_GL_MAP_WRITE_BIT;
}

/**
 * @brief Gives the guest a copy of the host mapping p of size bytes of buffer name: filled from the mapping when the
 * access reads. A coherent persistent mapping (writes visible to GL without a flush, and GL's writes to the guest
 * without a call) cannot be a copy, so it stops the program by name.
 */
static uint64_t tg64_gl_map_in(tg64_call *k, uint32_t name, void *p, uint64_t size, uint32_t bits, const char *fn)
{
    if (!p)
        return 0;
    if (bits & TG_GL_MAP_COHERENT_BIT)
        tg64_fail(fn, "a coherent persistent mapping (GL_MAP_COHERENT_BIT) cannot be a guest copy");
    if (!name)
        tg64_fail(fn, "a mapped target with no bound buffer");
    const gl_share_group *group = tg64_gl_group();
    if (!group)
        tg64_fail(fn, "no current GL share group");
    pthread_mutex_lock(&tg64_gl_lock);
    tg64_gl_map *m = tg64_gl_find(group, name);
    if (m)
        tg64_guest_free(m->guest, m->size ? (size_t)m->size : 1);
    else
        m = tg64_gl_find(NULL, 0);
    if (!m) {
        size_t old = tg64_gl_map_count, grow = old ? old : 8;
        if (grow > SIZE_MAX / sizeof *m - old)
            tg64_fail(fn, "out of host memory for GL mappings");
        tg64_gl_maps = realloc(tg64_gl_maps, (old + grow) * sizeof *m);
        if (!tg64_gl_maps)
            tg64_fail(fn, "out of host memory for GL mappings");
        tg64_gl_map_count = old + grow;
        m = &tg64_gl_maps[old];
        memset(m, 0, grow * sizeof *m);
    }
    uint64_t g = tg64_guest_alloc(size ? (size_t)size : 1);
    if (!g)
        tg64_fail(fn, "out of guest memory");
    if ((bits & TG_GL_MAP_READ_BIT) && size)
        memcpy(k->mem + g, p, (size_t)size);
    *m = (tg64_gl_map){group, name, bits, p, g, size};
    pthread_mutex_unlock(&tg64_gl_lock);
    return g;
}

/** @brief Ends the guest copy of buffer name before the host unmaps it: written back unless the access only reads. */
static void tg64_gl_map_out(tg64_call *k, uint32_t name, const void *live)
{
    pthread_mutex_lock(&tg64_gl_lock);
    tg64_gl_map *m = name ? tg64_gl_find(tg64_gl_group(), name) : NULL;
    if (m && m->host != live)
        m = NULL;
    tg64_gl_map done = m ? *m : (tg64_gl_map){0};
    if (m)
        *m = (tg64_gl_map){0};
    pthread_mutex_unlock(&tg64_gl_lock);
    if (!done.name)
        return;
    if ((done.access & TG_GL_MAP_WRITE_BIT) && !(done.access & TG_GL_MAP_FLUSH_EXPLICIT_BIT))
        memcpy(done.host, k->mem + done.guest, (size_t)done.size);
    tg64_guest_free(done.guest, done.size ? (size_t)done.size : 1);
}

/** @brief Copies [offset, offset+length) of buffer name's guest copy to the host mapping (an explicit flush). */
static void tg64_gl_map_flush(tg64_call *k, uint32_t name, const void *live, uint64_t offset, uint64_t length)
{
    pthread_mutex_lock(&tg64_gl_lock);
    tg64_gl_map *m = name ? tg64_gl_find(tg64_gl_group(), name) : NULL;
    if (m && m->host != live)
        m = NULL;
    const uint32_t required = TG_GL_MAP_WRITE_BIT | TG_GL_MAP_FLUSH_EXPLICIT_BIT;
    if (m && (m->access & required) == required && offset <= m->size && length <= m->size - offset)
        memcpy(m->host + offset, k->mem + m->guest + offset, (size_t)length);
    pthread_mutex_unlock(&tg64_gl_lock);
}

/** @brief The guest copy of buffer name, 0 when it is not mapped through the thunks. */
static uint64_t tg64_gl_map_ptr(uint32_t name, const void *live)
{
    pthread_mutex_lock(&tg64_gl_lock);
    tg64_gl_map *m = name ? tg64_gl_find(tg64_gl_group(), name) : NULL;
    if (m && m->host != live)
        m = NULL;
    uint64_t g = m ? m->guest : 0;
    pthread_mutex_unlock(&tg64_gl_lock);
    return g;
}

/** @brief The size of the buffer bound to target. */
static uint64_t tg64_gl_target_size(uint32_t target)
{
    int size = 0;
    ((void (*)(unsigned, unsigned, int *))tg64_gl_fn("glGetBufferParameteriv"))(target, TG_GL_BUFFER_SIZE, &size);
    return size > 0 ? (uint64_t)size : 0;
}

/** @brief The size of buffer name (direct state access). */
static uint64_t tg64_gl_named_size(uint32_t name, const char *getter)
{
    int size = 0;
    ((void (*)(unsigned, unsigned, int *))tg64_gl_fn(getter))(name, TG_GL_BUFFER_SIZE, &size);
    return size > 0 ? (uint64_t)size : 0;
}

/** @brief glMapBuffer and glMapBufferARB: target, access. */
static uint64_t tg64_gl_map_target(rl_ctx *c, uint8_t *mem, const char *fn)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint32_t target = tg64_ai(k, 0), access = tg64_ai(k, 1);
    void *p = ((void *(*)(unsigned, unsigned))tg64_gl_fn(fn))(target, access);
    uint64_t g = p ? tg64_gl_map_in(k, tg64_gl_bound(target, fn), p, tg64_gl_target_size(target), tg64_gl_bits(access), fn) : 0;
    tg64_set_ret(c, g);
    return tg64_end(k);
}

uint64_t tgh_glMapBuffer(rl_ctx *c, uint8_t *mem) { return tg64_gl_map_target(c, mem, "glMapBuffer"); }
uint64_t tgh_glMapBufferARB(rl_ctx *c, uint8_t *mem) { return tg64_gl_map_target(c, mem, "glMapBufferARB"); }

uint64_t tgh_glMapBufferRange(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint32_t target = tg64_ai(k, 0), bits = tg64_ai(k, 3);
    uint64_t offset = tg64_ai(k, 1), length = tg64_ai(k, 2);
    void *p = ((void *(*)(unsigned, intptr_t, intptr_t, unsigned))tg64_gl_fn("glMapBufferRange"))(target, (intptr_t)offset, (intptr_t)length, bits);
    uint64_t g = p ? tg64_gl_map_in(k, tg64_gl_bound(target, "glMapBufferRange"), p, length, bits, "glMapBufferRange") : 0;
    tg64_set_ret(c, g);
    return tg64_end(k);
}

/** @brief glMapNamedBuffer and glMapNamedBufferEXT: buffer, access. */
static uint64_t tg64_gl_map_named(rl_ctx *c, uint8_t *mem, const char *fn, const char *getter)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint32_t name = tg64_ai(k, 0), access = tg64_ai(k, 1);
    void *p = ((void *(*)(unsigned, unsigned))tg64_gl_fn(fn))(name, access);
    uint64_t g = p ? tg64_gl_map_in(k, name, p, tg64_gl_named_size(name, getter), tg64_gl_bits(access), fn) : 0;
    tg64_set_ret(c, g);
    return tg64_end(k);
}

uint64_t tgh_glMapNamedBuffer(rl_ctx *c, uint8_t *mem) { return tg64_gl_map_named(c, mem, "glMapNamedBuffer", "glGetNamedBufferParameteriv"); }
uint64_t tgh_glMapNamedBufferEXT(rl_ctx *c, uint8_t *mem) { return tg64_gl_map_named(c, mem, "glMapNamedBufferEXT", "glGetNamedBufferParameterivEXT"); }

/** @brief glMapNamedBufferRange and its EXT form: buffer, offset, length, access bits. */
static uint64_t tg64_gl_map_named_range(rl_ctx *c, uint8_t *mem, const char *fn)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint32_t name = tg64_ai(k, 0), bits = tg64_ai(k, 3);
    uint64_t offset = tg64_ai(k, 1), length = tg64_ai(k, 2);
    void *p = ((void *(*)(unsigned, intptr_t, intptr_t, unsigned))tg64_gl_fn(fn))(name, (intptr_t)offset, (intptr_t)length, bits);
    uint64_t g = p ? tg64_gl_map_in(k, name, p, length, bits, fn) : 0;
    tg64_set_ret(c, g);
    return tg64_end(k);
}

uint64_t tgh_glMapNamedBufferRange(rl_ctx *c, uint8_t *mem) { return tg64_gl_map_named_range(c, mem, "glMapNamedBufferRange"); }
uint64_t tgh_glMapNamedBufferRangeEXT(rl_ctx *c, uint8_t *mem) { return tg64_gl_map_named_range(c, mem, "glMapNamedBufferRangeEXT"); }

/** @brief glUnmapBuffer and glUnmapBufferARB: target. */
static uint64_t tg64_gl_unmap_target(rl_ctx *c, uint8_t *mem, const char *fn)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint32_t target = tg64_ai(k, 0);
    const char *getter = strstr(fn, "ARB") ? "glGetBufferPointervARB" : "glGetBufferPointerv";
    tg64_gl_map_out(k, tg64_gl_bound(target, fn), tg64_gl_live_map(target, getter));
    unsigned char r = ((unsigned char (*)(unsigned))tg64_gl_fn(fn))(target);
    tg64_set_ret(c, r);
    return tg64_end(k);
}

uint64_t tgh_glUnmapBuffer(rl_ctx *c, uint8_t *mem) { return tg64_gl_unmap_target(c, mem, "glUnmapBuffer"); }
uint64_t tgh_glUnmapBufferARB(rl_ctx *c, uint8_t *mem) { return tg64_gl_unmap_target(c, mem, "glUnmapBufferARB"); }

/** @brief glUnmapNamedBuffer and its EXT form: buffer. */
static uint64_t tg64_gl_unmap_named(rl_ctx *c, uint8_t *mem, const char *fn)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint32_t name = tg64_ai(k, 0);
    const char *getter = strstr(fn, "EXT") ? "glGetNamedBufferPointervEXT" : "glGetNamedBufferPointerv";
    tg64_gl_map_out(k, name, tg64_gl_live_map(name, getter));
    unsigned char r = ((unsigned char (*)(unsigned))tg64_gl_fn(fn))(name);
    tg64_set_ret(c, r);
    return tg64_end(k);
}

uint64_t tgh_glUnmapNamedBuffer(rl_ctx *c, uint8_t *mem) { return tg64_gl_unmap_named(c, mem, "glUnmapNamedBuffer"); }
uint64_t tgh_glUnmapNamedBufferEXT(rl_ctx *c, uint8_t *mem) { return tg64_gl_unmap_named(c, mem, "glUnmapNamedBufferEXT"); }

uint64_t tgh_glFlushMappedBufferRange(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint32_t target = tg64_ai(k, 0);
    tg64_gl_map_flush(k, tg64_gl_bound(target, "glFlushMappedBufferRange"), tg64_gl_live_map(target, "glGetBufferPointerv"), tg64_ai(k, 1), tg64_ai(k, 2));
    ((void (*)(unsigned, intptr_t, intptr_t))tg64_gl_fn("glFlushMappedBufferRange"))(target, (intptr_t)tg64_ai(k, 1), (intptr_t)tg64_ai(k, 2));
    return tg64_end(k);
}

/** @brief glFlushMappedNamedBufferRange and its EXT form: buffer, offset, length. */
static uint64_t tg64_gl_flush_named(rl_ctx *c, uint8_t *mem, const char *fn)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint32_t name = tg64_ai(k, 0);
    const char *getter = strstr(fn, "EXT") ? "glGetNamedBufferPointervEXT" : "glGetNamedBufferPointerv";
    tg64_gl_map_flush(k, name, tg64_gl_live_map(name, getter), tg64_ai(k, 1), tg64_ai(k, 2));
    ((void (*)(unsigned, intptr_t, intptr_t))tg64_gl_fn(fn))(name, (intptr_t)tg64_ai(k, 1), (intptr_t)tg64_ai(k, 2));
    return tg64_end(k);
}

uint64_t tgh_glFlushMappedNamedBufferRange(rl_ctx *c, uint8_t *mem) { return tg64_gl_flush_named(c, mem, "glFlushMappedNamedBufferRange"); }
uint64_t tgh_glFlushMappedNamedBufferRangeEXT(rl_ctx *c, uint8_t *mem) { return tg64_gl_flush_named(c, mem, "glFlushMappedNamedBufferRangeEXT"); }

/** @brief glGetBufferPointerv and glGetBufferPointervARB: target, pname, out. */
static uint64_t tg64_gl_pointer_target(rl_ctx *c, uint8_t *mem, const char *fn)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint32_t target = tg64_ai(k, 0), pname = tg64_ai(k, 1);
    uint64_t out = tg64_ai(k, 2);
    void *hp = NULL;
    ((void (*)(unsigned, unsigned, void **))tg64_gl_fn(fn))(target, pname, &hp);
    uint64_t g = pname == TG_GL_BUFFER_MAP_POINTER && hp ? tg64_gl_map_ptr(tg64_gl_bound(target, fn), hp) : 0;
    if (pname == TG_GL_BUFFER_MAP_POINTER && hp && !g)
        tg64_fail(fn, "a buffer mapped outside the thunks");
    if (out)
        tg_st(mem + out, 8, g);
    return tg64_end(k);
}

uint64_t tgh_glGetBufferPointerv(rl_ctx *c, uint8_t *mem) { return tg64_gl_pointer_target(c, mem, "glGetBufferPointerv"); }
uint64_t tgh_glGetBufferPointervARB(rl_ctx *c, uint8_t *mem) { return tg64_gl_pointer_target(c, mem, "glGetBufferPointervARB"); }

/** @brief glGetNamedBufferPointerv and its EXT form: buffer, pname, out. */
static uint64_t tg64_gl_pointer_named(rl_ctx *c, uint8_t *mem, const char *fn)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint32_t name = tg64_ai(k, 0), pname = tg64_ai(k, 1);
    uint64_t out = tg64_ai(k, 2);
    void *hp = NULL;
    ((void (*)(unsigned, unsigned, void **))tg64_gl_fn(fn))(name, pname, &hp);
    uint64_t g = pname == TG_GL_BUFFER_MAP_POINTER && hp ? tg64_gl_map_ptr(name, hp) : 0;
    if (pname == TG_GL_BUFFER_MAP_POINTER && hp && !g)
        tg64_fail(fn, "a buffer mapped outside the thunks");
    if (out)
        tg_st(mem + out, 8, g);
    return tg64_end(k);
}

uint64_t tgh_glGetNamedBufferPointerv(rl_ctx *c, uint8_t *mem) { return tg64_gl_pointer_named(c, mem, "glGetNamedBufferPointerv"); }
uint64_t tgh_glGetNamedBufferPointervEXT(rl_ctx *c, uint8_t *mem) { return tg64_gl_pointer_named(c, mem, "glGetNamedBufferPointervEXT"); }

uint64_t tgh_glShaderSourceARB(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint32_t shader = tg64_ai(k, 0);
    int32_t count = (int32_t)tg64_ai(k, 1);
    uint64_t strings = tg64_ai(k, 2), lengths = tg64_ai(k, 3);
    const char **hs = count > 0 ? tg64_alloc(k, sizeof *hs * (size_t)count) : NULL;
    for (int32_t i = 0; i < count; i++)
        hs[i] = tg64_ptr(k, tg_ld(mem + strings + 8 * (uint64_t)i, 8));
    ((void (*)(unsigned, int, const char **, const int *))tg64_gl_fn("glShaderSourceARB"))(shader, count, hs, tg64_ptr(k, lengths));
    return tg64_end(k);
}

uint64_t tgh_glGetVariantPointervEXT(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint32_t id = tg64_ai(k, 0), value = tg64_ai(k, 1);
    uint64_t out = tg64_ai(k, 2);
    void *hp = NULL;
    ((void (*)(unsigned, unsigned, void **))tg64_gl_fn("glGetVariantPointervEXT"))(id, value, &hp);
    if (out)
        tg_st(mem + out, 8, hp ? tg64_gl_unptr(k, hp, "glGetVariantPointervEXT") : 0);
    return tg64_end(k);
}

static void tg64_gl_dbg_give(tg64_call *k, gl_dbg_target target, uint32_t source, uint32_t type, uint32_t id,
                            uint32_t severity, int32_t length, const char *text)
{
    size_t n = length >= 0 ? (size_t)length : strlen(text);
    uint64_t g = tg64_guest_alloc(n + 1);
    if (!g)
        return;
    memcpy(k->mem + g, text, n);
    k->mem[g + n] = 0;
    const uint64_t args[7] = {source, type, id, severity, (uint32_t)length, g, target.user};
    tg64_guest_call(k, target.fn, args, 7);
    tg64_guest_free(g, n + 1);
}

static void tg64_gl_dbg_drain(tg64_call *k)
{
    const gl_context *ctx = gl_active_context();
    uintptr_t cookie = 0;
    gl_dbg_target target;
    gl_dbg_msg *m = gl_dbg_detach(ctx, &cookie, &target);
    while (m && ctx == gl_active_context() && gl_dbg_live(ctx, cookie)) {
        gl_dbg_msg *next = m->next;
        tg64_gl_dbg_give(k, target, m->source, m->type, m->id, m->severity, m->length, m->text);
        free(m);
        m = next;
    }
    gl_dbg_free_messages(m);
}

static void tg64_gl_dbg_tramp(unsigned source, unsigned type, unsigned id, unsigned severity, int length, const char *message,
                              const void *cookie)
{
    tg64_call *k = tg64_current();
    gl_dbg_target target;
    if (gl_dbg_receive((uintptr_t)cookie, k ? gl_active_context() : NULL, source, type, id, severity, length, message, &target))
        tg64_gl_dbg_give(k, target, source, type, id, severity, length, message);
}

typedef void (*gl_debug_proc)(unsigned, unsigned, unsigned, unsigned, int, const char *, const void *);

static uint64_t tg64_gl_dbg_set(rl_ctx *c, uint8_t *mem, const char *fn)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint64_t gfn = tg64_ai(k, 0), user = tg64_ai(k, 1);
    uintptr_t cookie;
    if (!gl_dbg_replace(gl_active_context(), gfn, user, &cookie))
        tg64_fail(fn, "could not register GL debug output");
    if (cookie)
        tg64_set_drain(tg64_gl_dbg_drain);
    ((void (*)(gl_debug_proc, const void *))tg64_gl_fn(fn))(cookie ? tg64_gl_dbg_tramp : NULL, (const void *)cookie);
    return tg64_end(k);
}

uint64_t tgh_glDebugMessageCallback(rl_ctx *c, uint8_t *mem) { return tg64_gl_dbg_set(c, mem, "glDebugMessageCallback"); }
uint64_t tgh_glDebugMessageCallbackARB(rl_ctx *c, uint8_t *mem) { return tg64_gl_dbg_set(c, mem, "glDebugMessageCallbackARB"); }

/**
 * @brief glXGetProcAddress and glXGetProcAddressARB: the guest address of the thunk of name, as eglGetProcAddress
 * answers (a name the host driver lacks, or one with no thunk, gives NULL). The host is asked first, so a name the
 * driver does not offer gives NULL as it would natively.
 */
static uint64_t tg64_gl_proc(rl_ctx *c, uint8_t *mem, const char *fn)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    const char *n = tg64_ptr(k, tg64_ai(k, 0));
    uint64_t g = 0;
    if (n && ((void *(*)(const char *))tg64_gl_fn(fn))(n)) {
        g = tg64_guest_symbol("libGL.so.1", n);
        if (!g)
            g = tg64_guest_symbol("libEGL.so.1", n);
        if (!g)
            fprintf(stderr, "relift: %s: %s has no thunk; the guest gets NULL\n", fn, n);
    }
    tg64_set_ret(c, g);
    return tg64_end(k);
}

uint64_t tgh_glXGetProcAddress(rl_ctx *c, uint8_t *mem) { return tg64_gl_proc(c, mem, "glXGetProcAddressARB"); }
uint64_t tgh_glXGetProcAddressARB(rl_ctx *c, uint8_t *mem) { return tg64_gl_proc(c, mem, "glXGetProcAddressARB"); }

/**
 * @brief glCreateSyncFromCLeventARB takes an OpenCL context and event; relift forwards no OpenCL, so what the guest
 * holds is not a host CL object and the call stops the program by name rather than hand GL a guest pointer.
 */
uint64_t tgh_glCreateSyncFromCLeventARB(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    tg64_fail("glCreateSyncFromCLeventARB", "an OpenCL context and event (relift forwards no OpenCL)");
}
