/** @file fs_host.h
 * @brief Handle-relative host operations for a mounted directory. Names are single components.
 */
#ifndef RL_FS_HOST_H
#define RL_FS_HOST_H

#include "hostio_win.h"

typedef struct fs_entry {
    bool directory, regular, link;
    uint64_t size, created, modified, accessed;
} fs_entry;

#if defined(_WIN32)
#include "core.h"
#include <stdlib.h>
#include <winternl.h>

typedef HANDLE fs_handle;
#define FS_HANDLE_INVALID INVALID_HANDLE_VALUE
#define FS_WIN_SHARE (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE)
#define FS_WIN_DIR_ACCESS (FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE)

static inline int fs_win_error(DWORD code)
{
    switch (code) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_NAME: return ENOENT;
    case ERROR_DIRECTORY: return ENOTDIR;
    case ERROR_FILE_EXISTS: case ERROR_ALREADY_EXISTS: return EEXIST;
    case ERROR_DIR_NOT_EMPTY: return ENOTEMPTY;
    case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION: return EBUSY;
    case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL: return ENOSPC;
    case ERROR_FILENAME_EXCED_RANGE: return ENAMETOOLONG;
    case ERROR_ACCESS_DENIED: return EACCES;
    default: return EIO;
    }
}

#define FS_WIN_PROC(name)                   \
    __typeof__(&name) p_##name;            \
    do {                                    \
        FARPROC p = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), #name); \
        memcpy(&p_##name, &p, sizeof p);    \
        if (!p_##name) {                    \
            errno = ENOSYS;                 \
            return -1;                      \
        }                                   \
    } while (0)

static inline void fs_host_close(fs_handle h) { CloseHandle(h); }

static inline uint64_t fs_win_time(FILETIME t)
{
    uint64_t ticks = ((uint64_t)t.dwHighDateTime << 32) | t.dwLowDateTime;
    return ticks >= 116444736000000000ull ? (ticks - 116444736000000000ull) / 10000000 : 0;
}

static inline int fs_win_stat(fs_handle h, fs_entry *out)
{
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(h, &info)) {
        errno = fs_win_error(GetLastError());
        return -1;
    }
    bool directory = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    bool link = (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    *out = (fs_entry){ .directory = directory && !link,
                       .regular = !directory && !link && GetFileType(h) == FILE_TYPE_DISK,
                       .link = link,
                       .size = (uint64_t)info.nFileSizeHigh << 32 | info.nFileSizeLow,
                       .created = fs_win_time(info.ftCreationTime),
                       .modified = fs_win_time(info.ftLastWriteTime),
                       .accessed = fs_win_time(info.ftLastAccessTime) };
    return 0;
}

/** Opens the named entry itself, not the target of any reparse point. */
static inline int fs_win_open(fs_handle parent, const char *name, ACCESS_MASK access, ULONG disposition,
                              ULONG options, fs_handle *out)
{
    WCHAR wide[FS_GUEST_PATH + 1];
    if (!*name || strpbrk(name, "/\\:") || !strcmp(name, ".") || !strcmp(name, "..")) {
        errno = ENOENT;
        return -1;
    }
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, wide, FS_GUEST_PATH + 1);
    if (!n) {
        errno = fs_win_error(GetLastError());
        return -1;
    }
    UNICODE_STRING component = { (USHORT)((n - 1) * sizeof(WCHAR)), (USHORT)(n * sizeof(WCHAR)), wide };
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &component, OBJ_CASE_INSENSITIVE, parent, NULL);
    IO_STATUS_BLOCK io;
    FS_WIN_PROC(NtCreateFile);
    FS_WIN_PROC(RtlNtStatusToDosError);
    NTSTATUS rc = p_NtCreateFile(out, access | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FS_WIN_SHARE,
                                disposition, options | FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT,
                                NULL, 0);
    if (rc < 0) {
        errno = fs_win_error(p_RtlNtStatusToDosError(rc));
        return -1;
    }
    return 0;
}

static inline fs_handle fs_win_directory(fs_handle h)
{
    if (h == FS_HANDLE_INVALID) {
        errno = fs_win_error(GetLastError());
        return h;
    }
    fs_entry entry;
    if (!fs_win_stat(h, &entry) && entry.directory)
        return h;
    fs_host_close(h);
    errno = ENOTDIR;
    return FS_HANDLE_INVALID;
}

/** @brief Follow links only when pinning a user-selected save base, never a guest component. */
static inline fs_handle fs_host_user_base(const char *path)
{
    wchar_t *wide = rl_file_save_wide_path(path);
    if (!wide)
        return FS_HANDLE_INVALID;
    fs_handle dir = fs_win_directory(CreateFileW(wide, FS_WIN_DIR_ACCESS, FS_WIN_SHARE, NULL, OPEN_EXISTING,
                                                FILE_FLAG_BACKUP_SEMANTICS, NULL));
    int error = errno;
    free(wide);
    errno = error;
    return dir;
}

static inline fs_handle fs_host_root(const char *path)
{
    return fs_win_directory(CreateFileA(path, FS_WIN_DIR_ACCESS, FS_WIN_SHARE, NULL, OPEN_EXISTING,
                                        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL));
}

static inline fs_handle fs_host_directory(fs_handle parent, const char *name)
{
    if (!strcmp(name, "."))
        return fs_win_directory(ReOpenFile(parent, FS_WIN_DIR_ACCESS, FS_WIN_SHARE, FILE_FLAG_BACKUP_SEMANTICS));
    fs_handle h;
    return fs_win_open(parent, name, FS_WIN_DIR_ACCESS, FILE_OPEN, FILE_DIRECTORY_FILE, &h) ? FS_HANDLE_INVALID
                                                                                         : fs_win_directory(h);
}

static inline int fs_host_file_mode(fs_handle parent, const char *name, int flags, unsigned mode)
{
    (void)mode;
    ACCESS_MASK access = FILE_READ_ATTRIBUTES;
    if (!(flags & O_WRONLY))
        access |= GENERIC_READ;
    if (flags & (O_WRONLY | O_RDWR))
        access |= GENERIC_WRITE;
    fs_handle h;
    ULONG disposition = flags & O_CREAT ? (flags & O_EXCL ? FILE_CREATE : FILE_OPEN_IF) : FILE_OPEN;
    if (fs_win_open(parent, name, access, disposition, FILE_NON_DIRECTORY_FILE, &h))
        return -1;
    fs_entry entry;
    if (fs_win_stat(h, &entry) || !entry.regular) {
        fs_host_close(h);
        errno = ENOENT;
        return -1;
    }
    int fd = _open_osfhandle((intptr_t)h, _O_BINARY | _O_NOINHERIT | (flags & (O_WRONLY | O_RDWR | O_APPEND)));
    if (fd < 0)
        fs_host_close(h);
    return fd;
}

static inline int fs_host_stat(fs_handle parent, const char *name, fs_entry *out)
{
    if (!strcmp(name, "."))
        return fs_win_stat(parent, out);
    fs_handle h;
    if (fs_win_open(parent, name, FILE_READ_ATTRIBUTES, FILE_OPEN, 0, &h))
        return -1;
    int rc = fs_win_stat(h, out);
    int saved = errno;
    fs_host_close(h);
    errno = saved;
    return rc;
}

static inline int fs_win_sync_directory(fs_handle dir)
{
    fs_handle writer = ReOpenFile(dir, GENERIC_WRITE, FS_WIN_SHARE, FILE_FLAG_BACKUP_SEMANTICS);
    if (writer == FS_HANDLE_INVALID)
        return EIO;
    bool flushed = FlushFileBuffers(writer) != 0;
    return CloseHandle(writer) && flushed ? 0 : EIO;
}

static inline int fs_win_mkdir(fs_handle parent, const char *name, ULONG options)
{
    fs_handle h;
    if (fs_win_open(parent, name, FILE_READ_ATTRIBUTES, FILE_CREATE, FILE_DIRECTORY_FILE | options, &h))
        return -1;
    fs_host_close(h);
    return 0;
}

static inline int fs_host_mkdir_mode(fs_handle parent, const char *name, unsigned mode)
{
    (void)mode;
    return fs_win_mkdir(parent, name, 0);
}

static inline int fs_host_unlink(fs_handle parent, const char *name, bool directory)
{
    fs_handle h;
    if (fs_win_open(parent, name, DELETE | FILE_READ_ATTRIBUTES, FILE_OPEN, directory ? FILE_DIRECTORY_FILE : 0, &h))
        return -1;
    fs_entry entry;
    int rc = fs_win_stat(h, &entry);
    if (!rc && entry.directory != directory) {
        errno = ENOENT;
        rc = -1;
    }
    FILE_DISPOSITION_INFO info = { .DeleteFile = TRUE };
    if (!rc && !SetFileInformationByHandle(h, FileDispositionInfo, &info, sizeof info)) {
        errno = fs_win_error(GetLastError());
        rc = -1;
    }
    int saved = errno;
    fs_host_close(h);
    errno = saved;
    return rc;
}

static inline int fs_host_rename_mode(fs_handle source, const char *old, fs_handle target, const char *name, bool replace)
{
    union {
        FILE_RENAME_INFORMATION info;
        char bytes[offsetof(FILE_RENAME_INFORMATION, FileName) + (FS_GUEST_PATH + 1) * sizeof(WCHAR)];
    } data = { 0 };
    if (!*name || strpbrk(name, "/\\:") || !strcmp(name, ".") || !strcmp(name, "..")) {
        errno = ENOENT;
        return -1;
    }
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1,
                                (WCHAR *)(void *)(data.bytes + offsetof(FILE_RENAME_INFORMATION, FileName)),
                                FS_GUEST_PATH + 1);
    if (!n) {
        errno = fs_win_error(GetLastError());
        return -1;
    }
    data.info.ReplaceIfExists = replace;
    data.info.RootDirectory = target;
    data.info.FileNameLength = (ULONG)((n - 1) * sizeof(WCHAR));
    FS_WIN_PROC(NtSetInformationFile);
    FS_WIN_PROC(RtlNtStatusToDosError);
    fs_handle h;
    if (fs_win_open(source, old, DELETE | FILE_READ_ATTRIBUTES, FILE_OPEN, 0, &h))
        return -1;
    IO_STATUS_BLOCK io;
    NTSTATUS rc = p_NtSetInformationFile(h, &io, &data.info,
                                         (ULONG)(offsetof(FILE_RENAME_INFORMATION, FileName) + n * sizeof(WCHAR)),
                                         FileRenameInformation);
    fs_host_close(h);
    if (rc < 0) {
        errno = fs_win_error(p_RtlNtStatusToDosError(rc));
        return -1;
    }
    return 0;
}

typedef struct fs_iter {
    void *buf;
    FILE_ID_BOTH_DIR_INFO *next;
    bool restart;
} fs_iter;

static inline int fs_iter_start(fs_handle dir, fs_iter *it)
{
    (void)dir;
    it->buf = malloc(8192);
    if (!it->buf) {
        errno = ENOMEM;
        return -1;
    }
    it->next = NULL;
    it->restart = true;
    return 0;
}

static inline int fs_iter_next(fs_handle dir, fs_iter *it, char name[FS_GUEST_PATH + 1])
{
    for (;;) {
        if (!it->next) {
            if (!GetFileInformationByHandleEx(dir, it->restart ? FileIdBothDirectoryRestartInfo : FileIdBothDirectoryInfo,
                                              it->buf, 8192)) {
                DWORD e = GetLastError();
                if (e == ERROR_NO_MORE_FILES || e == ERROR_FILE_NOT_FOUND)
                    return 0;
                errno = fs_win_error(e);
                return -1;
            }
            it->restart = false;
            it->next = it->buf;
        }
        FILE_ID_BOTH_DIR_INFO *e = it->next;
        it->next = e->NextEntryOffset ? (FILE_ID_BOTH_DIR_INFO *)((char *)e + e->NextEntryOffset) : NULL;
        int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, e->FileName, (int)(e->FileNameLength / sizeof(WCHAR)),
                                    name, FS_GUEST_PATH, NULL, NULL);
        if (n > 0) {
            name[n] = 0;
            return 1;
        }
    }
}

static inline void fs_iter_end(fs_iter *it) { free(it->buf); }

static inline int fs_host_space(fs_handle h, bool total, uint64_t *bytes)
{
    IO_STATUS_BLOCK io;
    FILE_FS_SIZE_INFORMATION info;
    FS_WIN_PROC(NtQueryVolumeInformationFile);
    FS_WIN_PROC(RtlNtStatusToDosError);
    NTSTATUS rc = p_NtQueryVolumeInformationFile(h, &io, &info, sizeof info, FileFsSizeInformation);
    if (rc < 0) {
        errno = fs_win_error(p_RtlNtStatusToDosError(rc));
        return -1;
    }
    *bytes = (uint64_t)(total ? info.TotalAllocationUnits.QuadPart : info.AvailableAllocationUnits.QuadPart) *
             info.SectorsPerAllocationUnit * info.BytesPerSector;
    return 0;
}

#undef FS_WIN_PROC
#undef FS_WIN_SHARE
#undef FS_WIN_DIR_ACCESS

#else

typedef int fs_handle;
#define FS_HANDLE_INVALID (-1)

static inline void fs_host_close(fs_handle h) { close(h); }

static inline fs_handle fs_host_user_base(const char *path)
{
    return open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}

static inline fs_handle fs_host_root(const char *path)
{
    return open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

static inline fs_handle fs_host_directory(fs_handle parent, const char *name)
{
    return openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

static inline int fs_host_file_mode(fs_handle parent, const char *name, int flags, unsigned mode)
{
    return openat(parent, name, flags | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, mode);
}

static inline int fs_host_stat(fs_handle parent, const char *name, fs_entry *out)
{
    struct stat st;
    if (fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW))
        return -1;
    *out = (fs_entry){ .directory = S_ISDIR(st.st_mode), .regular = S_ISREG(st.st_mode),
                       .link = S_ISLNK(st.st_mode), .size = (uint64_t)st.st_size,
                       .created = (uint64_t)st.st_ctime, .modified = (uint64_t)st.st_mtime,
                       .accessed = (uint64_t)st.st_atime };
    return 0;
}

static inline int fs_host_mkdir_mode(fs_handle parent, const char *name, unsigned mode)
{
    return mkdirat(parent, name, (mode_t)mode);
}

static inline int fs_host_unlink(fs_handle parent, const char *name, bool directory)
{
    return unlinkat(parent, name, directory ? AT_REMOVEDIR : 0);
}

static inline int fs_host_rename_mode(fs_handle source, const char *old, fs_handle target, const char *name, bool replace)
{
    (void)replace;
    return renameat(source, old, target, name);
}

typedef DIR *fs_iter;

static inline int fs_iter_start(fs_handle dir, fs_iter *it)
{
    int fd = fs_host_directory(dir, ".");
    if (fd < 0)
        return -1;
    *it = fdopendir(fd);
    if (!*it) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return 0;
}

static inline int fs_iter_next(fs_handle dir, fs_iter *it, char name[FS_GUEST_PATH + 1])
{
    (void)dir;
    for (;;) {
        errno = 0;
        struct dirent *e = readdir(*it);
        if (!e)
            return errno ? -1 : 0;
        size_t n = strlen(e->d_name);
        if (n <= FS_GUEST_PATH) {
            memcpy(name, e->d_name, n + 1);
            return 1;
        }
    }
}

static inline void fs_iter_end(fs_iter *it) { closedir(*it); }

static inline int fs_host_space(fs_handle h, bool total, uint64_t *bytes)
{
    struct statvfs sv;
    if (fstatvfs(h, &sv))
        return -1;
    *bytes = (uint64_t)(total ? sv.f_blocks : sv.f_bavail) * (uint64_t)sv.f_frsize;
    return 0;
}

#endif

static inline int fs_host_mkdir(fs_handle parent, const char *name)
{
    return fs_host_mkdir_mode(parent, name, 0777);
}

static inline int fs_host_file(fs_handle parent, const char *name, int flags)
{
    return fs_host_file_mode(parent, name, flags, 0666);
}

static inline int fs_host_rename(fs_handle source, const char *old, fs_handle target, const char *name)
{
    return fs_host_rename_mode(source, old, target, name, false);
}

#endif
