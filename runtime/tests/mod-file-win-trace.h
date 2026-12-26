#include <windows.h>
#include <stdio.h>
#ifdef TEST_FORCE_NT_PLAIN
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <winternl.h>
extern unsigned test_win32_ex, test_win32_plain, test_nt_ex, test_nt_plain;
static inline NTSTATUS NTAPI force_nt_plain(HANDLE h, PIO_STATUS_BLOCK io, PVOID info, ULONG bytes,
                                          FILE_INFORMATION_CLASS op)
{
    if ((int)op == 65) {
        ++test_nt_ex;
        return (NTSTATUS)0xc0000003;
    }
    assert(op == FileRenameInformation);
    typedef NTSTATUS (NTAPI *set_fn)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, FILE_INFORMATION_CLASS);
    set_fn set = (set_fn)(uintptr_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtSetInformationFile");
    assert(set);
    NTSTATUS status = set(h, io, info, bytes, op);
    if (status == 0)
        ++test_nt_plain;
    return status;
}
static inline FARPROC test_get_proc_address(HMODULE module, LPCSTR name)
{
    if (!strcmp(name, "NtSetInformationFile"))
        return (FARPROC)(uintptr_t)force_nt_plain;
    return GetProcAddress(module, name);
}
#define GetProcAddress test_get_proc_address
#endif

#ifdef TEST_STAGE_VISIBILITY
void test_observe_stage(void);
static inline BOOL test_stage_write(HANDLE h, const void *data, DWORD bytes, DWORD *wrote, OVERLAPPED *overlapped)
{
    BOOL ok = WriteFile(h, data, bytes, wrote, overlapped);
    if (ok && *wrote)
        test_observe_stage();
    return ok;
}
#endif

static inline BOOL traced_file_info(HANDLE h, FILE_INFO_BY_HANDLE_CLASS op, void *info, DWORD bytes)
{
#ifdef TEST_FORCE_NT_PLAIN
    if ((int)op == 22 || op == FileRenameInfo) {
        if ((int)op == 22)
            ++test_win32_ex;
        else
            ++test_win32_plain;
        SetLastError(ERROR_NOT_SUPPORTED);
        return FALSE;
    }
#endif
    BOOL result = SetFileInformationByHandle(h, op, info, bytes);
    DWORD error = GetLastError();
    if ((int)op == 22 || op == FileRenameInfo)
        fprintf(stderr, "%s stage=%p result=%d error=%lu\n", (int)op == 22 ? "FileRenameInfoEx" : "FileRenameInfo",
                (void *)h, result, result ? 0UL : (unsigned long)error);
    SetLastError(error);
    return result;
}
#define SetFileInformationByHandle traced_file_info

static inline BOOL traced_flush(HANDLE h)
{
    BY_HANDLE_FILE_INFORMATION info;
    BOOL dir = GetFileInformationByHandle(h, &info) && (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    BOOL ok = FlushFileBuffers(h);
    DWORD error = GetLastError();
    fprintf(stderr,"flush %s result=%d error=%lu\n",dir ? "dir" : "stage",ok,ok ? 0UL : (unsigned long)error);
    SetLastError(error);
    return ok;
}
#define FlushFileBuffers traced_flush

#ifdef RL_TEST_SPARSE
#include <assert.h>
extern unsigned char *large_base;
extern size_t large_total;
static inline BOOL bounded_read(HANDLE h, void *data, DWORD bytes, DWORD *got, OVERLAPPED *overlapped)
{
    if (!large_base)
        return ReadFile(h, data, bytes, got, overlapped);
    assert((unsigned char *)data == large_base + large_total);
    assert(bytes && bytes <= 16u * 1024 * 1024);
    assert(VirtualAlloc(data, bytes, MEM_COMMIT, PAGE_READWRITE));
    BOOL result = ReadFile(h, data, bytes, got, overlapped);
    assert(result && *got == bytes);
    large_total += bytes;
    if (large_total == (size_t)MAXDWORD + 2)
        assert(((unsigned char *)data)[bytes - 1] == 'z');
    assert(VirtualFree(data, bytes, MEM_DECOMMIT));
    return result;
}
#define ReadFile bounded_read
#endif

#ifdef RL_TEST_SPARSE_WRITE
#include <assert.h>
#include <winioctl.h>
extern const unsigned char *write_base;
extern size_t write_total;
extern unsigned write_calls;
extern int write_stall;
static inline BOOL bounded_write(HANDLE h, const void *data, DWORD bytes, DWORD *wrote, OVERLAPPED *overlapped)
{
    if (!write_base) {
#ifdef TEST_STAGE_VISIBILITY
        return test_stage_write(h, data, bytes, wrote, overlapped);
#else
        return WriteFile(h, data, bytes, wrote, overlapped);
#endif
    }
    assert(data == write_base + write_total);
    assert(bytes && bytes <= 16u * 1024 * 1024);
    assert(write_total + bytes <= (size_t)MAXDWORD + 2);
    if (!write_calls++) {
#ifndef TEST_STABLE_PARENT
        DWORD done;
        assert(DeviceIoControl(h, FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &done, NULL));
#endif
        bytes /= 2;
    } else if (write_stall) {
        *wrote = 0;
        return TRUE;
    }
    LARGE_INTEGER skip = {.QuadPart = bytes - 1}, pos;
    assert(SetFilePointerEx(h, skip, &pos, FILE_CURRENT));
    assert((size_t)pos.QuadPart == write_total + bytes - 1);
    DWORD actual;
    assert(WriteFile(h, "z", 1, &actual, NULL) && actual == 1);
    write_total += bytes;
    *wrote = bytes;
    return TRUE;
}
#define WriteFile bounded_write
#elif defined(TEST_STAGE_VISIBILITY)
#define WriteFile test_stage_write
#endif
