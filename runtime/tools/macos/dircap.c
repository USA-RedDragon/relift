#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mount.h>
#include <sys/syscall.h>
#include <unistd.h>

/* getdirentries64 (344) on a directory with the buffer size libc's readdir uses, called until it returns 0, every byte
 * of each reply and the base after it; and fstatfs64 (346) on the same descriptor. The formats the macOS layer's
 * answers follow (runtime/guests/macos/fs.c). */
static void dump(const uint8_t *b, long n)
{
    for (long i = 0; i < n; i++)
        printf("%02x%s", b[i], (i % 32 == 31) ? "\n" : "");
    printf("\n");
}

int main(int argc, char **argv)
{
    int fd = open(argc > 1 ? argv[1] : ".", O_RDONLY | O_DIRECTORY);
    if (fd < 0)
        return 1;
    uint8_t buf[8192];
    for (int k = 0; k < 4; k++) {
        int64_t base = -1;
        for (unsigned i = 0; i < sizeof buf; i++)
            buf[i] = 0xa5;
        long n = syscall(344, fd, buf, sizeof buf, &base);
        printf("getdirentries64 %d -> %ld base %lld tail %02x%02x%02x%02x\n", k, n, (long long)base, buf[8188], buf[8189],
               buf[8190], buf[8191]);
        if (n > 0)
            dump(buf, n);
        if (n <= 0)
            break;
    }
    struct statfs s;
    printf("fstatfs %d\n", fstatfs(fd, &s));
    dump((const uint8_t *)&s, sizeof s < 200 ? (long)sizeof s : 200);
    printf("sizeof statfs %zu\n", sizeof s);
    return 0;
}
