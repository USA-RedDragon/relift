#include "probe.h"

static int probe(void)
{
    HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_EXECUTE_READWRITE, 0, 4096, NULL);
    if (!section)
        return 1;
    void *p = MapViewOfFile(section, FILE_MAP_WRITE | FILE_MAP_EXECUTE, 0, 0, 0);
    MEMORY_BASIC_INFORMATION m;
    if (!p || !VirtualQuery(p, &m, sizeof m) || m.Protect != PAGE_EXECUTE_READWRITE)
        return 2;
    scan(p, "rw-");
    DWORD old;
    if (!VirtualProtect(p, 4096, PAGE_READWRITE, &old) || old != PAGE_EXECUTE_READWRITE)
        return 3;
    REFUSE(p, "mapped");
}
