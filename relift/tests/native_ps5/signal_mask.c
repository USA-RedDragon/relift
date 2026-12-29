typedef unsigned int u32;
typedef int (*mask_fn)(int, const u32 *, u32 *);

struct api {
    mask_fn mask;
    int *(*error)(void);
    void (*exit)(int);
#ifdef PS5
    mask_fn alias;
#endif
};

static int equal(const u32 *a, const u32 *b)
{
    for (int i = 0; i < 4; ++i)
        if (a[i] != b[i]) return 0;
    return 1;
}

static void write_set(volatile u32 *set, u32 first, u32 last)
{
    set[0] = first;
    set[1] = 0;
    set[2] = 0;
    set[3] = last;
}

static int exercise(mask_fn mask, int *error)
{
    enum { block = 1, unblock = 2, replace = 3, invalid = 9, einval = 22 };
    u32 empty[4], first[4], second[4], union_mask[4], request[4], old[5];
    write_set(empty, 0, 0);
    write_set(first, 1u << 9, 0);
    write_set(second, 1u << 11, 0x10);
    write_set(union_mask, (1u << 9) | (1u << 11), 0x10);
    write_set(request, (1u << 11) | (1u << 8) | (1u << 16), 0x10);
    write_set(old, ~0u, ~0u);
    old[4] = 0x51c0ffee;
    if (mask(invalid, 0, old) || !equal(old, empty)) return 40;
    if (mask(replace, first, old) || !equal(old, empty)) return 41;
    if (mask(block, request, old) || !equal(old, first)) return 42;
    if (mask(unblock, first, old)) return 47;
    if (old[0] != union_mask[0]) return 43;
    if (!equal(old, union_mask)) return 48;
    *error = 0;
    if (mask(invalid, first, old) != -1 || *error != einval || !equal(old, union_mask)) return 44;
    if (mask(replace, empty, old) || !equal(old, second)) return 45;
    if (mask(invalid, 0, old) || !equal(old, empty) || old[4] != 0x51c0ffee) return 46;
    return 37;
}

void signal_mask_main(unsigned long argc, const struct api *api)
{
    if (argc == 1) api->exit(exercise(api->mask, api->error()));
#ifdef PS5
    if (argc == 2) api->exit(100 + exercise(api->alias, api->error()));
#endif
    api->exit(90);
}
