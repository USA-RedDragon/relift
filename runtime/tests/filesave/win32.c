/* Exercise the production Win32 writer on Linux. These shims model only the
 * APIs and path constraints used here; the cross-compile checks the real ABI. */
#include "core.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "direct.h"
#include "io.h"
#include "windows.h"

static const char old[] = "old image", next[] = "different new image";
static const char target[] = "C:/game/cart.sav", disk[] = "cart.sav", temp[] = "stage.tmp";
static unsigned allocs, fail_alloc, late_allocs, deletes;
static bool armed, created, fail_write, fail_delete, saw_exclusive, saw_verbatim;
static const wchar_t *prefix;

void *__real_malloc(size_t);
void *__wrap_malloc(size_t n)
{
    if (armed) {
        if (created)
            late_allocs++;
        if (++allocs == fail_alloc) {
            errno = ENOMEM;
            return NULL;
        }
    }
    return __real_malloc(n);
}

size_t __real_fwrite(const void *, size_t, size_t, FILE *);
size_t __wrap_fwrite(const void *buf, size_t n, size_t count, FILE *f)
{
    if (armed && fail_write) {
        errno = EIO;
        count /= 2;
    }
    return __real_fwrite(buf, n, count, f);
}

int MultiByteToWideChar(unsigned cp, DWORD flags, const char *s, int n, wchar_t *out, int cap)
{
    assert((cp == CP_ACP || cp == CP_UTF8) && n == -1);
    (void)flags;
    int size = (int)strlen(s) + 1;
    if (!out)
        return size;
    if (cap < size)
        return 0;
    for (int i = 0; i < size; i++)
        out[i] = (unsigned char)s[i];
    return size;
}

int WideCharToMultiByte(unsigned cp, DWORD flags, const wchar_t *s, int n, char *out, int cap,
                        const char *fallback, int *used_fallback)
{
    assert(cp == CP_UTF8 && n == -1 && !fallback && !used_fallback);
    (void)flags;
    int size = (int)wcslen(s) + 1;
    if (!out)
        return size;
    if (cap < size)
        return 0;
    for (int i = 0; i < size; i++)
        out[i] = (char)s[i];
    return size;
}

DWORD GetFullPathNameW(const wchar_t *in, DWORD capacity, wchar_t *out, wchar_t **file)
{
    assert(!file && in[0]);
    bool absolute = in[1] == L':' || in[0] == L'\\';
    const wchar_t cwd[] = L"C:\\game\\";
    size_t base = absolute ? 0 : wcslen(cwd), n = base + wcslen(in);
    if (capacity <= n)
        return (DWORD)(n + 1);
    wmemcpy(out, cwd, base);
    for (size_t i = 0; in[i]; i++)
        out[base + i] = in[i] == L'/' ? L'\\' : in[i];
    out[n] = L'\0';
    return (DWORD)n;
}

static bool acceptable(const wchar_t *path)
{
    bool verbatim = wcsncmp(path, L"\\\\?\\", 4) == 0;
    if (verbatim && wcschr(path, L'/'))
        return false;
    if (wcslen(path) >= MAX_PATH) {
        if (!prefix || wcsncmp(path, prefix, wcslen(prefix))) {
            errno = ENAMETOOLONG;
            return false;
        }
        saw_verbatim = true;
    }
    return true;
}

static const char *mapped(const wchar_t *path)
{
    size_t n = wcslen(path);
    return n >= 4 && !wcscmp(path + n - 4, L".tmp") ? temp : disk;
}

FILE *_wfopen(const wchar_t *path, const wchar_t *mode)
{
    if (!acceptable(path))
        return NULL;
    const char *name = mapped(path);
    FILE *f = fopen(name, mode[0] == L'r' ? "rb" : "wb");
    if (f && name == temp && mode[0] == L'w')
        created = true;
    return f;
}

int _wopen(const wchar_t *path, int flags, ...)
{
    assert(mapped(path) == temp);
    saw_exclusive = (flags & (_O_EXCL | _O_CREAT)) == (_O_EXCL | _O_CREAT);
    if (!acceptable(path))
        return -1;
    int fd = open(temp, O_WRONLY | O_CREAT | (saw_exclusive ? O_EXCL : O_TRUNC), 0600);
    if (fd >= 0)
        created = true;
    return fd;
}

int _wremove(const wchar_t *path)
{
    assert(mapped(path) == temp);
    deletes++;
    if (fail_delete) {
        errno = EACCES;
        return -1;
    }
    return acceptable(path) ? unlink(temp) : -1;
}

int _wmkdir(const wchar_t *path) { return acceptable(path) ? 0 : -1; }
int FlushFileBuffers(HANDLE h) { return fsync((int)(intptr_t)h) == 0; }
int MoveFileExW(const wchar_t *from, const wchar_t *to, DWORD flags)
{
    assert(flags == (MOVEFILE_WRITE_THROUGH | MOVEFILE_REPLACE_EXISTING));
    assert(mapped(from) == temp && mapped(to) == disk);
    return acceptable(from) && acceptable(to) && rename(temp, disk) == 0;
}

static void seed(const char *name)
{
    FILE *f = fopen(name, "wb");
    assert(f && fputs(old, f) >= 0 && fclose(f) == 0);
}

static bool matches(FILE *f, const char *want)
{
    if (!f)
        return false;
    char buf[sizeof next + 1];
    size_t n = fread(buf, 1, sizeof buf, f);
    return fclose(f) == 0 && n == strlen(want) && !memcmp(buf, want, n);
}

static bool report(bool passed, const char *label)
{
    if (!passed)
        fprintf(stderr, "Win32 shim: %s\n", label);
    return passed;
}

static rl_file_save_result write_image(const char *path)
{
    allocs = late_allocs = deletes = 0;
    created = saw_exclusive = saw_verbatim = false;
    armed = true;
    rl_file_save_result result = rl_file_save_write(path, next, strlen(next));
    armed = false;
    return result;
}

static bool absent(void) { return access(temp, F_OK) == -1 && errno == ENOENT; }

int main(void)
{
    bool pass = true;
    seed(disk);
    rl_file_save_result result = write_image(target);
    unsigned allocations = allocs;
    pass &= report(result == RL_FILE_SAVE_COMMITTED && matches(fopen(disk, "rb"), next) && absent() &&
                   !late_allocs && saw_exclusive, "success must preallocate both paths and create exclusively");
    for (fail_alloc = 1; fail_alloc <= allocations; fail_alloc++) {
        seed(disk);
        result = write_image(target);
        bool intact = matches(fopen(disk, "rb"), old), clean = absent();
        if (result != RL_FILE_SAVE_FAILED || !intact || !clean || created) {
            fprintf(stderr, "Win32 shim: allocation %u outcome=%d old=%d clean=%d opened=%d\n",
                    fail_alloc, result, intact, clean, created);
            pass = false;
        }
        if (!clean)
            assert(unlink(temp) == 0);
    }
    fail_alloc = 0;
    seed(disk);
    seed(temp);
    result = write_image(target);
    bool their_temp = matches(fopen(temp, "rb"), old);
    pass &= report(result == RL_FILE_SAVE_FAILED && their_temp && matches(fopen(disk, "rb"), old) && !deletes,
                   "collision must not truncate or delete another writer's temporary");
    if (access(temp, F_OK) == 0)
        assert(unlink(temp) == 0);

    seed(disk);
    fail_write = true;
    result = write_image(target);
    pass &= report(result == RL_FILE_SAVE_FAILED && deletes == 1 && !late_allocs && absent() && matches(fopen(disk, "rb"), old),
                   "partial write must clean up without allocating");
    fail_delete = true;
    result = write_image(target);
    int error = errno;
    pass &= report(result == RL_FILE_SAVE_CLEANUP_FAILED && error == EACCES && deletes == 1 && !absent() && matches(fopen(disk, "rb"), old),
                   "a genuine delete failure must be reported separately with its errno");
    assert(unlink(temp) == 0);
    fail_write = fail_delete = false;

    const char *const bases[] = { "C:/game/", "//server/share/", "\\\\?\\C:\\game\\", "relative/" };
    const wchar_t *const prefixes[] = { L"\\\\?\\C:\\game\\", L"\\\\?\\UNC\\server\\share\\",
        L"\\\\?\\C:\\game\\", L"\\\\?\\C:\\game\\relative\\" };
    for (size_t i = 0; i < sizeof bases / sizeof *bases; i++) {
        char long_path[5000], converted[sizeof long_path];
        strcpy(long_path, bases[i]);
        for (unsigned j = 0; j < 280; j++)
            strcat(long_path, "long-save-dir-01/");
        strcat(long_path, "cart.sav");
        prefix = prefixes[i];
        pass &= report(rl_file_save_cli_path(converted, sizeof converted, long_path) && !strcmp(converted, long_path),
                       "CLI path longer than 4096 UTF-16 units must round-trip");
        seed(disk);
        result = write_image(long_path);
        pass &= report(result == RL_FILE_SAVE_COMMITTED && saw_verbatim && absent() && matches(rl_file_save_open(long_path), next),
                       bases[i]);
    }
    assert(unlink(disk) == 0);
    return pass ? 0 : 1;
}
