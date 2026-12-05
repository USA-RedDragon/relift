#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* The feature-flags shared memory object libsystem opens at start-up, as an ordinary process sees it: every field of its
 * fstat, and with an output path, its bytes written there (the copy relift import reads beside the shared cache). */
int main(int argc, char **argv)
{
    int fd = shm_open("com.apple.featureflags.shm", O_RDONLY, 0);
    if (fd < 0) {
        perror("shm_open");
        return 1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0)
        return 2;
    printf("fd %d dev 0x%x mode 0%o nlink %u ino %llu uid %u gid %u rdev %u size %lld blocks %lld blksize %d flags 0x%x gen %u\n",
           fd, st.st_dev, st.st_mode, st.st_nlink, (unsigned long long)st.st_ino, st.st_uid, st.st_gid, st.st_rdev,
           (long long)st.st_size, (long long)st.st_blocks, st.st_blksize, st.st_flags, st.st_gen);
    printf("atime %ld.%09ld mtime %ld.%09ld ctime %ld.%09ld birth %ld.%09ld\n", st.st_atimespec.tv_sec,
           st.st_atimespec.tv_nsec, st.st_mtimespec.tv_sec, st.st_mtimespec.tv_nsec, st.st_ctimespec.tv_sec,
           st.st_ctimespec.tv_nsec, st.st_birthtimespec.tv_sec, st.st_birthtimespec.tv_nsec);
    if (argc > 1) {
        const void *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0);
        FILE *o = fopen(argv[1], "wb");
        if (p == MAP_FAILED || !o || fwrite(p, 1, (size_t)st.st_size, o) != (size_t)st.st_size)
            return 3;
        fclose(o);
    }
    return 0;
}
