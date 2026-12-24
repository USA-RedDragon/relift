/**
 * @file fs.c
 * @brief The file system calls over host folders: /dev_hdd0/<path> is
 * <root>/dev_hdd0/<path>, and /dev_bdvd/<path> is <disc>/<path> when a
 * disc folder is mounted (rl_ps3_fs_mount_bdvd), opened for reading only.
 * Descriptors are small numbers from 3, as LV2
 * gives them; stdio streams keep it portable to every host.
 */
#include "ps3.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FILES 32u
#define FD_BASE 3u

#define O_ACCMODE 3u
#define O_CREAT 0x40u
#define O_TRUNC 0x200u
#define O_APPEND 0x400u

static char *g_root;
static char *g_bdvd;
static FILE *g_files[FILES];

bool rl_ps3_fs_init(const char *root)
{
    free(g_root);
    g_root = root ? strdup(root) : NULL;
    return !root || g_root;
}

bool rl_ps3_fs_shutdown(void)
{
    bool ok = true;
    for (unsigned i = 0; i < FILES; i++)
        if (g_files[i]) {
            ok = fclose(g_files[i]) == 0 && ok;
            g_files[i] = NULL;
        }
    free(g_root);
    g_root = NULL;
    free(g_bdvd);
    g_bdvd = NULL;
    return ok;
}

bool rl_ps3_fs_mount_bdvd(const char *dir)
{
    free(g_bdvd);
    g_bdvd = dir ? strdup(dir) : NULL;
    return !dir || g_bdvd;
}

static FILE *file(uint32_t fd) { return fd >= FD_BASE && fd - FD_BASE < FILES ? g_files[fd - FD_BASE] : NULL; }

/**
 * @brief The host path of a guest path under /dev_hdd0 or the mounted /dev_bdvd, or false; no component may be "..".
 * disc tells which of the two it is.
 */
static bool host_path(const char *path, char *out, size_t n, bool *disc)
{
    static const char hdd[] = "/dev_hdd0/";
    static const char bdvd[] = "/dev_bdvd";
    if (strstr(path, ".."))
        return false;
    int w = -1;
    *disc = strncmp(path, bdvd, sizeof bdvd - 1) == 0 && path[sizeof bdvd - 1] == '/';
    if (*disc && g_bdvd)
        w = snprintf(out, n, "%s%s", g_bdvd, path + sizeof bdvd - 1);
    else if (g_root && strncmp(path, hdd, sizeof hdd - 1) == 0)
        w = snprintf(out, n, "%s%s", g_root, path);
    return w > 0 && (size_t)w < n;
}

uint32_t rl_ps3_fs_open(const char *path, uint32_t flags, uint32_t *fd)
{
    char host[1024];
    bool disc = false;
    if (!host_path(path, host, sizeof host, &disc))
        return RL_PS3_ENOENT;
    unsigned slot = 0;
    while (slot < FILES && g_files[slot])
        slot++;
    if (slot == FILES)
        return RL_PS3_EINVAL;
    bool read_only = (flags & O_ACCMODE) == 0;
    if (disc && (!read_only || (flags & (O_CREAT | O_TRUNC | O_APPEND))))
        return RL_PS3_EINVAL;
    FILE *f = NULL;
    if (read_only)
        f = fopen(host, "rb");
    else if (flags & O_APPEND)
        f = fopen(host, (flags & O_ACCMODE) == 2 ? "a+b" : "ab");
    else if (flags & O_TRUNC)
        f = fopen(host, "w+b");
    else {
        f = fopen(host, "r+b");
        if (!f && (flags & O_CREAT))
            f = fopen(host, "w+b");
    }
    if (!f)
        return RL_PS3_ENOENT;
    g_files[slot] = f;
    *fd = FD_BASE + slot;
    return RL_PS3_OK;
}

uint32_t rl_ps3_fs_read(uint32_t fd, void *dst, uint64_t size, uint64_t *nread)
{
    FILE *f = file(fd);
    if (!f)
        return RL_PS3_EBADF;
    *nread = fread(dst, 1, (size_t)size, f);
    return RL_PS3_OK;
}

uint32_t rl_ps3_fs_write(uint32_t fd, const void *src, uint64_t size, uint64_t *written)
{
    FILE *f = file(fd);
    if (!f)
        return RL_PS3_EBADF;
    *written = fwrite(src, 1, (size_t)size, f);
    return RL_PS3_OK;
}

uint32_t rl_ps3_fs_close(uint32_t fd)
{
    FILE *f = file(fd);
    if (!f)
        return RL_PS3_EBADF;
    g_files[fd - FD_BASE] = NULL;
    return fclose(f) == 0 ? RL_PS3_OK : RL_PS3_EBADF;
}

uint32_t rl_ps3_fs_size(uint32_t fd, uint64_t *size)
{
    FILE *f = file(fd);
    if (!f)
        return RL_PS3_EBADF;
    long at = ftell(f);
    if (at < 0 || fseek(f, 0, SEEK_END) != 0)
        return RL_PS3_EBADF;
    long end = ftell(f);
    if (end < 0 || fseek(f, at, SEEK_SET) != 0)
        return RL_PS3_EBADF;
    *size = (uint64_t)end;
    return RL_PS3_OK;
}

uint32_t rl_ps3_fs_lseek(uint32_t fd, int64_t offset, uint32_t whence, uint64_t *pos)
{
    FILE *f = file(fd);
    if (!f)
        return RL_PS3_EBADF;
    if (whence > 2 || fseek(f, (long)offset, whence == 0 ? SEEK_SET : whence == 1 ? SEEK_CUR : SEEK_END) != 0)
        return RL_PS3_EINVAL;
    long at = ftell(f);
    if (at < 0)
        return RL_PS3_EINVAL;
    *pos = (uint64_t)at;
    return RL_PS3_OK;
}
