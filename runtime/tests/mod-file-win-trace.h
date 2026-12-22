#include <windows.h>
#include <stdio.h>
static inline BOOL traced_file_info(HANDLE h, FILE_INFO_BY_HANDLE_CLASS op, void *info, DWORD bytes)
{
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
    if (!write_base)
        return WriteFile(h, data, bytes, wrote, overlapped);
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
#endif
