#include "probe.h"

static int probe(void)
{
    HMODULE module = LoadLibraryExW(L".\\fixture.dll", NULL, DONT_RESOLVE_DLL_REFERENCES);
    void *p = module ? (void *)GetProcAddress(module, "entry") : NULL;
    if (!p)
        return 1;
    scan(p, "r-x");
    REFUSE(p, "loaded");
}
