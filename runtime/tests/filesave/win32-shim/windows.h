#ifndef FILESAVE_WIN32_SHIM_H
#define FILESAVE_WIN32_SHIM_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>
typedef void *HANDLE;
typedef unsigned long DWORD;
#define CP_UTF8 65001u
#define CP_ACP 0u
#define MB_ERR_INVALID_CHARS 8u
#define WC_ERR_INVALID_CHARS 0x80u
#define MOVEFILE_REPLACE_EXISTING 1u
#define MOVEFILE_WRITE_THROUGH 8u
#define MAX_PATH 260
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#define FILE_ATTRIBUTE_DIRECTORY 0x10u
DWORD GetFileAttributesW(const wchar_t *);
int MultiByteToWideChar(unsigned, DWORD, const char *, int, wchar_t *, int);
int WideCharToMultiByte(unsigned, DWORD, const wchar_t *, int, char *, int, const char *, int *);
DWORD GetFullPathNameW(const wchar_t *, DWORD, wchar_t *, wchar_t **);
int MoveFileExW(const wchar_t *, const wchar_t *, DWORD);
int FlushFileBuffers(HANDLE);
#endif
