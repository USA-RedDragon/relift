typedef unsigned long word;
typedef unsigned char byte;

enum { capacity = 0x80000, guard = 0x4000, map_size = capacity + 2 * guard, slots = 48 };

struct imports {
    int (*map)(byte **, word, int, int);
    int (*unmap)(byte *, word);
    int (*thread_create)(word *, void *, void *(*)(void *), void *, const char *);
    int (*thread_join)(word, void **);
    int (*yield)(void);
    void (*exit)(int);
    long (*write)(int, const void *, word);
    void *(*create)(const char *, void *, word, unsigned);
    int (*destroy)(void *);
    byte *(*malloc)(void *, word);
    void (*free)(void *, void *);
    byte *(*realloc)(void *, void *, word);
};

struct pool {
    byte *mapping;
    byte *base;
    void *handle;
};

struct block {
    byte *ptr;
    word size;
    byte tag;
};

struct work {
    const struct imports *api;
    struct pool *pool;
    unsigned *ready;
    unsigned self;
};

static byte pattern(word i, byte tag)
{
    return (byte)(tag ^ (i * 29) ^ (i >> 8));
}

static void fill(struct block b)
{
    volatile byte *p = b.ptr;
    for (word i = 0; i < b.size; ++i)
        p[i] = pattern(i, b.tag);
}

static int intact(struct block b)
{
    const volatile byte *p = b.ptr;
    for (word i = 0; i < b.size; ++i)
        if (p[i] != pattern(i, b.tag))
            return 0;
    return 1;
}

static int valid(const struct pool *pool, struct block b)
{
    word p = (word)b.ptr, base = (word)pool->base;
    return p >= base && p - base < capacity && !(p & 31) && b.size <= capacity - (p - base);
}

static int overlap(struct block a, struct block b)
{
    word p = (word)a.ptr, q = (word)b.ptr;
    return p < q + b.size && q < p + a.size;
}

static int open_pool(const struct imports *api, struct pool *pool, const char *name)
{
    pool->mapping = 0;
    if (api->map(&pool->mapping, map_size, 3, 0) || !pool->mapping)
        return 40;
    pool->base = pool->mapping + guard;
    fill((struct block){pool->mapping, guard, 0x61});
    fill((struct block){pool->base + capacity, guard, 0xb2});
    pool->handle = api->create(name, pool->base, capacity, 0);
    return pool->handle ? 0 : 41;
}

static int guards_intact(const struct pool *pool)
{
    return intact((struct block){pool->mapping, guard, 0x61}) &&
           intact((struct block){pool->base + capacity, guard, 0xb2});
}

static int add_block(const struct work *w, struct block *blocks, unsigned count, struct block b)
{
    if (!valid(w->pool, b))
        return 0;
    for (unsigned j = 0; j < count; ++j)
        if (blocks[j].ptr && overlap(blocks[j], b))
            return 0;
    blocks[count] = b;
    fill(b);
    return 1;
}

static int release(const struct work *w, struct block *b)
{
    if (!intact(*b))
        return 0;
    w->api->free(w->pool->handle, b->ptr);
    b->ptr = 0;
    return 1;
}

static int mixed(const struct work *w)
{
    struct block blocks[slots];
    const struct imports *api = w->api;
    void *pool = w->pool->handle;
    for (unsigned i = 0; i < slots; ++i) {
        if (i > 2 && i % 3 == 0 && !release(w, &blocks[i / 3]))
            return 51;
        word size = 1 + (i * 941 % 0x1900);
        struct block b = {api->malloc(pool, size), size, (byte)(i + 53 * w->self)};
        if (!add_block(w, blocks, i, b))
            return 52;
        if (i == 0) {
            __atomic_store_n(w->ready + w->self, 1, __ATOMIC_RELEASE);
            while (!__atomic_load_n(w->ready + (1 - w->self), __ATOMIC_ACQUIRE))
                api->yield();
        }
    }
    for (unsigned i = slots; i-- > 0;)
        if (blocks[i].ptr && !release(w, &blocks[i]))
            return 53;
    return 0;
}

void *mspace_worker(void *arg)
{
    struct work *w = arg;
    int result = mixed(w);
    __atomic_store_n(w->ready + w->self, 1, __ATOMIC_RELEASE);
    return (void *)(word)result;
}

static int reallocations(const struct work *w)
{
    const struct imports *api = w->api;
    void *pool = w->pool->handle;
    api->free(pool, 0);
    struct block zero = {api->malloc(pool, 0), 0, 0};
    if (!valid(w->pool, zero) || !release(w, &zero))
        return 60;
    struct block b = {api->realloc(pool, 0, 97), 97, 0x73};
    struct block neighbor = {api->malloc(pool, 141), 141, 0x3f};
    if (!valid(w->pool, b) || !valid(w->pool, neighbor) || overlap(b, neighbor))
        return 61;
    fill(b);
    fill(neighbor);
    b.ptr = api->realloc(pool, b.ptr, 0x5003);
    struct block grown = {b.ptr, 0x5003, b.tag};
    if (!valid(w->pool, grown) || overlap(grown, neighbor) || !intact(b))
        return 62;
    fill(grown);
    b.ptr = api->realloc(pool, grown.ptr, 71);
    b.size = 71;
    if (!valid(w->pool, b) || overlap(b, neighbor) || !intact(b))
        return 63;
    if (api->realloc(pool, b.ptr, capacity + 1) || !release(w, &b) || !release(w, &neighbor))
        return 64;
    return 0;
}

static int exhaust(const struct work *w)
{
    struct block blocks[slots];
    void *pool = w->pool->handle;
    unsigned used = 0;
    for (; used < slots; ++used) {
        struct block b = {w->api->malloc(pool, 0x4101), 0x4101, (byte)(0x40 + used)};
        if (!b.ptr)
            break;
        if (!add_block(w, blocks, used, b))
            return 70;
    }
    if (used < 2 || used == slots)
        return 71;
    while (used)
        if (!release(w, &blocks[--used]))
            return 72;
    struct block large = {w->api->malloc(pool, 0x78000), 0x78000, 0x68};
    if (!valid(w->pool, large))
        return 73;
    fill(large);
    return release(w, &large) ? 0 : 74;
}

static int exercise(word argc, const struct imports *api, const char *name, void *(*worker)(void *))
{
    struct pool first, second;
    int rc = open_pool(api, &first, name);
    if (rc)
        return rc;
    if (argc > 1) {
        struct block b = {api->malloc(first.handle, 65), 65, 0xe2};
        if (!valid(&first, b))
            return 42;
        fill(b);
        if (!intact(b) || api->write(1, name, 5) != 5)
            return 43;
        if (argc == 2)
            api->free(first.handle, first.mapping);
        else if (argc == 3) {
            api->free(first.handle, b.ptr);
            api->free(first.handle, b.ptr);
        } else
            (void)api->realloc(first.handle, b.ptr, 0);
        return 44;
    }
    rc = open_pool(api, &second, name);
    if (rc)
        return rc;
    unsigned ready[2] = {0, 0};
    struct work one = {api, &first, ready, 0};
    struct work two = {api, &second, ready, 1};
    word thread;
    if (api->thread_create(&thread, 0, worker, &two, 0))
        return 47;
    rc = (int)(word)mspace_worker(&one);
    void *thread_result = 0;
    if (api->thread_join(thread, &thread_result))
        return 48;
    if (rc)
        return rc;
    if (thread_result)
        return (int)(word)thread_result;
    rc = reallocations(&one);
    if (!rc)
        rc = exhaust(&one);
    if (rc)
        return rc;
    if (api->destroy(second.handle) || api->destroy(first.handle))
        return 81;
    if (!guards_intact(&first) || !guards_intact(&second))
        return 82;
    first.handle = api->create(name, first.base, capacity, 0);
    if (!first.handle)
        return 83;
    rc = exhaust(&one);
    if (rc)
        return rc;
    if (api->destroy(first.handle) || !guards_intact(&first))
        return 84;
    if (api->unmap(first.mapping, map_size) || api->unmap(second.mapping, map_size))
        return 85;
    return 37;
}

void mspace_main(word argc, const struct imports *api, const char *name, void *(*worker)(void *))
{
    api->exit(exercise(argc, api, name, worker));
}
