#ifndef RL_GPUAPI_GL_DEBUG_STATE_H
#define RL_GPUAPI_GL_DEBUG_STATE_H

#include "context_state.h"
#include <stdint.h>
#include <string.h>

typedef struct gl_dbg_msg {
    struct gl_dbg_msg *next;
    uint32_t source, type, id, severity;
    int32_t length;
    char text[];
} gl_dbg_msg;

typedef struct gl_dbg_target {
    uint64_t fn, user;
} gl_dbg_target;

typedef struct gl_dbg_binding {
    struct gl_dbg_binding *next;
    const gl_context *ctx;
    uintptr_t cookie;
    gl_dbg_target target;
    gl_dbg_msg *head, **tail;
} gl_dbg_binding;

static pthread_mutex_t gl_dbg_lock = PTHREAD_MUTEX_INITIALIZER;
static gl_dbg_binding *gl_dbg_bindings;
static uintptr_t gl_dbg_sequence;

static void gl_dbg_free_messages(gl_dbg_msg *head)
{
    while (head) {
        gl_dbg_msg *next = head->next;
        free(head);
        head = next;
    }
}

static void gl_dbg_remove(const gl_context *ctx)
{
    for (gl_dbg_binding **p = &gl_dbg_bindings; *p; p = &(*p)->next) {
        if ((*p)->ctx == ctx) {
            gl_dbg_binding *dead = *p;
            *p = dead->next;
            gl_dbg_free_messages(dead->head);
            free(dead);
            return;
        }
    }
}

static void gl_retire_context(const gl_context *ctx)
{
    pthread_mutex_lock(&gl_dbg_lock);
    gl_dbg_remove(ctx);
    pthread_mutex_unlock(&gl_dbg_lock);
}

static bool gl_dbg_replace(const gl_context *ctx, uint64_t fn, uint64_t user, uintptr_t *cookie)
{
    *cookie = 0;
    if (!ctx)
        return true;
    gl_dbg_binding *b = fn ? calloc(1, sizeof *b) : NULL;
    if (fn && !b)
        return false;
    pthread_mutex_lock(&gl_dbg_lock);
    if (b && gl_dbg_sequence == UINTPTR_MAX) {
        pthread_mutex_unlock(&gl_dbg_lock);
        free(b);
        return false;
    }
    gl_dbg_remove(ctx);
    if (b) {
        b->target = (gl_dbg_target){fn, user};
        b->ctx = ctx;
        *cookie = b->cookie = ++gl_dbg_sequence;
        b->tail = &b->head;
        b->next = gl_dbg_bindings;
        gl_dbg_bindings = b;
    }
    pthread_mutex_unlock(&gl_dbg_lock);
    return true;
}

static bool gl_dbg_receive(uintptr_t cookie, const gl_context *deliver_here, uint32_t source, uint32_t type,
                           uint32_t id, uint32_t severity, int32_t length, const char *text, gl_dbg_target *target)
{
    if (!text || !cookie)
        return false;
    bool immediate = false;
    pthread_mutex_lock(&gl_dbg_lock);
    gl_dbg_binding *b = gl_dbg_bindings;
    while (b && b->cookie != cookie)
        b = b->next;
    if (b && b->ctx == deliver_here) {
        *target = b->target;
        immediate = true;
    } else if (b) {
        size_t n = length >= 0 ? (size_t)length : strlen(text);
        if (n <= INT32_MAX && n <= SIZE_MAX - sizeof(gl_dbg_msg) - 1) {
            gl_dbg_msg *m = malloc(sizeof *m + n + 1);
            if (m) {
                *m = (gl_dbg_msg){NULL, source, type, id, severity, (int32_t)n};
                memcpy(m->text, text, n);
                m->text[n] = 0;
                *b->tail = m;
                b->tail = &m->next;
            }
        }
    }
    pthread_mutex_unlock(&gl_dbg_lock);
    return immediate;
}

static gl_dbg_msg *gl_dbg_detach(const gl_context *ctx, uintptr_t *cookie, gl_dbg_target *target)
{
    gl_dbg_msg *head = NULL;
    pthread_mutex_lock(&gl_dbg_lock);
    for (gl_dbg_binding *b = gl_dbg_bindings; b; b = b->next) {
        if (b->ctx != ctx)
            continue;
        head = b->head;
        b->head = NULL;
        b->tail = &b->head;
        *cookie = b->cookie;
        *target = b->target;
        break;
    }
    pthread_mutex_unlock(&gl_dbg_lock);
    return head;
}

static bool gl_dbg_live(const gl_context *ctx, uintptr_t cookie)
{
    bool live = false;
    pthread_mutex_lock(&gl_dbg_lock);
    for (const gl_dbg_binding *b = gl_dbg_bindings; b; b = b->next)
        if (b->ctx == ctx && b->cookie == cookie) {
            live = true;
            break;
        }
    pthread_mutex_unlock(&gl_dbg_lock);
    return live;
}

#endif
