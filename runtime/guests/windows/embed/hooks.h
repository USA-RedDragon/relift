/* Loader notifications: TLS callbacks, then the entry, for every reason
 * (process attach 1, detach 0; thread attach 2, detach 3). A thread attaches
 * at its first call; the opening thread gets only the process attach. */
enum { EMBED_PROCESS_DETACH, EMBED_PROCESS_ATTACH, EMBED_THREAD_ATTACH, EMBED_THREAD_DETACH };
#define EMBED_THREAD_EVENTS 1
enum { REFUSED = -1 };

static int notify(embed_owner *a, unsigned depth, uint64_t reason, embed_host host)
{
    uint64_t accepted = 1;
    /* Attach runs peers first and the root last; detach runs the reverse. */
    size_t n = COUNT(pe_modules);
    for (size_t k = 0; k < n; ++k) {
        size_t i = reason == EMBED_PROCESS_DETACH || reason == EMBED_THREAD_DETACH ? k : n - 1 - k;
        const struct pe_module *m = &pe_modules[i];
        for (const uint64_t *cb = m->init; *cb; ++cb) {
            int rc = activate(a, depth, *cb, (uint64_t[12]){m->base, reason, 0}, NULL, 0, &accepted, host);
            if (rc)
                return rc;
        }
        if (m->entry) {
            accepted = 1;
            int rc = activate(a, depth, m->entry, (uint64_t[12]){m->base, reason, 0}, NULL, 0, &accepted, host);
            if (rc)
                return rc;
            if (reason == EMBED_PROCESS_ATTACH && !(uint32_t)accepted)
                return REFUSED;
        }
    }
    if (reason == EMBED_THREAD_DETACH || reason == EMBED_PROCESS_DETACH) {
        for (unsigned i = 1; i < COUNT(a->image.fls_used); ++i) {
            uint64_t cb = a->image.fls_callbacks[i], value = a->image.fls_values[a->slot][i];
            a->image.fls_values[a->slot][i] = 0;
            if (cb && value) {
                int rc = activate(a, depth, cb, (uint64_t[12]){value}, NULL, 0, &accepted, host);
                if (rc)
                    return rc;
            }
        }
    }
    return SUCCESS;
}

static void *win_loader_worker(void *opaque)
{
    struct win_worker *job = opaque;
    pthread_mutex_lock(&job->start);
    pthread_mutex_unlock(&job->start);
    if (!job->run)
        return NULL;
    win_thread_id = job->id;
    embed_owner *a = job->owner;
    embed_host host = save_host();
    pthread_mutex_lock(&registry);
    unsigned parent = a->slot;
    int rc = attach(a);
    pthread_mutex_unlock(&registry);
    if (!rc) {
        rc = notify(a, 0, EMBED_THREAD_ATTACH, host);
        if (!rc) {
            rc = activate(a, 0, job->pc, (uint64_t[12]){job->arg}, NULL, 0, &job->result, host);
            int detach = notify(a, 0, EMBED_THREAD_DETACH, host);
            if (!rc)
                rc = detach;
        }
        a->attached[a->slot] = 0;
        a->slot = parent;
    }
    job->status = rc;
    return NULL;
}

static int hooks(embed_owner *a, const uint64_t *list, embed_host host)
{
    if (list == fini)
        return notify(a, 0, EMBED_PROCESS_DETACH, host);
    a->image.loading = a;
    int rc = notify(a, 0, EMBED_PROCESS_ATTACH, host);
    a->image.loading = NULL;
    /* The image is still private. Drain startup jobs one at a time,
     * preserving the product's single-active-thread invariant. */
    for (unsigned i = 0; i < a->image.nworkers; ++i) {
        struct win_worker *job = &a->image.workers[i];
        job->run = !rc;
        pthread_mutex_unlock(&job->start);
        pthread_join(job->thread, NULL);
        pthread_mutex_destroy(&job->start);
        if (!rc)
            rc = job->status;
    }
    if (rc == REFUSED) {
        notify(a, 0, EMBED_PROCESS_DETACH, host);
        rc = GUEST;
    }
    return rc;
}
