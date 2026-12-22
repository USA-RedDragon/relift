/* Read-only C: capability. Never concatenate a guest path with a host path.
 * Each component is opened relative to an already pinned directory. */
#include <dirent.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <sys/stat.h>
#include <unistd.h>

enum { WIN_FILE_BASE = 0x7ff50000, WIN_SEARCH_BASE = 0x7ff60000 };
static int win_files_open(embed_image *im, const char *root)
{
    im->drive_c = 1 + open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    return im->drive_c ? SUCCESS : ARGUMENT;
}
static void win_file_drop(struct win_file *f)
{
    if (f->search)
        closedir(f->search);
    if (f->fd)
        close(f->fd - 1);
    memset(f, 0, sizeof *f);
}
static void win_files_close(embed_image *im)
{
    for (size_t i = 0; i < COUNT(im->files); ++i)
        win_file_drop(&im->files[i]);
    if (im->drive_c)
        close(im->drive_c - 1);
    if (im->trust_fd)
        close(im->trust_fd - 1);
}
static struct win_file *win_handle(rl_ctx *c, uint8_t *mem, uint64_t handle, int search)
{
    embed_image *im = c->thread->image;
    uint64_t i = handle - (search ? WIN_SEARCH_BASE : WIN_FILE_BASE);
    if (i < COUNT(im->files) && (search ? im->files[i].search != NULL : im->files[i].fd != 0))
        return &im->files[i];
    set_error(c, mem, 6);
    return NULL;
}
static struct win_file *win_free_file(rl_ctx *c, uint8_t *mem)
{
    embed_image *im = c->thread->image;
    for (size_t i = 0; i < COUNT(im->files); ++i)
        if (!im->files[i].fd && !im->files[i].search)
            return &im->files[i];
    set_error(c, mem, 4);
    return NULL;
}
static char win_fold(unsigned ch) { return (char)(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch); }
static int win_ascii_name(char *out, const char *name)
{
    for (unsigned i = 0; i < 256; ++i) {
        unsigned ch = (unsigned char)name[i];
        if (ch > 127 || ch == '\\' || ch == ':')
            return 0;
        out[i] = win_fold(ch);
        if (!ch)
            return 1;
    }
    return 0;
}
/* Resolve an ASCII subset of absolute DOS paths. A search leaves the last
 * component as a pattern. No UNC paths, NT devices, streams or parent steps. */
static int win_path_units(rl_ctx *c, uint8_t *mem, uint64_t addr, char *pattern, unsigned unit)
{
    embed_image *im = c->thread->image;
    char path[1024];
    size_t n;
    unsigned ch = 1;
    for (n = 0; n < sizeof path; ++n) {
        uint64_t p = addr + unit * n;
        if (p < addr || !embed_access(c, p, unit, 0, 1))
            return -1;
        ch = unit == 2 ? rl_ld16(mem, p) : mem[p];
        if (ch > 127 || (ch == ':' && n != 1))
            break;
        path[n] = ch == '\\' ? '/' : win_fold(ch);
        if (!ch)
            break;
    }
    if (n == sizeof path || n < 3 || ch || memcmp(path, "c:/", 3) || !im->drive_c) {
        set_error(c, mem, 3);
        return -1;
    }
    int fd = openat(im->drive_c - 1, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    char *part = path + 3;
    while (fd >= 0 && *part) {
        char *next = strchr(part, '/');
        if (next)
            *next++ = 0;
        if (!*part || !strcmp(part, "..") || !strcmp(part, ".") || strlen(part) >= 256)
            break;
        if (pattern && !next) {
            memcpy(pattern, part, strlen(part) + 1);
            return fd;
        }
        DIR *dir = fdopendir(fd);
        if (!dir)
            break;
        int child = -1;
        struct dirent *entry;
        while ((entry = readdir(dir))) {
            char folded[256];
            if (!win_ascii_name(folded, entry->d_name) || strcmp(part, folded))
                continue;
            struct stat st;
            if (!fstatat(fd, entry->d_name, &st, AT_SYMLINK_NOFOLLOW) &&
                (S_ISDIR(st.st_mode) || (!next && S_ISREG(st.st_mode))))
                child = openat(fd, entry->d_name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK |
                               (next ? O_DIRECTORY : 0));
            break;
        }
        closedir(dir);
        fd = child;
        if (!next)
            part += strlen(part);
        else
            part = next;
    }
    if (fd >= 0 && !*part && !pattern)
        return fd;
    if (fd >= 0)
        close(fd);
    set_error(c, mem, 2);
    return -1;
}
static int win_path(rl_ctx *c, uint8_t *mem, uint64_t addr, char *pattern)
{
    return win_path_units(c, mem, addr, pattern, 2);
}
static uint32_t win_attrs(const struct stat *st)
{
    return S_ISDIR(st->st_mode) ? 16 : (st->st_mode & 0222) ? 128 : 1;
}
SVC(svc_kernel32_GetFileAttributesW)
{
    int fd = win_path(c, mem, A(0), NULL);
    RET(UINT32_MAX);
    if (fd >= 0) {
        struct stat st;
        if (!fstat(fd, &st))
            RET(win_attrs(&st));
        close(fd);
    }
}
SVC(svc_kernel32_CreateFileW)
{
    RET(UINT64_MAX);
    if (((uint32_t)A(1) & ~UINT32_C(0x80120089)) || A(4) != 3 || (A(5) & 0x44000000)) {
        set_error(c, mem, 5);
        return;
    }
    struct win_file *f = win_free_file(c, mem);
    if (!f)
        return;
    int fd = win_path(c, mem, A(0), NULL);
    if (fd < 0)
        return;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) {
        close(fd);
        set_error(c, mem, 5);
        return;
    }
    f->fd = fd + 1;
    RET(WIN_FILE_BASE + (f - c->thread->image->files));
}
SVC(svc_kernel32_GetFileType) { RET(win_handle(c, mem, A(0), 0) ? 1 : 0); }
SVC(svc_kernel32_ReadFile)
{
    uint64_t buf = A(1), count = A(3);
    uint32_t len = A(2);
    RET(0);
    struct win_file *f = win_handle(c, mem, A(0), 0);
    if (!f)
        return;
    if (!count || A(4)) {
        set_error(c, mem, 87);
        return;
    }
    CHECK(count, 4, 1);
    CHECK(buf, len, 1);
    rl_st32(mem, count, 0);
    ssize_t n = len ? read(f->fd - 1, mem + buf, len) : 0;
    if (n < 0) {
        set_error(c, mem, 30);
        return;
    }
    rl_st32(mem, count, (uint32_t)n);
    RET(1);
}
static void win_size(rl_ctx *c, uint8_t *mem, int extended)
{
    uint64_t dst = A(1);
    struct win_file *f = win_handle(c, mem, A(0), 0);
    struct stat st;
    RET(extended ? 0 : UINT32_MAX);
    if (!f || fstat(f->fd - 1, &st))
        return;
    if (extended) {
        CHECK(dst, 8, 1);
        rl_st64(mem, dst, st.st_size);
        RET(1);
    } else {
        if (dst) {
            CHECK(dst, 4, 1);
            rl_st32(mem, dst, (uint64_t)st.st_size >> 32);
        }
        RET((uint32_t)st.st_size);
    }
}
SVC(svc_kernel32_GetFileSize) { win_size(c, mem, 0); }
SVC(svc_kernel32_GetFileSizeEx) { win_size(c, mem, 1); }
SVC(svc_kernel32_SetFilePointerEx)
{
    struct win_file *f = win_handle(c, mem, A(0), 0);
    uint64_t dst = A(2);
    unsigned mode = A(3);
    RET(0);
    if (!f)
        return;
    if (dst) {
        CHECK(dst, 8, 1);
    }
    static const int origins[] = {SEEK_SET, SEEK_CUR, SEEK_END};
    off_t pos = mode < COUNT(origins) ? lseek(f->fd - 1, (int64_t)A(1), origins[mode]) : -1;
    if (pos < 0) {
        set_error(c, mem, 87);
        return;
    }
    if (dst)
        rl_st64(mem, dst, pos);
    RET(1);
}
SVC(svc_kernel32_CloseHandle)
{
    uint64_t h = A(0);
    embed_image *im = c->thread->image;
    if (h - WIN_MUTEX_BASE < COUNT(im->mutex_handles)) {
        struct win_mutex **slot = &im->mutex_handles[h - WIN_MUTEX_BASE];
        if (!*slot) {
            set_error(c, mem, 6);
            RET(0);
            return;
        }
        --(*slot)->refs;
        *slot = NULL;
        RET(1);
        return;
    }
    if (h - 0x7ff40001 < im->nworkers && !im->workers[h - 0x7ff40001].closed) {
        im->workers[h - 0x7ff40001].closed = 1;
        RET(1);
        return;
    }
    struct win_file *f = win_handle(c, mem, h, 0);
    if (f)
        win_file_drop(f);
    RET(f != NULL);
}
static uint64_t win_filetime(time_t t) { return ((uint64_t)t + UINT64_C(11644473600)) * 10000000; }
static int win_next(struct win_file *f, uint8_t *mem, uint64_t dst)
{
    struct dirent *entry;
    while ((entry = readdir(f->search))) {
        char name[256];
        struct stat st;
        if (!win_ascii_name(name, entry->d_name) || !strcmp(name, ".") || !strcmp(name, "..") ||
            fnmatch(f->pattern, name, FNM_NOESCAPE) ||
            fstatat(dirfd(f->search), entry->d_name, &st, AT_SYMLINK_NOFOLLOW) ||
            !(S_ISREG(st.st_mode) || S_ISDIR(st.st_mode)))
            continue;
        memset(mem + dst, 0, 592);
        rl_st32(mem, dst, win_attrs(&st));
        rl_st64(mem, dst + 12, win_filetime(st.st_atime));
        rl_st64(mem, dst + 20, win_filetime(st.st_mtime));
        if (S_ISREG(st.st_mode)) {
            rl_st32(mem, dst + 28, (uint64_t)st.st_size >> 32);
            rl_st32(mem, dst + 32, (uint32_t)st.st_size);
        }
        for (size_t i = 0; name[i]; ++i)
            rl_st16(mem, dst + 44 + i * 2, entry->d_name[i]);
        return 1;
    }
    return 0;
}
static void win_first(rl_ctx *c, uint8_t *mem, uint64_t dst)
{
    RET(UINT64_MAX);
    CHECK(dst, 592, 1);
    struct win_file *f = win_free_file(c, mem);
    if (!f)
        return;
    int fd = win_path(c, mem, A(0), f->pattern);
    if (fd < 0)
        return;
    f->search = fdopendir(fd);
    if (!f->search) {
        close(fd);
        set_error(c, mem, 3);
    } else if (!win_next(f, mem, dst)) {
        win_file_drop(f);
        set_error(c, mem, 2);
    } else {
        RET(WIN_SEARCH_BASE + (f - c->thread->image->files));
    }
}
SVC(svc_kernel32_FindFirstFileW) { win_first(c, mem, A(1)); }
SVC(svc_kernel32_FindFirstFileExW)
{
    if (A(1) > 1 || A(3) || A(4) || (A(5) & ~UINT64_C(2))) {
        set_error(c, mem, 87);
        RET(UINT64_MAX);
    } else {
        win_first(c, mem, A(2));
    }
}
SVC(svc_kernel32_FindNextFileW)
{
    struct win_file *f = win_handle(c, mem, A(0), 1);
    uint64_t dst = A(1);
    RET(0);
    if (!f)
        return;
    CHECK(dst, 592, 1);
    if (win_next(f, mem, dst))
        RET(1);
    else
        set_error(c, mem, 18);
}
SVC(svc_kernel32_FindClose)
{
    struct win_file *f = win_handle(c, mem, A(0), 1);
    if (f)
        win_file_drop(f);
    RET(f != NULL);
}
