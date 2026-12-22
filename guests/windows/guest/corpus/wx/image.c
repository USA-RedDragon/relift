#include "probe.h"

static int probe(void)
{
    HANDLE file = CreateFileW(L"fixture.dll", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return 1;
    HANDLE section = CreateFileMappingW(file, NULL, PAGE_READONLY | SEC_IMAGE, 0, 0, NULL);
    if (!section)
        return 2;
    BYTE *base = MapViewOfFile(section, FILE_MAP_READ, 0, 0, 0);
    if (!base)
        return 3;
    IMAGE_NT_HEADERS *nt = (void *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    void *p = base + nt->OptionalHeader.AddressOfEntryPoint;
    scan(p, "r--");
    REFUSE(p, "image");
}
