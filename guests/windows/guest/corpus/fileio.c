/* Files through the C runtime and through kernel32. */
#include <stdio.h>
#include <string.h>
#include <windows.h>

int main(void)
{
    CreateDirectoryA("fileio_tmp", NULL);
    FILE *f = fopen("fileio_tmp\\a.txt", "w");
    if (!f)
        return 1;
    for (int i = 0; i < 100; i++)
        fprintf(f, "line %d %d\n", i, i * i);
    fclose(f);
    f = fopen("fileio_tmp\\a.txt", "r");
    char line[64];
    unsigned long sum = 0;
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        for (char *p = line; *p; p++)
            sum = sum * 31 + (unsigned char)*p;
        n++;
    }
    fclose(f);
    printf("read %d lines, hash %lu\n", n, sum);
    HANDLE h = CreateFileA("fileio_tmp\\b.bin", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    unsigned char data[4096];
    for (int i = 0; i < 4096; i++)
        data[i] = (unsigned char)(i * 7);
    DWORD wrote = 0;
    WriteFile(h, data, sizeof data, &wrote, NULL);
    CloseHandle(h);
    h = CreateFileA("fileio_tmp\\b.bin", GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    unsigned char back[4096];
    DWORD got = 0;
    ReadFile(h, back, sizeof back, &got, NULL);
    LARGE_INTEGER size;
    GetFileSizeEx(h, &size);
    CloseHandle(h);
    printf("wrote %lu read %lu size %lld same %d\n", wrote, got, size.QuadPart, memcmp(data, back, sizeof data) == 0);
    WIN32_FIND_DATAA fd;
    HANDLE fh = FindFirstFileA("fileio_tmp\\*.*", &fd);
    int files = 0;
    if (fh != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                files++;
        } while (FindNextFileA(fh, &fd));
        FindClose(fh);
    }
    printf("files %d\n", files);
    DeleteFileA("fileio_tmp\\a.txt");
    DeleteFileA("fileio_tmp\\b.bin");
    printf("removed %d\n", RemoveDirectoryA("fileio_tmp") != 0);
    return 0;
}
