#include <relift/x64/abi.h>
#include <stdio.h>

#define EMBED_WIN64
#include "core/embed/instance.h"

enum { WIN_MUTEX_BASE = 0x7ff80000, TEB_ERROR = 0x68 };

static int embed_access(rl_ctx *c, uint64_t addr, size_t size, int write, size_t align)
{
    const embed_segment *s = c->thread->image->regions;
    return addr % align == 0 && (!write || s->writable) && contains(s->lo, s->hi, addr, size);
}

static void set_error(rl_ctx *c, uint8_t *mem, uint32_t e) { rl_st32(mem, c->gs_base + TEB_ERROR, e); }

#define A(i) (c->r[(i)])
#define SVC(name) void name(rl_ctx *c, uint8_t *mem); void name(rl_ctx *c, uint8_t *mem)
#define RET(v) (c->r[0] = (uint64_t)(v))
#define CHECK(a, n, w) if ((n) && !embed_access(c, (a), (n), (w), 1)) return
#include "guests/windows/embed/files.h"
#undef CHECK

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL: %s\n", #expr); return 1; } } while (0)

static int resolve(rl_ctx *c, const char *path)
{
    uint8_t *mem = c->thread->image->mem;
    for (size_t i = 0; i <= strlen(path); ++i)
        rl_st16(mem, 256 + 2 * i, (unsigned char)path[i]);
    return win_path(c, mem, 256, NULL);
}

int main(int argc, char **argv)
{
    CHECK(argc == 2 && chdir(argv[1]) == 0);
    CHECK(mkdir("drive", 0700) == 0 && mkdir("drive/Nested", 0700) == 0 && mkdir("other", 0700) == 0);
    FILE *marker = fopen("drive/Nested/Marker.txt", "w");
    CHECK(marker && fputs("inside", marker) >= 0 && fclose(marker) == 0);
    marker = fopen("other/Marker.txt", "w");
    CHECK(marker && fputs("outside", marker) >= 0 && fclose(marker) == 0);
    CHECK(symlink("drive", "alias") == 0 && symlink("other/Marker.txt", "not-dir") == 0);
    CHECK(symlink("../other", "drive/linked-dir") == 0);
    CHECK(symlink("../other/Marker.txt", "drive/linked-file") == 0);

    embed_host host = save_host();
    embed_image im = {0};
    static const uint8_t guest[512];
    const embed_segment region = {.hi = sizeof guest, .size = sizeof guest, .data = guest, .writable = 1};
    CHECK(map_image(&im, &region, 1, 0, NULL, 0, NULL, sizeof(rl_ctx), 0) == SUCCESS);
    CHECK(win_files_open(&im, "not-dir") == ARGUMENT && !im.drive_c);
    CHECK(win_files_open(&im, "missing") == ARGUMENT && !im.drive_c);
    CHECK(win_files_open(&im, "alias") == SUCCESS);
    CHECK(fcntl(im.drive_c - 1, F_GETFD) == FD_CLOEXEC);
    CHECK(unlink("alias") == 0 && symlink("other", "alias") == 0);

    struct rl_thread thread = {.image = &im};
    rl_ctx ctx = {.thread = &thread};
    int fd = resolve(&ctx, "C:\\nested\\marker.txt");
    char content[7] = {0};
    CHECK(fd >= 0 && read(fd, content, sizeof content) == 6 && !strcmp(content, "inside"));
    CHECK(close(fd) == 0);
    CHECK(resolve(&ctx, "C:\\linked-file") == -1 && rl_ld32(im.mem, TEB_ERROR) == 2);
    CHECK(resolve(&ctx, "C:\\linked-dir\\marker.txt") == -1 && rl_ld32(im.mem, TEB_ERROR) == 2);
    CHECK(resolve(&ctx, "C:\\..\\other\\marker.txt") == -1 && rl_ld32(im.mem, TEB_ERROR) == 2);

    win_files_close(&im);
    free(im.table);
    free(im.mem);
    restore_host(&host);
    puts("PASS: configured C: alias is pinned and descendants stay confined");
    return 0;
}
