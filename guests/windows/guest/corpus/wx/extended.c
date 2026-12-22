#include "probe.h"

typedef LONG (NTAPI *map_fn)(HANDLE, HANDLE, void **, ULONG_PTR, SIZE_T, LARGE_INTEGER *, SIZE_T *, ULONG, ULONG, ULONG);
typedef void *(WINAPI *alloc_fn)(HANDLE, void *, SIZE_T, ULONG, ULONG, void *, ULONG);
typedef void *(WINAPI *view_fn)(HANDLE, HANDLE, void *, ULONG64, SIZE_T, ULONG, ULONG, void *, ULONG);

static int probe(void)
{
    HANDLE self = GetCurrentProcess();
    HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
    alloc_fn alloc = (alloc_fn)GetProcAddress(kb, "VirtualAlloc2");
    view_fn view = (view_fn)GetProcAddress(kb, "MapViewOfFile3");
    map_fn map = (map_fn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtMapViewOfSection");
    HANDLE section = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_EXECUTE_READWRITE, 0, 4096, NULL);
    void *p = VirtualAllocEx(self, NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    void *q = NULL;
    SIZE_T size = 0;
    if (!p || !section || !map || map(section, self, &q, 0, 0, NULL, &size, 2, 0, PAGE_EXECUTE_READWRITE) < 0)
        return 1;
    if (!alloc || !view)
        return 4;
    void *a = alloc(self, NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE, NULL, 0);
    void *b = view(section, self, NULL, 0, 4096, 0, PAGE_EXECUTE_READWRITE, NULL, 0);
    MEMORY_BASIC_INFORMATION m;
    if (!a || !b || !VirtualQueryEx(self, a, &m, sizeof m) || m.Protect != PAGE_EXECUTE_READWRITE ||
        !VirtualQuery(b, &m, sizeof m) || m.Protect != PAGE_EXECUTE_READWRITE)
        return 2;
    scan(q, "rw-");
    DWORD old;
    if (!VirtualProtectEx(self, p, 4096, PAGE_READWRITE, &old) || old != PAGE_EXECUTE_READWRITE ||
        !UnmapViewOfFile(q))
        return 3;
    REFUSE(p, "extended");
}
