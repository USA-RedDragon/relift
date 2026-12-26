/**
 * @file mhost_win.c
 * @brief mhost.h on Windows, over the CRT's descriptor calls (core/hostio_win.h): files open, read, write, seek and
 * stat relative to the working directory. What Windows does not give the layer yet answers ENOSYS and is named
 * (mh_unsupported): opening relative to another directory, fchdir, descriptor paths, the volume list, directory
 * entries, the process's Unix identity, symbolic links, FIFOs and an exchanging rename. A file has no Unix owner, so
 * chown answers what xnu answers a process that is not root: success when it changes nothing, else EPERM. No Mac system call exists here, so every mh_native_* call answers
 * MH_NOT_NATIVE. close, fstat and lseek on a pipe hold the readiness sets (mhk_win_hold) so a pending zero-byte read
 * of theirs does not stall the call, and a write to a file or a change by path tells them (mhk_win_touched), as NTFS
 * reports a write through a handle that stays open only later and a change by path after the call returns.
 */
#if defined(_WIN32)

#include "mac_priv.h"
#include "mhost.h"
#include "mhost_k.h"

#include <direct.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <windows.h>

#include "hostio_win.h"

static int64_t fail(void) { return -(int64_t)mac_errno(errno); }

static int host_flags(uint32_t f)
{
    int o = (f & MH_O_RDWR) ? _O_RDWR : (f & MH_O_WRONLY) ? _O_WRONLY : _O_RDONLY;
    if (f & MH_O_APPEND)
        o |= _O_APPEND;
    if (f & MH_O_CREAT)
        o |= _O_CREAT;
    if (f & MH_O_TRUNC)
        o |= _O_TRUNC;
    if (f & MH_O_EXCL)
        o |= _O_EXCL;
    return o | _O_BINARY | _O_NOINHERIT;
}

static void from_host(const struct _stat64 *s, mh_file *st)
{
    memset(st, 0, sizeof *st);
    st->dev = (uint64_t)s->st_dev;
    st->ino = (uint64_t)s->st_ino;
    st->rdev = (uint64_t)s->st_rdev;
    st->size = (uint64_t)s->st_size;
    st->mode = (uint32_t)s->st_mode;
    st->nlink = (uint32_t)s->st_nlink;
    st->uid = (uint32_t)s->st_uid;
    st->gid = (uint32_t)s->st_gid;
    st->blksize = 4096;
    st->blocks = (st->size + 511) / 512;
    st->atime[0] = (int64_t)s->st_atime;
    st->mtime[0] = (int64_t)s->st_mtime;
    st->ctime[0] = (int64_t)s->st_ctime;
    st->btime[0] = (int64_t)s->st_ctime;
}

int64_t mh_open(int dir, const char *path, uint32_t flags, uint32_t mode)
{
    if (dir != MH_CWD)
        return mh_unsupported("opening a file relative to a directory descriptor");
    if (flags & (MH_O_DIRECTORY | MH_O_NONBLOCK | MH_O_NOFOLLOW))
        return mh_unsupported("opening with O_DIRECTORY, O_NONBLOCK or O_NOFOLLOW");
    int fd = _open(path, host_flags(flags), (int)(mode & (_S_IREAD | _S_IWRITE)));
    return fd < 0 ? fail() : fd;
}

int64_t mh_close(int fd)
{
    bool held = mhk_win_hold(fd);
    int64_t r = _close(fd) == 0 ? 0 : fail();
    if (held)
        mhk_win_release();
    return r;
}

int64_t mh_read(int fd, void *buf, size_t n)
{
    int k = _read(fd, buf, n > 0x7fffffff ? 0x7fffffff : (unsigned)n);
    return k < 0 ? fail() : k;
}

int64_t mh_write(int fd, const void *buf, size_t n)
{
    int k = _write(fd, buf, n > 0x7fffffff ? 0x7fffffff : (unsigned)n);
    if (k > 0)
        mhk_win_touched(fd);
    return k < 0 ? fail() : k;
}

int64_t mh_pread(int fd, void *buf, size_t n, uint64_t off)
{
    int64_t k = rl_io_at(fd, buf, n, (int64_t)off, 0);
    return k < 0 ? fail() : k;
}

int64_t mh_lseek(int fd, int64_t off, int whence)
{
    bool held = mhk_win_hold(fd);
    int64_t o = _lseeki64(fd, off, whence);
    int64_t r = o < 0 ? fail() : o;
    if (held)
        mhk_win_release();
    return r;
}

int64_t mh_fstat(int fd, mh_file *st)
{
    struct _stat64 s;
    bool held = mhk_win_hold(fd);
    int rc = _fstat64(fd, &s);
    int64_t r = rc != 0 ? fail() : 0;
    if (held)
        mhk_win_release();
    if (rc != 0)
        return r;
    from_host(&s, st);
    return 0;
}

int64_t mh_stat(int dir, const char *path, bool nofollow, mh_file *st)
{
    (void)nofollow;
    if (dir != MH_CWD)
        return mh_unsupported("stat relative to a directory descriptor");
    struct _stat64 s;
    if (_stat64(path, &s) != 0)
        return fail();
    from_host(&s, st);
    return 0;
}

int64_t mh_access(int dir, const char *path, int mode)
{
    if (dir != MH_CWD)
        return mh_unsupported("access relative to a directory descriptor");
    return _access(path, mode & 6) == 0 ? 0 : fail();
}

int64_t mh_chdir(const char *path) { return _chdir(path) == 0 ? 0 : fail(); }

int64_t mh_fchdir(int fd)
{
    (void)fd;
    return mh_unsupported("fchdir");
}

bool mh_isatty(int fd) { return _isatty(fd) != 0; }

int64_t mh_fd_path(int fd, char *buf, size_t n)
{
    (void)fd;
    (void)buf;
    (void)n;
    return mh_unsupported("the path of an open descriptor");
}

int64_t mh_realpath(const char *path, char *buf, size_t n) { return _fullpath(buf, path, n) ? 0 : fail(); }

int64_t mh_volumes(mh_volume *v, size_t max)
{
    (void)v;
    (void)max;
    return mh_unsupported("the volume list (getfsstat)");
}

int64_t mh_volume_at(const char *path, mh_volume *out)
{
    (void)path;
    (void)out;
    return mh_unsupported("the volume of a path (statfs)");
}

int64_t mh_volume_uuid(uint64_t dev, uint8_t out[16])
{
    (void)dev;
    memset(out, 0, 16);
    return mh_unsupported("a volume's UUID");
}

int64_t mh_dir_read(int fd, mh_dirent *e, size_t max)
{
    (void)fd;
    (void)e;
    (void)max;
    return mh_unsupported("reading a directory");
}

int64_t mh_dir_tell(int fd)
{
    (void)fd;
    return mh_unsupported("reading a directory");
}

int64_t mh_dir_seek(int fd, int64_t pos)
{
    (void)fd;
    (void)pos;
    return mh_unsupported("reading a directory");
}

uint32_t mh_pid(void) { return (uint32_t)GetCurrentProcessId(); }

int64_t mh_ids(mh_identity *out)
{
    (void)out;
    return mh_unsupported("the process's Unix identity (uid, gid, parent, session)");
}

int64_t mh_native_getfsstat(void *buf, size_t size)
{
    (void)buf;
    (void)size;
    return MH_NOT_NATIVE;
}

int64_t mh_native_fstatfs(int fd, void *buf)
{
    (void)fd;
    (void)buf;
    return MH_NOT_NATIVE;
}

int64_t mh_native_getattrlist(const char *path, const void *al, void *buf, size_t size, uint64_t opts)
{
    (void)path;
    (void)al;
    (void)buf;
    (void)size;
    (void)opts;
    return MH_NOT_NATIVE;
}

int64_t mh_native_fgetattrlist(int fd, const void *al, void *buf, size_t size, uint64_t opts)
{
    (void)fd;
    (void)al;
    (void)buf;
    (void)size;
    (void)opts;
    return MH_NOT_NATIVE;
}

int64_t mh_native_getattrlistbulk(int fd, const void *al, void *buf, size_t size, uint64_t opts)
{
    (void)fd;
    (void)al;
    (void)buf;
    (void)size;
    (void)opts;
    return MH_NOT_NATIVE;
}

int64_t mh_native_getdirentries(int fd, void *buf, size_t size, int64_t *base)
{
    (void)fd;
    (void)buf;
    (void)size;
    (void)base;
    return MH_NOT_NATIVE;
}

int64_t mh_pwrite(int fd, const void *buf, size_t n, uint64_t off)
{
    int64_t k = rl_io_at(fd, (void *)buf, n, (int64_t)off, 1);
    if (k > 0)
        mhk_win_touched(fd);
    return k < 0 ? fail() : k;
}

int64_t mh_rename(int fromdir, const char *from, int todir, const char *to, uint32_t flags)
{
    if (fromdir != MH_CWD || todir != MH_CWD)
        return mh_unsupported("rename relative to a directory descriptor");
    if (flags & MH_RENAME_SWAP)
        return mh_unsupported("renameatx_np with RENAME_SWAP");
    DWORD how = flags & MH_RENAME_EXCL ? 0 : MOVEFILE_REPLACE_EXISTING;
    if (MoveFileExA(from, to, how)) {
        mhk_win_touched(-1);
        return 0;
    }
    DWORD e = GetLastError();
    return e == ERROR_ALREADY_EXISTS || e == ERROR_FILE_EXISTS ? -17 : e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? -2 : -13;
}

int64_t mh_chmod(int dir, const char *path, uint32_t mode, bool nofollow)
{
    (void)nofollow;
    if (dir != MH_CWD)
        return mh_unsupported("chmod relative to a directory descriptor");
    if (_chmod(path, (mode & 0200) ? (_S_IREAD | _S_IWRITE) : _S_IREAD) != 0)
        return fail();
    mhk_win_touched(-1);
    return 0;
}

int64_t mh_fchmod(int fd, uint32_t mode)
{
    (void)fd;
    (void)mode;
    return mh_unsupported("fchmod");
}

int64_t mh_chown(int dir, const char *path, uint32_t uid, uint32_t gid, bool nofollow)
{
    (void)nofollow;
    if (dir != MH_CWD)
        return mh_unsupported("chown relative to a directory descriptor");
    struct _stat64 s;
    if (_stat64(path, &s) != 0)
        return fail();
    return uid == UINT32_MAX && gid == UINT32_MAX ? 0 : -1;
}

int64_t mh_fchown(int fd, uint32_t uid, uint32_t gid)
{
    mh_file st;
    int64_t rc = mh_fstat(fd, &st);
    if (rc != 0)
        return rc;
    return uid == UINT32_MAX && gid == UINT32_MAX ? 0 : -1;
}

int64_t mh_link(int fromdir, const char *from, int todir, const char *to, bool follow)
{
    (void)follow;
    if (fromdir != MH_CWD || todir != MH_CWD)
        return mh_unsupported("link relative to a directory descriptor");
    if (CreateHardLinkA(to, from, NULL)) {
        mhk_win_touched(-1);
        return 0;
    }
    DWORD e = GetLastError();
    return e == ERROR_ALREADY_EXISTS ? -17 : e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? -2 : -13;
}

int64_t mh_unlink(int dir, const char *path, bool rmdir)
{
    if (dir != MH_CWD)
        return mh_unsupported("unlink relative to a directory descriptor");
    if (rmdir)
        return _rmdir(path) == 0 ? 0 : fail();
    DWORD attr = GetFileAttributesA(path);
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY))
        return -1;
    if (_unlink(path) != 0)
        return fail();
    mhk_win_touched(-1);
    return 0;
}

int64_t mh_readlink(int dir, const char *path, char *buf, size_t n)
{
    (void)dir;
    (void)path;
    (void)buf;
    (void)n;
    return mh_unsupported("readlink");
}

int64_t mh_symlink(const char *target, int dir, const char *path)
{
    (void)target;
    (void)dir;
    (void)path;
    return mh_unsupported("symlink");
}

int64_t mh_mkdir(int dir, const char *path, uint32_t mode)
{
    (void)mode;
    if (dir != MH_CWD)
        return mh_unsupported("mkdir relative to a directory descriptor");
    return _mkdir(path) == 0 ? 0 : fail();
}

int64_t mh_mknod(int dir, const char *path, uint32_t mode, uint32_t dev)
{
    (void)dir;
    (void)path;
    (void)mode;
    (void)dev;
    return mh_unsupported("mknod and mkfifo");
}

int64_t mh_cpu_times(bool thread, uint64_t *user_us, uint64_t *sys_us)
{
    FILETIME c, e, k, u;
    BOOL ok = thread ? GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u) : GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    if (!ok)
        return -5;
    *user_us = (((uint64_t)u.dwHighDateTime << 32) | u.dwLowDateTime) / 10u;
    *sys_us = (((uint64_t)k.dwHighDateTime << 32) | k.dwLowDateTime) / 10u;
    return 0;
}

#endif
