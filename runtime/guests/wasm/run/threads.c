/** WASI preview 1 legacy thread-spawn. Each pthread owns one instance.
 * The guest joins through its own atomic waits. Only a trap or proc_exit
 * terminates the whole command from a child. */
#include <relift/finish.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <wasm.h>

typedef struct task {
    struct task *next;
    rl_ctx *ctx;
    uint8_t *mem;
    uint32_t tid, arg, entry;
} task;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static task *active;

static void *run(void *opaque)
{
    task *t = opaque;
    uint64_t args[] = {t->tid, t->arg};
    int trap = rl_wasm_instantiate(t->ctx, t->mem);
    if (!trap)
        trap = rl_wasm_call(t->ctx, t->mem, t->entry, args, NULL);
    if (trap == RL_WASM_TRAP_EXIT)
        rl_finish_exit(t->ctx->exit_code);
    if (trap) {
        fprintf(stderr, "WASI thread %u: %s\n", t->tid, rl_wasm_trap_message((uint32_t)trap));
        rl_finish_exit(1);
    }
    rl_wasm_free(t->ctx, t->mem);
    pthread_mutex_lock(&lock);
    task **link = &active;
    while (*link != t)
        link = &(*link)->next;
    *link = t->next;
    pthread_mutex_unlock(&lock);
    free(t);
    return NULL;
}

/* coverage: wasm/wasi thread-spawn */
RL_LIFTED(rlw0_77617369_7468726561642d737061776e)
{
    uint32_t arg = (uint32_t)c->fp[0];
    c->fp[0] = UINT32_MAX;
    task *t = calloc(1, sizeof *t);
    if (!t)
        return RL_OK;
    t->ctx = rl_wasm_new_sharing(c->mod, c);
    t->mem = mem;
    t->arg = arg;
    t->entry = (uint32_t)rl_wasm_export_index(c->mod, "wasi_thread_start", RL_WASM_FUNC);
    pthread_attr_t attr;
    if (!t->ctx || pthread_attr_init(&attr))
        goto fail;
    if (pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED)) {
        pthread_attr_destroy(&attr);
        goto fail;
    }
    pthread_mutex_lock(&lock);
    task **link = &active;
    uint32_t tid = 1;
    while (*link && (*link)->tid == tid) {
        link = &(*link)->next;
        tid++;
    }
    t->tid = tid;
    t->next = *link;
    pthread_t thread;
    /* The ABI reserves the upper three bits, and TID zero. */
    if (tid < (1u << 29) && !pthread_create(&thread, &attr, run, t)) {
        *link = t;
        c->fp[0] = tid;
    }
    pthread_mutex_unlock(&lock);
    pthread_attr_destroy(&attr);
    if (c->fp[0] == tid)
        return RL_OK;
fail:
    if (t->ctx)
        rl_wasm_free(t->ctx, mem);
    free(t);
    return RL_OK;
}
