typedef unsigned long usize;
typedef unsigned char byte;

struct api {
    void *(*map)(void *, usize, int, int, int, long);
    int (*advise)(void *, usize, int);
    int (*unmap)(void *, usize);
    int *(*errno_slot)(void);
    int (*protect)(void *, usize, int);
    int (*flex)(void **, usize, int, int);
    int (*flex_unmap)(void *, usize);
    long (*write)(int, const char *, usize);
    void (*exit)(int);
};

enum { page = 0x4000, read = 1, rw = 3, private_anon = 0x1002, normal = 0, invalid = 22 };

static int mappings(const struct api *api, const char *label, int fault)
{
    volatile byte *mem = api->map(0, 2 * page, rw, private_anon, -1, 0);
    if ((usize)mem == (usize)-1 || (usize)mem % page) return 40;
    if (mem[0] || mem[page - 1] || mem[page] || mem[2 * page - 1]) return 41;
    mem[0] = 0x36;
    mem[page] = 0x71;
    if (api->advise((void *)mem, 2 * page, normal)) return 42;
    if (mem[0] != 0x36 || mem[page] != 0x71) return 43;
    if (fault) {
        if (api->unmap((void *)(mem + page), page) || mem[0] != 0x36) return 44;
        if (api->write(1, label, 5) != 5) return 49;
        return mem[page];
    }
    int *err = api->errno_slot();
    *err = 0;
    if (api->advise((void *)mem, page, -1) != -1 || *err != invalid) return 45;
    *err = 0;
    if (api->map(0, 0, rw, private_anon, -1, 0) != (void *)-1 || *err != invalid) return 46;
    *err = 0;
    if (api->unmap((void *)mem, 0) != -1 || *err != invalid || mem[0] != 0x36) return 47;
    if (api->unmap((void *)mem, 2 * page)) return 48;
    return 37;
}

static int protection(const struct api *api, const char *label, int fault)
{
    void *addr = 0;
    if (api->flex(&addr, 3 * page, rw, 0) || !addr) return 50;
    volatile byte *mem = addr;
    mem[0] = 0x31;
    mem[page] = 0x42;
    mem[2 * page] = 0x53;
    if (api->protect((void *)(mem + page), page, read)) return 51;
    if (mem[page] != 0x42) return 52;
    mem[0] ^= 1;
    mem[2 * page] ^= 1;
    if (fault) {
        if (api->write(1, label + 6, 4) != 4) return 53;
        mem[page] = 0x77;
        return 54;
    }
    if (api->protect((void *)(mem + page), page, rw)) return 55;
    if (mem[0] != 0x30 || mem[page] != 0x42 || mem[2 * page] != 0x52) return 56;
    mem[page] = 0x77;
    if (mem[page] != 0x77 || api->flex_unmap(addr, 3 * page)) return 57;
    return 37;
}

void vm_main(usize argc, const struct api *api, const char *label)
{
    if (argc == 1 || argc == 2) api->exit(mappings(api, label, argc == 2));
    if (argc == 3 || argc == 4) api->exit(protection(api, label, argc == 4));
    api->exit(90);
}
