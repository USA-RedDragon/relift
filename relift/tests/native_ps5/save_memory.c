#include <stdint.h>

typedef struct {
    uint32_t flags, user;
    uint64_t length, icon_size, param, icon;
    uint32_t slot;
    uint8_t reserved[20];
} setup_record;

typedef struct {
    uint8_t *buffer;
    uint64_t length, offset;
    uint8_t reserved[40];
} data_record;

typedef struct {
    uint32_t user, pad;
    data_record *data;
    uint64_t param, icon;
    uint32_t slot;
    uint8_t reserved[28];
} get_record;

typedef struct {
    uint32_t user, pad;
    data_record *data;
    uint64_t param, icon;
    uint32_t count, slot;
    uint8_t reserved[24];
} set_record;

typedef struct {
    uint32_t user, slot, flags;
    uint8_t reserved[28];
} sync_record;

typedef struct {
    uint8_t title[128], subtitle[128], detail[1024];
    uint32_t user, padding;
    uint64_t mtime;
    uint8_t reserved[32];
} param_record;

typedef struct {
    void (*exit)(int);
    int64_t (*read)(int, void *, uint64_t);
    int64_t (*write)(int, const void *, uint64_t);
    uint32_t (*init)(const void *);
    uint32_t (*setup)(const setup_record *, uint64_t *);
    uint32_t (*get)(const get_record *);
    uint32_t (*set)(const set_record *);
    uint32_t (*sync)(const sync_record *);
} api;

_Static_assert(sizeof(setup_record) == 64, "setup layout");
_Static_assert(sizeof(data_record) == 64, "data layout");
_Static_assert(sizeof(get_record) == 64, "get layout");
_Static_assert(sizeof(set_record) == 64, "set layout");
_Static_assert(sizeof(sync_record) == 40, "sync layout");
_Static_assert(sizeof(param_record) == 1328, "param layout");

void save_main(long argc, const api *f, uint8_t *payload, param_record *metadata)
{
    if (f->init(0))
        f->exit(1);
    setup_record setup = {.flags = 3, .user = 1, .length = 2097152};
    data_record data = {.buffer = payload, .length = 368};
    get_record get = {.user = 1, .data = &data};
    set_record set = {.user = 1, .data = &data, .param = (uintptr_t)metadata, .count = 1};
    sync_record sync = {.user = 1};
    uint64_t existed = UINT64_MAX;
    int fresh = argc == 1 || argc == 6;
    if (fresh) {
        if (f->get(&get) != UINT32_C(0x809f0012))
            f->exit(2);
        if (f->setup(&setup, 0) || f->get(&get) || payload[0] || payload[367])
            f->exit(3);
    } else if (f->setup(&setup, &existed) || existed != setup.length) {
        f->exit(3);
    }
    data.offset = 7;
    data.length = 3;
    data.buffer = payload + 1;
    payload[0] = payload[4] = 0xa5;
    if (fresh) {
        payload[1] = 1;
        payload[2] = 2;
        payload[3] = 3;
        metadata->title[0] = 'M';
        metadata->user = 0xabcd;
        metadata->mtime = UINT64_MAX;
        if (f->set(&set))
            f->exit(4);
        if (argc == 6) {
            uint8_t marker = '!';
            if (f->write(1, &marker, 1) != 1 || f->read(0, &marker, 1) != 1)
                f->exit(6);
        }
        if (f->sync(&sync))
            f->exit(4);
    } else {
        get.param = (uintptr_t)metadata;
        if (argc == 3)
            data.offset = UINT64_MAX;
        else if (argc == 4) {
            metadata->reserved[31] = 1;
            (void)f->set(&set);
            f->exit(5);
        } else if (argc == 5)
            data.buffer = (void *)(uintptr_t)0x1000;
        if (f->get(&get) || payload[0] != 0xa5 || payload[1] != 1 || payload[2] != 2 || payload[3] != 3 || payload[4] != 0xa5 ||
            metadata->title[0] != 'M' || metadata->user != 0xabcd || metadata->mtime == 0 || metadata->mtime == UINT64_MAX)
            f->exit(5);
    }
    f->exit(37);
}
