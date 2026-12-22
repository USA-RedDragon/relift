#include <windows.h>
#include <winternl.h>
struct rl_save_parent {
    atomic_uint refs;
    HANDLE dir;
    bool uncertain;
};
static HANDLE child(HANDLE root, const wchar_t *name, ULONG disposition, ULONG type, ACCESS_MASK access,
                    NTSTATUS *status)
{
    typedef NTSTATUS(NTAPI * create_fn)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, PLARGE_INTEGER,
                                        ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
    create_fn create = (create_fn)(uintptr_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtCreateFile");
    if (!create)
        return NULL;
    USHORT len = (USHORT)(wcslen(name) * sizeof(WCHAR));
    UNICODE_STRING u = {len, len, (PWSTR)name};
    OBJECT_ATTRIBUTES a = {
        .Length = sizeof a, .RootDirectory = root, .ObjectName = &u, .Attributes = OBJ_CASE_INSENSITIVE};
    IO_STATUS_BLOCK io;
    HANDLE h = NULL;
    *status = create(&h, access | SYNCHRONIZE, &a, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                     disposition == FILE_CREATE ? 0 : FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                     disposition, type | FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (*status < 0)
        return NULL;
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(h, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        (type == FILE_NON_DIRECTORY_FILE && info.nNumberOfLinks != 1)) {
        CloseHandle(h);
        return NULL;
    }
    return h;
}
static bool pin_root(rl_save_parent *s, char *path, bool create_dirs)
{
    wchar_t raw[4352], full[8192];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, raw, 4352))
        return false;
    DWORD n = GetFullPathNameW(raw, 8192, full, NULL);
    if (n < 3 || n >= 8192 || full[1] != L':' || full[2] != L'\\')
        return false;
    WCHAR drive[] = {full[0], L':', L'\\', 0};
    HANDLE h = CreateFileW(drive, GENERIC_READ, 7, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    wchar_t *p = full + 3;
    while (*p) {
        wchar_t *end = wcschr(p, L'\\');
        if (end)
            *end = 0;
        NTSTATUS st = 0;
        HANDLE next = child(h, p, FILE_OPEN, FILE_DIRECTORY_FILE, GENERIC_READ | GENERIC_WRITE, &st);
        if (!next && st == (NTSTATUS)0xc0000022)
            next = child(h, p, FILE_OPEN, FILE_DIRECTORY_FILE, GENERIC_READ, &st);
        if (create_dirs && !next && st == (NTSTATUS)0xc0000034) {
            next = child(h, p, FILE_OPEN_IF, FILE_DIRECTORY_FILE, GENERIC_READ | GENERIC_WRITE, &st);
            if (!FlushFileBuffers(h))
                s->uncertain = true;
        }
        CloseHandle(h);

        if (!next)
            return false;
        h = next;
        if (!end)
            break;
        p = end + 1;
    }
    s->dir = h;
    return true;
}
static bool pin_child(rl_save_parent *s, const rl_save_parent *p, const char *name)
{
    WCHAR component[80];
    NTSTATUS status = 0;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, component, 80))
        return false;
    s->dir = child(p->dir, component, FILE_OPEN_IF, FILE_DIRECTORY_FILE, GENERIC_READ | GENERIC_WRITE, &status);
    if (s->dir && !FlushFileBuffers(p->dir))
        s->uncertain = true;
    return s->dir != NULL;
}
static void close_parent(rl_save_parent *s)
{
    if (s) {
        CloseHandle(s->dir);
        free(s);
    }
}
static rl_mod_file_result load(const rl_save_parent *s, const char *name, void *data, size_t cap, size_t *size)
{
    WCHAR leaf[256];
    NTSTATUS st = 0;
    if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, leaf, 256))
        return RL_MOD_FILE_INVALID;
    HANDLE h = child(s->dir, leaf, FILE_OPEN, FILE_NON_DIRECTORY_FILE, GENERIC_READ, &st);
    if (!h)
        return st == (NTSTATUS)0xc0000034 ? RL_MOD_FILE_NOT_FOUND : RL_MOD_FILE_IO;
    LARGE_INTEGER len;
    DWORD got;
    rl_mod_file_result rc = RL_MOD_FILE_IO;
    if (GetFileSizeEx(h, &len) && (uint64_t)len.QuadPart <= SIZE_MAX) {
        *size = (size_t)len.QuadPart;
        if (*size > cap)
            rc = RL_MOD_FILE_TOO_SMALL;
        else {
            size_t offset = 0;
            while (offset < *size) {
                size_t remaining = *size - offset;
                DWORD chunk = (DWORD)(remaining > 0x1000000u ? 0x1000000u : remaining);
                if (!ReadFile(h, (char *)data + offset, chunk, &got, NULL) || !got)
                    break;
                offset += got;
            }
            if (offset == *size)
                rc = RL_MOD_FILE_OK;
        }
    }
    CloseHandle(h);
    return rc;
}

static bool nt_rename(HANDLE h, void *info, DWORD bytes)
{
    typedef NTSTATUS (NTAPI *set_fn)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, FILE_INFORMATION_CLASS);
    set_fn set = (set_fn)(uintptr_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtSetInformationFile");
    if (!set)
        return false;
    IO_STATUS_BLOCK io;
#ifdef RL_TEST_RENAME_PLAIN
    NTSTATUS status = (NTSTATUS)0xc0000003;
#else
    NTSTATUS status = set(h, &io, info, bytes, (FILE_INFORMATION_CLASS)65);
#ifdef RL_TEST_RENAME_TRACE
    fprintf(stderr,"NtSetInformationFile Ex stage=%p status=%08lx\n", (void*)h,(unsigned long)status);
#endif
#endif
    if (status == (NTSTATUS)0xc0000003 || status == (NTSTATUS)0xc000000d || status == (NTSTATUS)0xc00000bb) {
        status = set(h, &io, info, bytes, FileRenameInformation);
#ifdef RL_TEST_RENAME_TRACE
        fprintf(stderr,"NtSetInformationFile plain stage=%p status=%08lx\n", (void*)h,(unsigned long)status);
#endif
    }
    return status == 0;
}
static rl_mod_file_result store(const rl_save_parent *s, const char *name, const void *data, size_t size)
{
    static atomic_uint count;
    WCHAR tmp[64];
    NTSTATUS st = 0;
    swprintf(tmp, 64, L".stage-%lu-%u", GetCurrentProcessId(), atomic_fetch_add(&count, 1));
    HANDLE h = child(s->dir, tmp, FILE_CREATE, FILE_NON_DIRECTORY_FILE, GENERIC_READ | GENERIC_WRITE | DELETE, &st);
    if (!h)
        return RL_MOD_FILE_IO;
    struct {
        DWORD flags;
        HANDLE root;
        DWORD bytes;
        WCHAR leaf[256];
    } rename_info = {1, s->dir, 0, {0}};
    int n = MultiByteToWideChar(CP_UTF8, 0, name, -1, rename_info.leaf, 256);
    rename_info.bytes = (DWORD)(n - 1) * sizeof(WCHAR);
    size_t offset = 0;
    while (offset < size) {
        size_t remaining = size - offset;
        DWORD chunk = (DWORD)(remaining > 0x1000000u ? 0x1000000u : remaining);
        DWORD wrote;
        if (!WriteFile(h, (const char *)data + offset, chunk, &wrote, NULL) || !wrote)
            break;
        offset += wrote;
    }
    bool ok = n > 0 && offset == size && FlushFileBuffers(h);
    if (ok) {
        DWORD bytes = (DWORD)offsetof(FILE_RENAME_INFO, FileName) + rename_info.bytes;
        if (bytes < sizeof(FILE_RENAME_INFO))
            bytes = sizeof(FILE_RENAME_INFO);
        ok = SetFileInformationByHandle(h, (FILE_INFO_BY_HANDLE_CLASS)22, &rename_info, bytes);
        if (!ok) {
            DWORD error = GetLastError();
            if (error == ERROR_INVALID_PARAMETER || error == ERROR_NOT_SUPPORTED) {
                ok = SetFileInformationByHandle(h, FileRenameInfo, &rename_info, bytes);
                error = GetLastError();
                if (!ok && (error == ERROR_INVALID_PARAMETER || error == ERROR_NOT_SUPPORTED))
                    ok = nt_rename(h, &rename_info, bytes);
            }
        }
    }
    if (!ok) {
        FILE_DISPOSITION_INFO drop = {TRUE};
        SetFileInformationByHandle(h, FileDispositionInfo, &drop, sizeof drop);
    }
    CloseHandle(h);
    if (!ok)
        return RL_MOD_FILE_IO;
    return FlushFileBuffers(s->dir) && !s->uncertain ? RL_MOD_FILE_OK : RL_MOD_FILE_COMMITTED_UNCERTAIN;
}