/**
 * @file mhost_a_win.c
 * @brief mhost_a.h on Windows, over the CRT's descriptors and the Win32 calls behind them. The process is its own
 * process group and session (as a Mac process started by launchd is), and no other process is visible to it: another
 * pid answers ESRCH. What Windows does not have answers ENOSYS and is named (mh_unsupported).
 */
#if defined(_WIN32)

#include "mac_priv.h"
#include "mhost.h"
#include "mhost_a.h"

#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <windows.h>

#include <psapi.h>

static int64_t fail(void) { return -(int64_t)mac_errno(errno); }

int64_t mh_dup(int fd)
{
    int h = _dup(fd);
    return h < 0 ? fail() : h;
}

int64_t mh_pipe(int fds[2]) { return _pipe(fds, 16384, _O_BINARY | _O_NOINHERIT) == 0 ? 0 : fail(); }

int64_t mh_fsync(int fd, bool data)
{
    (void)data;
    return _commit(fd) == 0 ? 0 : fail();
}

int64_t mh_ftruncate(int fd, int64_t len)
{
    errno_t e = _chsize_s(fd, len);
    if (e) {
        errno = e;
        return fail();
    }
    return 0;
}

int64_t mh_truncate(int dir, const char *path, int64_t len)
{
    if (dir != MH_CWD && path[0] != '/')
        return mh_unsupported("truncating a file relative to a directory descriptor");
    int fd = _open(path, _O_WRONLY | _O_BINARY);
    if (fd < 0)
        return fail();
    int64_t rc = mh_ftruncate(fd, len);
    _close(fd);
    return rc;
}

int64_t mh_flock(int fd, int op)
{
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE)
        return -9;
    OVERLAPPED o;
    memset(&o, 0, sizeof o);
    if (op & 8)
        return UnlockFileEx(h, 0, MAXDWORD, MAXDWORD, &o) || GetLastError() == ERROR_NOT_LOCKED ? 0 : -22;
    DWORD flags = (op & 2 ? LOCKFILE_EXCLUSIVE_LOCK : 0) | (op & 4 ? LOCKFILE_FAIL_IMMEDIATELY : 0);
    if (LockFileEx(h, flags, 0, MAXDWORD, MAXDWORD, &o))
        return 0;
    return GetLastError() == ERROR_LOCK_VIOLATION || GetLastError() == ERROR_IO_PENDING ? -35 : -22;
}

uint32_t mh_umask(uint32_t mask)
{
    int old = 0;
    _umask_s((int)(mask & (_S_IREAD | _S_IWRITE)), &old);
    return (uint32_t)old;
}

int64_t mh_readv(int fd, const mh_iov *v, int n)
{
    int64_t total = 0;
    for (int i = 0; i < n; i++) {
        int64_t k = mh_read(fd, v[i].base, v[i].len);
        if (k < 0)
            return total ? total : k;
        total += k;
        if ((size_t)k < v[i].len)
            break;
    }
    return total;
}

int64_t mh_writev(int fd, const mh_iov *v, int n)
{
    int64_t total = 0;
    for (int i = 0; i < n; i++) {
        int64_t k = mh_write(fd, v[i].base, v[i].len);
        if (k < 0)
            return total ? total : k;
        total += k;
        if ((size_t)k < v[i].len)
            break;
    }
    return total;
}

int64_t mh_fd_access(int fd)
{
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE)
        return -9;
    return _write(fd, "", 0) == 0 ? 2 : 0;
}

void mh_sync(void) { _flushall(); }

int64_t mh_getpgid(uint32_t pid) { return pid == 0 || pid == mh_pid() ? (int64_t)mh_pid() : -3; }

int64_t mh_setpgid(uint32_t pid, uint32_t pgid)
{
    if (pid != 0 && pid != mh_pid())
        return -3;
    return pgid == 0 || pgid == mh_pid() ? 0 : -1;
}

int64_t mh_setsid(void) { return -1; }

int64_t mh_getgroups(uint32_t *g, size_t max)
{
    (void)g;
    (void)max;
    return mh_unsupported("the process's supplementary groups");
}

int64_t mh_login(char *buf, size_t n)
{
    DWORD k = (DWORD)(n > 0xffff ? 0xffff : n);
    if (!GetUserNameA(buf, &k))
        return GetLastError() == ERROR_INSUFFICIENT_BUFFER ? -34 : -5;
    return 0;
}

static int nice_of(DWORD c)
{
    switch (c) {
    case IDLE_PRIORITY_CLASS:
        return 20;
    case BELOW_NORMAL_PRIORITY_CLASS:
        return 10;
    case ABOVE_NORMAL_PRIORITY_CLASS:
        return -10;
    case HIGH_PRIORITY_CLASS:
        return -15;
    case REALTIME_PRIORITY_CLASS:
        return -20;
    default:
        return 0;
    }
}

int64_t mh_getpriority(int which, uint32_t who, int *prio)
{
    if (which != 0 || (who != 0 && who != mh_pid()))
        return -3;
    *prio = nice_of(GetPriorityClass(GetCurrentProcess()));
    return 0;
}

int64_t mh_setpriority(int which, uint32_t who, int prio)
{
    if (which != 0 || (who != 0 && who != mh_pid()))
        return -3;
    DWORD c = prio >= 20   ? IDLE_PRIORITY_CLASS
              : prio > 0   ? BELOW_NORMAL_PRIORITY_CLASS
              : prio == 0  ? NORMAL_PRIORITY_CLASS
              : prio > -15 ? ABOVE_NORMAL_PRIORITY_CLASS
                           : HIGH_PRIORITY_CLASS;
    return SetPriorityClass(GetCurrentProcess(), c) ? 0 : -1;
}

static int64_t us_of(FILETIME t) { return (int64_t)((((uint64_t)t.dwHighDateTime << 32) | t.dwLowDateTime) / 10); }

int64_t mh_rusage(bool children, mh_usage *out)
{
    memset(out, 0, sizeof *out);
    if (children)
        return 0;
    FILETIME c, e, k, u;
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u))
        return -5;
    out->utime_us = us_of(u);
    out->stime_us = us_of(k);
    return 0;
}

int64_t mh_getrlimit(int res, uint64_t out[2])
{
    if (res < 0 || res > 8)
        return -22;
    out[0] = out[1] = MH_RLIM_INFINITY;
    if (res == 8) {
        out[0] = MAC_FDS;
        out[1] = MAC_FDS;
    }
    return 0;
}

int64_t mh_setrlimit(int res, const uint64_t lim[2])
{
    (void)res;
    (void)lim;
    return 0;
}


int64_t mh_settime(int64_t sec, int32_t usec)
{
    (void)sec;
    (void)usec;
    return -1;
}

int64_t mh_adjtime(int64_t delta_us, int64_t *old)
{
    (void)delta_us;
    (void)old;
    return -1;
}

static struct {
    bool set;
    mh_identity id;
} cred;

int64_t mh_cred_get(mh_identity *out)
{
    if (!cred.set) {
        cred.id.ruid = cred.id.euid = cred.id.suid = 501;
        cred.id.rgid = cred.id.egid = cred.id.sgid = 20;
        cred.id.pid = cred.id.pgrp = cred.id.sid = mh_pid();
        cred.set = true;
    }
    *out = cred.id;
    return 0;
}

int64_t mh_setres(bool gid, int64_t r, int64_t e, int64_t s)
{
    mh_identity id;
    mh_cred_get(&id);
    uint32_t *ids = gid ? &cred.id.rgid : &cred.id.ruid;
    uint32_t *ef = gid ? &cred.id.egid : &cred.id.euid;
    uint32_t *sv = gid ? &cred.id.sgid : &cred.id.suid;
    if (r >= 0)
        *ids = (uint32_t)r;
    if (e >= 0)
        *ef = (uint32_t)e;
    if (s >= 0)
        *sv = (uint32_t)s;
    return 0;
}

int64_t mh_setgroups(const uint32_t *g, size_t n)
{
    (void)g;
    (void)n;
    return -1;
}

int64_t mh_chroot(const char *path)
{
    (void)path;
    return -1;
}

int64_t mh_host_uuid(uint8_t out[16])
{
    char s[64];
    DWORD n = sizeof s;
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Cryptography", "MachineGuid", RRF_RT_REG_SZ, NULL, s, &n) !=
        ERROR_SUCCESS)
        return -35;
    int k = 0;
    for (const char *p = s; *p && k < 16; p++) {
        if (*p == '-')
            continue;
        unsigned v;
        if (sscanf(p, "%2x", &v) != 1)
            return -35;
        out[k++] = (uint8_t)v;
        p++;
    }
    return k == 16 ? 0 : -35;
}

int64_t mh_native_statfs(const char *path, void *buf)
{
    (void)path;
    (void)buf;
    return MH_NOT_NATIVE;
}

int64_t mh_pathconf(int fd, const char *path, int name, int64_t *out)
{
    (void)fd;
    (void)path;
    switch (name) {
    case 1:
        *out = 1024;
        return 0;
    case 4:
        *out = 255;
        return 0;
    case 18:
        *out = 64;
        return 0;
    default:
        return -22;
    }
}

bool mh_resident(const void *p, size_t n)
{
    PSAPI_WORKING_SET_EX_INFORMATION w[16];
    size_t k = (n + 4095) / 4096;
    if (k > 16)
        k = 16;
    for (size_t i = 0; i < k; i++)
        w[i].VirtualAddress = (PVOID)((uintptr_t)p + i * 4096);
    if (!K32QueryWorkingSetEx(GetCurrentProcess(), w, (DWORD)(k * sizeof w[0])))
        return false;
    for (size_t i = 0; i < k; i++)
        if (w[i].VirtualAttributes.Valid)
            return true;
    return false;
}

int64_t mh_xattr(int op, int fd, const char *path, bool nofollow, const char *name, void *buf, size_t n, uint32_t flags)
{
    (void)op;
    (void)fd;
    (void)path;
    (void)nofollow;
    (void)name;
    (void)buf;
    (void)n;
    (void)flags;
    return -45;
}

int64_t mh_chflags(int fd, const char *path, uint32_t flags)
{
    (void)fd;
    (void)path;
    return flags ? -45 : 0;
}

int64_t mh_utimes(int fd, const char *path, const int64_t *t)
{
    int h = fd >= 0 ? fd : _open(path, _O_RDWR | _O_BINARY);
    if (h < 0)
        return fail();
    HANDLE w = (HANDLE)_get_osfhandle(h);
    FILETIME at, mt, *pa = NULL, *pm = NULL;
    if (t) {
        uint64_t a = (uint64_t)((t[0] + 11644473600ll) * 10000000ll + t[1] / 100);
        uint64_t m = (uint64_t)((t[2] + 11644473600ll) * 10000000ll + t[3] / 100);
        at.dwLowDateTime = (DWORD)a;
        at.dwHighDateTime = (DWORD)(a >> 32);
        mt.dwLowDateTime = (DWORD)m;
        mt.dwHighDateTime = (DWORD)(m >> 32);
        pa = &at;
        pm = &mt;
    } else {
        SYSTEMTIME now;
        GetSystemTime(&now);
        SystemTimeToFileTime(&now, &at);
        mt = at;
        pa = &at;
        pm = &mt;
    }
    BOOL ok = SetFileTime(w, NULL, pa, pm);
    if (fd < 0)
        _close(h);
    return ok ? 0 : -1;
}

int64_t mh_revoke(const char *path)
{
    (void)path;
    return -45;
}

#endif
