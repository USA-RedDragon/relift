/**
 * @file save_journal.c
 * @brief Journaled save data on host directories: a mount works on a copy of
 * the save directory and Commit swaps the copy in atomically.
 *
 * The committed state is the save directory itself, plain files with no
 * metadata. Next to it, in the same parent, a mount keeps hidden siblings
 * named after the directory: ".<name>.work" (the working copy the game reads
 * and writes), ".<name>.new" (the synced copy being committed),
 * ".<name>.old" (the previous state during the swap) and ".<name>.commit"
 * (the marker that says the new copy is complete). Recovery on the next
 * mount decides by the marker: with it the swap finishes, without it the
 * leftovers are dropped, so the save directory is always one whole state.
 */
#include "save_journal.h"

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <sys/file.h>
#include <sys/statvfs.h>
#endif
#include <sys/stat.h>
#include <unistd.h>

#define FS_GUEST_PATH 1023u
#include "fs_host.h"

/** @brief Size of the buffer that moves file contents between directories. */
#define SAVE_COPY_CHUNK 0x10000u

/** @brief One mounted save data file system. */
struct rl_save_mount {
    char dir[PATH_MAX];
    char work[PATH_MAX];
    char stage[PATH_MAX];
    char old[PATH_MAX];
    char marker[PATH_MAX];
    fs_handle parent;
    char root[PATH_MAX];
    int direct;
    int read_only;
    int crashed;
    bool recovery_pending;
    int lock_fd;
    void *context;
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_fault;

static bool regular_file(int fd, bool exclusive)
{
#if defined(_WIN32)
    BY_HANDLE_FILE_INFORMATION info;
    fs_handle h = (fs_handle)_get_osfhandle(fd);
    return GetFileInformationByHandle(h, &info) && !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
           (!exclusive || info.nNumberOfLinks == 1);
#else
    struct stat st;
    return fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && (!exclusive || st.st_nlink == 1);
#endif
}

static int present(fs_handle parent, const char *name, bool directory, bool *found)
{
    fs_entry entry;
    *found = false;
    if (fs_host_stat(parent, name, &entry))
        return errno == ENOENT ? 0 : errno;
    if (directory ? !entry.directory : !entry.regular)
        return EACCES;
    *found = true;
    return 0;
}

static int sync_fd(int fd)
{
#ifdef F_FULLFSYNC
    if (fcntl(fd, F_FULLFSYNC) == 0)
        return 0;
#endif
    return fsync(fd) == 0 ? 0 : errno;
}

static int sync_dir(fs_handle dir)
{
#if defined(_WIN32)
    return fs_win_sync_directory(dir);
#else
    return sync_fd(dir);
#endif
}

static int remove_entry_tree(fs_handle parent, const char *name, size_t remaining)
{
    fs_handle dir = fs_host_directory(parent, name);
    if (dir == FS_HANDLE_INVALID)
        return errno;
    fs_iter it;
    int e = 0;
    if (fs_iter_start(dir, &it)) {
        e = errno;
    } else {
        char child[FS_GUEST_PATH + 1];
        int next = 0;
        while (!e && (next = fs_iter_next(dir, &it, child)) > 0) {
            if (!strcmp(child, ".") || !strcmp(child, ".."))
                continue;
            fs_entry entry;
            if (fs_host_stat(dir, child, &entry)) {
                e = errno;
            } else if (entry.directory) {
                size_t step = strlen(child) + 1;
                e = step > remaining ? ENAMETOOLONG : remove_entry_tree(dir, child, remaining - step);
            } else if (fs_host_unlink(dir, child, false)) {
                e = errno;
            }
        }
        if (next < 0)
            e = errno;
        fs_iter_end(&it);
    }
    fs_host_close(dir);
    if (!e && fs_host_unlink(parent, name, true))
        e = errno;
    return e;
}

static int remove_tree(fs_handle parent, const char *name)
{
    int e = remove_entry_tree(parent, name, FS_GUEST_PATH);
    return e == ENOENT ? 0 : e;
}

static int copy_file(fs_handle src, fs_handle dst, const char *name, int sync)
{
    int in = fs_host_file(src, name, O_RDONLY);
    int out, e = 0;
    char *buf;
    if (in < 0)
        return errno;
    if (!regular_file(in, false)) {
        close(in);
        return EACCES;
    }
    out = fs_host_file(dst, name, O_WRONLY | O_CREAT | O_EXCL);
    if (out < 0) {
        e = errno;
        close(in);
        return e;
    }
    buf = malloc(SAVE_COPY_CHUNK);
    if (!buf)
        e = ENOMEM;
    while (!e) {
        ssize_t n = read(in, buf, SAVE_COPY_CHUNK);
        char *p = buf;
        if (n < 0) {
            e = errno;
            break;
        }
        if (n == 0)
            break;
        while (n > 0) {
            ssize_t w = write(out, p, (size_t)n);
            if (w <= 0) {
                e = w < 0 ? errno : ENOSPC;
                break;
            }
            p += w;
            n -= w;
        }
    }
    free(buf);
    if (!e && sync)
        e = sync_fd(out);
    close(in);
    if (close(out) != 0 && !e)
        e = errno;
    return e;
}

/** @brief Copies the files and directories under src into the new directory dst. */
static int copy_tree(fs_handle from, const char *src, fs_handle to, const char *dst, int sync, size_t left)
{
    fs_handle in = fs_host_directory(from, src);
    if (in == FS_HANDLE_INVALID)
        return errno;
    int e = 0;
    fs_handle out = FS_HANDLE_INVALID;
    if (fs_host_mkdir(to, dst) || (out = fs_host_directory(to, dst)) == FS_HANDLE_INVALID)
        e = errno;
    fs_iter it;
    if (!e && fs_iter_start(in, &it))
        e = errno;
    if (!e) {
        int next = 0;
        char child[FS_GUEST_PATH + 1];
        while (!e && (next = fs_iter_next(in, &it, child)) > 0) {
            if (!strcmp(child, ".") || !strcmp(child, ".."))
                continue;
            fs_entry entry;
            size_t step = strlen(child) + 1;
            if (step > left)
                e = ENAMETOOLONG;
            else if (fs_host_stat(in, child, &entry))
                e = errno;
            else if (entry.directory)
                e = copy_tree(in, child, out, child, sync, left - step);
            else if (entry.regular)
                e = copy_file(in, out, child, sync);
            else
                e = EACCES;
        }
        if (next < 0)
            e = errno;
        fs_iter_end(&it);
    }
    if (!e && sync)
        e = sync_dir(out);
    if (out != FS_HANDLE_INVALID)
        fs_host_close(out);
    fs_host_close(in);
    return e;
}

static int sibling(char *out, const char *name, const char *kind)
{
    return snprintf(out, PATH_MAX, ".%s.%s", name, kind) < PATH_MAX ? 0 : ENAMETOOLONG;
}

/** @brief A marker selects the complete staged tree; without it retain the last published tree. */
static int recover_dir(const rl_save_mount *m)
{
    fs_handle p = m->parent;
    bool marker, stage, dir, old;
    int e = present(p, m->marker, false, &marker);
    if (!e)
        e = present(p, m->stage, true, &stage);
    if (!e)
        e = present(p, m->dir, true, &dir);
    if (!e)
        e = present(p, m->old, true, &old);
    if (e)
        return e;
    if (marker) {
        if (stage) {
            if (dir && old)
                return EIO;
            if (dir && fs_host_rename(p, m->dir, p, m->old))
                return errno;
            if (fs_host_rename(p, m->stage, p, m->dir))
                return errno;
        } else if (!dir) {
            return EIO;
        }
        e = sync_dir(p);
        if (!e && fs_host_unlink(p, m->marker, false))
            e = errno;
    } else {
        if (stage)
            e = remove_tree(p, m->stage);
        if (!e && !dir && old && fs_host_rename(p, m->old, p, m->dir))
            e = errno;
    }
    if (!e)
        e = sync_dir(p);
    return e ? e : remove_tree(p, m->old);
}

static int lock_save(fs_handle parent, const char *path, int *out)
{
    int fd = fs_host_file(parent, path, O_RDWR | O_CREAT);
    if (fd < 0)
        return errno;
    if (!regular_file(fd, true)) {
        close(fd);
        return EACCES;
    }
#if defined(_WIN32)
    OVERLAPPED offset = { 0 };
    if (!LockFileEx((HANDLE)_get_osfhandle(fd), LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0,
                    &offset)) {
        DWORD error = GetLastError();
        close(fd);
        return error == ERROR_LOCK_VIOLATION ? EBUSY : error == ERROR_ACCESS_DENIED ? EACCES : EIO;
    }
#else
    int rc;
    do {
        rc = flock(fd, LOCK_EX | LOCK_NB);
    } while (rc < 0 && errno == EINTR);
    if (rc < 0) {
        int e = errno;
        close(fd);
        return e == EWOULDBLOCK ? EBUSY : e;
    }
#endif
    *out = fd;
    return 0;
}

void rl_save_set_fault(int step) { g_fault = step; }

static int mount_save(const char *dir, int mode, fs_handle base, bool create, rl_save_mount **out)
{
    const char *slash = strrchr(dir, '/');
    if (!slash || !slash[1] || strlen(slash + 1) > NAME_MAX || !strcmp(slash + 1, ".") ||
        !strcmp(slash + 1, "..") || strpbrk(slash + 1, "\\:"))
        return EINVAL;
    rl_save_mount *m = calloc(1, sizeof *m);
    if (!m)
        return ENOMEM;
    const char *name = slash + 1;
    char lock[PATH_MAX];
    snprintf(m->dir, sizeof m->dir, "%s", name);
    bool direct = mode != RL_SAVE_JOURNALED;
    if (strlen(dir) >= PATH_MAX || sibling(m->work, name, "work") || sibling(m->stage, name, "new") ||
        sibling(m->old, name, "old") || sibling(m->marker, name, "commit") || sibling(lock, name, "lock") ||
        snprintf(m->root, sizeof m->root, "%.*s%s", (int)(slash - dir + 1), dir, direct ? name : m->work) >= PATH_MAX) {
        free(m);
        return ENAMETOOLONG;
    }
    if (base == FS_HANDLE_INVALID) {
        char parent[PATH_MAX];
        snprintf(parent, sizeof parent, "%.*s", slash == dir ? 1 : (int)(slash - dir), dir);
        m->parent = fs_host_user_base(parent);
    } else {
        m->parent = fs_host_directory(base, ".");
    }
    if (m->parent == FS_HANDLE_INVALID) {
        int error = errno;
        free(m);
        return error;
    }
    int e;
    bool found;
    m->direct = direct;
    m->read_only = mode == RL_SAVE_READONLY;
    m->lock_fd = -1;
    pthread_mutex_lock(&g_lock);
    e = lock_save(m->parent, lock, &m->lock_fd);
    if (e == EBUSY && m->read_only) {
        e = present(m->parent, m->dir, true, &found);
        if (!e && !found)
            e = ENOENT;
    } else if (!e) {
        if (mode != RL_SAVE_DIRECT) {
            e = recover_dir(m);
            if (!e)
                e = remove_tree(m->parent, m->work);
        }
        if (!e)
            e = present(m->parent, m->dir, true, &found);
        if (!e && !found) {
            if (!create)
                e = ENOENT;
            else if (fs_host_mkdir(m->parent, m->dir))
                e = errno;
        }
        if (!e && !m->direct) {
            e = copy_tree(m->parent, m->dir, m->parent, m->work, 0, FS_GUEST_PATH);
            if (e)
                remove_tree(m->parent, m->work);
        }
    }
    if ((e || m->read_only) && m->lock_fd >= 0) {
        close(m->lock_fd);
        m->lock_fd = -1;
    }
    pthread_mutex_unlock(&g_lock);
    if (e) {
        fs_host_close(m->parent);
        free(m);
        return e;
    }
    *out = m;
    return 0;
}

int rl_save_open(const char *dir, int mode, rl_save_mount **out)
{
    return mount_save(dir, mode, FS_HANDLE_INVALID, true, out);
}

int rl_save_open_at(const char *dir, intptr_t parent, rl_save_mount **out)
{
    if ((fs_handle)parent == FS_HANDLE_INVALID)
        return EINVAL;
    return mount_save(dir, RL_SAVE_JOURNALED, (fs_handle)parent, true, out);
}

int rl_save_open_existing_at(const char *dir, intptr_t parent, rl_save_mount **out)
{
    if ((fs_handle)parent == FS_HANDLE_INVALID)
        return EINVAL;
    return mount_save(dir, RL_SAVE_JOURNALED, (fs_handle)parent, false, out);
}

int rl_save_work_file(const rl_save_mount *m, const char *name, int flags)
{
    if (m->direct || !name || !*name || !strcmp(name, ".") || !strcmp(name, "..") || strpbrk(name, "/\\:")) {
        errno = EINVAL;
        return -1;
    }
    fs_handle dir = fs_host_directory(m->parent, m->work);
    if (dir == FS_HANDLE_INVALID)
        return -1;
    int fd = fs_host_file(dir, name, flags);
    int error = errno;
    fs_host_close(dir);
    errno = error;
    return fd;
}

int rl_save_read_only(const rl_save_mount *m) { return m->read_only; }

void rl_save_set_context(rl_save_mount *m, void *context) { m->context = context; }

void *rl_save_context(const rl_save_mount *m) { return m ? m->context : NULL; }

const char *rl_save_root(const rl_save_mount *m) { return m->root; }

static int fault_at(rl_save_mount *m, int step)
{
    if (g_fault != step)
        return 0;
    g_fault = 0;
    m->crashed = 1;
    return EIO;
}

static int transient_at(int step)
{
    if (g_fault != -step)
        return 0;
    g_fault = 0;
    return ENOSPC;
}

int rl_save_commit(rl_save_mount *m)
{
    int e;
    if (m->direct)
        return 0;
    pthread_mutex_lock(&g_lock);
    if (m->crashed) {
        pthread_mutex_unlock(&g_lock);
        return EIO;
    }
    if (m->recovery_pending) {
        e = recover_dir(m);
        if (e) {
            pthread_mutex_unlock(&g_lock);
            return e;
        }
        m->recovery_pending = false;
    }
    e = remove_tree(m->parent, m->stage);
    if (!e)
        e = copy_tree(m->parent, m->work, m->parent, m->stage, 1, FS_GUEST_PATH);
    if (!e)
        e = fault_at(m, 1);
    if (e) {
        if (!m->crashed)
            remove_tree(m->parent, m->stage);
        pthread_mutex_unlock(&g_lock);
        return e;
    }
    e = sync_dir(m->parent);
    if (!e)
        e = transient_at(1);
    if (!e) {
        int fd = fs_host_file(m->parent, m->marker, O_WRONLY | O_CREAT | O_EXCL);
        if (fd < 0) {
            e = errno;
        } else {
            e = sync_fd(fd);
            if (close(fd) && !e)
                e = errno;
        }
    }
    if (!e)
        e = sync_dir(m->parent);
    if (!e)
        e = fault_at(m, 2);
    if (!e)
        e = transient_at(2);
    if (!e && fs_host_rename(m->parent, m->dir, m->parent, m->old) != 0)
        e = errno;
    if (!e)
        e = fault_at(m, 3);
    if (!e)
        e = transient_at(3);
    if (!e && fs_host_rename(m->parent, m->stage, m->parent, m->dir) != 0)
        e = errno;
    if (!e)
        e = sync_dir(m->parent);
    if (!e)
        e = fault_at(m, 4);
    if (!e && fs_host_unlink(m->parent, m->marker, false) != 0)
        e = errno;
    if (!e)
        e = sync_dir(m->parent);
    if (!e)
        e = fault_at(m, 5);
    if (!e)
        e = remove_tree(m->parent, m->old);
    if (e && !m->crashed)
        m->recovery_pending = recover_dir(m) != 0;
    pthread_mutex_unlock(&g_lock);
    return e;
}

void rl_save_close(rl_save_mount *m)
{
    pthread_mutex_lock(&g_lock);
    if (!m->direct && !m->crashed)
        remove_tree(m->parent, m->work);
    if (m->lock_fd >= 0)
        close(m->lock_fd);
    fs_host_close(m->parent);
    pthread_mutex_unlock(&g_lock);
    free(m);
}