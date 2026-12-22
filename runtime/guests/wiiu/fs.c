#include "wiiu.h"

#include <relift/datacheck.h>
#include <relift/filesave.h>
#include <relift/settings.h>
#include "hostio_win.h"
#include "save_journal.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#define FSA_PATH_SIZE 0x280u
#define FSA_STAT_SIZE 0x64u

enum {
    FSA_EXISTS = -0x30016, FSA_NOT_FOUND = -0x30017, FSA_NOT_EMPTY = -0x30018,
    FSA_PERMISSION = -0x3001a, FSA_FULL = -0x3001c, FSA_UNSUPPORTED = -0x30020,
    FSA_PARAM = -0x30021, FSA_PATH = -0x30022, FSA_BUFFER = -0x30023,
    FSA_HANDLE = -0x30026, FSA_NOT_FILE = -0x30028, FSA_RANGE = -0x3002b,
    FSA_RESOURCE = -0x3002c, FSA_IO = -0x30041,
};

enum { CONTENT = -1, ACCOUNT, COMMON, SAVE_ROOTS };

typedef struct wiiu_file {
    FILE *stream;
    int root;
    bool read, write;
} wiiu_file;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static const char *content;
static uint32_t account;
static uint64_t title;
static char save_key[sizeof "wiiu-" + 64];
static rl_save_mount *mounts[SAVE_ROOTS];
static wiiu_file *files;
static size_t capacity;
static bool save_initialized;

static uint32_t arg(const rl_ctx *c, unsigned n) { return (uint32_t)c->r[3 + n]; }
static uint64_t result(rl_ctx *c, int status)
{
    c->r[3] = (uint32_t)status;
    return c->lr;
}

void rl_wiiu_fs_init(const uint8_t *image, size_t size, const rl_wiiu_options *options)
{
    account = options && options->account_id ? options->account_id : 0x80000001u;
    content = options ? options->content_dir : NULL;
    title = options && options->title_id ? options->title_id : RL_WIIU_TITLE_ID;
    if (options && options->title_id) {
        snprintf(save_key, sizeof save_key, "wiiu-%016" PRIx64, title);
    } else {
        memcpy(save_key, "wiiu-", 5);
        rl_data_sha256(image, size, save_key + 5);
    }
}

uint64_t rl_wiiu_title_id(void) { return title; }

bool rl_wiiu_fs_shutdown(void)
{
    bool ok = true;
    pthread_mutex_lock(&lock);
    for (size_t i = 1; i < capacity; ++i)
        if (files[i].stream && fclose(files[i].stream))
            ok = false;
    free(files);
    files = NULL;
    capacity = 0;
    for (unsigned i = 0; i < SAVE_ROOTS; ++i) {
        if (mounts[i])
            rl_save_close(mounts[i]);
        mounts[i] = NULL;
    }
    content = NULL;
    save_initialized = false;
    pthread_mutex_unlock(&lock);
    return ok;
}

static int host_error(int error)
{
    switch (error) {
    case ENOENT: case ENOTDIR: return FSA_NOT_FOUND;
    case EEXIST: return FSA_EXISTS;
    case EISDIR: return FSA_NOT_FILE;
    case ENOTEMPTY: return FSA_NOT_EMPTY;
    case EACCES: case EPERM: case EROFS: return FSA_PERMISSION;
    case ENOSPC: return FSA_FULL;
    case ENAMETOOLONG: return FSA_PATH;
    case ENOMEM: case EMFILE: case ENFILE: return FSA_RESOURCE;
    default: return FSA_IO;
    }
}

static bool read_text(const uint8_t *mem, uint32_t at, char *out, size_t length)
{
    if (!at)
        return false;
    for (size_t i = 0; i < length; ++i) {
        uint64_t byte = (uint64_t)at + i;
        if (!rl_wiiu_span(byte, 1, RL_VM_R))
            return false;
        if (!(out[i] = (char)mem[byte]))
            return true;
    }
    return false;
}

static bool prefix(const char *path, const char *match, const char **rest)
{
    size_t n = strlen(match);
    if (strncmp(path, match, n) || (path[n] && path[n] != '/'))
        return false;
    *rest = path + n;
    return true;
}

static int mount_save(int root)
{
    if (mounts[root])
        return 0;
    char name[sizeof save_key + 16], path[PATH_MAX];
    int length = root == COMMON ? snprintf(name, sizeof name, "%s-common", save_key)
                                : snprintf(name, sizeof name, "%s-%08" PRIx32, save_key, account);
    if (length < 0 || (size_t)length >= sizeof name || !rl_file_save_path(path, sizeof path, name, ""))
        return FSA_PATH;
    if (!rl_file_save_make_parents(path))
        return host_error(errno);
    int error = rl_save_open(path, RL_SAVE_JOURNALED, &mounts[root]);
    return error ? host_error(error) : 0;
}


static int split_path(const char *path, int *root, const char **rest)
{
    char user_path[sizeof "/vol/save/12345678"];
    snprintf(user_path, sizeof user_path, "/vol/save/%08" PRIx32, account);
    if (prefix(path, "/vol/content", rest))
        *root = CONTENT;
    else if (prefix(path, "/vol/save/common", rest))
        *root = COMMON;
    else if (prefix(path, user_path, rest))
        *root = ACCOUNT;
    else
        return FSA_NOT_FOUND;
    while (**rest == '/')
        ++*rest;
    return 0;
}

static int resolve_path(const char *guest, bool write, int *root, char *path, size_t capacity_bytes)
{
    const char *rest;
    int status = split_path(guest, root, &rest);
    if (status)
        return status;
    if (*root == CONTENT && write)
        return FSA_PERMISSION;
    const char *base = content;
    if (*root != CONTENT) {
        status = mount_save(*root);
        if (status)
            return status;
        base = rl_save_root(mounts[*root]);
    }
    if (!base || !*base)
        return FSA_NOT_FOUND;
    size_t used = strlen(base);
    if (used >= capacity_bytes)
        return FSA_PATH;
    memcpy(path, base, used + 1);
    while (*rest) {
        const char *end = strchr(rest, '/');
        size_t n = end ? (size_t)(end - rest) : strlen(rest);
        if (!n || rest[n - 1] == '.' || rest[n - 1] == ' ' || n + 1 >= capacity_bytes - used)
            return FSA_PATH;
        if (memchr(rest, '\\', n) || memchr(rest, ':', n))
            return FSA_PATH;
        path[used++] = '/';
        memcpy(path + used, rest, n);
        used += n;
        path[used] = 0;
        while (end && *end == '/')
            ++end;
        struct stat st;
        if (lstat(path, &st) == 0) {
            if (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode))
                return FSA_PATH;
        } else if (errno != ENOENT || (end && *end)) {
            return host_error(errno);
        }
        rest = end ? end : rest + n;
    }
    return 0;
}

static int reserve_file(void)
{
    for (size_t i = 1; i < capacity; ++i)
        if (!files[i].stream)
            return (int)i;
    size_t next = capacity ? capacity * 2 : 8, usable = SIZE_MAX / sizeof *files;
    if (usable > INT32_MAX)
        usable = INT32_MAX;
    if (next > usable)
        next = usable;
    if (next <= capacity)
        return FSA_RESOURCE;
    wiiu_file *p = realloc(files, next * sizeof *p);
    if (!p)
        return FSA_RESOURCE;
    size_t slot = capacity ? capacity : 1;
    memset(p + capacity, 0, (next - capacity) * sizeof *p);
    files = p;
    capacity = next;
    return (int)slot;
}

static wiiu_file *find_file(uint32_t handle)
{
    return handle && handle < capacity && files[handle].stream ? &files[handle] : NULL;
}

static const char *file_mode(const char *mode, bool *read, bool *write)
{
    if (!strcmp(mode, "r") || !strcmp(mode, "rb")) {
        *read = true;
        return "rb";
    }
    if (!mode[0] || !strchr("rwa", mode[0]))
        return NULL;
    bool update = false, binary = false;
    for (const char *p = mode + 1; *p; ++p) {
        if (*p == '+' && !update)
            update = true;
        else if (*p == 'b' && !binary)
            binary = true;
        else
            return NULL;
    }
    *write = true;
    *read = update;
    switch (mode[0]) {
    case 'r': return update ? "rb+" : NULL;
    case 'w': return update ? "wb+" : "wb";
    default: return update ? "ab+" : "ab";
    }
}

static int open_file(const char *guest, const char *mode, uint8_t *mem, uint32_t out)
{
    bool read = false, write = false;
    const char *hm = file_mode(mode, &read, &write);
    if (!hm)
        return FSA_PARAM;
    if (!rl_wiiu_span(out, 4, RL_VM_W))
        return FSA_BUFFER;
    char path[PATH_MAX];
    int root, status = resolve_path(guest, write, &root, path, sizeof path);
    if (status)
        return status;
    struct stat st;
    if (!stat(path, &st) && !S_ISREG(st.st_mode))
        return FSA_NOT_FILE;
    int handle = reserve_file();
    if (handle < 0)
        return handle;
    FILE *f = fopen(path, hm);
    if (!f)
        return host_error(errno);
    files[handle] = (wiiu_file){f, root, read, write};
    rl_wiiu_st32(mem, out, (uint32_t)handle);
    return 0;
}

static uint64_t fsa_open(rl_ctx *c, uint8_t *mem)
{
    char guest[FSA_PATH_SIZE], mode[4];
    if (!read_text(mem, arg(c, 1), guest, sizeof guest) || !read_text(mem, arg(c, 2), mode, sizeof mode))
        return result(c, FSA_PARAM);
    if (arg(c, 4) || arg(c, 5))
        return result(c, FSA_UNSUPPORTED);
    pthread_mutex_lock(&lock);
    int status = open_file(guest, mode, mem, arg(c, 6));
    pthread_mutex_unlock(&lock);
    return result(c, status);
}

static int close_file(uint32_t handle)
{
    wiiu_file *f = find_file(handle);
    if (!f)
        return FSA_HANDLE;
    int status = fclose(f->stream) ? host_error(errno) : 0;
    f->stream = NULL;
    return status;
}

static uint64_t fsa_close(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    pthread_mutex_lock(&lock);
    int status = close_file(arg(c, 1));
    pthread_mutex_unlock(&lock);
    return result(c, status);
}

static int transfer_file(uint8_t *mem, uint32_t at, uint32_t size, uint32_t count, uint32_t handle, bool write)
{
    wiiu_file *f = find_file(handle);
    if (!f)
        return FSA_HANDLE;
    if (!(write ? f->write : f->read))
        return FSA_PERMISSION;
    if (!size || !count)
        return 0;
    if (count > INT32_MAX || !rl_wiiu_span(at, (uint64_t)size * count, write ? RL_VM_R : RL_VM_W))
        return FSA_BUFFER;
    size_t n = write ? fwrite(mem + at, size, count, f->stream) : fread(mem + at, size, count, f->stream);
    if (ferror(f->stream)) {
        int status = host_error(errno);
        clearerr(f->stream);
        return status;
    }
    return (int)n;
}

static uint64_t fsa_transfer(rl_ctx *c, uint8_t *mem, bool write)
{
    pthread_mutex_lock(&lock);
    int status = transfer_file(mem, arg(c, 1), arg(c, 2), arg(c, 3), arg(c, 4), write);
    pthread_mutex_unlock(&lock);
    return result(c, status);
}
static uint64_t fsa_read(rl_ctx *c, uint8_t *mem) { return fsa_transfer(c, mem, false); }
static uint64_t fsa_write(rl_ctx *c, uint8_t *mem) { return fsa_transfer(c, mem, true); }

static uint64_t fsa_seek(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    pthread_mutex_lock(&lock);
    wiiu_file *f = find_file(arg(c, 1));
    int status = !f ? FSA_HANDLE : fseeko(f->stream, (off_t)arg(c, 2), SEEK_SET) ? host_error(errno) : 0;
    pthread_mutex_unlock(&lock);
    return result(c, status);
}

static uint64_t fsa_flush_file(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    pthread_mutex_lock(&lock);
    wiiu_file *f = find_file(arg(c, 1));
    int status = !f ? FSA_HANDLE : f->write && fflush(f->stream) ? host_error(errno) : 0;
    pthread_mutex_unlock(&lock);
    return result(c, status);
}

static int commit_root(int root)
{
    if (root == CONTENT)
        return FSA_PERMISSION;
    int status = mount_save(root);
    if (status)
        return status;
    for (size_t i = 1; i < capacity; ++i)
        if (files[i].stream && files[i].root == root && files[i].write && fflush(files[i].stream))
            return host_error(errno);
    int error = rl_save_commit(mounts[root]);
    return error ? host_error(error) : 0;
}

static uint64_t fsa_commit(rl_ctx *c, uint8_t *mem)
{
    char guest[FSA_PATH_SIZE];
    int root;
    const char *rest;
    if (!read_text(mem, arg(c, 1), guest, sizeof guest))
        return result(c, FSA_PATH);
    int status = split_path(guest, &root, &rest);
    if (status || *rest)
        return result(c, status ? status : FSA_PATH);
    pthread_mutex_lock(&lock);
    status = commit_root(root);
    pthread_mutex_unlock(&lock);
    return result(c, status);
}

static int put_stat(uint8_t *mem, uint32_t at, const struct stat *sb, int root)
{
    if (!rl_wiiu_span(at, FSA_STAT_SIZE, RL_VM_W))
        return FSA_BUFFER;
    if ((uint64_t)sb->st_size > UINT32_MAX)
        return FSA_RANGE;
    memset(mem + at, 0, FSA_STAT_SIZE);
    rl_wiiu_st32(mem, at, S_ISDIR(sb->st_mode) ? 0x80000000u : 0x01000000u);
    rl_wiiu_st32(mem, at + 4, root == CONTENT ? 0x444 : 0x666);
    rl_wiiu_st32(mem, at + 0x10, (uint32_t)sb->st_size);
    rl_wiiu_st32(mem, at + 0x14, (uint32_t)sb->st_size);
    return 0;
}

static uint64_t fsa_stat_file(rl_ctx *c, uint8_t *mem)
{
    pthread_mutex_lock(&lock);
    wiiu_file *f = find_file(arg(c, 1));
    struct stat st;
    int status = !f ? FSA_HANDLE : fstat(fileno(f->stream), &st) ? host_error(errno) : put_stat(mem, arg(c, 2), &st, f->root);
    pthread_mutex_unlock(&lock);
    return result(c, status);
}

static uint64_t fsa_stat(rl_ctx *c, uint8_t *mem)
{
    char guest[FSA_PATH_SIZE], path[PATH_MAX];
    if (!read_text(mem, arg(c, 1), guest, sizeof guest))
        return result(c, FSA_PATH);
    int root;
    struct stat st;
    pthread_mutex_lock(&lock);
    int status = resolve_path(guest, false, &root, path, sizeof path);
    if (!status)
        status = stat(path, &st) ? host_error(errno) : put_stat(mem, arg(c, 2), &st, root);
    pthread_mutex_unlock(&lock);
    return result(c, status);
}

typedef enum path_op { MAKE_DIR, REMOVE, RENAME } path_op;

static uint64_t fsa_path_op(rl_ctx *c, uint8_t *mem, path_op op)
{
    char guest[FSA_PATH_SIZE], path[PATH_MAX], to[PATH_MAX];
    if (!read_text(mem, arg(c, 1), guest, sizeof guest))
        return result(c, FSA_PATH);
    int root;
    const char *rest;
    int status = split_path(guest, &root, &rest);
    if (status || !*rest)
        return result(c, status ? status : FSA_PATH);
    pthread_mutex_lock(&lock);
    status = resolve_path(guest, true, &root, path, sizeof path);
    if (!status && op == RENAME) {
        if (!read_text(mem, arg(c, 2), guest, sizeof guest))
            status = FSA_PATH;
        else {
            int target;
            status = split_path(guest, &target, &rest);
            if (!status && (!*rest || target != root))
                status = FSA_PERMISSION;
            if (!status)
                status = resolve_path(guest, true, &target, to, sizeof to);
        }
    }
    if (!status) {
        int rc = op == MAKE_DIR ? mkdir(path, 0777) : op == REMOVE ? remove(path) : rename(path, to);
        if (rc)
            status = host_error(errno);
    }
    pthread_mutex_unlock(&lock);
    return result(c, status);
}
static uint64_t fsa_mkdir(rl_ctx *c, uint8_t *mem) { return fsa_path_op(c, mem, MAKE_DIR); }
static uint64_t fsa_remove(rl_ctx *c, uint8_t *mem) { return fsa_path_op(c, mem, REMOVE); }
static uint64_t fsa_rename(rl_ctx *c, uint8_t *mem) { return fsa_path_op(c, mem, RENAME); }

static int fs_status(int status)
{
    switch (status) {
    case FSA_EXISTS: return -5;
    case FSA_NOT_FOUND: return -6;
    case FSA_NOT_FILE: return -7;
    case FSA_PERMISSION: return -10;
    case FSA_RANGE: return -11;
    case FSA_FULL: return -12;
    case FSA_UNSUPPORTED: return -14;
    case FSA_IO: return -17;
    case FSA_RESOURCE: return -3;
    default: return status >= 0 ? status : -0x400;
    }
}

static int slot_root(uint8_t slot)
{
    if (slot == 1)
        return ACCOUNT;
    return slot == 0xff ? COMMON : FSA_NOT_FOUND;
}

static uint64_t save_init(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    pthread_mutex_lock(&lock);
    save_initialized = true;
    pthread_mutex_unlock(&lock);
    return result(c, 0);
}

static uint64_t save_shutdown(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    pthread_mutex_lock(&lock);
    save_initialized = false;
    pthread_mutex_unlock(&lock);
    return c->lr;
}

static int init_save_root(int root)
{
    pthread_mutex_lock(&lock);
    int status = !save_initialized ? FSA_NOT_FOUND : root < 0 ? root : mount_save(root);
    pthread_mutex_unlock(&lock);
    return fs_status(status);
}

static uint64_t save_init_dir(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return result(c, init_save_root(slot_root((uint8_t)arg(c, 0))));
}

static uint64_t save_init_common(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return result(c, init_save_root(COMMON));
}

static uint64_t save_open(rl_ctx *c, uint8_t *mem)
{
    int root = slot_root((uint8_t)arg(c, 2));
    if (root < 0)
        return result(c, fs_status(root));
    char name[FSA_PATH_SIZE], guest[FSA_PATH_SIZE], mode[4];
    if (!read_text(mem, arg(c, 3), name, sizeof name) || !read_text(mem, arg(c, 4), mode, sizeof mode))
        return result(c, fs_status(FSA_PARAM));
    int n = root == COMMON ? snprintf(guest, sizeof guest, "/vol/save/common/%s", name)
                           : snprintf(guest, sizeof guest, "/vol/save/%08" PRIx32 "/%s", account, name);
    if (n < 0 || (size_t)n >= sizeof guest)
        return result(c, fs_status(FSA_PATH));
    pthread_mutex_lock(&lock);
    int status = save_initialized ? open_file(guest, mode, mem, arg(c, 5)) : FSA_NOT_FOUND;
    pthread_mutex_unlock(&lock);
    return result(c, fs_status(status));
}

static uint64_t save_flush(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int root = slot_root((uint8_t)arg(c, 2));
    pthread_mutex_lock(&lock);
    int status = !save_initialized ? FSA_NOT_FOUND : root < 0 ? root : commit_root(root);
    pthread_mutex_unlock(&lock);
    return result(c, fs_status(status));
}

static uint64_t fs_transfer(rl_ctx *c, uint8_t *mem, bool write)
{
    if (arg(c, 6))
        return result(c, fs_status(FSA_UNSUPPORTED));
    pthread_mutex_lock(&lock);
    int status = transfer_file(mem, arg(c, 2), arg(c, 3), arg(c, 4), arg(c, 5), write);
    pthread_mutex_unlock(&lock);
    return result(c, fs_status(status));
}
static uint64_t fs_read(rl_ctx *c, uint8_t *mem) { return fs_transfer(c, mem, false); }
static uint64_t fs_write(rl_ctx *c, uint8_t *mem) { return fs_transfer(c, mem, true); }

static uint64_t fs_close(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    pthread_mutex_lock(&lock);
    int status = close_file(arg(c, 2));
    pthread_mutex_unlock(&lock);
    return result(c, fs_status(status));
}

rl_fn rl_wiiu_fs_find(const char *name)
{
    static const struct { const char *name; rl_fn fn; } g_fns[] = {
        {"FSAOpenFileEx", fsa_open}, {"FSACloseFile", fsa_close},
        {"FSAReadFile", fsa_read}, {"FSAWriteFile", fsa_write}, {"FSASetPosFile", fsa_seek},
        {"FSAGetStatFile", fsa_stat_file}, {"FSAGetStat", fsa_stat},
        {"FSAFlushFile", fsa_flush_file}, {"FSAFlushQuota", fsa_commit},
        {"FSAMakeDir", fsa_mkdir}, {"FSARemove", fsa_remove}, {"FSARename", fsa_rename},
        {"SAVEInit", save_init}, {"SAVEShutdown", save_shutdown}, {"SAVEInitSaveDir", save_init_dir},
        {"SAVEInitAccountSaveDir", save_init_dir}, {"SAVEInitCommonSaveDir", save_init_common},
        {"SAVEOpenFile", save_open}, {"SAVEFlushQuota", save_flush},
        {"FSReadFile", fs_read}, {"FSWriteFile", fs_write}, {"FSCloseFile", fs_close},
    };
    for (size_t i = 0; i < sizeof g_fns / sizeof *g_fns; ++i)
        if (!strcmp(name, g_fns[i].name))
            return g_fns[i].fn;
    return NULL;
}
