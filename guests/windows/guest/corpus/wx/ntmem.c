#include "probe.h"

typedef LONG (NTAPI *alloc_fn)(HANDLE, void **, ULONG_PTR, SIZE_T *, ULONG, ULONG);
typedef LONG (NTAPI *protect_fn)(HANDLE, void **, SIZE_T *, ULONG, ULONG *);

static int probe(void)
{
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    alloc_fn alloc = (alloc_fn)GetProcAddress(nt, "NtAllocateVirtualMemory");
    protect_fn protect = (protect_fn)GetProcAddress(nt, "NtProtectVirtualMemory");
    HANDLE self = GetCurrentProcess();
    void *p = NULL;
    SIZE_T size = 4096;
    ULONG old;
    if (!alloc || !protect || alloc(self, &p, 0, &size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READ) < 0)
        return 1;
    if (protect(self, &p, &size, PAGE_EXECUTE_READWRITE, &old) < 0 || old != PAGE_EXECUTE_READ)
        return 2;
    scan(p, "rw-");
    if (protect(self, &p, &size, PAGE_READWRITE, &old) < 0 || old != PAGE_EXECUTE_READWRITE)
        return 3;
    REFUSE(p, "ntmem");
}
