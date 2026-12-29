typedef unsigned long u64;
typedef unsigned int u32;

struct stamp { long sec, nsec; };
struct cond_api {
    int (*attr_init)(u64 *);
    int (*attr_type)(u64 *, int);
    int (*attr_destroy)(u64 *);
    int (*mutex_init)(u64 *, const u64 *);
    int (*mutex_destroy)(u64 *);
    int (*lock)(u64 *);
    int (*unlock)(u64 *);
    int (*cond_init)(u64 *, const u64 *, const char *);
    int (*cond_destroy)(u64 *);
    int (*signal)(u64 *);
    int (*broadcast)(u64 *);
    int (*wait)(u64 *, u64 *);
    int (*timedwait)(u64 *, u64 *, const struct stamp *);
    int (*sce_wait)(u64 *, u64 *);
    int (*sce_broadcast)(u64 *);
    int (*create)(u64 *, void *, void *(*)(void *), void *, const char *);
    int (*join)(u64, void **);
    int (*clock)(int, struct stamp *);
    long (*write)(int, const char *, u64);
    void (*exit)(int);
#ifdef PS5
    int (*timedlock)(u64 *, u32);
#endif
};

struct batch {
    const struct cond_api *api;
    u64 mutex, ready_cv, go_cv;
    unsigned ready, finished, go;
};
struct input { struct batch *b; unsigned index; };

enum { invalid = 22, forbidden = 1, timedout = 60 };
#define SCE(n) (0x80020000u + (n))

static void *condition_worker(void *arg)
{
    struct input *in = arg;
    struct batch *b = in->b;
    const struct cond_api *api = b->api;
    if (api->lock(&b->mutex)) return (void *)1;
    ++b->ready;
    if (api->signal(&b->ready_cv)) return (void *)2;
    while (!b->go) {
        int rc = in->index ? api->sce_wait(&b->go_cv, &b->mutex) : api->wait(&b->go_cv, &b->mutex);
        if (rc) return (void *)3;
    }
    b->finished |= 1u << in->index;
    if (api->signal(&b->ready_cv) || api->unlock(&b->mutex)) return (void *)4;
    return 0;
}

static int conditions(const struct cond_api *api, const char *name, unsigned sce)
{
    struct batch b;
    b.api = api;
    b.ready = b.finished = b.go = 0;
    u64 handles[2];
    struct input args[2];
    struct stamp until;
    if (api->mutex_init(&b.mutex, 0) || api->cond_init(&b.ready_cv, 0, name) || api->cond_init(&b.go_cv, 0, name)) return 48;
    if (api->wait(&b.go_cv, &b.mutex) != forbidden) return 49;
    if (api->lock(&b.mutex) || api->clock(0, &until)) return 50;
    until.sec += 2;
    for (unsigned i = 0; i < 2; ++i) {
        args[i].b = &b;
        args[i].index = i;
        if (api->create(&handles[i], 0, condition_worker, &args[i], name)) return 51;
    }
    while (b.ready != 2)
        if (api->timedwait(&b.ready_cv, &b.mutex, &until)) return 52;
    b.go = 1;
    if (sce ? api->sce_broadcast(&b.go_cv) : api->broadcast(&b.go_cv)) return 53;
    while (b.finished != 3)
        if (api->timedwait(&b.ready_cv, &b.mutex, &until)) return 54;
    until.sec = until.nsec = 0;
    if (api->timedwait(&b.go_cv, &b.mutex, &until) != timedout || api->unlock(&b.mutex)) return 55;
    for (unsigned i = 0; i < 2; ++i) {
        void *result = (void *)7;
        if (api->join(handles[i], &result) || result) return 56;
    }
    if (api->cond_destroy(&b.go_cv) || api->cond_destroy(&b.ready_cv) || api->mutex_destroy(&b.mutex)) return 57;
    return 37;
}

static int mutex_aliases(const struct cond_api *api)
{
    u64 attr, mutex;
    if (api->attr_init(&attr) || api->attr_type(&attr, 99) != invalid || api->attr_type(&attr, 2)) return 40;
    if (api->mutex_init(&mutex, &attr) || api->attr_destroy(&attr) || api->lock(&mutex)) return 41;
    if (api->lock(&mutex) || api->unlock(&mutex) || api->unlock(&mutex)) return 42;
    if (api->mutex_destroy(&mutex)) return 43;
    return 37;
}

#ifdef PS5
static void *timed_worker(void *arg)
{
    struct batch *b = arg;
    return (void *)(u64)(u32)b->api->timedlock(&b->mutex, 3000);
}

static int timed_mutex(const struct cond_api *api, const char *name)
{
    struct batch b;
    b.api = api;
    u64 worker;
    void *result = 0;
    if (api->mutex_init(&b.mutex, 0) || api->timedlock(&b.mutex, 3000)) return 60;
    if (api->create(&worker, 0, timed_worker, &b, name)) return 61;
    if (api->join(worker, &result) || (u64)result != SCE(timedout)) return 62;
    if (api->unlock(&b.mutex) || api->timedlock(&b.mutex, 0) || api->unlock(&b.mutex) || api->mutex_destroy(&b.mutex)) return 63;
    return 37;
}
#endif

void cond_main(u64 argc, const struct cond_api *api, const char *name)
{
    int code = 90;
    if (argc == 1) code = mutex_aliases(api);
    if (argc == 2 || argc == 3) code = conditions(api, name, argc == 3);
    if (argc == 4) {
        u64 cond, attr = 1;
        if (api->write(1, name, 4) != 4) api->exit(91);
        api->cond_init(&cond, &attr, name);
        code = 92;
    }
#ifdef PS5
    if (argc == 5) code = timed_mutex(api, name);
#endif
    api->exit(code);
}
