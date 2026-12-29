typedef unsigned long usize;
typedef unsigned int u32;

struct api {
    u32 (*mkdir)(const char *, int);
    u32 (*rename)(const char *, const char *);
    u32 (*unlink)(const char *);
    int (*posix_unlink)(const char *);
    int *(*errno_slot)(void);
    void (*exit)(int);
};

enum { slots = 64, denied = 13, exists = 17, missing = 2, loop = 62 };
#define SCE(n) (0x80020000u + (n))

static int create_and_move(const struct api *api, const char *paths)
{
    const char *dir = paths, *source = paths + slots, *target = paths + 2 * slots;
    if (api->mkdir(dir, 0777)) return 40;
    if (api->mkdir(dir, 0777) != SCE(exists)) return 41;
    if (api->rename(source, target) || api->rename(source, target) != SCE(missing)) return 42;
    return 37;
}

static int remove_both(const struct api *api, const char *paths)
{
    const char *first = paths + 3 * slots, *second = paths + 4 * slots;
    if (api->unlink(first) || api->posix_unlink(second)) return 45;
    if (api->unlink(first) != SCE(missing)) return 46;
    int *error = api->errno_slot();
    *error = 0;
    if (api->posix_unlink(second) != -1 || *error != missing) return 47;
    return 37;
}

static int confinement(const struct api *api, const char *paths)
{
    const char *parent = paths + 5 * slots, *linked = paths + 6 * slots;
    const char *parent_dir = paths + 7 * slots, *linked_dir = paths + 8 * slots;
    if (api->unlink(parent) != SCE(denied) || api->unlink(linked) != SCE(loop)) return 50;
    if (api->mkdir(parent_dir, 0777) != SCE(denied) || api->mkdir(linked_dir, 0777) != SCE(denied)) return 51;
    int *error = api->errno_slot();
    *error = 0;
    if (api->posix_unlink(linked) != -1 || *error != loop) return 52;
    const char *source = paths + 9 * slots;
    if (api->rename(source, parent) != SCE(denied) || api->rename(source, linked) != SCE(loop)) return 53;
    return 37;
}

void writable_main(usize argc, const struct api *api, const char *paths)
{
    if (argc == 1) api->exit(create_and_move(api, paths));
    if (argc == 2) api->exit(remove_both(api, paths));
    if (argc == 3) api->exit(confinement(api, paths));
    api->exit(90);
}
