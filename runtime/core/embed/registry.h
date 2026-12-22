/* Opaque tokens are never dereferenced or reused. A lookup racing close
 * cannot consult freed storage. Thread IDs, unlike pthread_t, don't recycle
 * after a missed detach. No TLS destructor can outlive this product. */
enum { MAX_DEPTH = 16 };
/* Each template has a trailing sentinel. Leave room for host services'
 * per-thread words and keep the same alignment as the image end. */
#define TLS_STRIDE ((sizeof tls_template - 1 + 16 + SPACE - 1) & ~(uint64_t)(SPACE - 1))
typedef struct embed_owner {
    embed_image image;
    embed_callback callbacks[GATES + 1];
    struct embed_owner *next;
    INSTANCE *handle;
    uintptr_t attached[MAX_THREADS];
    unsigned char fresh[MAX_THREADS];
    unsigned slot, depth;
} embed_owner;

#ifdef _WIN32
static SRWLOCK registry = SRWLOCK_INIT;
static void registry_lock(void) { AcquireSRWLockExclusive(&registry); }
static void registry_unlock(void) { ReleaseSRWLockExclusive(&registry); }
#else
static pthread_mutex_t registry = PTHREAD_MUTEX_INITIALIZER;
static void registry_lock(void) { pthread_mutex_lock(&registry); }
static void registry_unlock(void) { pthread_mutex_unlock(&registry); }
#endif
static embed_owner *live;
static uintptr_t serial, thread_serial;
static _Thread_local uintptr_t self;

static int publish(embed_owner *a, INSTANCE **out)
{
    registry_lock();
    if (serial == UINTPTR_MAX) {
        registry_unlock();
        return RESOURCE;
    }
    a->next = live;
    live = a;
    *out = a->handle = (INSTANCE *)++serial;
    registry_unlock();
    return SUCCESS;
}

/* Called with registry held, or during private initialization. */
static int attach(embed_owner *a)
{
    if (!self) {
        if (thread_serial == UINTPTR_MAX)
            return RESOURCE;
        self = ++thread_serial;
    }
    unsigned slot = MAX_THREADS;
    for (unsigned i = 0; i < MAX_THREADS; ++i) {
        if (a->attached[i] == self) {
            a->slot = i;
            return SUCCESS;
        }
        if (a->attached[i] == 0)
            slot = i;
    }
    if (slot == MAX_THREADS)
        return RESOURCE;
    a->slot = slot;
    a->attached[slot] = self;
    a->fresh[slot] = 1;
#ifdef EMBED_WIN64
    memset(a->image.tls_values[slot], 0, sizeof a->image.tls_values[slot]);
    memset(a->image.fls_values[slot], 0, sizeof a->image.fls_values[slot]);
#endif
    uint64_t tp = a->image.end + TLS_STRIDE * slot;
    memcpy(a->image.mem + tp, tls_template, sizeof tls_template - 1);
#ifdef EMBED_SYSV
    rl_st64(a->image.mem, tp + TLS_STRIDE - 16, 0);
    rl_st32(a->image.mem, tp + TLS_STRIDE - 4, 0);
#endif
    for (const uint32_t *o = tp_relative; *o != UINT32_MAX; ++o)
        rl_st64(a->image.mem, tp + *o, rl_ld64(a->image.mem, tp + *o) + tp);
    return SUCCESS;
}

enum operation { CALL, DRAIN, UNBIND };

static int acquire_locked(INSTANCE *handle, embed_owner **out, enum operation op)
{
    embed_owner **link = &live;
    while (*link && (*link)->handle != handle)
        link = &(*link)->next;
    embed_owner *a = *link;
    int rc = SUCCESS;
    if (!a)
        rc = ARGUMENT;
#ifdef EMBED_VULKAN
    else if (op == DRAIN && (a->depth || vk_busy(&a->image)))
        rc = BUSY;
#endif
    else if (op == UNBIND) {
        if (a->depth && a->attached[a->slot] == self)
            rc = BUSY;
        else
            for (unsigned i = 0; i < MAX_THREADS; ++i)
                if (a->attached[i] == self)
                    a->attached[i] = 0;
    } else if (a->depth && (op == DRAIN || a->attached[a->slot] != self))
        rc = BUSY;
    else if (a->depth == MAX_DEPTH)
        rc = RESOURCE;
    else {
        if (op == DRAIN)
            for (unsigned i = 0; i < MAX_THREADS; ++i)
                if (a->attached[i] && a->attached[i] != self)
                    rc = BUSY;
        if (!rc)
            rc = attach(a);
        if (!rc) {
            if (op == DRAIN)
                *link = a->next;
            else
                ++a->depth;
        }
    }
    *out = a;
    return rc;
}

static int acquire(INSTANCE *handle, embed_owner **out, enum operation op)
{
    registry_lock();
    int rc = acquire_locked(handle, out, op);
    registry_unlock();
    return rc;
}

static void leave(embed_owner *a)
{
    registry_lock();
    --a->depth;
    registry_unlock();
}

static void release_image(embed_owner *a)
{
#ifdef EMBED_VULKAN
    vk_close(&a->image);
#endif
#ifdef EMBED_SYSV
    while (a->image.env) {
        struct sysv_var *v = a->image.env;
        a->image.env = v->next;
        free(v);
    }
    while (a->image.exits)
        sysv_pop(&a->image.exits);
#endif
#ifdef EMBED_WIN64
    win_files_close(&a->image);
    for (unsigned i = 0; i < COUNT(a->image.heaps); ++i) {
        struct win_block *b = a->image.heaps[i].blocks;
        while (b) {
            struct win_block *next = b->next;
            free(b);
            b = next;
        }
    }
#endif
#if EMBED_HEAP
    heap_dispose(&a->image);
#endif
    free(a->image.table);
    free(a->image.mem);
    free(a);
}