#include "dispatch.h"

static int control(int fd, int results, uint32_t *base, int *busy)
{
    (void)results;
    uint32_t *shader = base + 4096;
    shader[0] = 0x7e0202ff;
    shader[1] = 0x12345678;
    shader[2] = 0xe0700000;
    shader[3] = 0x80000100;
    shader[4] = 0xbf8c0000;
    shader[5] = 0xbf810000;
    int rc = dispatch(fd, base, shader, 1, 0, 0x12345678, busy);
    return rc ? rc : line(fd, "12345678\n");
}

__attribute__((visibility("default"))) int relift_test_main(const char *outdir)
{
    static const char name[] = "/zero-control.txt";
    int fd = result_fd(outdir, name, sizeof name);
    if (fd < 0) return 1;
    return finish(fd, measure(fd, fd, control));
}
