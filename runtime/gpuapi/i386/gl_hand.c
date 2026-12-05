/**
 * @file gl_hand.c
 * @brief Hand-written GL pieces: buffer offsets and buffer mapping.
 *
 * A pointer argument of a vertex array, index or pixel command is a buffer
 * offset while a buffer is bound to its target, and a client pointer
 * otherwise; only the GL state tells which, so tg_gl_offset asks it.
 *
 * Buffer mapping: the host maps a buffer in its own memory, outside the
 * guest window, so every map gives the guest a copy in guest memory (filled
 * from the mapping when the access reads), an explicit flush and the unmap
 * write it back (unless read-only), and the map-pointer queries answer with
 * the copy's address. Debug output calls back into guest code.
 */
#include "tg.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/** @brief A GL pointer argument: a buffer offset while a buffer is bound to binding, else a guest pointer. */
const void *tg_gl_offset(tg_call *k, uint32_t g, uint32_t binding);
/** @brief A pointer GL gives back: a guest address, or a buffer offset as it is. */
uint32_t tg_gl_unptr(tg_call *k, const void *h, const char *fn);

/** @brief The GL constants these thunks use. */
enum {
    TG_GL_READ_ONLY = 0x88B8,
    TG_GL_WRITE_ONLY = 0x88B9,
    TG_GL_BUFFER_SIZE = 0x8764,
    TG_GL_BUFFER_MAP_POINTER = 0x88BD,
    TG_GL_MAP_READ_BIT = 0x1,
    TG_GL_MAP_WRITE_BIT = 0x2,
    TG_GL_MAP_FLUSH_EXPLICIT_BIT = 0x10,
    TG_GL_MAP_COHERENT_BIT = 0x80,
};

/** @brief One mapped buffer: the guest's copy of a host mapping. */
typedef struct tg_gl_map {
    /** @brief The buffer object name, 0 for a free entry. */
    uint32_t name;
    /** @brief The access, as glMapBufferRange's bits. */
    uint32_t access;
    /** @brief The host mapping (of the mapped range). */
    uint8_t *host;
    /** @brief The guest copy. */
    uint32_t guest;
    /** @brief Its size. */
    uint32_t size;
} tg_gl_map;

static tg_gl_map tg_gl_maps[64];
static pthread_mutex_t tg_gl_lock = PTHREAD_MUTEX_INITIALIZER;

/** @brief The host GL function name. */
static void *tg_gl_fn(const char *name)
{
    void *f = tg_dlsym("libGL.so.1", name, "glXGetProcAddressARB");
    if (!f)
        tg_fail(name, "missing in the host library libGL.so.1");
    return f;
}

/** @brief The binding query of a buffer target, or 0 for an unknown target. */
static uint32_t tg_gl_binding(uint32_t target)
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
static uint32_t tg_gl_bound(uint32_t target, const char *fn)
{
    uint32_t b = tg_gl_binding(target);
    if (!b)
        tg_fail(fn, "a buffer target the thunks do not know");
    int v = 0;
    ((void (*)(unsigned, int *))tg_gl_fn("glGetIntegerv"))(b, &v);
    return (uint32_t)v;
}

const void *tg_gl_offset(tg_call *k, uint32_t g, uint32_t binding)
{
    int v = 0;
    ((void (*)(unsigned, int *))tg_gl_fn("glGetIntegerv"))(binding, &v);
    return v ? (const void *)(uintptr_t)g : tg_ptr(k, g);
}

uint32_t tg_gl_unptr(tg_call *k, const void *h, const char *fn)
{
    uintptr_t d = (uintptr_t)h - (uintptr_t)k->mem;
    if ((uintptr_t)h >= (uintptr_t)k->mem && d <= UINT32_MAX)
        return (uint32_t)d;
    if ((uintptr_t)h <= UINT32_MAX)
        return (uint32_t)(uintptr_t)h;
    tg_fail(fn, "GL gave a pointer outside guest memory");
}

/** @brief The entry of buffer name (a free one for 0); NULL when there is none. Called with the lock held. */
static tg_gl_map *tg_gl_find(uint32_t name)
{
    for (size_t i = 0; i < sizeof tg_gl_maps / sizeof tg_gl_maps[0]; i++)
        if (tg_gl_maps[i].name == name)
            return &tg_gl_maps[i];
    return NULL;
}

/** @brief glMapBuffer's access as glMapBufferRange's bits. */
static uint32_t tg_gl_bits(uint32_t access)
{
    return access == TG_GL_READ_ONLY    ? TG_GL_MAP_READ_BIT
           : access == TG_GL_WRITE_ONLY ? TG_GL_MAP_WRITE_BIT
                                        : TG_GL_MAP_READ_BIT | TG_GL_MAP_WRITE_BIT;
}

/**
 * @brief Gives the guest a copy of the host mapping p of size bytes of buffer name: filled from the mapping when the
 * access reads. A coherent persistent mapping cannot be a copy, so it stops the program by name.
 */
static uint32_t tg_gl_map_in(tg_call *k, uint32_t name, void *p, uint64_t size, uint32_t bits, const char *fn)
{
    if (!p)
        return 0;
    if (bits & TG_GL_MAP_COHERENT_BIT)
        tg_fail(fn, "a coherent persistent mapping (GL_MAP_COHERENT_BIT) cannot be a guest copy");
    if (!name)
        tg_fail(fn, "a mapped target with no bound buffer");
    if (size > UINT32_MAX)
        tg_fail(fn, "a mapping larger than the guest's address space");
    pthread_mutex_lock(&tg_gl_lock);
    tg_gl_map *m = tg_gl_find(0);
    if (!m)
        tg_fail(fn, "too many mapped buffers");
    uint32_t g = tg_guest_alloc(size ? (size_t)size : 1);
    if (!g)
        tg_fail(fn, "out of guest memory");
    if ((bits & TG_GL_MAP_READ_BIT) && size)
        memcpy(k->mem + g, p, (size_t)size);
    *m = (tg_gl_map){name, bits, p, g, (uint32_t)size};
    pthread_mutex_unlock(&tg_gl_lock);
    return g;
}

/** @brief Ends the guest copy of buffer name before the host unmaps it: written back unless the access only reads. */
static void tg_gl_map_out(tg_call *k, uint32_t name)
{
    pthread_mutex_lock(&tg_gl_lock);
    tg_gl_map *m = name ? tg_gl_find(name) : NULL;
    tg_gl_map done = m ? *m : (tg_gl_map){0};
    if (m)
        m->name = 0;
    pthread_mutex_unlock(&tg_gl_lock);
    if (!done.name)
        return;
    if ((done.access & TG_GL_MAP_WRITE_BIT) && !(done.access & TG_GL_MAP_FLUSH_EXPLICIT_BIT))
        memcpy(done.host, k->mem + done.guest, done.size);
    tg_guest_free(done.guest, done.size ? done.size : 1);
}

/** @brief Copies [offset, offset+length) of buffer name's guest copy to the host mapping (an explicit flush). */
static void tg_gl_map_flush(tg_call *k, uint32_t name, uint64_t offset, uint64_t length)
{
    pthread_mutex_lock(&tg_gl_lock);
    tg_gl_map *m = name ? tg_gl_find(name) : NULL;
    if (m && offset <= m->size && length <= m->size - offset)
        memcpy(m->host + offset, k->mem + m->guest + offset, (size_t)length);
    pthread_mutex_unlock(&tg_gl_lock);
}

/** @brief The guest copy of buffer name, 0 when it is not mapped through the thunks. */
static uint32_t tg_gl_map_ptr(uint32_t name)
{
    pthread_mutex_lock(&tg_gl_lock);
    tg_gl_map *m = name ? tg_gl_find(name) : NULL;
    uint32_t g = m ? m->guest : 0;
    pthread_mutex_unlock(&tg_gl_lock);
    return g;
}

/** @brief The size of the buffer bound to target, or of buffer name with getter (direct state access). */
static uint64_t tg_gl_size(const char *getter, uint32_t what)
{
    int size = 0;
    ((void (*)(unsigned, unsigned, int *))tg_gl_fn(getter))(what, TG_GL_BUFFER_SIZE, &size);
    return size > 0 ? (uint64_t)size : 0;
}

/** @brief The pointer-sized integer (GLintptr, GLsizeiptr) argument at off: a signed 4-byte guest word. */
static intptr_t tg_gl_word(tg_call *k, uint32_t off) { return (intptr_t)(int32_t)tg_arg32(k, off); }

/** @brief glMapBuffer and glMapBufferARB: target, access. */
static uint64_t tg_gl_map_target(rl_ctx *c, uint8_t *mem, const char *fn)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t target = tg_arg32(k, 0), access = tg_arg32(k, 4);
    void *p = ((void *(*)(unsigned, unsigned))tg_gl_fn(fn))(target, access);
    uint32_t g = p ? tg_gl_map_in(k, tg_gl_bound(target, fn), p, tg_gl_size("glGetBufferParameteriv", target), tg_gl_bits(access), fn) : 0;
    tg_i386_set_eax(c, g);
    return tg_end(k, 0);
}

uint64_t tgh_glMapBuffer(rl_ctx *c, uint8_t *mem) { return tg_gl_map_target(c, mem, "glMapBuffer"); }
uint64_t tgh_glMapBufferARB(rl_ctx *c, uint8_t *mem) { return tg_gl_map_target(c, mem, "glMapBufferARB"); }

uint64_t tgh_glMapBufferRange(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t target = tg_arg32(k, 0), bits = tg_arg32(k, 12);
    intptr_t offset = tg_gl_word(k, 4), length = tg_gl_word(k, 8);
    void *p = ((void *(*)(unsigned, intptr_t, intptr_t, unsigned))tg_gl_fn("glMapBufferRange"))(target, offset, length, bits);
    uint32_t g = p ? tg_gl_map_in(k, tg_gl_bound(target, "glMapBufferRange"), p, (uint64_t)length, bits, "glMapBufferRange") : 0;
    tg_i386_set_eax(c, g);
    return tg_end(k, 0);
}

/** @brief glMapNamedBuffer and glMapNamedBufferEXT: buffer, access. */
static uint64_t tg_gl_map_named(rl_ctx *c, uint8_t *mem, const char *fn, const char *getter)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t name = tg_arg32(k, 0), access = tg_arg32(k, 4);
    void *p = ((void *(*)(unsigned, unsigned))tg_gl_fn(fn))(name, access);
    uint32_t g = p ? tg_gl_map_in(k, name, p, tg_gl_size(getter, name), tg_gl_bits(access), fn) : 0;
    tg_i386_set_eax(c, g);
    return tg_end(k, 0);
}

uint64_t tgh_glMapNamedBuffer(rl_ctx *c, uint8_t *mem) { return tg_gl_map_named(c, mem, "glMapNamedBuffer", "glGetNamedBufferParameteriv"); }
uint64_t tgh_glMapNamedBufferEXT(rl_ctx *c, uint8_t *mem) { return tg_gl_map_named(c, mem, "glMapNamedBufferEXT", "glGetNamedBufferParameterivEXT"); }

/** @brief glMapNamedBufferRange and its EXT form: buffer, offset, length, access bits. */
static uint64_t tg_gl_map_named_range(rl_ctx *c, uint8_t *mem, const char *fn)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t name = tg_arg32(k, 0), bits = tg_arg32(k, 12);
    intptr_t offset = tg_gl_word(k, 4), length = tg_gl_word(k, 8);
    void *p = ((void *(*)(unsigned, intptr_t, intptr_t, unsigned))tg_gl_fn(fn))(name, offset, length, bits);
    uint32_t g = p ? tg_gl_map_in(k, name, p, (uint64_t)length, bits, fn) : 0;
    tg_i386_set_eax(c, g);
    return tg_end(k, 0);
}

uint64_t tgh_glMapNamedBufferRange(rl_ctx *c, uint8_t *mem) { return tg_gl_map_named_range(c, mem, "glMapNamedBufferRange"); }
uint64_t tgh_glMapNamedBufferRangeEXT(rl_ctx *c, uint8_t *mem) { return tg_gl_map_named_range(c, mem, "glMapNamedBufferRangeEXT"); }

/** @brief glUnmapBuffer and glUnmapBufferARB: target. */
static uint64_t tg_gl_unmap_target(rl_ctx *c, uint8_t *mem, const char *fn)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t target = tg_arg32(k, 0);
    tg_gl_map_out(k, tg_gl_bound(target, fn));
    unsigned char r = ((unsigned char (*)(unsigned))tg_gl_fn(fn))(target);
    tg_i386_set_eax(c, r);
    return tg_end(k, 0);
}

uint64_t tgh_glUnmapBuffer(rl_ctx *c, uint8_t *mem) { return tg_gl_unmap_target(c, mem, "glUnmapBuffer"); }
uint64_t tgh_glUnmapBufferARB(rl_ctx *c, uint8_t *mem) { return tg_gl_unmap_target(c, mem, "glUnmapBufferARB"); }

/** @brief glUnmapNamedBuffer and its EXT form: buffer. */
static uint64_t tg_gl_unmap_named(rl_ctx *c, uint8_t *mem, const char *fn)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t name = tg_arg32(k, 0);
    tg_gl_map_out(k, name);
    unsigned char r = ((unsigned char (*)(unsigned))tg_gl_fn(fn))(name);
    tg_i386_set_eax(c, r);
    return tg_end(k, 0);
}

uint64_t tgh_glUnmapNamedBuffer(rl_ctx *c, uint8_t *mem) { return tg_gl_unmap_named(c, mem, "glUnmapNamedBuffer"); }
uint64_t tgh_glUnmapNamedBufferEXT(rl_ctx *c, uint8_t *mem) { return tg_gl_unmap_named(c, mem, "glUnmapNamedBufferEXT"); }

uint64_t tgh_glFlushMappedBufferRange(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t target = tg_arg32(k, 0);
    intptr_t offset = tg_gl_word(k, 4), length = tg_gl_word(k, 8);
    tg_gl_map_flush(k, tg_gl_bound(target, "glFlushMappedBufferRange"), (uint64_t)offset, (uint64_t)length);
    ((void (*)(unsigned, intptr_t, intptr_t))tg_gl_fn("glFlushMappedBufferRange"))(target, offset, length);
    return tg_end(k, 0);
}

/** @brief glFlushMappedNamedBufferRange and its EXT form: buffer, offset, length. */
static uint64_t tg_gl_flush_named(rl_ctx *c, uint8_t *mem, const char *fn)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t name = tg_arg32(k, 0);
    intptr_t offset = tg_gl_word(k, 4), length = tg_gl_word(k, 8);
    tg_gl_map_flush(k, name, (uint64_t)offset, (uint64_t)length);
    ((void (*)(unsigned, intptr_t, intptr_t))tg_gl_fn(fn))(name, offset, length);
    return tg_end(k, 0);
}

uint64_t tgh_glFlushMappedNamedBufferRange(rl_ctx *c, uint8_t *mem) { return tg_gl_flush_named(c, mem, "glFlushMappedNamedBufferRange"); }
uint64_t tgh_glFlushMappedNamedBufferRangeEXT(rl_ctx *c, uint8_t *mem) { return tg_gl_flush_named(c, mem, "glFlushMappedNamedBufferRangeEXT"); }

/** @brief The map-pointer queries: (target or buffer, pname, out); named says the first is a buffer name. */
static uint64_t tg_gl_pointer(rl_ctx *c, uint8_t *mem, const char *fn, bool named)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t what = tg_arg32(k, 0), pname = tg_arg32(k, 4), out = tg_arg32(k, 8);
    void *hp = NULL;
    ((void (*)(unsigned, unsigned, void **))tg_gl_fn(fn))(what, pname, &hp);
    uint32_t g = 0;
    if (pname == TG_GL_BUFFER_MAP_POINTER && hp) {
        g = tg_gl_map_ptr(named ? what : tg_gl_bound(what, fn));
        if (!g)
            tg_fail(fn, "a buffer mapped outside the thunks");
    }
    if (out)
        tg_put(k, out, &g, 4);
    return tg_end(k, 0);
}

uint64_t tgh_glGetBufferPointerv(rl_ctx *c, uint8_t *mem) { return tg_gl_pointer(c, mem, "glGetBufferPointerv", false); }
uint64_t tgh_glGetBufferPointervARB(rl_ctx *c, uint8_t *mem) { return tg_gl_pointer(c, mem, "glGetBufferPointervARB", false); }
uint64_t tgh_glGetNamedBufferPointerv(rl_ctx *c, uint8_t *mem) { return tg_gl_pointer(c, mem, "glGetNamedBufferPointerv", true); }
uint64_t tgh_glGetNamedBufferPointervEXT(rl_ctx *c, uint8_t *mem) { return tg_gl_pointer(c, mem, "glGetNamedBufferPointervEXT", true); }

uint64_t tgh_glShaderSourceARB(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t shader = tg_arg32(k, 0);
    int32_t count = (int32_t)tg_arg32(k, 4);
    uint32_t strings = tg_arg32(k, 8), lengths = tg_arg32(k, 12);
    const char **hs = count > 0 ? tg_alloc(k, sizeof *hs * (size_t)count) : NULL;
    for (int32_t i = 0; i < count; i++)
        hs[i] = tg_ptr(k, (uint32_t)tg_ld(mem + strings + 4 * (uint32_t)i, 4));
    ((void (*)(unsigned, int, const char **, const int *))tg_gl_fn("glShaderSourceARB"))(shader, count, hs, tg_ptr(k, lengths));
    return tg_end(k, 0);
}

uint64_t tgh_glGetVariantPointervEXT(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t id = tg_arg32(k, 0), value = tg_arg32(k, 4), out = tg_arg32(k, 8);
    void *hp = NULL;
    ((void (*)(unsigned, unsigned, void **))tg_gl_fn("glGetVariantPointervEXT"))(id, value, &hp);
    if (out)
        tg_st(mem + out, 4, hp ? tg_gl_unptr(k, hp, "glGetVariantPointervEXT") : 0);
    return tg_end(k, 0);
}

uint64_t tgh_glCreateSyncFromCLeventARB(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    tg_fail("glCreateSyncFromCLeventARB", "an OpenCL context and event (relift forwards no OpenCL)");
}

/*
 * Debug output, as on the 64-bit guests: on the guest's thread the guest callback runs at once; a message from a
 * thread of the driver's own is queued and given to the guest callback by the guest's next GL call as it ends.
 */

/** @brief The guest's debug callback and user value. */
static uint32_t tg_gl_dbg_fn, tg_gl_dbg_user;

/** @brief A queued message. */
typedef struct tg_gl_dbg_msg {
    struct tg_gl_dbg_msg *next;
    uint32_t source, type, id, severity;
    int32_t length;
    char text[];
} tg_gl_dbg_msg;

static tg_gl_dbg_msg *tg_gl_dbg_head, **tg_gl_dbg_tail = &tg_gl_dbg_head;
static uint32_t tg_gl_dbg_queued;

/** @brief Gives one message to the guest callback (cdecl, seven words) on the guest thread of call k. */
static void tg_gl_dbg_give(tg_call *k, uint32_t source, uint32_t type, uint32_t id, uint32_t severity, int32_t length,
                           const char *text)
{
    uint32_t fn = __atomic_load_n(&tg_gl_dbg_fn, __ATOMIC_ACQUIRE);
    if (!fn)
        return;
    size_t n = length >= 0 ? (size_t)length : strlen(text);
    uint32_t g = tg_guest_alloc(n + 1);
    if (!g)
        return;
    memcpy(k->mem + g, text, n);
    k->mem[g + n] = 0;
    const uint32_t slots[7] = {source, type, id, severity, (uint32_t)length, g,
                               __atomic_load_n(&tg_gl_dbg_user, __ATOMIC_ACQUIRE)};
    tg_i386_call_guest(k->c, k->mem, fn, slots, 7, NULL);
    tg_guest_free(g, n + 1);
}

static void tg_gl_dbg_drain(tg_call *k)
{
    if (!__atomic_load_n(&tg_gl_dbg_queued, __ATOMIC_ACQUIRE))
        return;
    pthread_mutex_lock(&tg_gl_lock);
    tg_gl_dbg_msg *m = tg_gl_dbg_head;
    tg_gl_dbg_head = NULL;
    tg_gl_dbg_tail = &tg_gl_dbg_head;
    __atomic_store_n(&tg_gl_dbg_queued, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&tg_gl_lock);
    while (m) {
        tg_gl_dbg_msg *next = m->next;
        tg_gl_dbg_give(k, m->source, m->type, m->id, m->severity, m->length, m->text);
        free(m);
        m = next;
    }
}

/** @brief The host callback the driver calls. */
static void tg_gl_dbg_tramp(unsigned source, unsigned type, unsigned id, unsigned severity, int length, const char *message,
                            const void *user)
{
    (void)user;
    if (!message)
        return;
    tg_call *k = tg_current_or_null();
    if (k) {
        tg_gl_dbg_give(k, source, type, id, severity, length, message);
        return;
    }
    size_t n = length >= 0 ? (size_t)length : strlen(message);
    tg_gl_dbg_msg *m = malloc(sizeof *m + n + 1);
    if (!m)
        return;
    *m = (tg_gl_dbg_msg){NULL, source, type, id, severity, (int32_t)n};
    memcpy(m->text, message, n);
    m->text[n] = 0;
    pthread_mutex_lock(&tg_gl_lock);
    *tg_gl_dbg_tail = m;
    tg_gl_dbg_tail = &m->next;
    __atomic_store_n(&tg_gl_dbg_queued, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&tg_gl_lock);
}

/** @brief glDebugMessageCallback and glDebugMessageCallbackARB: callback, userParam. */
static uint64_t tg_gl_dbg_set(rl_ctx *c, uint8_t *mem, const char *fn)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t gfn = tg_arg32(k, 0), user = tg_arg32(k, 4);
    __atomic_store_n(&tg_gl_dbg_user, user, __ATOMIC_RELEASE);
    __atomic_store_n(&tg_gl_dbg_fn, gfn, __ATOMIC_RELEASE);
    tg_set_drain(tg_gl_dbg_drain);
    ((void (*)(void *, const void *))tg_gl_fn(fn))(gfn ? (void *)tg_gl_dbg_tramp : NULL, NULL);
    return tg_end(k, 0);
}

uint64_t tgh_glDebugMessageCallback(rl_ctx *c, uint8_t *mem) { return tg_gl_dbg_set(c, mem, "glDebugMessageCallback"); }
uint64_t tgh_glDebugMessageCallbackARB(rl_ctx *c, uint8_t *mem) { return tg_gl_dbg_set(c, mem, "glDebugMessageCallbackARB"); }
