typedef unsigned char byte;
typedef unsigned int u32;

struct api {
    void (*exit)(int);
    u32 (*random)(void *, unsigned long);
};

static int exercise(const struct api *api)
{
    const u32 invalid = 0x817c0016u;
    volatile byte data[67];
    for (int i = 0; i < 67; ++i) data[i] = 0xa5;
    void *dst = (void *)&data[1];
    if (api->random(0, 0)) return 40;
    if (api->random(0, 1) != invalid) return 41;
    if (api->random(dst, 65) != invalid) return 42;
    for (int i = 0; i < 67; ++i)
        if (data[i] != 0xa5) return 43;
    if (api->random(dst, 1)) return 45;
    for (int i = 2; i < 67; ++i)
        if (data[i] != 0xa5) return 46;
    if (data[0] != 0xa5) return 46;
    data[1] = 0xa5;
    if (api->random(dst, 64)) return 44;
    if (data[0] != 0xa5 || data[65] != 0xa5 || data[66] != 0xa5) return 47;
    for (int i = 1; i <= 64; ++i)
        if (data[i] != 0xa5) return 37;
    return 48;
}

void random_main(unsigned long argc, const struct api *api, void *text)
{
    if (argc == 1) api->exit(exercise(api));
    if (argc == 2) {
        if (api->random(text, 0)) api->exit(49);
        api->random(text, 1);
        api->exit(50);
    }
    api->exit(90);
}
