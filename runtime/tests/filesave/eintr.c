#define _GNU_SOURCE
/* Syscall injection adapted from the shared-writer review probes. The real
 * writer and real files are used; only the named boundary reports EINTR. */
#include "core.h"

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

static const char path[] = "saves/cart.sav";
static const char old[] = "the complete old save", next[] = "the complete new image, a different length";
static const char other[] = "another writer's stage";
static char collision[256];

enum step { NONE, MKDIR, MKDIR_COMPLETED, MKDIR_FILE, STAT, STAGE_OPEN, STAGE_COLLISION, WRITE, FLUSH,
            FILE_SYNC, FULL_SYNC, FILE_CLOSE, PARENT_OPEN, PARENT_SYNC, PARENT_CLOSE,
            REPLACE_MOVE, EXCLUSIVE_MOVE, LINK, UNLINK, READ_OPEN, READ };
enum mode { REPLACE, NATIVE, FALLBACK };
static enum step fault;
static unsigned remaining, hits, syncs, completed;
static bool fallback, published;

static bool interrupt(enum step step)
{
    if (fault != step || !remaining)
        return false;
    --remaining;
    ++hits;
    errno = EINTR;
    return true;
}

int __real_mkdir(const char *, mode_t);
int __wrap_mkdir(const char *name, mode_t mode)
{
    if (interrupt(MKDIR))
        return -1;
    if (interrupt(MKDIR_COMPLETED)) {
        /* The first call actually created the directory before reporting EINTR. */
        if (hits == 1)
            assert(__real_mkdir(name, mode) == 0);
        return errno = EINTR, -1;
    }
    if (interrupt(MKDIR_FILE))
        return -1;
    return __real_mkdir(name, mode);
}

int __real_stat(const char *, struct stat *);
int __wrap_stat(const char *name, struct stat *st)
{
    return interrupt(STAT) ? -1 : __real_stat(name, st);
}

FILE *__real_fopen(const char *, const char *);
FILE *__wrap_fopen(const char *name, const char *mode)
{
    if (!strcmp(mode, "wbx")) {
        if (interrupt(STAGE_OPEN))
            return NULL;
        if (interrupt(STAGE_COLLISION)) {
            if (hits == 1) {
                assert(strlen(name) < sizeof collision);
                strcpy(collision, name);
                FILE *f = __real_fopen(name, "wbx");
                assert(f && fputs(other, f) >= 0 && fclose(f) == 0);
            }
            return errno = EINTR, NULL;
        }
    }
    if (!strcmp(mode, "rb") && interrupt(READ_OPEN))
        return NULL;
    return __real_fopen(name, mode);
}

size_t __real_fwrite(const void *, size_t, size_t, FILE *);
size_t __wrap_fwrite(const void *data, size_t size, size_t count, FILE *f)
{
    if (!interrupt(WRITE))
        return __real_fwrite(data, size, count, f);
    size_t n = __real_fwrite(data, size, count / 2, f);
    errno = EINTR;
    return n;
}

int __real_fflush(FILE *);
int __wrap_fflush(FILE *f)
{
    if (!interrupt(FLUSH))
        return __real_fflush(f);
    /* Leave only a prefix on disk, as a failed flush can do. */
    assert(__real_fflush(f) == 0 && ftruncate(fileno(f), sizeof next / 2) == 0);
    return errno = EINTR, EOF;
}

size_t __real_fread(void *, size_t, size_t, FILE *);
size_t __wrap_fread(void *data, size_t size, size_t count, FILE *f)
{
    if (!interrupt(READ))
        return __real_fread(data, size, count, f);
    size_t prefix = sizeof old / 2;
    size_t n = __real_fread(data, size, count < prefix ? count : prefix, f);
    /* C doesn't promise a usable file position after a stream read error. */
    assert(fseek(f, 0, SEEK_END) == 0);
    errno = EINTR;
    return n;
}

int __real_fclose(FILE *);
int __wrap_fclose(FILE *f)
{
    int r = __real_fclose(f);
    return interrupt(FILE_CLOSE) ? EOF : r;
}

int __real_open(const char *, int, ...);
int __wrap_open(const char *name, int flags, ...)
{
    assert(flags & O_DIRECTORY);
    return interrupt(PARENT_OPEN) ? -1 : __real_open(name, flags);
}

int __real_fsync(int);
int __wrap_fsync(int fd)
{
    struct stat st;
    assert(fstat(fd, &st) == 0);
    if (interrupt(S_ISDIR(st.st_mode) ? PARENT_SYNC : FILE_SYNC))
        return -1;
    if (S_ISDIR(st.st_mode) && !published)
        ++syncs;
    return __real_fsync(fd);
}

int __real_close(int);
int __wrap_close(int fd)
{
    int r = __real_close(fd);
    assert(r == 0);
    return published && interrupt(PARENT_CLOSE) ? -1 : r;
}

int __real_rename(const char *, const char *);
int __wrap_rename(const char *from, const char *to)
{
    if (interrupt(REPLACE_MOVE))
        return -1;
    int r = __real_rename(from, to);
    published = r == 0;
    return r;
}

static int exclusive_move(const char *from, const char *to)
{
    if (interrupt(EXCLUSIVE_MOVE))
        return -1;
    if (fallback)
        return errno = ENOSYS, -1;
    int r = renameat2(AT_FDCWD, from, AT_FDCWD, to, RENAME_NOREPLACE);
    published = r == 0;
    return r;
}

#if defined(FILESAVE_DARWIN_SHIM)
int filesave_renamex_np(const char *from, const char *to, unsigned flags)
{
    assert(flags == 0x04); /* RENAME_EXCL */
    return exclusive_move(from, to);
}

int __wrap_fcntl(int fd, int cmd, ...)
{
    assert(cmd == 0x1234); /* F_FULLFSYNC */
    if (interrupt(FULL_SYNC))
        return -1;
    if (fault == FILE_SYNC)
        return errno = ENOTSUP, -1; /* Exercise the fsync fallback as well. */
    return __real_fsync(fd);
}
#else
long __wrap_syscall(long nr, ...)
{
    assert(nr == SYS_renameat2);
    va_list args;
    va_start(args, nr);
    int fromfd = va_arg(args, int);
    const char *from = va_arg(args, char *);
    int tofd = va_arg(args, int);
    const char *to = va_arg(args, const char *);
    int flags = va_arg(args, int);
    va_end(args);
    assert(fromfd == AT_FDCWD && tofd == AT_FDCWD && flags == RENAME_NOREPLACE);
    return exclusive_move(from, to);
}
#endif

int __real_link(const char *, const char *);
int __wrap_link(const char *from, const char *to)
{
    assert(fallback);
    if (interrupt(LINK))
        return -1;
    int r = __real_link(from, to);
    published = r == 0;
    return r;
}

int __real_unlink(const char *);
int __wrap_unlink(const char *name) { return interrupt(UNLINK) ? -1 : __real_unlink(name); }

static bool contents(const char *name, const char *expected)
{
    FILE *f = fopen(name, "rb");
    if (!expected) {
        if (!f)
            return errno == ENOENT;
        assert(fclose(f) == 0);
        return false;
    }
    if (!f)
        return false;
    char data[sizeof next + 1];
    size_t n = fread(data, 1, sizeof data, f);
    assert(!ferror(f) && fclose(f) == 0);
    return n == strlen(expected) && !memcmp(data, expected, n);
}

static void seed(const char *name)
{
    FILE *f = fopen(name, "wbx");
    assert(f && fputs(old, f) >= 0 && fclose(f) == 0);
}

static bool probe(enum step inject, unsigned count, enum mode mode, bool occupied)
{
    assert(fault == NONE);
    if (inject == MKDIR_FILE)
        seed("saves");
    else if (inject != MKDIR && inject != MKDIR_COMPLETED)
        assert(mkdir("saves", 0700) == 0);
    if (occupied)
        seed(path);
    collision[0] = '\0';
    hits = syncs = 0;
    remaining = count;
    published = false;
    fallback = mode == FALLBACK;
    fault = inject;
    rl_file_save_result result;
    if (inject == READ || inject == READ_OPEN) {
        rl_file_save save;
        FILE *f = rl_file_save_begin(&save, path, NULL);
        assert(f && fputs(old, f) >= 0);
        result = rl_file_save_end_if_changed(&save, true);
    } else {
        result = mode == REPLACE ? rl_file_save_write(path, next, strlen(next)) :
                                  rl_file_save_write_exclusive(path, next, strlen(next));
    }
    int error = errno;
    fault = NONE;

    bool is_read = inject == READ || inject == READ_OPEN;
    bool close_error = inject == FILE_CLOSE || inject == PARENT_CLOSE;
    bool exhausted = (inject == WRITE || inject == FLUSH) && count > 3;
    bool reject = occupied && mode != REPLACE;
    bool committed = !reject && !is_read && !exhausted && inject != FILE_CLOSE && inject != MKDIR_FILE;
    rl_file_save_result want = is_read ? RL_FILE_SAVE_UNCHANGED : !committed ? RL_FILE_SAVE_FAILED :
        inject == PARENT_CLOSE ? RL_FILE_SAVE_DURABILITY_UNKNOWN : RL_FILE_SAVE_COMMITTED;
    bool image = inject == MKDIR_FILE ? contents("saves", old) : contents(path, committed ? next : occupied ? old : NULL);
    bool foreign = inject != STAGE_COLLISION || (collision[0] && contents(collision, other));
    if (collision[0])
        assert(unlink(collision) == 0);
    if (access(path, F_OK) == 0)
        assert(unlink(path) == 0);
    bool clean = inject == MKDIR_FILE ? unlink("saves") == 0 : rmdir("saves") == 0 || errno == ENOENT;
    if (!clean) {
        DIR *d = opendir("saves");
        assert(d);
        for (struct dirent *e; (e = readdir(d));)
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
                assert(unlinkat(dirfd(d), e->d_name, 0) == 0);
        assert(closedir(d) == 0 && rmdir("saves") == 0);
    }
    bool pass = result == want && image && clean && foreign && hits == (close_error ? 1 : exhausted ? 4 : count) &&
        (!reject || exhausted || error == EEXIST) && (inject != MKDIR_FILE || error == ENOTDIR) &&
        (inject != MKDIR_COMPLETED || syncs == 1) && (!exhausted || error == EINTR);
    ++completed;
    if (!pass)
        fprintf(stderr, "EINTR step=%d count=%u mode=%d occupied=%d: result=%d expected=%d errno=%d hits=%u image=%d clean=%d foreign=%d parent-syncs=%u\n",
                inject, count, mode, occupied, result, want, error, hits, image, clean, foreign, syncs);
    return pass;
}

int main(void)
{
    bool pass = true;
    for (enum mode mode = REPLACE; mode <= FALLBACK; ++mode) {
        for (unsigned count = 1; count <= 3; count += 2) {
            for (enum step step = MKDIR; step <= UNLINK; ++step) {
#if !defined(FILESAVE_DARWIN_SHIM)
                if (step == FULL_SYNC)
                    continue;
#endif
                if ((step == REPLACE_MOVE && mode != REPLACE) || (step == EXCLUSIVE_MOVE && mode == REPLACE) ||
                    (step == LINK && mode != FALLBACK))
                    continue;
                /* Unlink follows either a successful link or an exclusive collision. */
                if (step == UNLINK && mode == REPLACE)
                    continue;
                bool has_old = mode == REPLACE && step > MKDIR_FILE;
                if (step == UNLINK && mode == NATIVE)
                    has_old = true;
                if (step == STAT)
                    has_old = true;
                pass &= probe(step, count, mode, has_old);
                if (mode != REPLACE && (step == EXCLUSIVE_MOVE || step == LINK || step == STAGE_COLLISION))
                    pass &= probe(step, count, mode, true);
            }
            pass &= probe(READ_OPEN, count, REPLACE, true);
            pass &= probe(READ, count, REPLACE, true);
        }
        pass &= probe(WRITE, 12, mode, true);
        pass &= probe(FLUSH, 12, mode, true);
    }
    printf("%s EINTR: %u cases %s\n",
#if defined(FILESAVE_DARWIN_SHIM)
           "simulated Darwin",
#else
           "Linux",
#endif
           completed, pass ? "passed" : "ran (failures above)");
    return !pass;
}
