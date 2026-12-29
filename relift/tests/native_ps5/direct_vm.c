typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char byte;

struct api {
    u64 (*pool)(void);
    int (*allocate)(u64, u64, u64, u64, int, u64 *);
    int (*allocate_main)(u64, u64, int, u64 *);
    int (*reserve)(void **, u64, int, u64);
    int (*map)(void **, u64, int, int, u64, u64);
    int (*map2)(void *, u64, int, int, int, u64, u64);
    u32 (*mtype)(void *, u64, int, int);
    int (*release)(u64, u64);
    int (*unmap)(void *, u64);
    int (*flex)(void **, u64, int, int);
    long (*write)(int, const char *, u64);
    void (*exit)(int);
};

enum { page = 0x4000, fixed = 0x10, cached_shared = 12 };

static int lifecycle(const struct api *api)
{
    const u64 size = 2 * page;
    const u64 pool = api->pool();
    if (pool != (12288ul << 20)) return 45;
    u64 offset = ~0ul, second = ~0ul;
    if (api->allocate(pool - size, pool, size, page, cached_shared, &offset) || offset != pool - size) return 46;
    if (api->allocate_main(size, page, cached_shared, &second) || second >= offset || second % page) return 47;
    void *first = 0, *alias = 0, *other = 0;
    if (api->reserve(&first, size, 0, page) || !first || (u64)first % page) return 48;
    void *reserved = first;
    if (api->map(&first, size, 3, fixed, offset, page) || first != reserved) return 49;
    if (api->map(&alias, size, 3, 0, offset, page) || alias == first || !alias) return 50;
    if (api->map(&other, size, 3, 0, second, page) || !other || other == first || other == alias) return 51;
    volatile byte *a = first, *b = alias, *c = other;
    a[page + 5] = 0x43;
    c[page + 5] = 0x71;
    if (b[page + 5] != 0x43) return 52;
    b[page + 5] = 0x92;
    if (a[page + 5] != 0x92 || c[page + 5] != 0x71) return 53;
    if (api->unmap(first, size) || api->unmap(alias, size) || api->unmap(other, size)) return 54;
    if (api->release(offset, size) || api->release(second, size)) return 55;
    return 37;
}

static int type_changes(const struct api *api)
{
    void *view = 0;
    if (api->flex(&view, page, 3, 0) || !view) return 60;
    volatile byte *p = view;
    p[7] = 0x57;
    if (api->mtype(view, page, 0, 1) != 0x8002002du) return 61;
    p[7] ^= 1;
    if (p[7] != 0x56 || api->unmap(view, page)) return 62;
    if (api->mtype(view, page, 0, 1)) return 63;
    return 37;
}

void direct_main(u64 argc, const struct api *api, const char *marker)
{
    if (argc == 1) api->exit(lifecycle(api));
    if (argc == 2) api->exit(type_changes(api));
    if (argc == 3) {
        void *view = 0;
        u64 offset = 0;
        const u64 size = 4 * page;
        if (api->allocate_main(size, size, cached_shared, &offset)) api->exit(71);
        if (api->reserve(&view, size, 0, size) || !view || (u64)view % size) api->exit(74);
        if (api->write(1, marker, 6) != 6) api->exit(72);
        api->map2(view, size, cached_shared, 0x30, fixed, offset, size);
        api->exit(73);
    }
    api->exit(90);
}
