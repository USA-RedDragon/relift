typedef unsigned int u32;

struct api {
    void (*exit)(int);
    u32 (*is_loaded)(u32);
    u32 (*load)(u32);
    u32 (*unload)(u32);
};

static int lifecycle(const struct api *api)
{
    const u32 png = 0x008c, preload = 0x0096, not_loaded = 0x805a1001u;
    if (api->is_loaded(png) != not_loaded || api->is_loaded(preload)) return 40;
    if (api->load(png) || api->is_loaded(png)) return 41;
    if (api->load(png)) return 42;
    if (api->unload(png)) return 43;
    if (api->is_loaded(png)) return 44;
    if (api->unload(png) || api->is_loaded(png) != not_loaded) return 45;
    if (api->unload(png) != not_loaded || api->is_loaded(preload)) return 46;
    return 37;
}

static int invalid_id(const struct api *api)
{
    const u32 id = 0x0008, invalid = 0x805a1000u;
    if (api->is_loaded(id) != invalid) return 51;
    if (api->load(id) != invalid) return 52;
    if (api->unload(id) != invalid) return 53;
    return 38;
}

void sysmodule_main(unsigned long argc, const struct api *api)
{
    if (argc == 1) api->exit(lifecycle(api));
    if (argc == 2) api->exit(invalid_id(api));
    if (argc == 3) {
        if (api->is_loaded(0x0085) != 0x805a1001u) api->exit(61);
        api->load(0x0085);
        api->exit(62);
    }
    api->exit(90);
}
