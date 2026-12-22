#include <windows.h>

#include "uv.h"
#include "win/internal.h"
#include "win/winapi.h"

sRtlGetVersion pRtlGetVersion;
sRtlNtStatusToDosError pRtlNtStatusToDosError;
sNtDeviceIoControlFile pNtDeviceIoControlFile;
sNtQueryInformationFile pNtQueryInformationFile;
sNtSetInformationFile pNtSetInformationFile;
sNtQueryVolumeInformationFile pNtQueryVolumeInformationFile;
sNtQueryDirectoryFile pNtQueryDirectoryFile;
sNtQuerySystemInformation pNtQuerySystemInformation;
sNtQueryInformationProcess pNtQueryInformationProcess;
sPowerRegisterSuspendResumeNotification pPowerRegisterSuspendResumeNotification;
sProcessPrng pProcessPrng;
sSetWinEventHook pSetWinEventHook;
uv_sGetHostNameW pGetHostNameW;
sGetFileInformationByName pGetFileInformationByName;

#define IMPORT(sym) extern void relift_imp_##sym(void) __asm__(#sym)
IMPORT(RtlGetVersion);
IMPORT(RtlNtStatusToDosError);
IMPORT(NtDeviceIoControlFile);
IMPORT(NtQueryInformationFile);
IMPORT(NtSetInformationFile);
IMPORT(NtQueryVolumeInformationFile);
IMPORT(NtQueryDirectoryFile);
IMPORT(NtQuerySystemInformation);
IMPORT(NtQueryInformationProcess);
IMPORT(PowerRegisterSuspendResumeNotification);
IMPORT(ProcessPrng);
IMPORT(GetHostNameW);

static void *loaded_proc(const wchar_t *module, const char *name)
{
    HMODULE m = GetModuleHandleW(module);
    return m ? (void *)(uintptr_t)GetProcAddress(m, name) : NULL;
}

void uv__winapi_init(void)
{
#define BIND(p, sym) p = (void *)(uintptr_t)relift_imp_##sym
    BIND(pRtlGetVersion, RtlGetVersion);
    BIND(pRtlNtStatusToDosError, RtlNtStatusToDosError);
    BIND(pNtDeviceIoControlFile, NtDeviceIoControlFile);
    BIND(pNtQueryInformationFile, NtQueryInformationFile);
    BIND(pNtSetInformationFile, NtSetInformationFile);
    BIND(pNtQueryVolumeInformationFile, NtQueryVolumeInformationFile);
    BIND(pNtQueryDirectoryFile, NtQueryDirectoryFile);
    BIND(pNtQuerySystemInformation, NtQuerySystemInformation);
    BIND(pNtQueryInformationProcess, NtQueryInformationProcess);
    BIND(pPowerRegisterSuspendResumeNotification, PowerRegisterSuspendResumeNotification);
    BIND(pProcessPrng, ProcessPrng);
    BIND(pGetHostNameW, GetHostNameW);
    pSetWinEventHook = loaded_proc(L"user32.dll", "SetWinEventHook");
    pGetFileInformationByName =
        loaded_proc(L"api-ms-win-core-file-l2-1-4.dll", "GetFileInformationByName");
}
