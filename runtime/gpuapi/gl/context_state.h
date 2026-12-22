#ifndef RL_GPUAPI_GL_CONTEXT_STATE_H
#define RL_GPUAPI_GL_CONTEXT_STATE_H

#include "context.h"
#include <pthread.h>
#include <stdlib.h>

typedef struct gl_share_group {
    size_t contexts;
} gl_share_group;

typedef struct gl_context {
    struct gl_context *next;
    gl_share_group *group;
    void *display, *native;
    tg_gl_api api;
    size_t bound;
    bool destroyed;
} gl_context;

static void gl_retire_context(const gl_context *ctx);
static void gl_retire_group(const gl_share_group *group);

static pthread_mutex_t gl_context_lock = PTHREAD_MUTEX_INITIALIZER;
static gl_context *gl_contexts;
static pthread_once_t gl_current_once = PTHREAD_ONCE_INIT;
static pthread_key_t gl_current_key;
static int gl_current_error;

static gl_context *gl_find_context(tg_gl_api api, void *display, void *native)
{
    for (gl_context *ctx = gl_contexts; ctx; ctx = ctx->next)
        if (ctx->api == api && ctx->display == display && ctx->native == native && !ctx->destroyed)
            return ctx;
    return NULL;
}

static gl_context *gl_add_context(tg_gl_api api, void *display, void *native, gl_context *share)
{
    gl_context *ctx = calloc(1, sizeof *ctx);
    if (!ctx)
        return NULL;
    gl_share_group *group = share ? share->group : calloc(1, sizeof *group);
    if (!group) {
        free(ctx);
        return NULL;
    }
    group->contexts++;
    *ctx = (gl_context){ .next = gl_contexts, .group = group, .display = display, .native = native, .api = api };
    gl_contexts = ctx;
    return ctx;
}

static bool gl_register_context(tg_gl_api api, void *display, void *native, void *share)
{
    if (!native)
        return true;
    pthread_mutex_lock(&gl_context_lock);
    gl_context *ctx = gl_find_context(api, display, native);
    if (!ctx) {
        gl_context *parent = share ? gl_find_context(api, display, share) : NULL;
        if (share && !parent)
            parent = gl_add_context(api, display, share, NULL);
        if (!share || parent)
            ctx = gl_add_context(api, display, native, parent);
    }
    pthread_mutex_unlock(&gl_context_lock);
    return ctx != NULL;
}

static void gl_drop_context_if_unused(gl_context *ctx)
{
    if (!ctx->destroyed || ctx->bound)
        return;
    gl_context **p = &gl_contexts;
    while (*p != ctx)
        p = &(*p)->next;
    *p = ctx->next;
    gl_retire_context(ctx);
    if (--ctx->group->contexts == 0) {
        gl_retire_group(ctx->group);
        free(ctx->group);
    }
    free(ctx);
}

static void gl_unbind_current_thread(void *arg)
{
    gl_context *ctx = arg;
    pthread_mutex_lock(&gl_context_lock);
    ctx->bound--;
    gl_drop_context_if_unused(ctx);
    pthread_mutex_unlock(&gl_context_lock);
}

static void gl_start_contexts(void)
{
    gl_current_error = pthread_key_create(&gl_current_key, gl_unbind_current_thread);
}

static gl_context *gl_active_context(void)
{
    pthread_once(&gl_current_once, gl_start_contexts);
    return gl_current_error ? NULL : pthread_getspecific(gl_current_key);
}

static bool gl_bind_context(tg_gl_api api, void *display, void *native)
{
    gl_context *old = gl_active_context();
    if (gl_current_error)
        return false;
    if ((!native && (!old || old->api != api)) ||
        (old && old->api == api && old->display == display && old->native == native))
        return true;
    pthread_mutex_lock(&gl_context_lock);
    gl_context *ctx = native ? gl_find_context(api, display, native) : NULL;
    if (native && !ctx)
        ctx = gl_add_context(api, display, native, NULL);
    bool ok = (!native || ctx) && pthread_setspecific(gl_current_key, ctx) == 0;
    if (ok) {
        if (ctx)
            ctx->bound++;
        if (old) {
            old->bound--;
            gl_drop_context_if_unused(old);
        }
    }
    pthread_mutex_unlock(&gl_context_lock);
    return ok;
}

static void gl_destroy_context(tg_gl_api api, void *display, void *native)
{
    pthread_mutex_lock(&gl_context_lock);
    gl_context *ctx = gl_find_context(api, display, native);
    if (ctx) {
        ctx->destroyed = true;
        gl_drop_context_if_unused(ctx);
    }
    pthread_mutex_unlock(&gl_context_lock);
}

static void gl_terminate_contexts(tg_gl_api api, void *display)
{
    pthread_mutex_lock(&gl_context_lock);
    for (gl_context *ctx = gl_contexts; ctx;) {
        gl_context *next = ctx->next;
        if (ctx->api == api && ctx->display == display) {
            ctx->destroyed = true;
            gl_drop_context_if_unused(ctx);
        }
        ctx = next;
    }
    pthread_mutex_unlock(&gl_context_lock);
}

#endif
