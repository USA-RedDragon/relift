/* Run the unmodified probe under the Windows loader, including rollback. */
#include <windows.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
__declspec(dllimport) unsigned take_events(uint64_t *);
static uint64_t (*tick)(void);
static DWORD WINAPI other(void *arg)
{
    uint64_t (*finish)(void) = (void *)GetProcAddress((HMODULE)arg, "finish");
    assert(finish && tick() == 43);
    return (DWORD)finish();
}
static void dump(void)
{
    uint64_t log_[32];
    unsigned n = take_events(log_);
    assert(n && n <= 32);
    for (unsigned i = 0; i < n; ++i)
        printf("%lu\n", (unsigned long)log_[i]);
}
int main(void)
{
    assert(!LoadLibraryA("tls.dll") && GetLastError() == ERROR_DLL_INIT_FAILED);
    dump();
    HMODULE dll = LoadLibraryA("tls.dll");
    assert(dll);
    dump();
    tick = (void *)GetProcAddress(dll, "tick");
    assert(tick && tick() == 43);
    HANDLE worker = CreateThread(NULL, 0, other, dll, 0, NULL);
    assert(worker && WaitForSingleObject(worker, 10000) == WAIT_OBJECT_0);
    DWORD code;
    assert(GetExitCodeThread(worker, &code) && code == 17);
    CloseHandle(worker);
    dump();
    assert(tick() == 44 && FreeLibrary(dll));
    dump();
}
