/**
 * @file fs.c
 * @brief fsp-srv (IFileSystemProxy) with the SD card file system on a host
 * directory: IFileSystem, IFile and IDirectory over POSIX calls. The data
 * storages are in fs_romfs.c.
 *
 * Command ids, argument layouts and results follow switchbrew.org
 * (Filesystem services), libnx (ISC) fs_sf.h and Atmosphere's result
 * numbers for nn::fs, read as specifications.
 */
#include "data_sha256.h"
#include "mod_save.h"
#include <pthread.h>
#include "fs_priv.h"
#include "hos.h"
#include "hos_fs.h"
#include "hos_mods.h"
#include "ipc.h"
#include "services.h"

#include <relift/settings.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if !defined(_WIN32)
#include <sys/statvfs.h>
#endif
#include <unistd.h>

/** @brief Size of a guest path buffer (FspPath) in bytes. */
#define FS_GUEST_PATH 0x301u
#include "fs_host.h"

/** @brief Size of one FsDirectoryEntry in bytes. */
#define FS_DIRENT_SIZE 0x310u
/** @brief Largest piece moved between a host file and guest memory in one step. */
#define FS_CHUNK 0x10000u

/** @brief File open mode bits (FsOpenMode). */
enum {
    FS_MODE_READ = 1,
    FS_MODE_WRITE = 2,
    FS_MODE_APPEND = 4
};

/** @brief Directory open mode bits (FsDirOpenMode). */
enum {
    FS_DIR_READ_DIRS = 1,
    FS_DIR_READ_FILES = 2,
    FS_DIR_NO_FILE_SIZE = 1u << 31
};

static char g_root[PATH_MAX];
static bool g_sdmc_follow_root;
static char g_save[PATH_MAX] = "./save";

typedef struct fs_mount {
    fs_handle root;
    rl_save_mount *save;
} fs_mount;

static rl_result need_write(const rl_ipc_req *r)
{
    const fs_mount *m = r->self->state;
    return m->save && rl_save_read_only(m->save) ? FS_WRITE_NOT_PERMITTED : KR_SUCCESS;
}

typedef struct fs_save fs_save;

typedef struct fs_save_path {
    struct fs_save_path *next;
    fs_save *save;
    unsigned handles;
    bool dirty;
    char relative[FS_GUEST_PATH];
} fs_save_path;

struct fs_save {
    rl_save_mount *journal;
    fs_save_path *paths;
    uint64_t user[2];
    char *mount;
};

typedef struct fs_save_event {
    struct fs_save_event *next;
    rl_mod_save_file file;
    rl_save_parent *parent;
} fs_save_event;

static pthread_mutex_t g_save_events_lock = PTHREAD_MUTEX_INITIALIZER;

static fs_save_path *save_path(fs_save *s, const char *relative)
{
    if (!s || !s->mount)
        return NULL;
    if (!*relative || strlen(relative) >= FS_GUEST_PATH)
        return NULL;
    for (fs_save_path *p = s->paths; p; p = p->next)
        if (!strcmp(p->relative, relative))
            return p;
    fs_save_path *path = calloc(1, sizeof *path);
    if (path) {
        path->save = s;
        strcpy(path->relative, relative);
        path->next = s->paths;
        s->paths = path;
    }
    return path;
}

static void save_dirty(fs_save_path *p)
{
    if (p && p->save && *p->relative)
        p->dirty = true;
}

static void save_clean_paths(fs_save *s)
{
    fs_save_path **pp = &s->paths;
    while (*pp) {
        fs_save_path *path = *pp;
        if (!path->handles && !path->dirty) {
            *pp = path->next;
            free(path);
        } else {
            pp = &path->next;
        }
    }
}

static void save_move(fs_save *s, const char *from, const char *to)
{
    if (!s || !s->mount)
        return;
    const char *source = from;
    size_t n = strlen(source);
    for (fs_save_path *p = s->paths; p; p = p->next) {
        if (!*p->relative || strncmp(p->relative, source, n) || (n && p->relative[n] && p->relative[n] != '/'))
            continue;
        if (!to) {
            p->relative[0] = 0;
            p->dirty = false;
        } else {
            char dest[FS_GUEST_PATH];
            int k = snprintf(dest, sizeof dest, "%s%s", to, p->relative + n);
            if (k >= 0 && (size_t)k < sizeof dest) {
                strcpy(p->relative, dest);
                p->dirty = true;
            } else {
                p->relative[0] = 0;
                p->dirty = false;
            }
        }
    }
    save_clean_paths(s);
}

static fs_save *mount_save(const rl_ipc_req *r)
{
    const fs_mount *m = r->self->state;
    return rl_save_context(m->save);
}

static rl_result fs_locked(rl_ipc_req *r, rl_result (*op)(rl_ipc_req *))
{
    bool tracked = mount_save(r) != NULL;
    if (tracked)
        pthread_mutex_lock(&g_save_events_lock);
    rl_result result = op(r);
    if (tracked)
        pthread_mutex_unlock(&g_save_events_lock);
    return result;
}

static rl_result errno_result(int e)
{
    switch (e) {
    case ENOENT:
    case ENOTDIR:
    case EISDIR:
    case ELOOP:
        return FS_PATH_NOT_FOUND;
    case ENOMEM:
    case EMFILE:
    case ENFILE:
        return KR_OUT_OF_RESOURCE;
    case EEXIST:
        return FS_PATH_ALREADY_EXISTS;
    case ENOTEMPTY:
        return FS_DIRECTORY_NOT_EMPTY;
    case EBUSY:
    case ETXTBSY:
        return FS_TARGET_LOCKED;
    case ENOSPC:
    case EDQUOT:
        return FS_USABLE_SPACE_NOT_ENOUGH;
    case ENAMETOOLONG:
        return FS_PATH_TOO_LONG;
    default:
        return FS_UNEXPECTED;
    }
}

typedef struct fs_parent {
    fs_handle dir;
    char path[FS_GUEST_PATH + 1];
    const char *leaf;
} fs_parent;

/** @brief Validates the whole guest path, then walks each ancestor without following links. */
static rl_result path_parent(const rl_ipc_req *r, uint32_t idx, fs_parent *out)
{
    char gp[FS_GUEST_PATH + 1];
    rl_ipc_buf b = rl_ipc_auto_in(r, idx);
    uint64_t len = b.size < FS_GUEST_PATH ? b.size : FS_GUEST_PATH;
    if (!len)
        return FS_INVALID_PATH;
    if (!rl_ipc_buf_read(&b, gp, len))
        return KR_INVALID_MEM_STATE;
    gp[len] = 0;
    if (len == FS_GUEST_PATH && strlen(gp) == len)
        return FS_PATH_TOO_LONG;
    if (gp[0] != '/')
        return FS_INVALID_PATH_FORMAT;

    char *end = out->path;
    const char *p = gp;
    while (*p) {
        while (*p == '/')
            p++;
        if (!*p)
            break;
        const char *e = p;
        while (*e && *e != '/')
            e++;
        size_t n = (size_t)(e - p);
        if (n == 2 && p[0] == '.' && p[1] == '.')
            return FS_INVALID_PATH;
        if (n != 1 || p[0] != '.') {
            memcpy(end, p, n);
            end += n;
            *end++ = 0;
        }
        p = e;
    }

    const fs_mount *m = r->self->state;
    fs_handle dir = fs_host_directory(m->root, ".");
    if (dir == FS_HANDLE_INVALID)
        return errno_result(errno);
    p = out->path;
    if (p == end)
        p = ".";
    else
        for (size_t n; p + (n = strlen(p) + 1) < end; p += n) {
            fs_handle next = fs_host_directory(dir, p);
            int error = errno;
            fs_host_close(dir);
            if (next == FS_HANDLE_INVALID)
                return errno_result(error);
            dir = next;
        }
    if (end == out->path)
        out->path[0] = 0;
    else
        for (char *q = out->path; q < p; q++) {
            q += strlen(q);
            *q = '/';
        }
    out->dir = dir;
    out->leaf = p;
    return KR_SUCCESS;
}

static rl_result entry_stat(const rl_ipc_req *r, fs_entry *entry)
{
    fs_parent p;
    rl_result rc = path_parent(r, 0, &p);
    if (rc != KR_SUCCESS)
        return rc;
    if (fs_host_stat(p.dir, p.leaf, entry))
        rc = errno_result(errno);
    else if (!entry->directory && !entry->regular)
        rc = FS_PATH_NOT_FOUND;
    fs_host_close(p.dir);
    return rc;
}

static rl_result create_file_impl(rl_ipc_req *r)
{
    if (need_write(r) != KR_SUCCESS)
        return need_write(r);
    struct {
        uint32_t option;
        uint32_t pad;
        uint64_t size;
    } in;
    fs_parent p;
    if (!rl_ipc_in(r, &in, sizeof in))
        return SF_RESULT_INVALID_HEADER;
    if (in.size > (uint64_t)INT64_MAX)
        return FS_INVALID_SIZE;
    rl_result rc = path_parent(r, 0, &p);
    if (rc != KR_SUCCESS)
        return rc;
    int fd = fs_host_file(p.dir, p.leaf, O_WRONLY | O_CREAT | O_EXCL);
    if (fd < 0)
        rc = errno_result(errno);
    else if (in.size && ftruncate(fd, (off_t)in.size) != 0) {
        rc = errno_result(errno);
        close(fd);
        fs_host_unlink(p.dir, p.leaf, false);
    } else {
        close(fd);
        save_dirty(save_path(mount_save(r), p.path));
    }
    fs_host_close(p.dir);
    return rc;
}

static rl_result delete_kind(rl_ipc_req *r, bool directory)
{
    rl_result rc = need_write(r);
    if (rc != KR_SUCCESS)
        return rc;
    fs_parent p;
    rc = path_parent(r, 0, &p);
    if (rc != KR_SUCCESS)
        return rc;
    fs_entry st;
    if (fs_host_stat(p.dir, p.leaf, &st))
        rc = errno_result(errno);
    else if (st.directory != directory || !strcmp(p.leaf, "."))
        rc = FS_PATH_NOT_FOUND;
    else if (fs_host_unlink(p.dir, p.leaf, directory))
        rc = errno_result(errno);
    else
        save_move(mount_save(r), p.path, NULL);
    fs_host_close(p.dir);
    return rc;
}

static rl_result delete_file_impl(rl_ipc_req *r) { return delete_kind(r, false); }
static rl_result delete_directory_impl(rl_ipc_req *r) { return delete_kind(r, true); }

static rl_result create_directory(rl_ipc_req *r)
{
    rl_result rc = need_write(r);
    if (rc != KR_SUCCESS)
        return rc;
    fs_parent p;
    rc = path_parent(r, 0, &p);
    if (rc != KR_SUCCESS)
        return rc;
    if (!strcmp(p.leaf, "."))
        rc = FS_PATH_ALREADY_EXISTS;
    else if (fs_host_mkdir(p.dir, p.leaf))
        rc = errno_result(errno);
    fs_host_close(p.dir);
    return rc;
}

/** @brief Removes directory contents without ever opening a link as a directory. */
static rl_result remove_tree(fs_handle parent, const char *name, bool keep_dir, fs_save *save, const char *path)
{
    fs_handle dir = fs_host_directory(parent, name);
    if (dir == FS_HANDLE_INVALID)
        return errno_result(errno);
    fs_iter it;
    rl_result rc = KR_SUCCESS;
    if (fs_iter_start(dir, &it)) {
        rc = errno_result(errno);
    } else {
        char child[FS_GUEST_PATH + 1];
        int n = 0;
        while (rc == KR_SUCCESS && (n = fs_iter_next(dir, &it, child)) > 0) {
            if (!strcmp(child, ".") || !strcmp(child, ".."))
                continue;
            fs_entry st;
            char relative[FS_GUEST_PATH];
            int len = snprintf(relative, sizeof relative, "%s%s%s", path, *path ? "/" : "", child);
            if (len < 0 || (size_t)len >= sizeof relative)
                rc = FS_PATH_TOO_LONG;
            else if (fs_host_stat(dir, child, &st))
                rc = errno_result(errno);
            else if (st.directory)
                rc = remove_tree(dir, child, false, save, relative);
            else if (fs_host_unlink(dir, child, false))
                rc = errno_result(errno);
            else
                save_move(save, relative, NULL);
        }
        if (n < 0)
            rc = errno_result(errno);
        fs_iter_end(&it);
    }
    fs_host_close(dir);
    if (rc == KR_SUCCESS && !keep_dir && fs_host_unlink(parent, name, true))
        rc = errno_result(errno);
    return rc;
}

static rl_result remove_directory_contents(rl_ipc_req *r, bool keep_dir)
{
    rl_result rc = need_write(r);
    if (rc != KR_SUCCESS)
        return rc;
    fs_parent p;
    rc = path_parent(r, 0, &p);
    if (rc == KR_SUCCESS) {
        rc = !keep_dir && !strcmp(p.leaf, ".") ? FS_PATH_NOT_FOUND :
             remove_tree(p.dir, p.leaf, keep_dir, mount_save(r), p.path);
        fs_host_close(p.dir);
    }
    return rc;
}

static rl_result delete_directory_recursively_impl(rl_ipc_req *r) { return remove_directory_contents(r, false); }
static rl_result clean_directory_recursively_impl(rl_ipc_req *r) { return remove_directory_contents(r, true); }

static rl_result rename_kind(rl_ipc_req *r, bool want_dir)
{
    rl_result rc = need_write(r);
    if (rc != KR_SUCCESS)
        return rc;
    fs_parent from, to;
    rc = path_parent(r, 0, &from);
    if (rc != KR_SUCCESS)
        return rc;
    rc = path_parent(r, 1, &to);
    if (rc == KR_SUCCESS) {
        fs_entry st;
        if (fs_host_stat(from.dir, from.leaf, &st))
            rc = errno_result(errno);
        else if (!(want_dir ? st.directory : st.regular) || !strcmp(from.leaf, "."))
            rc = FS_PATH_NOT_FOUND;
        else if (fs_host_stat(to.dir, to.leaf, &st) == 0)
            rc = FS_PATH_ALREADY_EXISTS;
        else if (errno != ENOENT || fs_host_rename(from.dir, from.leaf, to.dir, to.leaf))
            rc = errno_result(errno);
        else {
            save_move(mount_save(r), from.path, to.path);
            if (!want_dir)
                save_dirty(save_path(mount_save(r), to.path));
        }
        fs_host_close(to.dir);
    }
    fs_host_close(from.dir);
    return rc;
}

static rl_result rename_file_impl(rl_ipc_req *r) { return rename_kind(r, 0); }

static rl_result rename_directory_impl(rl_ipc_req *r) { return rename_kind(r, 1); }

static rl_result get_entry_type(rl_ipc_req *r)
{
    fs_entry st;
    rl_result rc = entry_stat(r, &st);
    if (rc != KR_SUCCESS)
        return rc;
    *(uint32_t *)rl_ipc_out(r, 4) = st.directory ? 0u : 1u;
    return KR_SUCCESS;
}

/** @brief State of an IFile. */
typedef struct fs_file {
    int fd;
    uint32_t mode;
    fs_save_path *save_path;
} fs_file;

/** @brief One entry of an open directory. */
typedef struct fs_dirent {
    char name[FS_GUEST_PATH];
    uint8_t type;
    uint64_t size;
} fs_dirent;

/** @brief State of an IDirectory: the entries are read when it is opened. */
typedef struct fs_dir {
    fs_dirent *ents;
    uint32_t count;
    uint32_t pos;
} fs_dir;

static void file_destroy(void *state)
{
    fs_file *f = state;
    close(f->fd);
    if (f->save_path) {
        pthread_mutex_lock(&g_save_events_lock);
        fs_save_path *path = f->save_path;
        --path->handles;
        if (path->save)
            save_clean_paths(path->save);
        else if (!path->handles)
            free(path);
        pthread_mutex_unlock(&g_save_events_lock);
    }
    free(f);
}

static void dir_destroy(void *state)
{
    fs_dir *d = state;
    free(d->ents);
    free(d);
}

static rl_result file_read(rl_ipc_req *r);
static rl_result file_write(rl_ipc_req *r);
static rl_result file_flush(rl_ipc_req *r);
static rl_result file_set_size(rl_ipc_req *r);
static rl_result file_get_size(rl_ipc_req *r);
static rl_result dir_read(rl_ipc_req *r);
static rl_result dir_get_entry_count(rl_ipc_req *r);

/* coverage:region switch/ipc kind=entries prefix=fsp-srv:IFile: */
static const rl_ipc_cmd file_cmds[] = {
    { 0, "Read", file_read },         { 1, "Write", file_write },       { 2, "Flush", file_flush },
    { 3, "SetSize", file_set_size },  { 4, "GetSize", file_get_size },
};
/* coverage:end */

static const rl_ipc_class file_class = { "nn::fssrv::sf::IFile", file_cmds, sizeof file_cmds / sizeof file_cmds[0], 0,
                                         file_destroy };

/* coverage:region switch/ipc kind=entries prefix=fsp-srv:IDirectory: */
static const rl_ipc_cmd dir_cmds[] = {
    { 0, "Read", dir_read },
    { 1, "GetEntryCount", dir_get_entry_count },
};
/* coverage:end */

static const rl_ipc_class dir_class = { "nn::fssrv::sf::IDirectory", dir_cmds, sizeof dir_cmds / sizeof dir_cmds[0], 0,
                                        dir_destroy };

static rl_result open_file_impl(rl_ipc_req *r)
{
    uint32_t mode;
    if (!rl_ipc_in(r, &mode, 4))
        return SF_RESULT_INVALID_HEADER;
    if ((mode & ~7u) != 0 || (mode & (FS_MODE_READ | FS_MODE_WRITE)) == 0)
        return FS_INVALID_OPEN_MODE;
    if ((mode & FS_MODE_WRITE) && need_write(r) != KR_SUCCESS)
        return need_write(r);
    int flags = (mode & FS_MODE_WRITE) ? (mode & FS_MODE_READ ? O_RDWR : O_WRONLY) : O_RDONLY;
    fs_parent p;
    rl_result rc = path_parent(r, 0, &p);
    if (rc != KR_SUCCESS)
        return rc;
    int fd = fs_host_file(p.dir, p.leaf, flags);
    int error = errno;
    fs_host_close(p.dir);
    if (fd < 0)
        return errno_result(error);
    struct stat sb;
    if (fstat(fd, &sb) != 0 || !S_ISREG(sb.st_mode)) {
        close(fd);
        return FS_PATH_NOT_FOUND;
    }
    fs_file *f = calloc(1, sizeof *f);
    if (!f) {
        close(fd);
        return KR_OUT_OF_RESOURCE;
    }
    f->fd = fd;
    f->mode = mode;
    const fs_mount *m = r->self->state;
    if (m->save) {
        static unsigned save_opens;
        rl_log(RL_LOG_INFO, "fs", "save data: %s opened for %s (save open %u)", p.leaf,
               (mode & FS_MODE_WRITE) ? "writing" : "reading", __atomic_add_fetch(&save_opens, 1, __ATOMIC_RELAXED));
    }
    rl_ipc_object *o = rl_ipc_object_new(&file_class, f);
    if (!o) {
        file_destroy(f);
        return KR_OUT_OF_RESOURCE;
    }
    rc = rl_ipc_push_object(r, o);
    if (rc == KR_SUCCESS) {
        f->save_path = save_path(mount_save(r), p.path);
        if (f->save_path)
            ++f->save_path->handles;
    }
    return rc;
}

static int dirent_cmp(const void *a, const void *b)
{
    return strcmp(((const fs_dirent *)a)->name, ((const fs_dirent *)b)->name);
}

static rl_result open_directory(rl_ipc_req *r)
{
    uint32_t mode;
    if (!rl_ipc_in(r, &mode, 4))
        return SF_RESULT_INVALID_HEADER;
    fs_parent p;
    rl_result rc = path_parent(r, 0, &p);
    if (rc != KR_SUCCESS)
        return rc;
    fs_handle dir = fs_host_directory(p.dir, p.leaf);
    int error = errno;
    fs_host_close(p.dir);
    if (dir == FS_HANDLE_INVALID)
        return errno_result(error);
    fs_iter it;
    if (fs_iter_start(dir, &it)) {
        rc = errno_result(errno);
        fs_host_close(dir);
        return rc;
    }
    fs_dir *d = calloc(1, sizeof *d);
    if (!d) {
        fs_iter_end(&it);
        fs_host_close(dir);
        return KR_OUT_OF_RESOURCE;
    }
    uint32_t cap = 0;
    char name[FS_GUEST_PATH + 1];
    int n;
    while ((n = fs_iter_next(dir, &it, name)) > 0) {
        if (!strcmp(name, ".") || !strcmp(name, "..") || strlen(name) >= FS_GUEST_PATH - 1)
            continue;
        fs_entry st;
        if (fs_host_stat(dir, name, &st) || (!st.regular && !st.directory) ||
            !(mode & (st.directory ? FS_DIR_READ_DIRS : FS_DIR_READ_FILES)))
            continue;
        if (d->count == cap) {
            fs_dirent *grown;
            cap = cap ? cap * 2 : 16;
            grown = realloc(d->ents, (size_t)cap * sizeof *grown);
            if (!grown) {
                fs_iter_end(&it);
                fs_host_close(dir);
                dir_destroy(d);
                return KR_OUT_OF_RESOURCE;
            }
            d->ents = grown;
        }
        fs_dirent *e = &d->ents[d->count++];
        memset(e, 0, sizeof *e);
        memcpy(e->name, name, strlen(name));
        e->type = st.directory ? 0 : 1;
        e->size = (st.directory || (mode & FS_DIR_NO_FILE_SIZE)) ? 0 : st.size;
    }
    if (n < 0)
        rc = errno_result(errno);
    fs_iter_end(&it);
    fs_host_close(dir);
    if (rc != KR_SUCCESS) {
        dir_destroy(d);
        return rc;
    }
    if (d->count > 1)
        qsort(d->ents, d->count, sizeof *d->ents, dirent_cmp);
    rl_ipc_object *o = rl_ipc_object_new(&dir_class, d);
    if (!o) {
        dir_destroy(d);
        return KR_OUT_OF_RESOURCE;
    }
    return rl_ipc_push_object(r, o);
}

static fs_save_event *commit_events(fs_save *s)
{
    fs_save_event *events = NULL;
    rl_save_parent *parent = NULL;
    bool attempted = false;
    uint64_t generation = 0;
    for (fs_save_path *p = s->paths; p; p = p->next) {
        if (!p->dirty)
            continue;
        p->dirty = false;
        fs_save_event *ev = malloc(sizeof *ev);
        if (!ev)
            continue;
        struct stat st;
        if (!rl_save_event_init(&ev->file, s->user, s->mount, p->relative) ||
            lstat(ev->file.path, &st) || !S_ISREG(st.st_mode) ||
            rl_data_sha256_stream(ev->file.path, ev->file.sha256, &ev->file.size)) {
            free(ev);
            continue;
        }
        if (!generation)
            generation = rl_save_event_generation();
        ev->file.generation = generation;
        ev->parent = NULL;
        if (rl_save_relative_valid(p->relative)) {
            if (!attempted) {
                attempted = true;
                parent = rl_save_parent_open(s->mount, p->relative);
            }
            if (parent) {
                rl_save_parent_retain(parent);
                ev->parent = parent;
            }
        }
        ev->next = events;
        events = ev;
    }
    rl_save_parent_release(parent);
    save_clean_paths(s);
    return events;
}

static rl_result commit(rl_ipc_req *r)
{
    const fs_mount *m = r->self->state;
    rl_save_mount *journal = m->save;
    if (!journal || rl_save_read_only(journal))
        return KR_SUCCESS;
    fs_save_event *events = NULL;
    fs_save *s = rl_save_context(journal);
    if (s)
        pthread_mutex_lock(&g_save_events_lock);
    int e = rl_save_commit(journal);
    if (s) {
        if (!e)
            events = commit_events(s);
        pthread_mutex_unlock(&g_save_events_lock);
    }
    while (events) {
        fs_save_event *next = events->next;
        rl_save_event_committed(&events->file, events->parent);
        free(events);
        events = next;
    }
    return e ? errno_result(e) : KR_SUCCESS;
}

static rl_result space_size(rl_ipc_req *r, int total)
{
    const fs_mount *m = r->self->state;
    uint64_t v;
    if (fs_host_space(m->root, total != 0, &v))
        return errno_result(errno);
    *(uint64_t *)rl_ipc_out(r, 8) = v;
    return KR_SUCCESS;
}

static rl_result get_free_space_size(rl_ipc_req *r) { return space_size(r, 0); }

static rl_result get_total_space_size(rl_ipc_req *r) { return space_size(r, 1); }

static rl_result get_file_time_stamp_raw(rl_ipc_req *r)
{
    fs_entry st;
    uint64_t *out;
    rl_result rc = entry_stat(r, &st);
    if (rc != KR_SUCCESS)
        return rc;
    out = rl_ipc_out(r, 0x20);
    out[0] = st.created;
    out[1] = st.modified;
    out[2] = st.accessed;
    ((uint8_t *)out)[0x18] = 1;
    return KR_SUCCESS;
}

static rl_result create_file(rl_ipc_req *r) { return fs_locked(r, create_file_impl); }
static rl_result delete_file(rl_ipc_req *r) { return fs_locked(r, delete_file_impl); }
static rl_result delete_directory(rl_ipc_req *r) { return fs_locked(r, delete_directory_impl); }
static rl_result delete_directory_recursively(rl_ipc_req *r) { return fs_locked(r, delete_directory_recursively_impl); }
static rl_result clean_directory_recursively(rl_ipc_req *r) { return fs_locked(r, clean_directory_recursively_impl); }
static rl_result rename_file(rl_ipc_req *r) { return fs_locked(r, rename_file_impl); }
static rl_result rename_directory(rl_ipc_req *r) { return fs_locked(r, rename_directory_impl); }
static rl_result open_file(rl_ipc_req *r) { return fs_locked(r, open_file_impl); }

/* coverage:region switch/ipc kind=entries prefix=fsp-srv:IFileSystem: */
static const rl_ipc_cmd fs_cmds[] = {
    { 0, "CreateFile", create_file },
    { 1, "DeleteFile", delete_file },
    { 2, "CreateDirectory", create_directory },
    { 3, "DeleteDirectory", delete_directory },
    { 4, "DeleteDirectoryRecursively", delete_directory_recursively },
    { 5, "RenameFile", rename_file },
    { 6, "RenameDirectory", rename_directory },
    { 7, "GetEntryType", get_entry_type },
    { 8, "OpenFile", open_file },
    { 9, "OpenDirectory", open_directory },
    { 10, "Commit", commit },
    { 11, "GetFreeSpaceSize", get_free_space_size },
    { 12, "GetTotalSpaceSize", get_total_space_size },
    { 13, "CleanDirectoryRecursively", clean_directory_recursively },
    { 14, "GetFileTimeStampRaw", get_file_time_stamp_raw },
};
/* coverage:end */

static void save_destroy(rl_save_mount *state)
{
    if (!state)
        return;
    fs_save *s = rl_save_context(state);
    if (s) {
        pthread_mutex_lock(&g_save_events_lock);
        for (fs_save_path *p = s->paths; p;) {
            fs_save_path *next = p->next;
            p->save = NULL;
            if (!p->handles)
                free(p);
            p = next;
        }
    }
    rl_save_close(state);
    if (s) {
        pthread_mutex_unlock(&g_save_events_lock);
        free(s->mount);
        free(s);
    }
}

static void fs_destroy(void *state)
{
    fs_mount *m = state;
    fs_host_close(m->root);
    if (m->save)
        save_destroy(m->save);
    free(m);
}

static const rl_ipc_class fs_class = { "nn::fssrv::sf::IFileSystem", fs_cmds, sizeof fs_cmds / sizeof fs_cmds[0], 0,
                                       fs_destroy };

/** @brief The layout of the first 24 bytes of an IFile Read or Write request. */
typedef struct file_io_in {
    uint32_t option;
    uint32_t pad;
    int64_t offset;
    uint64_t size;
} file_io_in;

static rl_result file_read_impl(rl_ipc_req *r)
{
    fs_file *f = r->self->state;
    file_io_in in;
    rl_ipc_buf out = rl_ipc_auto_out(r, 0);
    uint8_t *buf;
    uint64_t done = 0;
    if (!rl_ipc_in(r, &in, sizeof in))
        return SF_RESULT_INVALID_HEADER;
    if (!(f->mode & FS_MODE_READ))
        return FS_READ_NOT_PERMITTED;
    if (in.offset < 0)
        return FS_INVALID_OFFSET;
    if (in.size > out.size)
        in.size = out.size;
    buf = malloc(in.size < FS_CHUNK ? (size_t)in.size + 1 : FS_CHUNK);
    if (!buf)
        return KR_OUT_OF_RESOURCE;
    struct stat st;
    fs_save_path *p = f->save_path;
    bool whole = p && p->save && *p->relative && in.offset == 0 &&
                 fstat(f->fd, &st) == 0 && (uint64_t)st.st_size <= in.size;
    rl_data_sha256_state hash;
    if (whole)
        rl_data_sha256_init(&hash);
    while (done < in.size) {
        uint64_t want = in.size - done < FS_CHUNK ? in.size - done : FS_CHUNK;
        ssize_t n = pread(f->fd, buf, (size_t)want, (off_t)((uint64_t)in.offset + done));
        rl_ipc_buf piece;
        if (n < 0) {
            int e = errno;
            free(buf);
            return errno_result(e);
        }
        if (n == 0)
            break;
        piece.addr = out.addr + done;
        piece.size = (uint64_t)n;
        piece.attr = out.attr;
        if (!rl_ipc_buf_write(&piece, buf, (uint64_t)n)) {
            free(buf);
            return KR_INVALID_MEM_STATE;
        }
        if (whole)
            rl_data_sha256_add(&hash, buf, (size_t)n);
        done += (uint64_t)n;
    }
    free(buf);
    if (whole && (uint64_t)st.st_size == done) {
        rl_mod_save_file event;
        if (rl_save_event_init(&event, p->save->user, p->save->mount, p->relative)) {
            event.size = done;
            rl_data_sha256_final(&hash, event.sha256);
            rl_save_event_read(&event, rl_save_parent_open(p->save->mount, p->relative));
        }
    }
    *(uint64_t *)rl_ipc_out(r, 8) = done;
    return KR_SUCCESS;
}

static rl_result file_write_impl(rl_ipc_req *r)
{
    fs_file *f = r->self->state;
    file_io_in in;
    rl_ipc_buf src = rl_ipc_auto_in(r, 0);
    struct stat st;
    uint8_t *buf;
    uint64_t done = 0;
    if (!rl_ipc_in(r, &in, sizeof in))
        return SF_RESULT_INVALID_HEADER;
    if (!(f->mode & FS_MODE_WRITE))
        return FS_WRITE_NOT_PERMITTED;
    if (in.offset < 0)
        return FS_INVALID_OFFSET;
    if (in.size > src.size)
        return FS_INVALID_SIZE;
    if (!(f->mode & FS_MODE_APPEND)) {
        if (fstat(f->fd, &st) != 0)
            return errno_result(errno);
        if ((uint64_t)in.offset + in.size > (uint64_t)st.st_size)
            return FS_APPEND_REQUIRED;
    }
    buf = malloc(in.size < FS_CHUNK ? (size_t)in.size + 1 : FS_CHUNK);
    if (!buf)
        return KR_OUT_OF_RESOURCE;
    while (done < in.size) {
        uint64_t want = in.size - done < FS_CHUNK ? in.size - done : FS_CHUNK;
        rl_ipc_buf piece;
        ssize_t n;
        piece.addr = src.addr + done;
        piece.size = want;
        piece.attr = src.attr;
        if (!rl_ipc_buf_read(&piece, buf, want)) {
            free(buf);
            return KR_INVALID_MEM_STATE;
        }
        n = pwrite(f->fd, buf, (size_t)want, (off_t)((uint64_t)in.offset + done));
        if (n <= 0) {
            int e = n < 0 ? errno : ENOSPC;
            free(buf);
            return errno_result(e);
        }
        done += (uint64_t)n;
    }
    free(buf);
    if (done)
        save_dirty(f->save_path);
    return KR_SUCCESS;
}

static rl_result file_flush(rl_ipc_req *r)
{
    (void)r;
    return KR_SUCCESS;
}

static rl_result file_set_size_impl(rl_ipc_req *r)
{
    fs_file *f = r->self->state;
    uint64_t size;
    if (!rl_ipc_in(r, &size, 8))
        return SF_RESULT_INVALID_HEADER;
    if (!(f->mode & FS_MODE_WRITE))
        return FS_WRITE_NOT_PERMITTED;
    if (size > (uint64_t)INT64_MAX)
        return FS_INVALID_SIZE;
    if (ftruncate(f->fd, (off_t)size) != 0)
        return errno_result(errno);
    save_dirty(f->save_path);
    return KR_SUCCESS;
}

static rl_result file_locked(rl_ipc_req *r, rl_result (*op)(rl_ipc_req *))
{
    fs_file *f = r->self->state;
    if (f->save_path)
        pthread_mutex_lock(&g_save_events_lock);
    rl_result rc = op(r);
    if (f->save_path)
        pthread_mutex_unlock(&g_save_events_lock);
    return rc;
}

static rl_result file_read(rl_ipc_req *r) { return file_locked(r, file_read_impl); }
static rl_result file_write(rl_ipc_req *r) { return file_locked(r, file_write_impl); }
static rl_result file_set_size(rl_ipc_req *r) { return file_locked(r, file_set_size_impl); }

static rl_result file_get_size(rl_ipc_req *r)
{
    fs_file *f = r->self->state;
    struct stat st;
    if (fstat(f->fd, &st) != 0)
        return errno_result(errno);
    *(uint64_t *)rl_ipc_out(r, 8) = (uint64_t)st.st_size;
    return KR_SUCCESS;
}

static rl_result dir_read(rl_ipc_req *r)
{
    fs_dir *d = r->self->state;
    rl_ipc_buf out = rl_ipc_auto_out(r, 0);
    uint64_t room = out.size / FS_DIRENT_SIZE;
    uint64_t n = d->count - d->pos;
    uint8_t *buf;
    if (n > room)
        n = room;
    if (n) {
        buf = calloc((size_t)n, FS_DIRENT_SIZE);
        if (!buf)
            return KR_OUT_OF_RESOURCE;
        for (uint64_t i = 0; i < n; i++) {
            const fs_dirent *e = &d->ents[d->pos + i];
            uint8_t *rec = buf + i * FS_DIRENT_SIZE;
            memcpy(rec, e->name, FS_GUEST_PATH);
            rec[0x301] = e->type == 0 ? 1 : 0;
            rec[0x304] = e->type;
            memcpy(rec + 0x308, &e->size, 8);
        }
        if (!rl_ipc_buf_write(&out, buf, n * FS_DIRENT_SIZE)) {
            free(buf);
            return KR_INVALID_MEM_STATE;
        }
        free(buf);
        d->pos += (uint32_t)n;
    }
    *(uint64_t *)rl_ipc_out(r, 8) = n;
    return KR_SUCCESS;
}

static rl_result dir_get_entry_count(rl_ipc_req *r)
{
    fs_dir *d = r->self->state;
    *(uint64_t *)rl_ipc_out(r, 8) = d->count;
    return KR_SUCCESS;
}

static rl_result set_current_process(rl_ipc_req *r)
{
    (void)r;
    return KR_SUCCESS;
}

/** @brief Takes ownership of the root handle and optional save mount. */
static rl_result push_mount(rl_ipc_req *r, fs_handle dir, rl_save_mount *save)
{
    if (dir == FS_HANDLE_INVALID) {
        rl_result rc = errno_result(errno);
        if (save)
            save_destroy(save);
        return rc;
    }
    fs_mount *m = calloc(1, sizeof *m);
    if (!m) {
        fs_host_close(dir);
        if (save)
            save_destroy(save);
        return KR_OUT_OF_RESOURCE;
    }
    *m = (fs_mount){ dir, save };
    rl_ipc_object *o = rl_ipc_object_new(&fs_class, m);
    if (!o) {
        fs_destroy(m);
        return KR_OUT_OF_RESOURCE;
    }
    return rl_ipc_push_object(r, o);
}

static rl_result open_sd_card_file_system(rl_ipc_req *r)
{
    fs_handle dir = g_sdmc_follow_root ? fs_host_user_base(g_root) : fs_host_root(g_root);
    return push_mount(r, dir, NULL);
}

static rl_result disable_auto_save_data_creation(rl_ipc_req *r)
{
    (void)r;
    return KR_SUCCESS;
}

static rl_result get_global_access_log_mode(rl_ipc_req *r)
{
    *(uint32_t *)rl_ipc_out(r, 4) = 0;
    return KR_SUCCESS;
}

const char *rl_hos_fs_save_dir(void) { return g_save; }

static void make_dirs(const char *path);

static void parent_dirs(const char *dir)
{
    char parent[PATH_MAX];
    const char *slash = strrchr(dir, '/');
    if (!slash || slash == dir)
        return;
    snprintf(parent, sizeof parent, "%.*s", (int)(slash - dir), dir);
    make_dirs(parent);
}

/** @brief nn::fs::SaveDataAttribute. */
typedef struct fs_save_attr {
    uint64_t program_id;
    uint64_t uid[2];
    uint64_t system_id;
    uint8_t type;
    uint8_t rank;
    uint16_t index;
    uint8_t reserved[0x1c];
} fs_save_attr;

typedef struct fs_save_in {
    uint64_t space;
    fs_save_attr attr;
} fs_save_in;

/** @brief The host directory of a save data: <save root>/<program id>/<kind>. */
static rl_result save_dir(const fs_save_attr *a, char *out, size_t n)
{
    uint64_t program = a->program_id ? a->program_id : hos.cfg.program_id;
    int k;
    switch (a->type) {
    case 0:
        k = snprintf(out, n, "%s/system/%016llx", g_save, (unsigned long long)a->system_id);
        break;
    case 1:
        k = snprintf(out, n, "%s/%016llx/user-%016llx%016llx", g_save, (unsigned long long)program,
                     (unsigned long long)a->uid[0], (unsigned long long)a->uid[1]);
        break;
    case 2:
        k = snprintf(out, n, "%s/%016llx/bcat", g_save, (unsigned long long)program);
        break;
    case 3:
        k = snprintf(out, n, "%s/%016llx/device", g_save, (unsigned long long)program);
        break;
    case 4:
        k = snprintf(out, n, "%s/%016llx/temporary", g_save, (unsigned long long)program);
        break;
    case 5:
        k = snprintf(out, n, "%s/%016llx/cache-%u", g_save, (unsigned long long)program, (unsigned)a->index);
        break;
    default:
        return FS_INVALID_ARGUMENT;
    }
    return k > 0 && (size_t)k < n ? KR_SUCCESS : FS_PATH_TOO_LONG;
}

static rl_result open_save_data_file_system(rl_ipc_req *r)
{
    fs_save_in in;
    char dir[PATH_MAX];
    rl_result rc;
    rl_save_mount *mount;
    int e, mode;
    if (!rl_ipc_in(r, &in, sizeof in))
        return SF_RESULT_INVALID_HEADER;
    rc = save_dir(&in.attr, dir, sizeof dir);
    if (rc != KR_SUCCESS)
        return rc;
    parent_dirs(dir);
    mode = r->cmd == 53 ? RL_SAVE_READONLY : in.attr.type == 4 ? RL_SAVE_DIRECT : RL_SAVE_JOURNALED;
    e = rl_save_open(dir, mode, &mount);
    if (e) {
        rl_log(RL_LOG_ERROR, "fs", "cannot mount save data at %s: %s", dir, strerror(e));
        return errno_result(e);
    }
    if (rl_save_events_enabled()) {
        char *resolved = NULL;
#if defined(_WIN32)
        char absolute[PATH_MAX];
        if (_fullpath(absolute, dir, sizeof absolute))
            resolved = strdup(absolute);
#else
        resolved = realpath(dir, NULL);
#endif
        if (resolved) {
            fs_save *s = calloc(1, sizeof *s);
            if (s) {
                s->journal = mount;
                s->mount = resolved;
                if (in.attr.type == 1)
                    memcpy(s->user, in.attr.uid, sizeof s->user);
                rl_save_set_context(mount, s);
            } else {
                free(resolved);
            }
        }
    }
    return push_mount(r, fs_host_root(rl_save_root(mount)), mount);
}

static rl_result open_data_file_system_current(rl_ipc_req *r)
{
    (void)r;
    return FS_TARGET_NOT_FOUND;
}

/* coverage:region switch/ipc kind=entries prefix=fsp-srv: */
static const rl_ipc_cmd proxy_cmds[] = {
    { 1, "SetCurrentProcess", set_current_process },
    { 2, "OpenDataFileSystemByCurrentProcess", open_data_file_system_current },
    { 18, "OpenSdCardFileSystem", open_sd_card_file_system },
    { 51, "OpenSaveDataFileSystem", open_save_data_file_system },
    { 52, "OpenSaveDataFileSystemBySystemSaveDataId", open_save_data_file_system },
    { 53, "OpenReadOnlySaveDataFileSystem", open_save_data_file_system },
    { 200, "OpenDataStorageByCurrentProcess", rl_fs_open_data_storage_current },
    { 201, "OpenDataStorageByProgramId", rl_fs_open_data_storage_program },
    { 202, "OpenDataStorageByDataId", rl_fs_open_data_storage_data_id },
    { 203, "OpenPatchDataStorageByCurrentProcess", rl_fs_open_patch_data_storage },
    { 205, "OpenDataStorageWithProgramIndex", rl_fs_open_data_storage_program_index },
    { 1003, "DisableAutoSaveDataCreation", disable_auto_save_data_creation },
    RL_SRV_STUB(1004, "SetGlobalAccessLogMode"),
    { 1005, "GetGlobalAccessLogMode", get_global_access_log_mode },
    RL_SRV_STUB(1006, "OutputAccessLogToSdCard"),
};
/* coverage:end */

static const rl_ipc_class proxy_class = { "nn::fssrv::sf::IFileSystemProxy", proxy_cmds,
                                          sizeof proxy_cmds / sizeof proxy_cmds[0], 0, NULL };

static rl_ipc_object *proxy_factory(void) { return rl_ipc_object_new(&proxy_class, NULL); }

static void init_sdmc(const char *sdmc_host_dir, bool follow_root)
{
    size_t n;
    if (!sdmc_host_dir || !*sdmc_host_dir)
        sdmc_host_dir = "./sdmc";
    n = strlen(sdmc_host_dir);
    if (n >= sizeof g_root)
        n = sizeof g_root - 1;
    memcpy(g_root, sdmc_host_dir, n);
    while (n > 1 && g_root[n - 1] == '/')
        n--;
    g_root[n] = 0;
    g_sdmc_follow_root = follow_root;
    rl_ipc_register_service("fsp-srv", proxy_factory);
}

void rl_hos_fs_init(const char *sdmc_host_dir) { init_sdmc(sdmc_host_dir, false); }

void rl_hos_fs_set_save(const char *dir)
{
    size_t n;
    if (!dir || !*dir)
        dir = "./save";
    n = strlen(dir);
    if (n >= sizeof g_save)
        n = sizeof g_save - 1;
    memcpy(g_save, dir, n);
    while (n > 1 && g_save[n - 1] == '/')
        n--;
    g_save[n] = 0;
}

static void make_dirs(const char *path)
{
    char buf[4096];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof buf)
        return;
    memcpy(buf, path, n + 1);
    for (size_t i = 1; i <= n; i++)
        if (buf[i] == '/' || buf[i] == 0) {
            char c = buf[i];
            buf[i] = 0;
            if (mkdir(buf, 0777) != 0 && errno != EEXIST)
                rl_log(RL_LOG_WARN, "fs", "cannot create %s: %s", buf, strerror(errno));
            buf[i] = c;
        }
}

void rl_srv_install_fs(void)
{
    const char *sdmc = getenv("RELIFT_SDMC");
    bool configured = sdmc && *sdmc;
    make_dirs(configured ? sdmc : "./sdmc");
    init_sdmc(sdmc, configured);
    rl_switch_declare_settings();
    const char *save = rl_setting_str("save.dir");
    char user[4096], fallback[4200];
    if (!*save && rl_settings_user_file(user, sizeof user)) {
        char *slash = strrchr(user, '/');
        if (slash)
            *slash = 0;
        snprintf(fallback, sizeof fallback, "%s/save", user);
        save = fallback;
    }
    rl_hos_fs_set_save(save);
    rl_fs_romfs_env();
    rl_hos_mods_install();
    if (rl_hos_fs_romfs_unservable())
        rl_process_exit(rl_stop_code(NULL, "fs", "cannot serve the configured RomFS image"));
}
