/**
 * @file hostio_win.c
 * @brief hostio.h over Win32 and the C runtime's descriptors: Windows.
 *
 * A host descriptor is a CRT file descriptor over a handle opened with
 * CreateFileW, so a directory opens like a file. Guest paths are UTF-8 with
 * `/` separators, which Windows takes as they are, except that a path that
 * starts `/c/` or `/c` (one letter, then a separator or the end) names drive
 * C: and `getcwd` answers in that form, so the paths a Linux program sees
 * are absolute. There are no directory
 * descriptors to open relative to: a path relative to one is joined to the
 * directory's own path. Symbolic links and ownership have no Windows form
 * here: a link is followed and every file belongs to user and group 1000.
 * Windows keeps no status flags on a descriptor, so the access mode,
 * O_APPEND and O_NONBLOCK are kept beside it (shared by its duplicates); a
 * read of an empty pipe with O_NONBLOCK answers EAGAIN, and a positioned read
 * or write leaves the file position where it was. A pipe's two ends share an
 * inode number of their own. An epoll wait sleeps on Windows objects: an
 * event relift sets when it writes to, reads from or closes a pipe end, the
 * Winsock event of each socket and each console handle; only a pipe made
 * outside relift and a nested epoll instance are looked at again in slices.
 */
#if defined(_WIN32)

#include "hostio.h"
#include "hostfs2.h"

#include <winsock2.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>
#include <tlhelp32.h>

#define PATH_MAX_W 32768

static int g_umask = 022;

static int64_t map_error(DWORD e)
{
    switch (e) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_DRIVE:
        return -L_ENOENT;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
        return -L_EACCES;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS:
        return -L_EEXIST;
    case ERROR_DIR_NOT_EMPTY:
        return -L_ENOTEMPTY;
    case ERROR_DIRECTORY:
        return -L_ENOTDIR;
    case ERROR_INVALID_HANDLE:
        return -L_EBADF;
    case ERROR_BROKEN_PIPE:
    case ERROR_NO_DATA:
    case ERROR_PIPE_NOT_CONNECTED:
        return -L_EPIPE;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
        return -L_ENOMEM;
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
        return -L_ENOSPC;
    case ERROR_WRITE_PROTECT:
        return -L_EROFS;
    case ERROR_INVALID_PARAMETER:
    case ERROR_INVALID_NAME:
    case ERROR_NEGATIVE_SEEK:
        return -L_EINVAL;
    case ERROR_FILENAME_EXCED_RANGE:
        return -L_ENAMETOOLONG;
    case ERROR_NOT_SAME_DEVICE:
        return -L_EXDEV;
    case ERROR_TOO_MANY_OPEN_FILES:
        return -L_EMFILE;
    case ERROR_NOT_SUPPORTED:
        return -L_ENOTSUP;
    default:
        return -L_EIO;
    }
}

static int64_t last_error(void) { return map_error(GetLastError()); }

static HANDLE handle_of(int fd) { return (HANDLE)_get_osfhandle(fd); }

enum { WFD_MAX = 4096 };

typedef struct seq_record {
    struct seq_record *next;
    size_t size;
    uint8_t data[];
} seq_record;

typedef struct seq_end {
    struct seq_end *peer;
    seq_record *head, *tail;
    size_t used;
    unsigned refs;
    bool eof;
} seq_end;

static SRWLOCK seq_lock = SRWLOCK_INIT;


/** @brief What Windows keeps nowhere for a descriptor: its open file description's id (shared by dups), access mode, O_APPEND and O_NONBLOCK, and the pipe it is an end of. */
typedef struct wfd {
    uint32_t desc;
    uint32_t pipe;
    uint8_t known;
    uint8_t acc;
    uint8_t append;
    uint8_t nonblock;
    uint8_t reuse;
    seq_end *seq;
} wfd;

static wfd g_wfd[WFD_MAX];
static volatile LONG g_ids;

static wfd *wfd_of(int fd) { return fd >= 0 && fd < WFD_MAX && g_wfd[fd].known ? &g_wfd[fd] : NULL; }

static void wfd_note(int fd, uint32_t acc, bool append, uint32_t pipe)
{
    if (fd < 0 || fd >= WFD_MAX)
        return;
    g_wfd[fd] = (wfd){ .desc = (uint32_t)InterlockedIncrement(&g_ids), .pipe = pipe, .known = 1, .acc = (uint8_t)acc, .append = append };
}

/** @brief Queue records in process. One byte on the connected loopback socket keeps the wait layer readable while records or EOF remain. */
int64_t hio_win_seq_pair(int sv[2])
{
    wfd *a = wfd_of(sv[0]), *b = wfd_of(sv[1]);
    if (!a || !b)
        return -L_EMFILE;
    seq_end *x = calloc(1, sizeof *x), *y = calloc(1, sizeof *y);
    if (!x || !y) {
        free(x);
        free(y);
        return -L_ENOMEM;
    }
    x->peer = y;
    y->peer = x;
    x->refs = y->refs = 1;
    a->seq = x;
    b->seq = y;
    return 0;
}

bool hio_win_seq(int fd)
{
    wfd *f = wfd_of(fd);
    return f && f->seq;
}

static void seq_eof(seq_end *end, SOCKET sender)
{
    if (!end || end->eof)
        return;
    if (!end->head)
        send(sender, "", 1, 0);
    end->eof = true;
}

static void seq_drop(wfd *f, SOCKET sender)
{
    seq_end *end = f->seq;
    f->seq = NULL;
    if (!end || --end->refs)
        return;
    if (end->peer) {
        seq_eof(end->peer, sender);
        end->peer->peer = NULL;
    }
    while (end->head) {
        seq_record *record = end->head;
        end->head = record->next;
        free(record);
    }
    free(end);
}

int64_t hio_win_seq_shutdown(int fd, int how)
{
    AcquireSRWLockExclusive(&seq_lock);
    seq_end *end = g_wfd[fd].seq;
    if (end && how != 0)
        seq_eof(end->peer, (SOCKET)(uintptr_t)handle_of(fd));
    if (end && how != 1 && !end->eof) {
        for (int i = 0; i < WFD_MAX; ++i) {
            if (end->peer && g_wfd[i].seq == end->peer) {
                seq_eof(end, (SOCKET)(uintptr_t)handle_of(i));
                break;
            }
        }
    }
    ReleaseSRWLockExclusive(&seq_lock);
    return end ? 0 : -L_EBADF;
}

int64_t hio_win_seq_send(int fd, const void *data, size_t size)
{
    enum { budget = 212992 };
    if (size > budget - 32)
        return -L_EMSGSIZE;
    AcquireSRWLockExclusive(&seq_lock);
    seq_end *end = g_wfd[fd].seq;
    seq_end *to = end ? end->peer : NULL;
    int64_t rc = -L_EPIPE;
    if (to && !to->eof) {
        size_t cost = sizeof(seq_record) + size;
        seq_record *record = to->used >= budget ? NULL : malloc(cost);
        rc = to->used >= budget ? -L_EAGAIN : -L_ENOMEM;
        if (record) {
            record->size = size;
            record->next = NULL;
            if (size)
                memcpy(record->data, data, size);
            if (!to->head && send((SOCKET)(uintptr_t)handle_of(fd), "", 1, 0) != 1) {
                free(record);
                rc = -L_EAGAIN;
            } else {
                if (to->tail)
                    to->tail->next = record;
                else
                    to->head = record;
                to->tail = record;
                to->used += cost;
                rc = (int64_t)size;
            }
        }
    }
    ReleaseSRWLockExclusive(&seq_lock);
    return rc;
}

int64_t hio_win_seq_recv(int fd, hio_msg *m, uint32_t flags)
{
    AcquireSRWLockExclusive(&seq_lock);
    seq_end *end = g_wfd[fd].seq;
    int64_t rc = !end ? -L_EBADF : end->eof ? 0 : -L_EAGAIN;
    m->flags = m->namelen = 0;
    m->nrights = 0;
    if (end && end->head) {
        seq_record *record = end->head;
        size_t n = record->size < m->len ? record->size : m->len;
        if (n)
            memcpy(m->data, record->data, n);
        if (n < record->size)
            m->flags = 0x20;
        rc = (int64_t)(flags & 0x20 ? record->size : n);
        if (!(flags & 2)) {
            end->head = record->next;
            end->used -= sizeof *record + record->size;
            free(record);
            if (!end->head) {
                end->tail = NULL;
                if (!end->eof) {
                    char token;
                    recv((SOCKET)(uintptr_t)handle_of(fd), &token, 1, 0);
                }
            }
        }
    }
    ReleaseSRWLockExclusive(&seq_lock);
    return rc;
}

static void wfd_copy(int from, int to)
{
    if (to < 0 || to >= WFD_MAX)
        return;
    AcquireSRWLockExclusive(&seq_lock);
    wfd *f = wfd_of(from);
    if (f && f->seq)
        ++f->seq->refs;
    g_wfd[to] = f ? *f : (wfd){ 0 };
    ReleaseSRWLockExclusive(&seq_lock);
}

typedef LONG(NTAPI *nt_query_file_fn)(HANDLE, void *, void *, ULONG, int);

/** @brief The access mode of a handle relift did not open, from the access it was granted (FileAccessInformation); O_RDWR when Windows will not say. */
static uint32_t granted_access(HANDLE h)
{
    static nt_query_file_fn query;
    if (!query)
        query = (nt_query_file_fn)(void (*)(void))GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationFile");
    ULONG_PTR io[2];
    ACCESS_MASK mask = 0;
    if (!query || query(h, io, &mask, sizeof mask, 8) < 0)
        return L_O_RDWR;
    bool r = (mask & (FILE_READ_DATA | GENERIC_READ)) != 0, w = (mask & (FILE_WRITE_DATA | FILE_APPEND_DATA | GENERIC_WRITE)) != 0;
    return r && !w ? L_O_RDONLY : w && !r ? L_O_WRONLY : L_O_RDWR;
}

static bool is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

static bool widen(const char *s, wchar_t *out, size_t cap)
{
    if (s[0] == '/' && is_letter(s[1]) && (s[2] == '/' || s[2] == 0)) {
        if (cap < 4)
            return false;
        out[0] = (wchar_t)s[1];
        out[1] = L':';
        out[2] = L'/';
        s += s[2] ? 3 : 2;
        out += 3;
        cap -= 3;
    }
    return MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)cap) > 0;
}

static bool narrow(const wchar_t *s, char *out, size_t cap)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, out, (int)cap, NULL, NULL);
    return n > 0;
}

static bool is_absolute(const char *p) { return p[0] == '/' || p[0] == '\\' || (p[0] && p[1] == ':'); }

/** @brief The wide path of `path` relative to directory descriptor `dir`. */
static int64_t wpath(int dir, const char *path, wchar_t *out)
{
    if (dir == HIO_CWD || is_absolute(path))
        return widen(path, out, PATH_MAX_W) ? 0 : -L_ENAMETOOLONG;
    wchar_t base[PATH_MAX_W];
    DWORD n = GetFinalPathNameByHandleW(handle_of(dir), base, PATH_MAX_W, FILE_NAME_NORMALIZED);
    if (n == 0 || n >= PATH_MAX_W)
        return -L_EBADF;
    size_t skip = wcsncmp(base, L"\\\\?\\", 4) == 0 ? 4 : 0;
    wchar_t rel[PATH_MAX_W];
    if (!widen(path, rel, PATH_MAX_W))
        return -L_ENAMETOOLONG;
    if (wcslen(base + skip) + wcslen(rel) + 2 >= PATH_MAX_W)
        return -L_ENAMETOOLONG;
    wcscpy(out, base + skip);
    wcscat(out, L"\\");
    wcscat(out, rel);
    return 0;
}

/** @brief The errno of a failed call on path w: Windows answers ENOENT where a leading component is a file, which the kernel answers ENOTDIR. */
static int64_t path_error(const wchar_t *w)
{
    DWORD e = GetLastError();
    if (e != ERROR_PATH_NOT_FOUND && e != ERROR_FILE_NOT_FOUND && e != ERROR_DIRECTORY && e != ERROR_INVALID_NAME)
        return map_error(e);
    wchar_t p[PATH_MAX_W];
    size_t n = wcslen(w);
    if (n >= PATH_MAX_W)
        return map_error(e);
    wcscpy(p, w);
    for (size_t i = wcsncmp(w, L"\\\\?\\", 4) == 0 ? 4 : 1; i < n; i++) {
        if (p[i] != L'/' && p[i] != L'\\')
            continue;
        if (p[i - 1] == L':')
            continue;
        p[i] = 0;
        DWORD a = GetFileAttributesW(p);
        p[i] = w[i];
        if (a == INVALID_FILE_ATTRIBUTES)
            break;
        if (!(a & FILE_ATTRIBUTE_DIRECTORY))
            return -L_ENOTDIR;
    }
    return map_error(e);
}

void hio_init(void) {}

int64_t hio_open(int dir, const char *path, uint32_t lf, uint32_t mode)
{
    (void)mode;
    wchar_t w[PATH_MAX_W];
    int64_t rc = wpath(dir, path, w);
    if (rc < 0)
        return rc;
    if ((lf & L_O_TMPFILE) == L_O_TMPFILE || (lf & L_O_PATH))
        return -L_EINVAL;
    DWORD access = 0;
    switch (lf & L_O_ACCMODE) {
    case L_O_RDONLY:
        access = GENERIC_READ;
        break;
    case L_O_WRONLY:
        access = GENERIC_WRITE;
        break;
    case L_O_RDWR:
        access = GENERIC_READ | GENERIC_WRITE;
        break;
    default:
        return -L_EINVAL;
    }
    DWORD disp;
    if (lf & L_O_CREAT)
        disp = (lf & L_O_EXCL) ? CREATE_NEW : (lf & L_O_TRUNC) ? CREATE_ALWAYS : OPEN_ALWAYS;
    else
        disp = (lf & L_O_TRUNC) ? TRUNCATE_EXISTING : OPEN_EXISTING;
    DWORD attrs = FILE_ATTRIBUTE_NORMAL | FILE_FLAG_BACKUP_SEMANTICS;
    if (lf & L_O_NOFOLLOW)
        attrs |= FILE_FLAG_OPEN_REPARSE_POINT;
    HANDLE h = CreateFileW(w, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, disp, attrs, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return path_error(w);
    if (lf & L_O_DIRECTORY) {
        BY_HANDLE_FILE_INFORMATION info;
        if (!GetFileInformationByHandle(h, &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            CloseHandle(h);
            return -L_ENOTDIR;
        }
    }
    int fd = _open_osfhandle((intptr_t)h, _O_BINARY | ((lf & L_O_APPEND) ? _O_APPEND : 0));
    if (fd < 0) {
        CloseHandle(h);
        return -L_EMFILE;
    }
    wfd_note(fd, lf & L_O_ACCMODE, (lf & L_O_APPEND) != 0, 0);
    if (fd < WFD_MAX)
        g_wfd[fd].nonblock = (lf & L_O_NONBLOCK) != 0;
    return fd;
}

static void ep_forget(int fd);
static void ep_kick_pipe(uint32_t id);

int64_t hio_close(int fd)
{
    ep_forget(fd);
    uint32_t pipe = 0;
    if (fd >= 0 && fd < WFD_MAX) {
        if (g_wfd[fd].seq) {
            AcquireSRWLockExclusive(&seq_lock);
            seq_drop(&g_wfd[fd], (SOCKET)(uintptr_t)handle_of(fd));
            ReleaseSRWLockExclusive(&seq_lock);
        }
        pipe = g_wfd[fd].pipe;
        g_wfd[fd] = (wfd){ 0 };
    }
    if (pipe) {
        int rc = _close(fd);
        ep_kick_pipe(pipe);
        return rc < 0 ? -L_EBADF : 0;
    }
    return _close(fd) < 0 ? -L_EBADF : 0;
}

/** @brief Whether a read of h would block: a pipe with nothing in it and its writer still open, or a console with no input. */
static bool would_block(HANDLE h)
{
    DWORD type = GetFileType(h), avail = 0;
    if (type == FILE_TYPE_PIPE)
        return PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL) && avail == 0;
    if (type == FILE_TYPE_CHAR)
        return WaitForSingleObject(h, 0) != WAIT_OBJECT_0;
    return false;
}

int64_t hio_read(int fd, void *buf, size_t n)
{
    if (hio_win_seq(fd)) {
        hio_msg msg = { .data = buf, .len = n };
        return n ? hio_win_seq_recv(fd, &msg, 0) : 0;
    }
    HANDLE h = handle_of(fd);
    wfd *f = wfd_of(fd);
    if (f && f->nonblock && n && would_block(h))
        return -L_EAGAIN;
    DWORD got = 0;
    if (!ReadFile(h, buf, (DWORD)(n > 0x7fffffffu ? 0x7fffffffu : n), &got, NULL)) {
        DWORD e = GetLastError();
        if (e == ERROR_BROKEN_PIPE || e == ERROR_HANDLE_EOF)
            return 0;
        return map_error(e);
    }
    if (got && f && f->pipe)
        ep_kick_pipe(f->pipe);
    return got;
}

int64_t hio_write(int fd, const void *buf, size_t n)
{
    if (hio_win_seq(fd))
        return hio_win_seq_send(fd, buf, n);
    int r = _write(fd, buf, (unsigned)(n > 0x7fffffffu ? 0x7fffffffu : n));
    wfd *f = wfd_of(fd);
    if (r > 0 && f && f->pipe)
        ep_kick_pipe(f->pipe);
    return r < 0 ? last_error() : r;
}

static int64_t at_offset(int fd, uint64_t off, void *rbuf, const void *wbuf, size_t n)
{
    HANDLE h = handle_of(fd);
    OVERLAPPED o;
    memset(&o, 0, sizeof o);
    o.Offset = (DWORD)off;
    o.OffsetHigh = (DWORD)(off >> 32);
    DWORD done = 0;
    DWORD len = (DWORD)(n > 0x7fffffffu ? 0x7fffffffu : n);
    LARGE_INTEGER zero = { 0 }, pos;
    bool kept = SetFilePointerEx(h, zero, &pos, FILE_CURRENT) != 0;
    BOOL ok = rbuf ? ReadFile(h, rbuf, len, &done, &o) : WriteFile(h, wbuf, len, &done, &o);
    DWORD err = ok ? 0 : GetLastError();
    if (kept)
        SetFilePointerEx(h, pos, NULL, FILE_BEGIN);
    SetLastError(err);
    if (!ok) {
        DWORD e = GetLastError();
        if (e == ERROR_HANDLE_EOF)
            return 0;
        return map_error(e);
    }
    return done;
}

int64_t hio_pread(int fd, void *buf, size_t n, uint64_t off) { return at_offset(fd, off, buf, NULL, n); }

int64_t hio_pwrite(int fd, const void *buf, size_t n, uint64_t off) { return at_offset(fd, off, NULL, buf, n); }

int64_t hio_lseek(int fd, int64_t off, int whence)
{
    int w;
    switch (whence) {
    case L_SEEK_SET:
        w = SEEK_SET;
        break;
    case L_SEEK_CUR:
        w = SEEK_CUR;
        break;
    case L_SEEK_END:
        w = SEEK_END;
        break;
    default:
        return -L_EINVAL;
    }
    __int64 r = _lseeki64(fd, off, w);
    if (r < 0)
        return GetFileType(handle_of(fd)) == FILE_TYPE_DISK ? -L_EINVAL : -L_ESPIPE;
    return r;
}

static int64_t unix_time_s(FILETIME ft, uint64_t *nsec)
{
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    uint64_t since_epoch = t >= 116444736000000000ull ? t - 116444736000000000ull : 0;
    *nsec = (since_epoch % 10000000ull) * 100;
    return (int64_t)(since_epoch / 10000000ull);
}


bool hio_win_socket(int fd, uintptr_t *sock)
{
    HANDLE h = handle_of(fd);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    int type = 0, len = sizeof type;
    if (getsockopt((SOCKET)(uintptr_t)h, SOL_SOCKET, SO_TYPE, (char *)&type, &len) != 0)
        return false;
    if (sock)
        *sock = (uintptr_t)h;
    return true;
}

bool hio_win_tcp_reuse(int fd, const int *value)
{
    wfd *f = wfd_of(fd);
    if (!f)
        return false;
    if (value) {
        for (int i = 0; i < WFD_MAX; ++i)
            if (g_wfd[i].known && g_wfd[i].desc == f->desc)
                g_wfd[i].reuse = *value != 0;
    }
    return f->reuse != 0;
}

int64_t hio_win_adopt_socket(uintptr_t sock)
{
    int fd = _open_osfhandle((intptr_t)sock, _O_BINARY | _O_NOINHERIT);
    if (fd >= 0)
        wfd_note(fd, L_O_RDWR, false, 0);
    return fd < 0 ? -L_EMFILE : fd;
}

uint32_t hio_win_socket_ready(uintptr_t sock, uint32_t events, int64_t timeout_ns)
{
    fd_set rd, wr, ex;
    FD_ZERO(&rd);
    FD_ZERO(&wr);
    FD_ZERO(&ex);
    SOCKET s = (SOCKET)sock;
    if (events & L_POLLIN)
        FD_SET(s, &rd);
    if (events & L_POLLOUT)
        FD_SET(s, &wr);
    FD_SET(s, &ex);
    struct timeval tv = { 0, 0 };
    if (timeout_ns > 0) {
        tv.tv_sec = (long)(timeout_ns / 1000000000);
        tv.tv_usec = (long)((timeout_ns % 1000000000) / 1000);
    }
    int n = select(0, &rd, &wr, &ex, timeout_ns < 0 ? NULL : &tv);
    uint32_t out = 0;
    if (n > 0) {
        if (FD_ISSET(s, &rd))
            out |= L_POLLIN;
        if (FD_ISSET(s, &wr))
            out |= L_POLLOUT;
        if (FD_ISSET(s, &ex))
            out |= L_POLLERR;
    }
    return out;
}

static int64_t stat_handle(HANDLE h, l_stat *st)
{
    memset(st, 0, sizeof *st);
    DWORD type = GetFileType(h);
    st->st_uid = st->st_gid = 1000;
    st->st_blksize = 4096;
    if (type == FILE_TYPE_CHAR) {
        st->st_mode = L_S_IFCHR | 0620;
        st->st_nlink = 1;
        return 0;
    }
    int sock_type = 0, sock_len = sizeof sock_type;
    if (getsockopt((SOCKET)(uintptr_t)h, SOL_SOCKET, SO_TYPE, (char *)&sock_type, &sock_len) == 0) {
        st->st_mode = L_S_IFSOCK | 0777;
        st->st_nlink = 1;
        return 0;
    }
    if (type == FILE_TYPE_PIPE) {
        st->st_mode = L_S_IFIFO | 0600;
        st->st_nlink = 1;
        return 0;
    }
    BY_HANDLE_FILE_INFORMATION i;
    if (!GetFileInformationByHandle(h, &i))
        return last_error();
    uint64_t size = ((uint64_t)i.nFileSizeHigh << 32) | i.nFileSizeLow;
    bool dir = (i.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    bool ro = (i.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0;
    st->st_dev = i.dwVolumeSerialNumber;
    st->st_ino = ((uint64_t)i.nFileIndexHigh << 32) | i.nFileIndexLow;
    st->st_mode = dir ? (L_S_IFDIR | (ro ? 0555 : 0755)) : (L_S_IFREG | (ro ? 0444 : 0644));
    st->st_nlink = i.nNumberOfLinks;
    st->st_size = dir ? 0 : (int64_t)size;
    st->st_blocks = (int64_t)((size + 511) / 512);
    st->st_atime_sec = unix_time_s(i.ftLastAccessTime, &st->st_atime_ns);
    st->st_mtime_sec = unix_time_s(i.ftLastWriteTime, &st->st_mtime_ns);
    st->st_ctime_sec = unix_time_s(i.ftCreationTime, &st->st_ctime_ns);
    return 0;
}

int64_t hio_fstat(int fd, l_stat *st)
{
    HANDLE h = handle_of(fd);
    if (h == INVALID_HANDLE_VALUE)
        return -L_EBADF;
    int64_t rc = stat_handle(h, st);
    if (rc == 0 && (st->st_mode & L_S_IFMT) == L_S_IFIFO) {
        wfd *f = wfd_of(fd);
        st->st_dev = 0xc;
        st->st_ino = f && f->pipe ? f->pipe : (uint64_t)(uintptr_t)h | (1ull << 40);
    }
    return rc;
}

int64_t hio_stat(int dir, const char *path, bool nofollow, l_stat *st)
{
    wchar_t w[PATH_MAX_W];
    int64_t rc = wpath(dir, path, w);
    if (rc < 0)
        return rc;
    HANDLE h = CreateFileW(w, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | (nofollow ? FILE_FLAG_OPEN_REPARSE_POINT : 0), NULL);
    if (h == INVALID_HANDLE_VALUE)
        return path_error(w);
    rc = stat_handle(h, st);
    CloseHandle(h);
    return rc;
}

int64_t hio_ftruncate(int fd, uint64_t len) { return _chsize_s(fd, (__int64)len) != 0 ? -L_EINVAL : 0; }

int64_t hio_fsync(int fd) { return FlushFileBuffers(handle_of(fd)) ? 0 : last_error(); }

int64_t hio_dup(int fd, int min)
{
    (void)min;
    int r = _dup(fd);
    if (r < 0)
        return -L_EMFILE;
    _setmode(r, _O_BINARY);
    wfd_copy(fd, r);
    return r;
}

int64_t hio_dup2(int fd, int target)
{
    if (fd == target && wfd_of(fd))
        return target;
    int saved = -1;
    if (hio_win_seq(target)) {
        saved = _dup(target);
        if (saved < 0)
            return -L_EMFILE;
    }
    if (_dup2(fd, target) < 0) {
        if (saved >= 0)
            _close(saved);
        return -L_EBADF;
    }
    if (saved >= 0) {
        AcquireSRWLockExclusive(&seq_lock);
        seq_drop(&g_wfd[target], (SOCKET)(uintptr_t)handle_of(saved));
        ReleaseSRWLockExclusive(&seq_lock);
        _close(saved);
    }
    wfd_copy(fd, target);
    return target;
}

int64_t hio_pipe(int fds[2])
{
    if (_pipe(fds, 65536, _O_BINARY) < 0)
        return -L_EMFILE;
    uint32_t id = (uint32_t)InterlockedIncrement(&g_ids);
    wfd_note(fds[0], L_O_RDONLY, false, id);
    wfd_note(fds[1], L_O_WRONLY, false, id);
    return 0;
}

int64_t hio_mkdir(int dir, const char *path, uint32_t mode)
{
    (void)mode;
    wchar_t w[PATH_MAX_W];
    int64_t rc = wpath(dir, path, w);
    if (rc < 0)
        return rc;
    return CreateDirectoryW(w, NULL) ? 0 : last_error();
}

int64_t hio_symlink(const char *target, int dir, const char *path)
{
    (void)target;
    (void)dir;
    (void)path;
    return -L_EPERM;
}

int64_t hio_link(int od, const char *op, int nd, const char *np, bool follow)
{
    (void)follow;
    wchar_t wo[PATH_MAX_W], wn[PATH_MAX_W];
    int64_t rc = wpath(od, op, wo);
    if (rc == 0)
        rc = wpath(nd, np, wn);
    if (rc < 0)
        return rc;
    return CreateHardLinkW(wn, wo, NULL) ? 0 : last_error();
}

/** @brief Windows file systems hold no FIFO nodes: the name is checked as for any node (EEXIST, ENOENT, ENOTDIR), then refused with EPERM, as Linux refuses one on vfat. */
int64_t hio_mkfifo(int dir, const char *path, uint32_t mode) { return hio_mknod(dir, path, L_S_IFIFO | mode, 0, 0); }

int64_t hio_statfs(int fd, const char *path, l_statfs *out)
{
    wchar_t w[PATH_MAX_W], root[PATH_MAX_W];
    const wchar_t *at = NULL;
    if (path) {
        int64_t rc = wpath(HIO_CWD, path, w);
        if (rc < 0)
            return rc;
        if (GetFileAttributesW(w) == INVALID_FILE_ATTRIBUTES)
            return path_error(w);
        at = w;
    } else if (fd >= 0) {
        HANDLE h = handle_of(fd);
        if (h == INVALID_HANDLE_VALUE)
            return -L_EBADF;
        DWORD n = GetFileType(h) == FILE_TYPE_DISK ? GetFinalPathNameByHandleW(h, w, PATH_MAX_W, FILE_NAME_NORMALIZED) : 0;
        if (n && n < PATH_MAX_W)
            at = w;
    }
    if (at && !GetVolumePathNameW(at, root, PATH_MAX_W))
        at = NULL;
    ULARGE_INTEGER avail, total, freeb;
    if (!GetDiskFreeSpaceExW(at ? root : NULL, &avail, &total, &freeb))
        return last_error();
    DWORD serial = 0, namelen = 255;
    if (at)
        GetVolumeInformationW(root, NULL, 0, &serial, &namelen, NULL, NULL, 0);
    memset(out, 0, sizeof *out);
    out->f_type = 0x5346544e;
    out->f_bsize = 4096;
    out->f_frsize = 4096;
    out->f_blocks = total.QuadPart / 4096;
    out->f_bfree = freeb.QuadPart / 4096;
    out->f_bavail = avail.QuadPart / 4096;
    out->f_namelen = namelen;
    out->f_fsid[0] = (int32_t)serial;
    return 0;
}

int64_t hio_unlink(int dir, const char *path, bool remove_dir)
{
    wchar_t w[PATH_MAX_W];
    int64_t rc = wpath(dir, path, w);
    if (rc < 0)
        return rc;
    if (remove_dir)
        return RemoveDirectoryW(w) ? 0 : last_error();
    DWORD a = GetFileAttributesW(w);
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY))
        return -L_EISDIR;
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY))
        SetFileAttributesW(w, a & ~FILE_ATTRIBUTE_READONLY);
    return DeleteFileW(w) ? 0 : last_error();
}

int64_t hio_rename(int od, const char *op, int nd, const char *np)
{
    wchar_t a[PATH_MAX_W], b[PATH_MAX_W];
    int64_t rc = wpath(od, op, a);
    if (rc < 0)
        return rc;
    rc = wpath(nd, np, b);
    if (rc < 0)
        return rc;
    return MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING) ? 0 : last_error();
}

int64_t hio_access(int dir, const char *path, uint32_t mode)
{
    wchar_t w[PATH_MAX_W];
    int64_t rc = wpath(dir, path, w);
    if (rc < 0)
        return rc;
    DWORD a = GetFileAttributesW(w);
    if (a == INVALID_FILE_ATTRIBUTES)
        return last_error();
    if ((mode & 2) && (a & FILE_ATTRIBUTE_READONLY) && !(a & FILE_ATTRIBUTE_DIRECTORY))
        return -L_EACCES;
    return 0;
}

int64_t hio_readlink(int dir, const char *path, char *buf, size_t n)
{
    (void)dir;
    (void)path;
    (void)buf;
    (void)n;
    return -L_EINVAL;
}

int64_t hio_getcwd(char *buf, size_t n)
{
    wchar_t w[PATH_MAX_W];
    if (!_wgetcwd(w, PATH_MAX_W))
        return -L_ENOENT;
    for (wchar_t *p = w; *p; p++)
        if (*p == L'\\')
            *p = L'/';
    char tmp[PATH_MAX_W];
    if (!narrow(w, tmp, sizeof tmp))
        return -L_ERANGE;
    char out[PATH_MAX_W];
    if (tmp[0] && tmp[1] == ':') {
        out[0] = '/';
        out[1] = (tmp[0] >= 'A' && tmp[0] <= 'Z') ? (char)(tmp[0] + 32) : tmp[0];
        strcpy(out + 2, tmp[2] == '/' ? tmp + 2 : "");
    } else {
        strcpy(out, tmp);
    }
    if (strlen(out) + 1 > n)
        return -L_ERANGE;
    strcpy(buf, out);
    return (int64_t)strlen(buf) + 1;
}

int64_t hio_chdir(const char *path)
{
    wchar_t w[PATH_MAX_W];
    if (!widen(path, w, PATH_MAX_W))
        return -L_ENAMETOOLONG;
    return _wchdir(w) < 0 ? -L_ENOENT : 0;
}

int64_t hio_chmod(int dir, const char *path, uint32_t mode)
{
    wchar_t w[PATH_MAX_W];
    int64_t rc = wpath(dir, path, w);
    if (rc < 0)
        return rc;
    DWORD a = GetFileAttributesW(w);
    if (a == INVALID_FILE_ATTRIBUTES)
        return last_error();
    a = (mode & 0222) ? (a & ~FILE_ATTRIBUTE_READONLY) : (a | FILE_ATTRIBUTE_READONLY);
    return SetFileAttributesW(w, a) ? 0 : last_error();
}

static FILETIME to_filetime(int64_t sec, int64_t nsec)
{
    uint64_t t = (uint64_t)sec * 10000000ull + (uint64_t)nsec / 100 + 116444736000000000ull;
    FILETIME ft = { (DWORD)t, (DWORD)(t >> 32) };
    return ft;
}

int64_t hio_utimens(int dir, const char *path, const int64_t t[4], bool nofollow)
{
    HANDLE h;
    bool own = false;
    if (path[0] == 0 && dir != HIO_CWD) {
        h = handle_of(dir);
    } else {
        wchar_t w[PATH_MAX_W];
        int64_t rc = wpath(dir, path, w);
        if (rc < 0)
            return rc;
        h = CreateFileW(w, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                        FILE_FLAG_BACKUP_SEMANTICS | (nofollow ? FILE_FLAG_OPEN_REPARSE_POINT : 0), NULL);
        if (h == INVALID_HANDLE_VALUE)
            return last_error();
        own = true;
    }
    FILETIME now, a, m;
    GetSystemTimePreciseAsFileTime(&now);
    FILETIME *pa = NULL, *pm = NULL;
    if (t[1] == 0x3fffffff) {
        a = now;
        pa = &a;
    } else if (t[1] != 0x3ffffffe) {
        a = to_filetime(t[0], t[1]);
        pa = &a;
    }
    if (t[3] == 0x3fffffff) {
        m = now;
        pm = &m;
    } else if (t[3] != 0x3ffffffe) {
        m = to_filetime(t[2], t[3]);
        pm = &m;
    }
    BOOL ok = SetFileTime(h, NULL, pa, pm);
    int64_t rc = ok ? 0 : last_error();
    if (own)
        CloseHandle(h);
    return rc;
}

bool hio_isatty(int fd) { return _isatty(fd) != 0; }

int64_t hio_winsize(int fd, uint16_t ws[4])
{
    CONSOLE_SCREEN_BUFFER_INFO i;
    if (!GetConsoleScreenBufferInfo(handle_of(fd), &i))
        return -L_ENOTTY;
    ws[0] = (uint16_t)(i.srWindow.Bottom - i.srWindow.Top + 1);
    ws[1] = (uint16_t)(i.srWindow.Right - i.srWindow.Left + 1);
    ws[2] = ws[3] = 0;
    return 0;
}

int64_t hio_ioctl(int fd, unsigned long req, void *buf)
{
    (void)fd;
    (void)req;
    (void)buf;
    return -L_ENOTTY;
}

int64_t hio_nread(int fd, int32_t *n)
{
    if (hio_win_seq(fd)) {
        AcquireSRWLockExclusive(&seq_lock);
        seq_end *end = g_wfd[fd].seq;
        *n = end && end->head ? (int32_t)end->head->size : 0;
        ReleaseSRWLockExclusive(&seq_lock);
        return 0;
    }
    HANDLE h = handle_of(fd);
    DWORD avail = 0;
    uintptr_t sk;
    if (hio_win_socket(fd, &sk)) {
        u_long pending = 0;
        if (ioctlsocket((SOCKET)sk, FIONREAD, &pending) != 0)
            return -L_ENOTTY;
        avail = (DWORD)pending;
    } else if (GetFileType(h) == FILE_TYPE_PIPE) {
        if (!PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL))
            return last_error();
    } else {
        LARGE_INTEGER size, pos;
        if (!GetFileSizeEx(h, &size))
            return -L_ENOTTY;
        pos.QuadPart = 0;
        SetFilePointerEx(h, pos, &pos, FILE_CURRENT);
        avail = size.QuadPart > pos.QuadPart ? (DWORD)(size.QuadPart - pos.QuadPart) : 0;
    }
    *n = (int32_t)avail;
    return 0;
}

/** @brief The record of a descriptor, made from what Windows says of its handle when relift did not open it: NULL for no descriptor. */
static wfd *wfd_known(int fd)
{
    wfd *f = wfd_of(fd);
    if (f)
        return f;
    HANDLE h = handle_of(fd);
    if (h == INVALID_HANDLE_VALUE || fd < 0 || fd >= WFD_MAX)
        return NULL;
    wfd_note(fd, granted_access(h), false, 0);
    return &g_wfd[fd];
}

/** @brief Sets O_APPEND and O_NONBLOCK on every descriptor of the open file description, as the kernel keeps them on the description. */
static void wfd_set(wfd *f, bool append, bool nonblock)
{
    uint32_t d = f->desc;
    for (int i = 0; i < WFD_MAX; i++)
        if (g_wfd[i].known && g_wfd[i].desc == d) {
            g_wfd[i].append = append;
            g_wfd[i].nonblock = nonblock;
        }
}

int64_t hio_set_nonblock(int fd, bool on)
{
    wfd *f = wfd_known(fd);
    if (!f)
        return -L_EBADF;
    wfd_set(f, f->append, on);
    return 0;
}

int64_t hio_get_status_flags(int fd)
{
    wfd *f = wfd_known(fd);
    if (!f)
        return -L_EBADF;
    return f->acc | (f->append ? L_O_APPEND : 0) | (f->nonblock ? L_O_NONBLOCK : 0);
}

int64_t hio_set_status_flags(int fd, uint32_t flags)
{
    wfd *f = wfd_known(fd);
    if (!f)
        return -L_EBADF;
    wfd_set(f, f->append, (flags & L_O_NONBLOCK) != 0);
    return 0;
}

int64_t hio_poll(int fd, uint32_t events, int64_t timeout_ns)
{
    HANDLE h = handle_of(fd);
    if (h == INVALID_HANDLE_VALUE)
        return L_POLLNVAL;
    uintptr_t sk;
    if (hio_win_socket(fd, &sk))
        return hio_win_socket_ready(sk, events, timeout_ns);
    wfd *file = wfd_of(fd);
    uint32_t out = file && file->pipe && file->acc == L_O_RDONLY ? 0 : events & L_POLLOUT;
    if (!(events & L_POLLIN))
        return out;
    DWORD type = GetFileType(h);
    ULONGLONG end = timeout_ns < 0 ? 0 : GetTickCount64() + (ULONGLONG)(timeout_ns / 1000000);
    for (;;) {
        if (type == FILE_TYPE_PIPE) {
            DWORD avail = 0;
            if (!PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL))
                return out | L_POLLHUP;
            if (avail)
                return out | L_POLLIN;
        } else if (type == FILE_TYPE_CHAR) {
            if (WaitForSingleObject(h, 0) == WAIT_OBJECT_0)
                return out | L_POLLIN;
        } else {
            return out | L_POLLIN;
        }
        if (out || (timeout_ns >= 0 && GetTickCount64() >= end))
            return out;
        Sleep(1);
    }
}

void *hio_waker_new(void) { return CreateEventW(NULL, TRUE, FALSE, NULL); }

void hio_waker_free(void *w)
{
    if (w)
        CloseHandle((HANDLE)w);
}

void hio_waker_kick(void *w) { SetEvent((HANDLE)w); }

void hio_waker_clear(void *w) { ResetEvent((HANDLE)w); }

int64_t hio_wait(int fd, uint32_t events, int64_t timeout_ns, void *waker)
{
    HANDLE ev = (HANDLE)waker;
    ULONGLONG end = timeout_ns < 0 ? 0 : GetTickCount64() + (ULONGLONG)((timeout_ns + 999999) / 1000000);
    HANDLE h = fd >= 0 ? handle_of(fd) : INVALID_HANDLE_VALUE;
    uintptr_t sk = 0;
    bool is_sock = fd >= 0 && hio_win_socket(fd, &sk);
    DWORD type = h != INVALID_HANDLE_VALUE && !is_sock ? GetFileType(h) : FILE_TYPE_UNKNOWN;
    wfd *file = wfd_of(fd);
    uint32_t out = fd < 0 || (file && file->pipe && file->acc == L_O_RDONLY) ? 0 : events & L_POLLOUT;
    for (;;) {
        if (is_sock) {
            uint32_t r = hio_win_socket_ready(sk, events, 0);
            if (r)
                return r;
        } else if (fd >= 0 && (events & L_POLLIN)) {
            if (type == FILE_TYPE_PIPE) {
                DWORD avail = 0;
                if (!PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL))
                    return L_POLLIN | L_POLLHUP;
                if (avail)
                    return L_POLLIN;
            } else if (type == FILE_TYPE_CHAR) {
                if (WaitForSingleObject(h, 0) == WAIT_OBJECT_0)
                    return L_POLLIN;
            } else {
                return L_POLLIN;
            }
        } else if (out) {
            return out;
        }
        if (ev && WaitForSingleObject(ev, 0) == WAIT_OBJECT_0)
            return -L_EINTR;
        DWORD slice = 1;
        if (timeout_ns >= 0) {
            ULONGLONG now = GetTickCount64();
            if (now >= end)
                return 0;
            if (end - now < slice)
                slice = (DWORD)(end - now);
        }
        if (fd < 0 && ev) {
            DWORD ms = timeout_ns < 0 ? INFINITE : (DWORD)(end - GetTickCount64());
            if (WaitForSingleObject(ev, ms) == WAIT_OBJECT_0)
                return -L_EINTR;
            if (timeout_ns >= 0)
                return 0;
        } else if (ev) {
            WaitForSingleObject(ev, slice);
        } else {
            Sleep(slice);
        }
    }
}

typedef struct win_dir {
    HANDLE find;
    wchar_t pattern[PATH_MAX_W];
    WIN32_FIND_DATAW data;
    bool have;
    bool done;
    int fd;
} win_dir;

void *hio_dir_open(int fd)
{
    win_dir *d = calloc(1, sizeof *d);
    if (!d)
        return NULL;
    wchar_t base[PATH_MAX_W];
    DWORD n = GetFinalPathNameByHandleW(handle_of(fd), base, PATH_MAX_W - 3, FILE_NAME_NORMALIZED);
    if (n == 0 || n >= PATH_MAX_W - 3) {
        free(d);
        return NULL;
    }
    size_t skip = wcsncmp(base, L"\\\\?\\", 4) == 0 ? 4 : 0;
    wcscpy(d->pattern, base + skip);
    wcscat(d->pattern, L"\\*");
    d->fd = fd;
    d->find = INVALID_HANDLE_VALUE;
    return d;
}

void hio_dir_close(void *dir)
{
    win_dir *d = dir;
    if (d->find != INVALID_HANDLE_VALUE)
        FindClose(d->find);
    _close(d->fd);
    free(d);
}

int64_t hio_dir_next(void *dir, char name[256], uint64_t *ino, uint8_t *type)
{
    win_dir *d = dir;
    if (d->done)
        return 0;
    if (d->find == INVALID_HANDLE_VALUE) {
        d->find = FindFirstFileW(d->pattern, &d->data);
        if (d->find == INVALID_HANDLE_VALUE) {
            d->done = true;
            return GetLastError() == ERROR_FILE_NOT_FOUND ? 0 : last_error();
        }
    } else if (!FindNextFileW(d->find, &d->data)) {
        d->done = true;
        return GetLastError() == ERROR_NO_MORE_FILES ? 0 : last_error();
    }
    char tmp[1024];
    if (!narrow(d->data.cFileName, tmp, sizeof tmp))
        return -L_EIO;
    size_t n = strlen(tmp);
    if (n > 255)
        n = 255;
    memcpy(name, tmp, n);
    name[n] = 0;
    *ino = ((uint64_t)d->data.nFileSizeHigh << 32) ^ d->data.nFileSizeLow ^ (uint64_t)n;
    *type = (d->data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? L_DT_DIR : L_DT_REG;
    return 1;
}

void hio_dir_rewind(void *dir)
{
    win_dir *d = dir;
    if (d->find != INVALID_HANDLE_VALUE)
        FindClose(d->find);
    d->find = INVALID_HANDLE_VALUE;
    d->done = false;
}

int64_t hio_realtime_ns(void)
{
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    uint64_t nsec;
    int64_t sec = unix_time_s(ft, &nsec);
    return sec * 1000000000ll + (int64_t)nsec;
}

int64_t hio_cputime_ns(void)
{
    FILETIME c, e, k, u;
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u))
        return 0;
    uint64_t kt = ((uint64_t)k.dwHighDateTime << 32) | k.dwLowDateTime;
    uint64_t ut = ((uint64_t)u.dwHighDateTime << 32) | u.dwLowDateTime;
    return (int64_t)((kt + ut) * 100);
}

int32_t hio_pid(void) { return (int32_t)GetCurrentProcessId(); }

int32_t hio_ppid(void)
{
    DWORD me = GetCurrentProcessId(), parent = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return 1;
    PROCESSENTRY32 e = { .dwSize = sizeof e };
    for (BOOL ok = Process32First(snap, &e); ok; ok = Process32Next(snap, &e))
        if (e.th32ProcessID == me) {
            parent = e.th32ParentProcessID;
            break;
        }
    CloseHandle(snap);
    if (!parent)
        return 1;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, parent);
    if (!p)
        return GetLastError() == ERROR_ACCESS_DENIED ? (int32_t)parent : 1;
    FILETIME pc, pe, pk, pu, mc, me_e, mk, mu;
    bool older = GetProcessTimes(p, &pc, &pe, &pk, &pu) && GetProcessTimes(GetCurrentProcess(), &mc, &me_e, &mk, &mu) &&
                 CompareFileTime(&pc, &mc) <= 0;
    DWORD code = 0;
    bool live = GetExitCodeProcess(p, &code) && code == STILL_ACTIVE;
    CloseHandle(p);
    return older && live ? (int32_t)parent : 1;
}

uint32_t hio_uid(void) { return 1000; }

uint32_t hio_gid(void) { return 1000; }

void hio_nodename(char *buf, size_t n)
{
    DWORD len = (DWORD)n;
    if (n == 0)
        return;
    if (!GetComputerNameA(buf, &len))
        strncpy(buf, "localhost", n);
    buf[n - 1] = 0;
}

uint32_t hio_cpu_count(void)
{
    DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return n ? n : 1;
}

uint32_t hio_umask(uint32_t mask)
{
    int old = g_umask;
    g_umask = (int)mask;
    return (uint32_t)old;
}

enum { EP_MAX = 64, EP_WATCH = 256, EP_SOCKS = 256, EP_SLICE_MS = 10 };

enum { EP_IN = 0x1, EP_OUT = 0x4, EP_ERR = 0x8, EP_HUP = 0x10, EP_RDHUP = 0x2000, EP_ONESHOT = 1u << 30, EP_ET = 1u << 31 };

/** @brief One watched descriptor of an epoll instance: the Linux events asked for, the data word, the events last seen ready (for edge-triggered watches), the pipe the descriptor is an end of, and its socket. */
typedef struct ep_watch {
    int fd;
    uint32_t events;
    uint32_t seen;
    uint32_t pipe;
    uint64_t data;
    uintptr_t sock;
    bool is_sock;
} ep_watch;

/**
 * @brief An epoll instance. Its descriptor is the NUL device's. A wait sleeps
 * in WaitForMultipleObjects on the instance's own event, which relift sets when
 * it writes to, reads from or closes a watched pipe end, on the Winsock event of
 * each watched socket and on each watched console handle; a pipe relift did not
 * make, or a nested epoll instance, is looked at again every few milliseconds.
 */
typedef struct ep_set {
    int fd;
    int n;
    HANDLE ev;
    ep_watch w[EP_WATCH];
} ep_set;

/** @brief The Winsock event of a socket some instance watches, shared by every instance that watches it, as WSAEventSelect allows one event per socket. */
typedef struct ep_sock {
    uintptr_t sock;
    WSAEVENT ev;
    int refs;
} ep_sock;

static ep_set *g_eps[EP_MAX];
static ep_sock g_socks[EP_SOCKS];
static volatile LONG g_ep_count;
static SRWLOCK g_ep_lock = SRWLOCK_INIT;

static ep_set *ep_find(int ep)
{
    for (int i = 0; i < EP_MAX; i++)
        if (g_eps[i] && g_eps[i]->fd == ep)
            return g_eps[i];
    return NULL;
}

/** @brief The shared Winsock event of sock, made and selected on first use: NULL when none can be made. Under the lock. */
static WSAEVENT ep_sock_ref(uintptr_t sock)
{
    ep_sock *free_slot = NULL;
    for (int i = 0; i < EP_SOCKS; i++) {
        if (g_socks[i].refs && g_socks[i].sock == sock) {
            g_socks[i].refs++;
            return g_socks[i].ev;
        }
        if (!g_socks[i].refs && !free_slot)
            free_slot = &g_socks[i];
    }
    if (!free_slot)
        return NULL;
    WSAEVENT ev = WSACreateEvent();
    if (ev == WSA_INVALID_EVENT)
        return NULL;
    if (WSAEventSelect((SOCKET)sock, ev, FD_READ | FD_WRITE | FD_ACCEPT | FD_CONNECT | FD_CLOSE | FD_OOB) != 0) {
        WSACloseEvent(ev);
        return NULL;
    }
    *free_slot = (ep_sock){ .sock = sock, .ev = ev, .refs = 1 };
    return ev;
}

/** @brief Drops one use of sock's shared event; the last one deselects it. Under the lock. */
static void ep_sock_unref(uintptr_t sock)
{
    for (int i = 0; i < EP_SOCKS; i++)
        if (g_socks[i].refs && g_socks[i].sock == sock) {
            if (--g_socks[i].refs == 0) {
                WSAEventSelect((SOCKET)sock, NULL, 0);
                WSACloseEvent(g_socks[i].ev);
                g_socks[i] = (ep_sock){ 0 };
            }
            return;
        }
}

static WSAEVENT ep_sock_event(uintptr_t sock)
{
    for (int i = 0; i < EP_SOCKS; i++)
        if (g_socks[i].refs && g_socks[i].sock == sock)
            return g_socks[i].ev;
    return NULL;
}

/** @brief Removes watch k of instance e. Under the lock. */
static void ep_drop(ep_set *e, int k)
{
    if (e->w[k].is_sock)
        ep_sock_unref(e->w[k].sock);
    e->w[k] = e->w[--e->n];
}

/** @brief Drops a closed descriptor: from every instance's watches, as the kernel drops a file's last reference, and the instance itself when it is one. */
static void ep_forget(int fd)
{
    if (!g_ep_count)
        return;
    AcquireSRWLockExclusive(&g_ep_lock);
    for (int i = 0; i < EP_MAX; i++) {
        ep_set *e = g_eps[i];
        if (!e)
            continue;
        if (e->fd == fd) {
            while (e->n)
                ep_drop(e, e->n - 1);
            CloseHandle(e->ev);
            free(e);
            g_eps[i] = NULL;
            InterlockedDecrement(&g_ep_count);
            continue;
        }
        for (int k = 0; k < e->n; k++)
            if (e->w[k].fd == fd)
                ep_drop(e, k--);
    }
    ReleaseSRWLockExclusive(&g_ep_lock);
}

/** @brief Something happened to pipe id (bytes written or read, an end closed): every instance that watches an end of it wakes, and its edge-triggered watches there count it as a new edge. */
static void ep_kick_pipe(uint32_t id)
{
    if (!id || !g_ep_count)
        return;
    AcquireSRWLockExclusive(&g_ep_lock);
    for (int i = 0; i < EP_MAX; i++) {
        ep_set *e = g_eps[i];
        if (!e)
            continue;
        bool hit = false;
        for (int k = 0; k < e->n; k++)
            if (e->w[k].pipe == id) {
                e->w[k].seen = 0;
                hit = true;
            }
        if (hit)
            SetEvent(e->ev);
    }
    ReleaseSRWLockExclusive(&g_ep_lock);
}

int64_t hio_epoll_create(void)
{
    HANDLE h = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return last_error();
    int fd = _open_osfhandle((intptr_t)h, _O_BINARY);
    if (fd < 0) {
        CloseHandle(h);
        return -L_EMFILE;
    }
    ep_set *e = calloc(1, sizeof *e);
    HANDLE ev = e ? CreateEventW(NULL, FALSE, FALSE, NULL) : NULL;
    int64_t rc = !e ? -L_ENOMEM : !ev ? -L_ENOMEM : -L_EMFILE;
    AcquireSRWLockExclusive(&g_ep_lock);
    for (int i = 0; ev && i < EP_MAX; i++)
        if (!g_eps[i]) {
            e->fd = fd;
            e->ev = ev;
            g_eps[i] = e;
            InterlockedIncrement(&g_ep_count);
            rc = fd;
            break;
        }
    ReleaseSRWLockExclusive(&g_ep_lock);
    if (rc < 0) {
        if (ev)
            CloseHandle(ev);
        free(e);
        _close(fd);
        return rc;
    }
    wfd_note(fd, L_O_RDWR, false, 0);
    return rc;
}

int64_t hio_epoll_ctl(int ep, int op, int fd, uint32_t events, uint64_t data)
{
    if (handle_of(fd) == INVALID_HANDLE_VALUE)
        return -L_EBADF;
    uintptr_t sock = 0;
    bool is_sock = hio_win_socket(fd, &sock);
    wfd *f = wfd_of(fd);
    AcquireSRWLockExclusive(&g_ep_lock);
    ep_set *e = ep_find(ep);
    int64_t rc = 0;
    int k = 0;
    if (e)
        while (k < e->n && e->w[k].fd != fd)
            k++;
    if (!e || ep == fd)
        rc = -L_EINVAL;
    else if (!is_sock && GetFileType(handle_of(fd)) == FILE_TYPE_DISK && !ep_find(fd))
        rc = -L_EPERM;
    else if (op == 1 && k < e->n)
        rc = -L_EEXIST;
    else if ((op == 2 || op == 3) && k == e->n)
        rc = -L_ENOENT;
    else if (op == 1 && e->n == EP_WATCH)
        rc = -L_ENOSPC;
    else if (op == 1 && is_sock && !ep_sock_ref(sock))
        rc = -L_ENOMEM;
    else if (op == 1 || op == 3)
        e->w[op == 1 ? e->n++ : k] = (ep_watch){ .fd = fd, .events = events | EP_ERR | EP_HUP, .data = data, .pipe = f ? f->pipe : 0, .sock = sock, .is_sock = is_sock };
    else if (op == 2)
        ep_drop(e, k);
    else
        rc = -L_EINVAL;
    if (rc == 0 && op != 2)
        SetEvent(e->ev);
    ReleaseSRWLockExclusive(&g_ep_lock);
    return rc;
}

/** @brief The watches of instance e that are ready now, at most max, stored in out: a one-shot watch is then disarmed, and an edge-triggered one reports only events newly ready. Under the lock. */
static int ep_scan(ep_set *e, hio_epoll_event *out, int max)
{
    int got = 0;
    for (int k = 0; k < e->n && got < max; k++) {
        ep_watch *w = &e->w[k];
        uint32_t want = w->events & (EP_IN | EP_OUT | EP_RDHUP);
        if (!(w->events & ~(uint32_t)(EP_ERR | EP_HUP | EP_ET)))
            continue;
        int64_t p = hio_poll(w->fd, ((want & (EP_IN | EP_RDHUP)) ? L_POLLIN : 0) | ((want & EP_OUT) ? L_POLLOUT : 0), 0);
        uint32_t r = 0;
        if (p & L_POLLIN)
            r |= want & EP_IN;
        if (p & L_POLLOUT)
            r |= EP_OUT & want;
        if (p & L_POLLHUP)
            r |= EP_HUP | (want & (EP_IN | EP_RDHUP));
        if (p & (L_POLLERR | L_POLLNVAL))
            r |= EP_ERR;
        uint32_t fresh = (w->events & EP_ET) ? r & ~w->seen : r;
        w->seen = r;
        if (!fresh)
            continue;
        out[got].events = (w->events & EP_ET) ? fresh : r;
        out[got].data = w->data;
        got++;
        if (w->events & EP_ONESHOT)
            w->events &= EP_ONESHOT | EP_ET;
    }
    return got;
}

/** @brief The handles a wait on e sleeps on (its event first, then sockets and consoles) in hs, and whether some watch has none and must be looked at again in slices. Under the lock. */
static DWORD ep_handles(ep_set *e, HANDLE *hs, DWORD cap, bool *slice)
{
    DWORD n = 0;
    hs[n++] = e->ev;
    *slice = false;
    for (int k = 0; k < e->n; k++) {
        ep_watch *w = &e->w[k];
        HANDLE h = NULL;
        if (w->is_sock)
            h = ep_sock_event(w->sock);
        else if (w->pipe)
            continue;
        else if (ep_find(w->fd))
            *slice = true;
        else if (GetFileType(handle_of(w->fd)) == FILE_TYPE_CHAR && (w->events & (EP_IN | EP_RDHUP)))
            h = handle_of(w->fd);
        else if (GetFileType(handle_of(w->fd)) == FILE_TYPE_PIPE)
            *slice = true;
        if (!h)
            continue;
        bool dup = false;
        for (DWORD i = 1; i < n && !dup; i++)
            dup = hs[i] == h;
        if (dup)
            continue;
        if (n == cap) {
            *slice = true;
            continue;
        }
        hs[n++] = h;
    }
    return n;
}

/** @brief After handle hs[i] woke a wait on e: a socket's event is reset and its watches count it as a new edge. Under the lock. */
static void ep_woke(ep_set *e, HANDLE h)
{
    for (int k = 0; k < e->n; k++)
        if (e->w[k].is_sock && ep_sock_event(e->w[k].sock) == h)
            e->w[k].seen = 0;
    for (int i = 0; i < EP_SOCKS; i++)
        if (g_socks[i].refs && g_socks[i].ev == h)
            WSAResetEvent(h);
}

int64_t hio_epoll_wait(int ep, hio_epoll_event *out, int max, int64_t timeout_ns, void *waker)
{
    HANDLE ev = (HANDLE)waker;
    ULONGLONG end = timeout_ns < 0 ? 0 : GetTickCount64() + (ULONGLONG)((timeout_ns + 999999) / 1000000);
    for (;;) {
        HANDLE hs[MAXIMUM_WAIT_OBJECTS];
        DWORD cap = ev ? MAXIMUM_WAIT_OBJECTS - 1 : MAXIMUM_WAIT_OBJECTS;
        bool slice = false;
        AcquireSRWLockExclusive(&g_ep_lock);
        ep_set *e = ep_find(ep);
        int got = e ? ep_scan(e, out, max) : -1;
        DWORD n = got == 0 ? ep_handles(e, hs, cap, &slice) : 0;
        ReleaseSRWLockExclusive(&g_ep_lock);
        if (got < 0)
            return -L_EINVAL;
        if (got)
            return got;
        if (ev && WaitForSingleObject(ev, 0) == WAIT_OBJECT_0)
            return -L_EINTR;
        DWORD ms = INFINITE;
        if (timeout_ns >= 0) {
            ULONGLONG now = GetTickCount64();
            if (now >= end)
                return 0;
            ms = (DWORD)(end - now);
        }
        if (slice && ms > EP_SLICE_MS)
            ms = EP_SLICE_MS;
        if (ev)
            hs[n++] = ev;
        DWORD r = WaitForMultipleObjects(n, hs, FALSE, ms);
        if (ev && r == WAIT_OBJECT_0 + n - 1)
            return -L_EINTR;
        if (r > WAIT_OBJECT_0 && r < WAIT_OBJECT_0 + n) {
            AcquireSRWLockExclusive(&g_ep_lock);
            if ((e = ep_find(ep)) != NULL)
                ep_woke(e, hs[r - WAIT_OBJECT_0]);
            ReleaseSRWLockExclusive(&g_ep_lock);
        }
    }
}

int64_t hio_inotify_init1(uint32_t flags)
{
    (void)flags;
    return -L_ENOSYS;
}

int64_t hio_inotify_add_watch(int fd, const char *path, uint32_t mask)
{
    (void)fd;
    (void)path;
    (void)mask;
    return -L_ENOSYS;
}

int64_t hio_inotify_rm_watch(int fd, int wd)
{
    (void)fd;
    (void)wd;
    return -L_ENOSYS;
}

int64_t hio_eventfd(uint32_t init, uint32_t flags)
{
    (void)init;
    (void)flags;
    return -L_ENOSYS;
}
int64_t hio_timerfd_create(int clock, uint32_t flags)
{
    (void)clock;
    (void)flags;
    return -L_ENOSYS;
}
int64_t hio_timerfd_settime(int fd, uint32_t flags, const int64_t nv[4], int64_t old[4])
{
    (void)fd;
    (void)flags;
    (void)nv;
    (void)old;
    return -L_ENOSYS;
}
int64_t hio_timerfd_gettime(int fd, int64_t v[4])
{
    (void)fd;
    (void)v;
    return -L_ENOSYS;
}

#endif
