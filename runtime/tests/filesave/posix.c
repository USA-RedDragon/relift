/* Link with core/filesave.c and --wrap for the fault boundaries below. */
#include "core.h"

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char path[] = "saves/cart.sav";
static const char old[] = "old full save", new[] = "new full save, different length";
enum fault { TEMP_OPEN, WRITE, FLUSH, FILE_SYNC, FILE_CLOSE, PARENT_ALLOC, PARENT_OPEN, PARENT_EINTR,
             RENAME, PARENT_SYNC, PARENT_CLOSE, OK };
static enum fault fault;
static bool armed, injected, replaced, dir_at_rename;
static int dirfd_seen;

static bool inject(enum fault at, int error)
{
    if (!armed || injected || fault != at)
        return false;
    injected = true;
    errno = error;
    return true;
}

FILE *__real_fopen(const char *, const char *);
FILE *__wrap_fopen(const char *path_arg, const char *mode)
{
    if (mode[0] == 'w' && inject(TEMP_OPEN, EACCES))
        return NULL;
    return __real_fopen(path_arg, mode);
}

size_t __real_fwrite(const void *, size_t, size_t, FILE *);
size_t __wrap_fwrite(const void *src, size_t size, size_t count, FILE *f)
{
    if (inject(WRITE, EIO))
        count /= 2; /* Stage a real partial image. */
    return __real_fwrite(src, size, count, f);
}

int __real_fflush(FILE *);
int __wrap_fflush(FILE *f) { return inject(FLUSH, EIO) ? EOF : __real_fflush(f); }

int __real_fclose(FILE *);
int __wrap_fclose(FILE *f)
{
    int r = __real_fclose(f);
    return inject(FILE_CLOSE, EIO) ? EOF : r;
}

void *__real_malloc(size_t);
void *__wrap_malloc(size_t size)
{
    return size == sizeof "saves" && inject(PARENT_ALLOC, ENOMEM) ? NULL : __real_malloc(size);
}

int __real_open(const char *, int, ...);
int __wrap_open(const char *name, int flags, ...)
{
    assert(flags & O_DIRECTORY);
    if (inject(PARENT_OPEN, EACCES) || inject(PARENT_EINTR, EINTR))
        return -1;
    int fd = __real_open(name, flags);
    if (armed)
        dirfd_seen = fd;
    return fd;
}

int __real_fsync(int);
int __wrap_fsync(int fd)
{
    if (armed && fd == dirfd_seen)
        assert(replaced);
    if (inject(fd == dirfd_seen ? PARENT_SYNC : FILE_SYNC, EIO))
        return -1;
    return __real_fsync(fd);
}

int __real_close(int);
int __wrap_close(int fd)
{
    int r = __real_close(fd);
    return fd == dirfd_seen && inject(PARENT_CLOSE, EIO) ? -1 : r;
}

int __real_rename(const char *, const char *);
int __wrap_rename(const char *from, const char *to)
{
    if (armed) {
        struct stat st;
        dir_at_rename = dirfd_seen >= 0 && fstat(dirfd_seen, &st) == 0 && S_ISDIR(st.st_mode);
        assert(!strcmp(to, path));
    }
    if (inject(RENAME, EIO))
        return -1;
    int r = __real_rename(from, to);
    if (armed)
        replaced = r == 0;
    return r;
}

static bool check_image(const char *expected)
{
    FILE *f = fopen(path, "rb");
    char data[sizeof new + 1];
    assert(f);
    size_t n = fread(data, 1, sizeof data, f);
    assert(!ferror(f) && fclose(f) == 0);
    return n == strlen(expected) && !memcmp(data, expected, n);
}

static bool no_temporary(void)
{
    DIR *d = opendir("saves");
    assert(d);
    unsigned n = 0;
    while (readdir(d))
        n++;
    assert(closedir(d) == 0);
    return n == 3; /* ., .., cart.sav */
}

int main(void)
{
    static const char *const names[] = { "temp open", "write", "flush", "file fsync", "file close",
        "parent alloc", "parent open", "parent EINTR", "rename", "parent fsync", "parent close", "normal" };
    assert(mkdir("saves", 0700) == 0);
    bool passed = true;
    for (fault = TEMP_OPEN; fault <= OK; fault++) {
        FILE *f = fopen(path, "wb");
        assert(f && fputs(old, f) >= 0 && fclose(f) == 0);
        injected = replaced = dir_at_rename = false;
        dirfd_seen = -1;
        armed = true;
        rl_file_save_result result = rl_file_save_write(path, new, strlen(new));
        armed = false;
        const bool committed = fault == OK || fault == PARENT_EINTR || fault == PARENT_SYNC || fault == PARENT_CLOSE;
        const rl_file_save_result want = !committed ? RL_FILE_SAVE_FAILED :
            fault == PARENT_SYNC || fault == PARENT_CLOSE ? RL_FILE_SAVE_DURABILITY_UNKNOWN : RL_FILE_SAVE_COMMITTED;
        bool contents = check_image(committed ? new : old);
        bool clean = no_temporary();
        if (result != want || !contents || !clean || (fault != OK && !injected) ||
            (committed && (!replaced || !dir_at_rename))) {
            fprintf(stderr, "%s: outcome %d expected %d; intact=%d clean=%d injected=%d parent-open-at-rename=%d\n",
                    names[fault], result, want, contents, clean, injected, dir_at_rename);
            passed = false;
        }
    }
    assert(remove(path) == 0 && rmdir("saves") == 0);
    return passed ? 0 : 1;
}
