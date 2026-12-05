#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>

int __shared_region_check_np(uint64_t *start);
ssize_t fsgetpath(char *buf, size_t size, fsid_t *fsid, uint64_t objid);

int main(void)
{
    uint64_t base = 0;
    if (__shared_region_check_np(&base) != 0)
        return 1;
    const uint8_t *h = (const uint8_t *)(uintptr_t)base;
    uint64_t off, max;
    memcpy(&off, h + 0x1F0, 8);
    memcpy(&max, h + 0x1F8, 8);
    printf("base 0x%llx dynamicDataOffset 0x%llx max 0x%llx\n", (unsigned long long)base, (unsigned long long)off,
           (unsigned long long)max);
    const uint8_t *d = h + off;
    printf("bytes:");
    for (int i = 0; i < 0x200; i++)
        printf("%s%02x", i % 16 ? "" : "\n", d[i]);
    printf("\n");
    uint32_t cx, cp;
    memcpy(&cx, d + 32, 4);
    memcpy(&cp, d + 36, 4);
    printf("cryptex_off %u cache_off %u\n", cx, cp);
    if (cx)
        printf("cryptex %s\n", (const char *)d + cx);
    if (cp)
        printf("cache %s\n", (const char *)d + cp);
    fsid_t fsid;
    uint64_t ino;
    memcpy(&fsid, d + 16, 8);
    memcpy(&ino, d + 24, 8);
    char path[1024];
    ssize_t n = fsgetpath(path, sizeof path, &fsid, ino);
    printf("fsgetpath = %zd %s\n", n, n > 0 ? path : "");
    struct stat st;
    if (n > 0 && stat(path, &st) == 0)
        printf("stat dev 0x%x ino 0x%llx\n", st.st_dev, (unsigned long long)st.st_ino);
    return 0;
}
