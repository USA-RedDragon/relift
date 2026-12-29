#include <stddef.h>

extern int open(const char *, int, ...);
extern long write(int, const void *, size_t);
extern int close(int);

__attribute__((visibility("default"))) int relift_test_main(const char *outdir)
{
    static const char name[] = "/zero-smoke.txt";
    static const char result[] = "relift zero smoke 1\n";
    char path[512];
    size_t n = 0;
    if (!outdir || !*outdir)
        return 1;
    while (outdir[n]) {
        if (n >= sizeof path - sizeof name)
            return 1;
        path[n] = outdir[n];
        ++n;
    }
    for (size_t i = 0; i < sizeof name; ++i)
        path[n + i] = name[i];
    int fd = open(path, 0xa01, 0600);
    if (fd < 0)
        return 2;
    long written = write(fd, result, sizeof result - 1);
    int closed = close(fd);
    return written == sizeof result - 1 && !closed ? 0 : 3;
}
