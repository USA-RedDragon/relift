/* Link with core/filesave.c and --wrap for the fault boundaries below. */
#include "core.h"

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <linux/fs.h>
#include <unistd.h>

static const char path[] = "saves/cart.sav";
static const char old[] = "old full save", new[] = "new full save, different length";
enum fault { TEMP_ALLOC, TEMP_OPEN, WRITE, FLUSH, FILE_SYNC, FILE_EINTR, FILE_CLOSE, PARENT_ALLOC,
             PARENT_OPEN, PARENT_EINTR, RENAME, PARENT_SYNC, PARENT_CLOSE, OK, LINK, UNLINK_EINTR, UNLINK };
static bool fallback, link_called;
static unsigned unlink_calls;
static enum fault fault;
static bool armed, injected, replaced, dir_at_rename, file_synced, parent_sync_attempted;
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
    if (inject(TEMP_ALLOC, ENOMEM) || (size == sizeof "saves" && inject(PARENT_ALLOC, ENOMEM)))
        return NULL;
    return __real_malloc(size);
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
    if (armed && fd == dirfd_seen) {
        assert(replaced && (!link_called || unlink_calls != 0));
        parent_sync_attempted = true;
    }
    if ((fd != dirfd_seen && inject(FILE_EINTR, EINTR)) ||
        inject(fd == dirfd_seen ? PARENT_SYNC : FILE_SYNC, EIO))
        return -1;
    int r = __real_fsync(fd);
    if (armed && fd != dirfd_seen)
        file_synced = r == 0;
    return r;
}

int __real_close(int);
int __wrap_close(int fd)
{
    int r = __real_close(fd);
    return fd == dirfd_seen && inject(PARENT_CLOSE, EIO) ? -1 : r;
}

static void publishing(const char *to)
{
    if (armed) {
        struct stat st;
        dir_at_rename = dirfd_seen >= 0 && fstat(dirfd_seen, &st) == 0 && S_ISDIR(st.st_mode);
        assert(!strcmp(to, path) && file_synced);
    }
}

int __real_rename(const char *, const char *);
int __wrap_rename(const char *from, const char *to)
{
    publishing(to);
    if (inject(RENAME, EIO))
        return -1;
    int r = __real_rename(from, to);
    if (armed)
        replaced = r == 0;
    return r;
}

long __real_syscall(long, ...);
long __wrap_syscall(long nr, ...)
{
    assert(nr == SYS_renameat2);
    va_list args;
    va_start(args, nr);
    int fromfd = va_arg(args, int);
    char *from = va_arg(args, char *);
    int tofd = va_arg(args, int);
    const char *to = va_arg(args, const char *);
    int flags = va_arg(args, int);
    va_end(args);
    assert(fromfd == AT_FDCWD && tofd == AT_FDCWD && flags == RENAME_NOREPLACE);
    publishing(to);
    if (inject(RENAME, EIO))
        return -1;
    if (fallback) {
        errno = EOPNOTSUPP;
        return -1;
    }
    long r = __real_syscall(nr, fromfd, from, tofd, to, flags);
    if (armed)
        replaced = r == 0;
    return r;
}

int __real_link(const char *, const char *);
int __wrap_link(const char *from, const char *to)
{
    publishing(to);
    link_called = true;
    if (inject(LINK, EIO))
        return -1;
    int r = __real_link(from, to);
    if (armed)
        replaced = r == 0;
    return r;
}

int __real_unlink(const char *);
int __wrap_unlink(const char *name)
{
    if (armed && link_called && replaced) {
        assert(strcmp(name, path) && strstr(name, ".tmp"));
        unlink_calls++;
        if (inject(UNLINK_EINTR, EINTR) || inject(UNLINK, EACCES))
            return -1;
    }
    return __real_unlink(name);
}

static bool check_image(const char *expected)
{
    FILE *f = fopen(path, "rb");
    char data[sizeof new + 1];
    if (!f)
        return false;
    size_t n = fread(data, 1, sizeof data, f);
    assert(!ferror(f) && fclose(f) == 0);
    return n == strlen(expected) && !memcmp(data, expected, n);
}

static bool check_directory(bool has_target, bool has_stage)
{
    DIR *d = opendir("saves");
    assert(d);
    unsigned targets = 0, stages = 0;
    for (struct dirent *it; (it = readdir(d));) {
        if (!strcmp(it->d_name, ".") || !strcmp(it->d_name, ".."))
            continue;
        if (!strcmp(it->d_name, "cart.sav")) {
            targets++;
        } else {
            if (!has_stage || !strstr(it->d_name, ".tmp")) {
                closedir(d);
                return false;
            }
            char stage[sizeof "saves/" + sizeof it->d_name];
            snprintf(stage, sizeof stage, "saves/%s", it->d_name);
            struct stat a, b;
            assert(stat(stage, &a) == 0 && stat(path, &b) == 0 && a.st_ino == b.st_ino && a.st_dev == b.st_dev);
            assert(unlink(stage) == 0);
            stages++;
        }
    }
    assert(closedir(d) == 0);
    return targets == (unsigned)has_target && stages == (unsigned)has_stage;
}

/* Mode 0 replaces; 1 uses the native exclusive rename; 2 forces the hard-link fallback. */
static bool probe(unsigned mode, bool occupied)
{
    static const char *const names[] = { "temp alloc", "temp open", "write", "flush", "file fsync", "file EINTR",
        "file close", "parent alloc", "parent open", "parent EINTR", "rename", "parent fsync", "parent close",
        "normal", "link", "unlink EINTR", "unlink" };
    if (occupied) {
        FILE *f = fopen(path, "wb");
        assert(f && fputs(old, f) >= 0 && fclose(f) == 0);
    }
    fallback = mode == 2;
    injected = replaced = dir_at_rename = link_called = file_synced = parent_sync_attempted = false;
    unlink_calls = 0;
    dirfd_seen = -1;
    armed = true;
    rl_file_save_result result = mode ? rl_file_save_write_exclusive(path, new, strlen(new)) :
        rl_file_save_write(path, new, strlen(new));
    int error = errno;
    armed = false;
    const bool committed = !occupied || !mode;
    const bool new_target = committed && (fault == OK || fault == PARENT_EINTR || fault == FILE_EINTR ||
                                          fault == PARENT_SYNC || fault == PARENT_CLOSE || fault >= UNLINK_EINTR);
    const rl_file_save_result want = !new_target ? RL_FILE_SAVE_FAILED : fault == UNLINK ? RL_FILE_SAVE_CLEANUP_FAILED :
        fault == PARENT_SYNC || fault == PARENT_CLOSE ? RL_FILE_SAVE_DURABILITY_UNKNOWN : RL_FILE_SAVE_COMMITTED;
    bool image = new_target || occupied;
    bool contents = image ? check_image(new_target ? new : old) : access(path, F_OK) < 0 && errno == ENOENT;
    bool clean = check_directory(image, new_target && fault == UNLINK);
    if (access(path, F_OK) == 0)
        assert(remove(path) == 0);
    if (result == want && contents && clean && (fault == OK || injected) &&
        (!new_target || (replaced && dir_at_rename && parent_sync_attempted && link_called == fallback)) &&
        (!(occupied && mode) || (error == EEXIST && link_called == fallback)) &&
        (fault != UNLINK_EINTR || unlink_calls == 2) && (fault != UNLINK || (unlink_calls == 1 && error == EACCES)))
        return true;
    fprintf(stderr, "%s (mode=%u occupied=%d): outcome %d expected %d; contents=%d clean=%d injected=%d errno=%d\n",
            names[fault], mode, occupied, result, want, contents, clean, injected, error);
    return false;
}

int main(void)
{
    assert(mkdir("saves", 0700) == 0);
    bool passed = true;
    for (fault = TEMP_ALLOC; fault <= OK; fault++) {
        passed &= probe(0, true);
        passed &= probe(1, false);
        passed &= probe(2, false);
    }
    for (fault = LINK; fault <= UNLINK; fault++)
        passed &= probe(2, false);
    fault = OK;
    passed &= probe(1, true);
    passed &= probe(2, true);
    assert(rmdir("saves") == 0);
    return passed ? 0 : 1;
}
