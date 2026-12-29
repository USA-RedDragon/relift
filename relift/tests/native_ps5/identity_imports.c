typedef unsigned long u64;
typedef unsigned int u32;

struct api {
    u64 (*self)(void);
    int (*equal)(u64, u64);
    int (*join)(u64, void **);
    int (*detach)(u64);
    int (*sce_detach)(u64);
    int (*getname)(u64, char *);
    int (*create)(u64 *, void *, void *(*)(void *), void *, const char *);
    int (*init)(u64 *, const u64 *);
    int (*lock)(u64 *);
    int (*unlock)(u64 *);
    int (*destroy)(u64 *);
    int (*yield)(void);
    long (*write)(int, const char *, u64);
    void (*exit)(int);
#ifdef PS5
    void (*exit_thread)(void *);
    int (*sce_equal)(u64, u64);
    u32 (*thread_id)(void);
#endif
};

struct worker {
    const struct api *api;
    u64 gate, handle;
    unsigned done;
    u32 id;
    unsigned how;
};

enum { no_thread = 3, invalid = 22, deadlock = 11 };
#define SCE(n) (0x80020000u + (n))

static void *run_worker(void *arg)
{
    struct worker *w = arg;
    if (w->api->lock(&w->gate)) return (void *)1;
    w->handle = w->api->self();
#ifdef PS5
    w->id = w->api->thread_id();
#endif
    if (w->api->unlock(&w->gate)) return (void *)2;
#ifdef PS5
    if (w->how == 3) {
        __atomic_store_n(&w->done, 1, __ATOMIC_RELEASE);
        w->api->exit_thread((void *)0x8246);
        return (void *)3;
    }
#endif
    __atomic_store_n(&w->done, 1, __ATOMIC_RELEASE);
    return (void *)0x1357;
}

static int joined(const struct api *api, const char *name, unsigned how)
{
    struct worker w;
    w.api = api;
    w.gate = w.handle = w.done = w.id = 0;
    w.how = how;
    const u64 self = api->self();
    if (!self || !api->equal(self, self) || api->equal(self, self + 1)) return 40;
    void *returned = (void *)9;
    if (api->join(self, &returned) != deadlock || returned != (void *)9) return 41;
    if (api->init(&w.gate, 0) || api->lock(&w.gate)) return 42;
    u64 handle = 0;
    if (api->create(&handle, 0, run_worker, &w, name) || !handle || api->equal(self, handle)) return 43;
    char actual[16];
    actual[9] = '!';
    if (api->getname(handle, actual)) return 44;
    for (unsigned i = 0; i <= 8; ++i)
        if (actual[i] != name[i]) return 45;
    if (actual[9] != '!') return 46;
#ifdef PS5
    const u32 main_id = api->thread_id();
    if (!main_id || !api->sce_equal(handle, handle) || api->sce_equal(self, handle)) return 47;
#endif
    if (api->unlock(&w.gate) || api->join(handle, &returned)) return 48;
    if (returned != (how == 3 ? (void *)0x8246 : (void *)0x1357) || !w.done || !api->equal(w.handle, handle)) return 49;
#ifdef PS5
    if (!w.id || w.id == main_id || api->thread_id() != main_id) return 50;
#endif
    if (api->getname(handle, actual) != (int)SCE(no_thread) || api->join(handle, &returned) != no_thread) return 51;
    if (api->destroy(&w.gate)) return 52;
    return 37;
}

static int detached(const struct api *api, const char *name)
{
    for (unsigned alias = 0; alias < 2; ++alias) {
        struct worker w;
        w.api = api;
        w.gate = w.handle = w.done = w.id = w.how = 0;
        u64 handle;
        if (api->init(&w.gate, 0) || api->lock(&w.gate) || api->create(&handle, 0, run_worker, &w, name)) return 60;
        if (alias ? api->sce_detach(handle) : api->detach(handle)) return 61;
        if (api->detach(handle) != invalid || api->sce_detach(handle) != (int)SCE(invalid)) return 62;
        void *result = (void *)8;
        if (api->join(handle, &result) != invalid || result != (void *)8) return 63;
        if (api->unlock(&w.gate)) return 64;
        unsigned attempt = 0;
        while (!__atomic_load_n(&w.done, __ATOMIC_ACQUIRE)) {
            if (++attempt == 50000) return 65;
            if (api->yield()) return 66;
        }
        if (!api->equal(handle, w.handle) || api->destroy(&w.gate)) return 67;
    }
    if (api->detach(0) != no_thread || api->sce_detach(0) != (int)SCE(invalid)) return 68;
    return 37;
}

void identity_main(u64 argc, const struct api *api, const char *labels)
{
    int status = 90;
    if (argc == 1) status = joined(api, labels, 0);
    if (argc == 2) status = detached(api, labels);
#ifdef PS5
    if (argc == 3) {
        if (api->write(1, labels, 8) != 8) api->exit(91);
        api->exit_thread((void *)0x2468);
        status = 92;
    }
    if (argc == 4) status = joined(api, labels, 3);
#endif
    api->exit(status);
}
