#include "probe.h"

static int probe(void)
{
    HMODULE module = LoadLibraryW(L"winmm.dll");
    DWORD (WINAPI *now)(void) = module ? (void *)GetProcAddress(module, "timeGetTime") : NULL;
    if (!now)
        return 1;
    now();
    now();
    DWORD old;
    if (!VirtualProtect((void *)now, 1, PAGE_READONLY, &old))
        return 2;
    scan((void *)now, "r--");
    REFUSE(now, "native");
}
