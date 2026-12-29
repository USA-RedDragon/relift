typedef unsigned long usize;
typedef unsigned int u32;
typedef long i64;

struct api {
    int (*open)(const char *, int, int);
    int (*close)(int);
    i64 (*seek)(int, i64, int);
    i64 (*pwrite)(int, const void *, usize, i64);
    i64 (*pread)(int, void *, usize, i64);
    void (*exit)(int);
};

enum { bad_fd = 9, fault = 14, invalid = 22, not_seekable = 29, read_write = 2, seek_set = 0, seek_cur = 1 };
#define SCE(n) (0x80020000u + (n))

static int write_at_offset(const struct api *api, const char *path)
{
    int fd = api->open(path, read_write, 0);
    if (fd < 3) return 40;
    if (api->seek(fd, 4, seek_set) != 4) return 41;
    const char update[] = { 'X', 'Y' };
    if (api->pwrite(fd, update, sizeof update, 1) != 2) return 42;
    if (api->seek(fd, 0, seek_cur) != 4) return 43;
    char output[2] = { 0 };
    if (api->pread(fd, output, sizeof output, 1) != 2 || output[0] != 'X' || output[1] != 'Y') return 44;
    if ((u32)api->pwrite(fd, update, sizeof update, -1) != SCE(invalid)) return 45;
    if ((u32)api->pwrite(fd, (void *)0, 1, 0) != SCE(fault)) return 46;
    if (api->close(fd)) return 47;
    return 37;
}

static int rejected_writes(const struct api *api, const char *path)
{
    const char byte = 'z';
    if ((u32)api->pwrite(1, &byte, 1, 0) != SCE(not_seekable)) return 50;
    if ((u32)api->pwrite(-1, &byte, 1, 0) != SCE(bad_fd)) return 51;
    int fd = api->open(path, 0, 0);
    if (fd < 3) return 52;
    if ((u32)api->pwrite(fd, &byte, 1, 0) != SCE(bad_fd)) return 53;
    if (api->close(fd)) return 54;
    return 37;
}

void pwrite_main(usize argc, const struct api *api, const char *paths)
{
    if (argc == 1) api->exit(write_at_offset(api, paths));
    if (argc == 2) api->exit(rejected_writes(api, paths + 64));
    api->exit(90);
}
