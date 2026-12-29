typedef unsigned long u64;
typedef unsigned int u32;
typedef int (*start_fn)(void *);
#define SCE(err) (0x80020000u + (err))

enum { perm = 1, busy = 16, inval = 22, deadlock = 11 };

struct state { u32 once, calls; char marker[8]; };

struct thread_api {
    u64 (*self)(void);
    int (*create)(u64 *, u64 *, start_fn, void *, const char *);
    int (*join)(u64, u64 *);
    int (*attr_init)(u64 *);
    int (*attr_destroy)(u64 *);
    int (*attr_get)(u64, u64 *);
    int (*attr_stack)(u64 *, u64);
    int (*attr_addr)(u64 *, u64 *);
    int (*attr_policy)(u64 *, int);
    int (*attr_get_policy)(u64 *, int *);
    int (*attr_inherit)(u64 *, int);
    int (*attr_get_inherit)(u64 *, int *);
    int (*attr_prio)(u64 *, int *);
    int (*attr_get_prio)(u64 *, int *);
    int (*attr_mask)(u64 *, u64);
    int (*attr_get_mask)(u64 *, u64 *);
    int (*set_prio)(u64, int);
    int (*get_prio)(u64, int *);
    int (*set_mask)(u64, u64);
    int (*get_mask)(u64, u64 *);
    int (*rdlock)(u64 *);
    int (*wrlock)(u64 *);
    int (*unlock)(u64 *);
    int (*key_create)(u32 *, void (*)(void *));
    int (*set_specific)(u32, u64);
    u64 (*get_specific)(u32);
    int (*once)(u32 *, void (*)(void));
    int (*posix_rdlock)(u64 *);
    int (*posix_wrlock)(u64 *);
    int (*posix_unlock)(u64 *);
    int (*attr_get_detach)(u64 *, int *);
    long (*write)(int, const char *, u64);
    void (*exit)(int);
#ifdef PS5
    int (*rw_init)(u64 *, const u64 *, const char *);
    int (*rw_destroy)(u64 *);
    int (*try_read)(u64 *);
    int (*try_write)(u64 *);
    int (*timed_read)(u64 *, u32);
    int (*timed_write)(u64 *, u32);
    int (*key_delete)(u32);
    int (*sce_key_create)(u32 *, void (*)(void *));
    int (*sce_set_specific)(u32, u64);
    u64 (*sce_get_specific)(u32);
    int (*sce_once)(u32 *, void (*)(void));
    int (*attr_guard)(u64 *, u64);
    int (*attr_get_stack)(u64 *, u64 *);
    int (*attr_detach)(u64 *, int);
    int (*get_sched)(u64, int *, int *);
    int (*set_sched)(u64, int, int *);
#endif
};

struct worker_args { const struct thread_api *api; u32 key; };

int thread_worker(void *opaque)
{
    const struct worker_args *w = opaque;
    const struct thread_api *api = w->api;
    int prio;
    u64 mask, self = api->self();
    if (!self || api->get_prio(self, &prio) || prio != 614 || api->get_mask(self, &mask) || mask != 5) return 5;
    if (api->get_specific(w->key) || api->set_specific(w->key, 0x7543) || api->get_specific(w->key) != 0x7543) return 6;
    return 63;
}

static int thread_attributes(const struct thread_api *api, start_fn start)
{
    u64 attr, tid, answer, mask;
    int v, prio = 614;
    u64 self = api->self();
    struct worker_args args;
    args.api = api;
    if (!self || api->set_prio(self, 622) || api->set_mask(self, 2)) return 40;
    if (api->get_prio(self, &v) || v != 622 || api->get_mask(self, &mask) || mask != 2) return 41;
    if ((u32)api->set_mask(self, 0) != SCE(inval) || (u32)api->set_prio(self, 255) != SCE(inval)) return 42;
    if (api->attr_init(&attr) || api->attr_stack(&attr, 0x20000) || api->attr_inherit(&attr, 0)) return 43;
    if (api->attr_policy(&attr, 3) || api->attr_prio(&attr, &prio) || api->attr_mask(&attr, 5)) return 44;
    if (api->attr_get_inherit(&attr, &v) || v || api->attr_get_policy(&attr, &v) || v != 3 || api->attr_get_prio(&attr, &v) || v != prio) return 45;
    if (api->attr_get_mask(&attr, &mask) || mask != 5) return 46;
    if (api->key_create(&args.key, 0) || api->get_specific(args.key) || api->set_specific(args.key, 0x1389)) return 47;
    if (api->create(&tid, &attr, start, &args, 0) || api->join(tid, &answer) || answer != 63) return 48;
    if (api->get_specific(args.key) != 0x1389 || api->attr_destroy(&attr)) return 49;
    return 37;
}

static int shared_rw_once(const struct thread_api *api, struct state *s, void (*once)(void))
{
    u64 lock = 0;
    if (api->rdlock(&lock) || api->posix_rdlock(&lock) || api->unlock(&lock) || api->posix_unlock(&lock)) return 50;
    if (api->wrlock(&lock) || api->unlock(&lock) || (u32)api->unlock(&lock) != SCE(perm)) return 51;
    if (api->posix_wrlock(&lock) || api->posix_unlock(&lock) || api->posix_unlock(&lock) != perm) return 54;
    if (api->once(&s->once, once) || api->once(&s->once, once) || s->calls != 1 || s->once != 2) return 52;
    if (api->once(&s->once, 0) != inval) return 53;
    return 37;
}

#ifdef PS5
static int ps5_thread(const struct thread_api *api, struct state *s, void (*once)(void))
{
    u64 rw = 0, attr, size;
    u32 key;
    int policy, prio = 619;
    if (api->rw_init(&rw, 0, 0) || api->timed_read(&rw, 0) || api->try_read(&rw)) return 60;
    if ((u32)api->try_write(&rw) != SCE(busy) || (u32)api->rw_destroy(&rw) != SCE(busy)) return 61;
    if (api->unlock(&rw) || api->unlock(&rw) || api->timed_write(&rw, 0)) return 62;
    if ((u32)api->timed_read(&rw, 0) != SCE(deadlock) || api->unlock(&rw) || api->try_write(&rw) || api->unlock(&rw) || api->rw_destroy(&rw)) return 63;
    if (api->sce_key_create(&key, 0) || api->sce_set_specific(key, 0x9182) || api->sce_get_specific(key) != 0x9182 || api->key_delete(key)) return 64;
    if ((u32)api->sce_set_specific(key, 0x9182) != SCE(inval) || api->sce_get_specific(key)) return 65;
    if (api->sce_once(&s->once, once) || api->sce_once(&s->once, once) || s->calls != 1 || s->once != 1) return 66;
    if (api->attr_init(&attr) || api->attr_stack(&attr, 0x28000) || api->attr_guard(&attr, 0x4000) || api->attr_detach(&attr, 1)) return 67;
    if (api->attr_get_stack(&attr, &size) || size != 0x28000 || api->attr_get_detach(&attr, &policy) || policy != 1 || api->attr_destroy(&attr)) return 68;
    u64 self = api->self();
    if (api->set_sched(self, 3, &prio) || api->get_sched(self, &policy, &prio) || policy != 3 || prio != 619) return 69;
    return 37;
}
#endif

void thread_main(u64 argc, const struct thread_api *api, struct state *s, start_fn worker, void (*once)(void))
{
    int rc = 90;
    if (argc == 1) rc = thread_attributes(api, worker);
    if (argc == 2) rc = shared_rw_once(api, s, once);
#ifdef PS5
    if (argc == 4) rc = ps5_thread(api, s, once);
#endif
    if (argc == 3) {
        u64 attr, tid, addr;
        if (api->attr_init(&attr) || api->attr_get(api->self(), &attr) || api->attr_addr(&attr, &addr) || !addr) api->exit(91);
        if (api->write(1, s->marker, 6) != 6) api->exit(92);
        api->create(&tid, &attr, worker, 0, 0);
        rc = 93;
    }
    api->exit(rc);
}
