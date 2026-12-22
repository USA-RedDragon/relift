/**
 * @file loop.c
 * @brief The event loop (loop.h): timers kept sorted by deadline then insertion, a list of animation frame callbacks,
 * and a mutex-guarded inbox other threads post to.
 */
#include "loop.h"
#include <relift/finish.h>

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct timer {
    uint32_t id;
    uint64_t at;
    uint64_t seq;
    rlw_val fn;
} timer;

typedef struct frame_cb {
    uint32_t id;
    rlw_val fn;
} frame_cb;

typedef struct msg {
    double value;
    uint32_t port;
} msg;

struct rlw_ticket {
    rlw_loop *loop;
    rlw_ticket *next;
    rlw_val fn;
    int ready;
};

struct rlw_loop {
    rlw_ticket *tickets;
    size_t signalled;
    rlw_realm *r;
    uint64_t (*now)(void *user);
    void *user;
    timer *t;
    size_t nt, ct;
    uint64_t seq;
    uint32_t next_id;
    frame_cb *f;
    size_t nf, cf;
    rlw_val on_message;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    msg *in;
    size_t nin, cin;
};

static uint64_t host_now(void *u)
{
    (void)u;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void *grow(void *p, size_t *cap, size_t need, size_t size)
{
    if (need <= *cap)
        return p;
    size_t c = *cap ? *cap * 2 : 8;
    while (c < need)
        c *= 2;
    void *np = realloc(p, c * size);
    if (!np)
        rl_stop("wasm", "WebAssembly cannot grow the event loop queue");
    *cap = c;
    return np;
}

rlw_loop *rlw_loop_new(rlw_realm *r, uint64_t (*now)(void *user), void *user)
{
    rlw_loop *l = calloc(1, sizeof *l);
    if (!l)
        return NULL;
    l->r = r;
    l->now = now ? now : host_now;
    l->user = user;
    l->next_id = 1;
    l->on_message = RLW_UNDEFINED;
    pthread_mutex_init(&l->lock, NULL);
    pthread_cond_init(&l->cond, NULL);
    return l;
}

void rlw_loop_free(rlw_loop *l)
{
    if (!l)
        return;
    for (size_t i = 0; i < l->nt; i++)
        rlw_release(l->r, l->t[i].fn);
    for (size_t i = 0; i < l->nf; i++)
        rlw_release(l->r, l->f[i].fn);
    while (l->tickets)
        rlw_loop_cancel(l->tickets);
    rlw_release(l->r, l->on_message);
    free(l->t);
    free(l->f);
    free(l->in);
    pthread_mutex_destroy(&l->lock);
    pthread_cond_destroy(&l->cond);
    free(l);
}

rlw_realm *rlw_loop_realm(rlw_loop *l) { return l->r; }

static uint32_t new_id(rlw_loop *l)
{
    uint32_t id = l->next_id++;
    if (!l->next_id)
        l->next_id = 1;
    return id;
}

uint32_t rlw_loop_timeout(rlw_loop *l, rlw_val fn, uint64_t ms)
{
    l->t = grow(l->t, &l->ct, l->nt + 1, sizeof *l->t);
    timer nt = {new_id(l), l->now(l->user) + ms, l->seq++, rlw_retain(l->r, fn)};
    size_t i = l->nt;
    while (i > 0 && (l->t[i - 1].at > nt.at || (l->t[i - 1].at == nt.at && l->t[i - 1].seq > nt.seq))) {
        l->t[i] = l->t[i - 1];
        i--;
    }
    l->t[i] = nt;
    l->nt++;
    return nt.id;
}

void rlw_loop_clear_timeout(rlw_loop *l, uint32_t id)
{
    for (size_t i = 0; i < l->nt; i++)
        if (l->t[i].id == id) {
            rlw_release(l->r, l->t[i].fn);
            memmove(&l->t[i], &l->t[i + 1], (l->nt - i - 1) * sizeof *l->t);
            l->nt--;
            return;
        }
}

uint64_t rlw_loop_next_deadline(rlw_loop *l) { return l->nt ? l->t[0].at : UINT64_MAX; }

uint32_t rlw_loop_animation_frame(rlw_loop *l, rlw_val fn)
{
    l->f = grow(l->f, &l->cf, l->nf + 1, sizeof *l->f);
    uint32_t id = new_id(l);
    l->f[l->nf++] = (frame_cb){id, rlw_retain(l->r, fn)};
    return id;
}

void rlw_loop_cancel_animation_frame(rlw_loop *l, uint32_t id)
{
    for (size_t i = 0; i < l->nf; i++)
        if (l->f[i].id == id) {
            rlw_release(l->r, l->f[i].fn);
            memmove(&l->f[i], &l->f[i + 1], (l->nf - i - 1) * sizeof *l->f);
            l->nf--;
            return;
        }
}

void rlw_loop_frame(rlw_loop *l, double ms)
{
    frame_cb *run = l->f;
    size_t n = l->nf;
    l->f = NULL;
    l->nf = l->cf = 0;
    for (size_t i = 0; i < n; i++) {
        rlw_val ts = rlw_number(l->r, ms);
        rlw_release(l->r, rlw_call(l->r, run[i].fn, RLW_UNDEFINED, &ts, 1));
        rlw_release(l->r, ts);
        rlw_release(l->r, run[i].fn);
        rlw_run_microtasks(l->r);
    }
    free(run);
}

void rlw_loop_on_message(rlw_loop *l, rlw_val fn)
{
    rlw_val old = l->on_message;
    l->on_message = rlw_retain(l->r, fn);
    rlw_release(l->r, old);
}

void rlw_loop_post(rlw_loop *l, double value, uint32_t port)
{
    pthread_mutex_lock(&l->lock);
    l->in = grow(l->in, &l->cin, l->nin + 1, sizeof *l->in);
    l->in[l->nin++] = (msg){value, port};
    pthread_cond_signal(&l->cond);
    pthread_mutex_unlock(&l->lock);
}

rlw_ticket *rlw_loop_defer(rlw_loop *l, rlw_val fn)
{
    rlw_ticket *t = calloc(1,sizeof *t);
    if (!t)
        rl_stop("wasm", "WebAssembly cannot allocate an event loop ticket");
    t->loop = l;
    t->fn = rlw_retain(l->r,fn);
    t->next = l->tickets;
    l->tickets = t;
    return t;
}

void rlw_loop_signal(void *ticket)
{
    rlw_ticket *t = ticket;
    rlw_loop *l = t->loop;
    pthread_mutex_lock(&l->lock);
    if (!t->ready) {
        t->ready = 1;
        l->signalled++;
        pthread_cond_signal(&l->cond);
    }
    pthread_mutex_unlock(&l->lock);
}

void rlw_loop_cancel(rlw_ticket *t)
{
    rlw_loop *l = t->loop;
    rlw_ticket **p = &l->tickets;
    while (*p != t)
        p = &(*p)->next;
    *p = t->next;
    rlw_release(l->r,t->fn);
    pthread_mutex_lock(&l->lock);
    if (t->ready)
        l->signalled--;
    pthread_mutex_unlock(&l->lock);
    free(t);
}

static void run_ready(rlw_loop *l)
{
    pthread_mutex_lock(&l->lock);
    rlw_ticket *ready = NULL;
    for (rlw_ticket **p = &l->tickets; *p;) {
        rlw_ticket *t = *p;
        if (t->ready) {
            *p = t->next;
            t->next = ready;
            ready = t;
            l->signalled--;
        } else {
            p = &t->next;
        }
    }
    pthread_mutex_unlock(&l->lock);
    while (ready) {
        rlw_ticket *t = ready;
        ready = t->next;
        rlw_release(l->r,rlw_call(l->r,t->fn,RLW_UNDEFINED,NULL,0));
        rlw_release(l->r,t->fn);
        free(t);
        rlw_run_microtasks(l->r);
    }
}

void rlw_loop_run_once(rlw_loop *l)
{
    rlw_poll(l->r);
    run_ready(l);
    uint64_t now = l->now(l->user);
    while (l->nt && l->t[0].at <= now) {
        timer t = l->t[0];
        memmove(&l->t[0], &l->t[1], (l->nt - 1) * sizeof *l->t);
        l->nt--;
        rlw_release(l->r, rlw_call(l->r, t.fn, RLW_UNDEFINED, NULL, 0));
        rlw_release(l->r, t.fn);
        rlw_run_microtasks(l->r);
    }
    pthread_mutex_lock(&l->lock);
    msg *in = l->in;
    size_t n = l->nin;
    l->in = NULL;
    l->nin = l->cin = 0;
    pthread_mutex_unlock(&l->lock);
    for (size_t i = 0; i < n; i++) {
        rlw_val v = rlw_number(l->r, in[i].value);
        rlw_release(l->r, rlw_call(l->r, l->on_message, RLW_UNDEFINED, &v, 1));
        rlw_release(l->r, v);
        rlw_run_microtasks(l->r);
    }
    free(in);
}

int rlw_loop_wait(rlw_loop *l, uint64_t ms)
{
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += (time_t)(ms / 1000u);
    until.tv_nsec += (long)(ms % 1000u) * 1000000L;
    if (until.tv_nsec >= 1000000000L) {
        until.tv_sec++;
        until.tv_nsec -= 1000000000L;
    }
    pthread_mutex_lock(&l->lock);
    int rc = 0;
    while (!l->nin && !l->signalled && rc != ETIMEDOUT)
        rc = pthread_cond_timedwait(&l->cond, &l->lock, &until);
    int got = l->nin || l->signalled;
    pthread_mutex_unlock(&l->lock);
    return got;
}
