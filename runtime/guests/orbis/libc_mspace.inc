typedef struct mspace_block {
    uint64_t start, charge, requested;
    struct mspace_block *next;
} mspace_block;

typedef struct mspace_pool {
    uint64_t base, end, live, peak;
    mspace_block *blocks;
    pthread_mutex_t lock;
    struct mspace_pool *next;
} mspace_pool;

static pthread_mutex_t pools_lock = PTHREAD_MUTEX_INITIALIZER;
static mspace_pool *pools;

static _Noreturn void mspace_stop(const char *name, const char *reason)
{
    rl_orbis_stop("orbis-mspace", "%s: %s", name, reason);
}

static void mspace_drop(mspace_pool **link)
{
    mspace_pool *pool = *link;
    pthread_mutex_lock(&pool->lock);
    *link = pool->next;
    while (pool->blocks) {
        mspace_block *block = pool->blocks;
        pool->blocks = block->next;
        free(block);
    }
    pthread_mutex_unlock(&pool->lock);
    pthread_mutex_destroy(&pool->lock);
    free(pool);
}

void rl_orbis_mspace_reset(void)
{
    pthread_mutex_lock(&pools_lock);
    while (pools)
        mspace_drop(&pools);
    pthread_mutex_unlock(&pools_lock);
}

uint64_t h_sceLibcMspaceCreate(rl_orbis_call *k)
{
    const char *name = "sceLibcMspaceCreate";
    uint64_t base = k->a[1], size = k->a[2];
    if ((uint32_t)k->a[3])
        mspace_stop(name, "unsupported flags: nonzero");
    if (!base || (base & 15))
        mspace_stop(name, "missing or misaligned storage");
    if (size <= 0x580 || (size & 15))
        mspace_stop(name, "undersized or unaligned capacity");
    if (size > SIZE_MAX || size > UINT64_MAX - base || !rl_orbis_guest_accessible(base, (size_t)size, RL_VM_RW))
        mspace_stop(name, "inaccessible storage range");
    pthread_mutex_lock(&pools_lock);
    for (mspace_pool *p = pools; p; p = p->next) {
        if (p->base < base + size && base < p->end) {
            pthread_mutex_unlock(&pools_lock);
            mspace_stop(name, "overlapping pool");
        }
    }
    mspace_pool *p = calloc(1, sizeof *p);
    if (!p || pthread_mutex_init(&p->lock, NULL)) {
        free(p);
        pthread_mutex_unlock(&pools_lock);
        mspace_stop(name, "host bookkeeping unavailable");
    }
    p->base = base;
    p->end = base + size;
    p->next = pools;
    pools = p;
    pthread_mutex_unlock(&pools_lock);
    return base;
}

uint64_t h_sceLibcMspaceDestroy(rl_orbis_call *k)
{
    pthread_mutex_lock(&pools_lock);
    mspace_pool **link = &pools;
    while (*link && (*link)->base != k->a[0])
        link = &(*link)->next;
    if (!*link) {
        pthread_mutex_unlock(&pools_lock);
        mspace_stop("sceLibcMspaceDestroy", "unknown pool");
    }
    mspace_drop(link);
    pthread_mutex_unlock(&pools_lock);
    return 0;
}

static mspace_pool *mspace_take(uint64_t base, const char *name)
{
    pthread_mutex_lock(&pools_lock);
    mspace_pool *p = pools;
    while (p && p->base != base)
        p = p->next;
    if (p)
        pthread_mutex_lock(&p->lock);
    pthread_mutex_unlock(&pools_lock);
    if (!p)
        mspace_stop(name, "unknown pool");
    if (!rl_orbis_guest_accessible(base, (size_t)(p->end - base), RL_VM_RW)) {
        pthread_mutex_unlock(&p->lock);
        mspace_stop(name, "inaccessible storage range");
    }
    return p;
}

static mspace_block **mspace_find(mspace_pool *pool, uint64_t pointer, const char *name)
{
    mspace_block **link = &pool->blocks;
    while (*link && (*link)->start < pointer)
        link = &(*link)->next;
    if (!*link || (*link)->start != pointer) {
        pthread_mutex_unlock(&pool->lock);
        mspace_stop(name, "foreign or freed pointer");
    }
    return link;
}

static void mspace_release(mspace_pool *pool, mspace_block **link)
{
    mspace_block *block = *link;
    *link = block->next;
    pool->live -= block->charge;
    free(block);
}

static uint64_t mspace_charge(uint64_t size)
{
    return size ? (size + 31) & ~UINT64_C(31) : 32;
}

static uint64_t mspace_place(mspace_pool *pool, uint64_t size, const char *name)
{
    uint64_t charge = mspace_charge(size);
    if (!charge)
        return 0;
    uint64_t start = (pool->base + 64 + 31) & ~UINT64_C(31);
    uint64_t best = UINT64_MAX, address = 0;
    mspace_block **place = NULL;
    for (mspace_block **link = &pool->blocks; ; link = &(*link)->next) {
        uint64_t gap = (*link ? (*link)->start : pool->end) - start;
        if (gap >= charge && gap < best) {
            place = link;
            address = start;
            best = gap;
        }
        if (!*link || best == charge)
            break;
        start = (*link)->start + (*link)->charge;
    }
    if (!place)
        return 0;
    mspace_block *block = malloc(sizeof *block);
    if (!block) {
        pthread_mutex_unlock(&pool->lock);
        mspace_stop(name, "host bookkeeping unavailable");
    }
    *block = (mspace_block){ address, charge, size, *place };
    *place = block;
    pool->live += charge;
    if (pool->peak < pool->live)
        pool->peak = pool->live;
    return address;
}

uint64_t h_sceLibcMspaceMalloc(rl_orbis_call *k)
{
    const char *name = "sceLibcMspaceMalloc";
    mspace_pool *p = mspace_take(k->a[0], name);
    uint64_t result = mspace_place(p, k->a[1], name);
    pthread_mutex_unlock(&p->lock);
    return result;
}

uint64_t h_sceLibcMspaceFree(rl_orbis_call *k)
{
    if (!k->a[1])
        return 0;
    const char *name = "sceLibcMspaceFree";
    mspace_pool *p = mspace_take(k->a[0], name);
    mspace_release(p, mspace_find(p, k->a[1], name));
    pthread_mutex_unlock(&p->lock);
    return 0;
}

uint64_t h_sceLibcMspaceRealloc(rl_orbis_call *k)
{
    const char *name = "sceLibcMspaceRealloc";
    uint64_t pointer = k->a[1], size = k->a[2], charge = mspace_charge(size);
    if (pointer && !size)
        mspace_stop(name, "zero-size realloc");
    mspace_pool *p = mspace_take(k->a[0], name);
    mspace_block *old = pointer ? *mspace_find(p, pointer, name) : NULL;
    if (old && charge && charge <= (old->next ? old->next->start : p->end) - pointer) {
        p->live = p->live - old->charge + charge;
        if (p->peak < p->live)
            p->peak = p->live;
        old->charge = charge;
        old->requested = size;
        pthread_mutex_unlock(&p->lock);
        return pointer;
    }
    uint64_t result = mspace_place(p, size, name);
    if (result && old) {
        uint8_t buffer[1024];
        for (uint64_t pos = 0; pos < old->requested;) {
            uint64_t left = old->requested - pos;
            size_t n = left < sizeof buffer ? (size_t)left : sizeof buffer;
            if (!rl_orbis_read(pointer + pos, buffer, n) || !rl_orbis_write(result + pos, buffer, n)) {
                mspace_release(p, mspace_find(p, result, name));
                pthread_mutex_unlock(&p->lock);
                mspace_stop(name, "inaccessible block during resize");
            }
            pos += n;
        }
        mspace_release(p, mspace_find(p, pointer, name));
    }
    pthread_mutex_unlock(&p->lock);
    return result;
}
