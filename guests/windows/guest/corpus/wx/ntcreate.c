#include "probe.h"

typedef LONG (NTAPI *create_fn)(HANDLE *, ACCESS_MASK, void *, LARGE_INTEGER *, ULONG, ULONG, HANDLE);

typedef LONG (NTAPI *query_fn)(HANDLE, ULONG, void *, SIZE_T, SIZE_T *);
typedef struct section_basic {
    void *base;
    ULONG attributes;
    LARGE_INTEGER size;
} section_basic;

static int probe(void)
{
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    create_fn create = (create_fn)GetProcAddress(nt, "NtCreateSection");
    query_fn query = (query_fn)GetProcAddress(nt, "NtQuerySection");

    HANDLE file = CreateFileW(L"fixture.dll", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    HANDLE image = NULL;
    section_basic info;
    if (!create || !query || file == INVALID_HANDLE_VALUE ||
        create(&image, SECTION_ALL_ACCESS, NULL, NULL, PAGE_READONLY, SEC_IMAGE, file) < 0 ||
        query(image, 0, &info, sizeof info, NULL) < 0)
        return 4;
    if (info.attributes & SEC_IMAGE)
        return 5;
    CloseHandle(image);
    CloseHandle(file);

    HANDLE section = NULL;
    LARGE_INTEGER bytes = { .QuadPart = 4096 };
    if (create(&section, SECTION_ALL_ACCESS, NULL, &bytes, PAGE_EXECUTE_READWRITE, SEC_COMMIT, NULL) < 0)
        return 1;
    void *p = MapViewOfFile(section, FILE_MAP_WRITE | FILE_MAP_EXECUTE, 0, 0, 0);
    MEMORY_BASIC_INFORMATION m;
    if (!p || !VirtualQuery(p, &m, sizeof m) || m.Protect != PAGE_EXECUTE_READWRITE)
        return 2;
    scan(p, "rw-");
    DWORD old;
    if (!VirtualProtect(p, 4096, PAGE_READWRITE, &old) || old != PAGE_EXECUTE_READWRITE)
        return 3;
    REFUSE(p, "ntcreate");
}
