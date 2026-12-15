/* Exercise the file API through the actual Win64 IAT and guest memory. */
typedef unsigned long long word;
typedef unsigned uint;
typedef const unsigned short *path;
#define DLL __declspec(dllimport)
DLL word CreateFileW(path, uint, uint, void *, uint, uint, word);
DLL int ReadFile(word, void *, uint, uint *, void *);
DLL int GetFileSizeEx(word, word *);
DLL uint GetFileSize(word, uint *);
DLL int SetFilePointerEx(word, word, word *, uint);
DLL uint GetFileAttributesW(path);
DLL int CloseHandle(word);
DLL word FindFirstFileW(path, void *);
DLL int FindNextFileW(word, void *);
DLL int FindClose(word);
DLL uint GetLastError(void);
#define BAD (~(word)0)
#define FILE_NAME L"c:\\ReLift\\data.BIN"
int start(void *base, uint reason, void *reserved) { return 1; }
__declspec(dllexport) word run(void)
{
    if (GetFileAttributesW(L"C:\\relift") != 16 || GetFileAttributesW(FILE_NAME) == ~0u)
        return 1;
    if (GetFileAttributesW(L"C:\\..\\outside") != ~0u || GetFileAttributesW(L"C:\\link\\outside") != ~0u
        || GetFileAttributesW(L"D:\\relift\\Data.bin") != ~0u)
        return 2;
    if (CreateFileW(FILE_NAME, 0x40000000, 0, 0, 3, 0, 0) != BAD || GetLastError() != 5)
        return 3;
    word h = CreateFileW(FILE_NAME, 0x80000000, 1, 0, 3, 0, 0), n = 0;
    uint high = 1, count;
    if (h == BAD || !GetFileSizeEx(h, &n) || n != 6 || GetFileSize(h, &high) != 6 || high)
        return 4;
    char b[8];
    if (!ReadFile(h, b, 2, &count, 0) || count != 2 || b[0] != 'a' || b[1] != 'b')
        return 5;
    if (!SetFilePointerEx(h, (word)-2, &n, 2) || n != 4 || !ReadFile(h, b, 8, &count, 0)
        || count != 2 || b[0] != 'e' || b[1] != 'f')
        return 6;
    if (!CloseHandle(h) || CloseHandle(h) || GetLastError() != 6)
        return 7;
    uint data[148];
    h = FindFirstFileW(L"C:\\relift\\*.BIN", data);
    if (h == BAD || data[8] != 6 || *(unsigned short *)(data + 11) != 'D')
        return 8;
    if (FindNextFileW(h, data) || GetLastError() != 18 || !FindClose(h))
        return 9;
    return 42;
}
