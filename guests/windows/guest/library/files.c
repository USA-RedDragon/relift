/* Exercise the file API through the actual Win64 IAT and guest memory. */
typedef unsigned long long word;
typedef unsigned uint;
typedef const unsigned short *path;
#define DLL __declspec(dllimport)
DLL int CreateProcessW(path, path, void *, void *, int, uint, void *, path, void *, void *);
DLL uint GetFileVersionInfoSizeA(const char *, uint *);
DLL int GetFileVersionInfoA(const char *, uint, uint, void *);
DLL uint GetFileVersionInfoSizeExW(uint, path, uint *);
DLL int GetFileVersionInfoExW(uint, path, uint, uint, void *);
DLL int VerQueryValueA(const void *, const char *, void **, uint *);
DLL int VerQueryValueW(const void *, path, void **, uint *);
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
    static uint version[1024];
    void *value;
    path image = L"C:\\relift\\probe.dll";
    uint size = GetFileVersionInfoSizeExW(1, image, &high);
    if (!size || size > sizeof version || high || GetFileVersionInfoSizeExW(1, FILE_NAME, 0))
        return 10;
    if (GetFileVersionInfoExW(1, image, 0, size - 1, version) || GetLastError() != 122)
        return 11;
    if (!GetFileVersionInfoExW(1, image, 0, size, version) ||
        !VerQueryValueW(version, L"\\", &value, &count) || count != 52 ||
        ((uint *)value)[0] != 0xfeef04bd || ((uint *)value)[2] != 0x30011 || ((uint *)value)[3] != 0x2d0006)
        return 12;
    if (!VerQueryValueW(version, L"\\StringFileInfo\\040904B0\\ProductName", &value, &count) ||
        count != 8 || *(unsigned short *)value != 'F' || VerQueryValueW(version, L"\\missing", &value, &count))
        return 13;
    if (GetFileVersionInfoSizeA("C:\\relift\\probe.dll", 0) != size ||
        !GetFileVersionInfoA("C:\\relift\\probe.dll", 0, size, version) ||
        !VerQueryValueA(version, "\\VarFileInfo\\Translation", &value, &count) ||
        count != 4 || *(uint *)value != 0x04b00409)
        return 14;
    if (CreateProcessW(image, 0, 0, 0, 0, 0, 0, 0, 0, 0) || GetLastError() != 5)
        return 15;
    return 42;
}
