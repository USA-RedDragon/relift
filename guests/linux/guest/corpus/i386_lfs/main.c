/* 64-bit file offsets: a sparse file past 4 GiB through ftruncate, lseek, pwrite, pread, stat and O_LARGEFILE. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int main(void)
{
    const char *dir = getenv("TMPDIR");
    char path[256];
    snprintf(path, sizeof path, "%s/lfs.bin", dir ? dir : ".");
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC | O_LARGEFILE, 0600);
    printf("open ok %d\n", fd >= 0);
    int64_t big = 5LL << 30;
    printf("ftruncate %d\n", ftruncate(fd, big));
    struct stat st;
    fstat(fd, &st);
    printf("size %" PRId64 " is_reg %d\n", (int64_t)st.st_size, S_ISREG(st.st_mode));
    off_t at = lseek(fd, (4LL << 30) + 10, SEEK_SET);
    printf("lseek %" PRId64 "\n", (int64_t)at);
    printf("write %zd\n", write(fd, "past4g", 6));
    printf("tell %" PRId64 "\n", (int64_t)lseek(fd, 0, SEEK_CUR));
    char buf[8] = { 0 };
    printf("pread %zd\n", pread(fd, buf, 6, (4LL << 30) + 10));
    printf("data %s\n", buf);
    printf("pwrite %zd\n", pwrite(fd, "tail", 4, big - 4));
    printf("end %" PRId64 "\n", (int64_t)lseek(fd, 0, SEEK_END));
    printf("seek back %" PRId64 "\n", (int64_t)lseek(fd, -4, SEEK_END));
    memset(buf, 0, sizeof buf);
    read(fd, buf, 4);
    printf("tail %s\n", buf);
    printf("seek negative %" PRId64 "\n", (int64_t)lseek(fd, -1, SEEK_SET));
    stat(path, &st);
    printf("stat size %" PRId64 " blocks small %d\n", (int64_t)st.st_size, st.st_blocks < 1000);
    close(fd);
    unlink(path);
    return 0;
}
