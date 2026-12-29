typedef unsigned long u64;
typedef unsigned int u32;

struct equeue_api {
    int (*create)(u64 *, const char *);
    int (*destroy)(u64);
    int (*wait)(u64, void *, int, int *, const u32 *);
    u64 (*counter)(void);
    long (*write)(int, const char *, u64);
    void (*exit)(int);
    int (*add_flip)(u64, int, void *);
#ifdef PS5
    int (*video_open)(int, int, int, void *);
#endif
};

#define SCE(n) (0x80020000u + (n))
enum { bad_fd = 9, invalid = 22, timed_out = 60 };

static int lifecycle(const struct equeue_api *api, const char *name)
{
    u64 queue = 0, other = 0;
    struct { u64 event[4]; u64 sentinel; } slot = {{1, 2, 3, 4}, 5};
    struct { int count; u32 guard; } out = {-1, 0x9942};
    u32 timeout = 2000;
    if (api->create(&queue, name) || !queue || api->create(&other, name) || !other || queue == other) return 40;
    u64 start = api->counter();
    if ((u32)api->wait(queue, slot.event, 1, &out.count, &timeout) != SCE(timed_out)) return 41;
    if (api->counter() - start < 2000000 || out.count || out.guard != 0x9942) return 42;
    if (slot.event[0] != 1 || slot.event[1] != 2 || slot.event[2] != 3 || slot.event[3] != 4 || slot.sentinel != 5) return 43;
    if (api->destroy(queue)) return 44;
    timeout = 0;
    out.count = -2;
    if ((u32)api->wait(queue, slot.event, 1, &out.count, &timeout) != SCE(bad_fd) || out.count != -2) return 45;
    if ((u32)api->wait(other, slot.event, 0, &out.count, &timeout) != SCE(invalid) || out.count != -2) return 46;
    if ((u32)api->wait(other, slot.event, 1, &out.count, &timeout) != SCE(timed_out) || out.count) return 47;
    if (api->destroy(other)) return 48;
    return 37;
}

void equeue_main(u64 argc, const struct equeue_api *api, const char *mark)
{
    if (argc == 1) api->exit(lifecycle(api, mark));
    u64 queue = 0;
    if (api->create(&queue, mark) || api->destroy(queue)) api->exit(81);
    int port = 1;
#ifdef PS5
    port = api->video_open(255, 0, 0, 0);
    if (port < 0) api->exit(82);
#endif
    if (api->write(1, mark, 6) != 6) api->exit(83);
    api->add_flip(queue, port, 0);
    api->exit(84);
}
