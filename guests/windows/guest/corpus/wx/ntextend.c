#include "probe.h"

typedef LONG (NTAPI *extend_fn)(HANDLE, LARGE_INTEGER *);

static int probe(void)
{
    extend_fn extend = (extend_fn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtExtendSection");
    HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_EXECUTE_READWRITE, 0, 4096, NULL);
    LARGE_INTEGER size = { .QuadPart = 4096 };
    if (!extend || !section || extend(section, &size) < 0 || size.QuadPart != 4096)
        return 1;

    size.QuadPart = 8192;
    if (extend(section, &size) >= 0)
        return 2;
    void *p = MapViewOfFile(section, FILE_MAP_WRITE | FILE_MAP_EXECUTE, 0, 0, 0);
    MEMORY_BASIC_INFORMATION m;
    if (!p || !VirtualQuery(p, &m, sizeof m) || m.Protect != PAGE_EXECUTE_READWRITE || m.RegionSize != 4096)
        return 3;
    scan(p, "rw-");
    if (!UnmapViewOfFile(p))
        return 4;
    REFUSE(p, "ntextend");
}
