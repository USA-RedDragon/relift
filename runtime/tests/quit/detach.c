#include <windows.h>
BOOL WINAPI DllMain(HINSTANCE instance, DWORD why, void *reserved)
{
    (void)instance;
    (void)reserved;
    if (why == DLL_PROCESS_DETACH)
        Sleep(INFINITE);
    return TRUE;
}
