/** @file work_pool.c
 * @brief The owner participates in each batch and joins idle workers before unloading.
 */
#include "work_pool.h"
#include <stdlib.h>

#ifndef __wasm__
#include "core.h"

enum { HELPERS = 3 };

struct rl_work_pool {
    pthread_mutex_t mutex;
    pthread_cond_t start, done;
    pthread_t threads[HELPERS];
    unsigned helpers, pending, count, next;
    bool phase, stop;
    rl_work_item work;
    void *context;
};

static void run_part(rl_work_pool *pool, unsigned part)
{
    unsigned parts = pool->helpers + 1;
    unsigned first = (uint64_t)pool->count * part / parts;
    unsigned end = (uint64_t)pool->count * (part + 1) / parts;
    for (unsigned i = first; i < end; i++)
        pool->work(pool->context, i);
}

static void *worker(void *arg)
{
    rl_work_pool *pool = arg;
    bool phase = false;
    pthread_mutex_lock(&pool->mutex);
    for (;;) {
        while (!pool->stop && phase == pool->phase)
            pthread_cond_wait(&pool->start, &pool->mutex);
        if (pool->stop)
            break;
        phase = pool->phase;
        unsigned part = pool->next++;
        pthread_mutex_unlock(&pool->mutex);
        run_part(pool, part);
        pthread_mutex_lock(&pool->mutex);
        if (!--pool->pending)
            pthread_cond_signal(&pool->done);
    }
    pthread_mutex_unlock(&pool->mutex);
    return NULL;
}
#endif

rl_work_pool *rl_work_pool_create(void)
{
#ifndef __wasm__
    unsigned cpus = rl_os_cpu_count();
    if (cpus < 2)
        return NULL;
    rl_work_pool *pool = calloc(1, sizeof *pool);
    if (!pool || pthread_mutex_init(&pool->mutex, NULL))
        goto fail;
    if (pthread_cond_init(&pool->start, NULL))
        goto mutex;
    if (pthread_cond_init(&pool->done, NULL))
        goto start;
    while (pool->helpers < HELPERS && pool->helpers + 1 < cpus) {
        if (pthread_create(&pool->threads[pool->helpers], NULL, worker, pool))
            break;
        pool->helpers++;
    }
    if (pool->helpers)
        return pool;
    pthread_cond_destroy(&pool->done);
start:
    pthread_cond_destroy(&pool->start);
mutex:
    pthread_mutex_destroy(&pool->mutex);
fail:
    free(pool);
#endif
    return NULL;
}

void rl_work_pool_run(rl_work_pool *pool, unsigned count, rl_work_item work, void *context)
{
#ifndef __wasm__
    if (pool && count > pool->helpers) {
        pthread_mutex_lock(&pool->mutex);
        pool->count = count;
        pool->work = work;
        pool->context = context;
        pool->next = 0;
        pool->pending = pool->helpers;
        pool->phase = !pool->phase;
        pthread_cond_broadcast(&pool->start);
        pthread_mutex_unlock(&pool->mutex);
        run_part(pool, pool->helpers);
        pthread_mutex_lock(&pool->mutex);
        while (pool->pending)
            pthread_cond_wait(&pool->done, &pool->mutex);
        pool->context = NULL;
        pthread_mutex_unlock(&pool->mutex);
        return;
    }
#else
    (void)pool;
#endif
    for (unsigned i = 0; i < count; i++)
        work(context, i);
}

void rl_work_pool_free(rl_work_pool *pool)
{
#ifndef __wasm__
    if (!pool)
        return;
    pthread_mutex_lock(&pool->mutex);
    pool->stop = true;
    pthread_cond_broadcast(&pool->start);
    pthread_mutex_unlock(&pool->mutex);
    for (unsigned i = 0; i < pool->helpers; i++)
        pthread_join(pool->threads[i], NULL);
    pthread_cond_destroy(&pool->done);
    pthread_cond_destroy(&pool->start);
    pthread_mutex_destroy(&pool->mutex);
#endif
    free(pool);
}
