typedef unsigned int u32;
typedef unsigned long usize;

struct api {
    void (*exit)(int);
    u32 (*init)(const u32 *);
    u32 (*initial)(u32 *);
    u32 (*list)(u32 *);
    u32 (*name)(u32, char *, usize);
};

static int local_login(const struct api *api)
{
    u32 one[2];
    u32 ids[5];
    char name[19];
    volatile u32 *words = ids;
    volatile char *bytes = name;
    words[0] = 0xa5a5a5a5u;
    words[1] = 0xa5a5a5a5u;
    words[2] = 0xa5a5a5a5u;
    words[3] = 0xa5a5a5a5u;
    words[4] = 0xa5a5a5a5u;
    volatile u32 *initial = one;
    initial[0] = 0xa5a5a5a5u;
    initial[1] = 0xa5a5a5a5u;
    for (usize i = 0; i < 19; ++i) bytes[i] = 'X';
    if (api->init(0) || api->init(0) != 0x80960003u) return 40;
    if (api->initial(one) || one[0] != 1 || one[1] != 0xa5a5a5a5u) return 41;
    if (api->list(ids) || ids[0] != one[0] || ids[4] != 0xa5a5a5a5u) return 42;
    if (ids[1] != ~0u || ids[2] != ~0u || ids[3] != ~0u) return 43;
    if (api->name(one[0], name + 1, 17) || name[0] != 'X' || name[18] != 'X') return 44;
    if (name[1] != 'U' || name[2] != 's' || name[3] != 'e' || name[4] != 'r' || name[5] != '1') return 45;
    for (usize i = 6; i < 18; ++i) if (name[i]) return 46;
    return 37;
}

static int invalid_arguments(const struct api *api)
{
    u32 id = 0xa5a5a5a5u;
    const u32 priority = 0;
    char output[17];
    volatile char *bytes = output;
    for (usize i = 0; i < sizeof output; ++i) bytes[i] = 'X';
    if (api->init(&priority) != 0x80960005u) return 51;
    if (api->initial(&id) != 0x80960002u || id != 0xa5a5a5a5u) return 52;
    if (api->init(0)) return 53;
    if (api->name(~0u, output, sizeof output) != 0x80960009u) return 54;
    for (usize i = 0; i < sizeof output; ++i) if (output[i] != 'X') return 55;
    if (api->name(1, output, 0) != 0x8096000au) return 56;
    for (usize i = 0; i < sizeof output; ++i) if (output[i] != 'X') return 57;
    return 38;
}

void user_service_main(usize argc, const struct api *api)
{
    if (argc == 1) api->exit(local_login(api));
    if (argc == 2) api->exit(invalid_arguments(api));
    if (argc == 3) {
        char output[16];
        if (api->init(0)) api->exit(61);
        api->name(1, output, sizeof output);
        api->exit(62);
    }
    api->exit(90);
}
