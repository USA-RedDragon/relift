#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* The feature-flags shared memory object libsystem opens at start-up: its size, mode and bytes, as an ordinary process
 * sees them. */
int main(void)
{
    int fd = shm_open("com.apple.featureflags.shm", O_RDONLY, 0);
    printf("fd %d\n", fd);
    if (fd < 0)
        return 1;
    struct stat st;
    fstat(fd, &st);
    printf("size %lld mode 0%o uid %d gid %d\n", (long long)st.st_size, st.st_mode, st.st_uid, st.st_gid);
    const unsigned char *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED)
        return 2;
    long long last = 0;
    for (long long i = 0; i < st.st_size; i++)
        if (p[i])
            last = i + 1;
    printf("nonzero bytes up to %lld\n", last);
    for (long long i = 0; i < last; i++)
        printf("%02x%s", p[i], (i % 32 == 31) ? "\n" : "");
    printf("\n");
    return 0;
}
