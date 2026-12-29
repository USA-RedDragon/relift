#ifndef FILESAVE_WIN32_SHIM_H
#define FILESAVE_WIN32_SHIM_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>
typedef void *HANDLE;
typedef unsigned long DWORD;
typedef struct { DWORD dwFileAttributes; } BY_HANDLE_FILE_INFORMATION;
typedef struct { DWORD Offset, OffsetHigh; } OVERLAPPED;
#define CP_UTF8 65001u
#define CP_ACP 0u
#define MB_ERR_INVALID_CHARS 8u
#define WC_ERR_INVALID_CHARS 0x80u
#define MOVEFILE_REPLACE_EXISTING 1u
#define MOVEFILE_WRITE_THROUGH 8u
#define MAX_PATH 260
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define FILE_ATTRIBUTE_DIRECTORY 0x10u
#define FILE_ATTRIBUTE_REPARSE_POINT 0x400u
#define FILE_FLAG_OPEN_REPARSE_POINT 0x00200000u
#define FILE_SHARE_READ 1u
#define FILE_SHARE_WRITE 2u
#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define LOCKFILE_FAIL_IMMEDIATELY 1u
#define LOCKFILE_EXCLUSIVE_LOCK 2u
#define OPEN_ALWAYS 4u
DWORD GetFileAttributesW(const wchar_t *);
HANDLE CreateFileW(const wchar_t *, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
int GetFileInformationByHandle(HANDLE, BY_HANDLE_FILE_INFORMATION *);
int LockFileEx(HANDLE, DWORD, DWORD, DWORD, DWORD, OVERLAPPED *);
int CloseHandle(HANDLE);
int MultiByteToWideChar(unsigned, DWORD, const char *, int, wchar_t *, int);
int WideCharToMultiByte(unsigned, DWORD, const wchar_t *, int, char *, int, const char *, int *);
DWORD GetFullPathNameW(const wchar_t *, DWORD, wchar_t *, wchar_t **);
int MoveFileExW(const wchar_t *, const wchar_t *, DWORD);
int FlushFileBuffers(HANDLE);
#endif
