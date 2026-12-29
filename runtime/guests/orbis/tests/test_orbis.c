/**
 * @file test_orbis.c
 * @brief The PS4 guest layer without a real lifted program: the NID table
 * and its text form, the guest address space and mmap, the libkernel
 * functions called as the miss hook calls them, a whole hand-lifted program
 * from its start through imports to _exit, the stops for an unimplemented
 * NID and an unlifted computed call, and the Jaguar CPUID mask. This binary
 * links the core, the x86-64 layer and the orbis layer only.
 */
#include "orbis_int.h"
#include "orbis_companion.h"
#include "core.h"
#include "agc_tess.h"
#include "data_sha256.h"
#include "compute.h"
#include "draw.h"
#include "pm4.h"
#include "surface_gfx10.h"
#include "videoout.h"
#include "vkdev.h"
#include "vkg_types.h"
#include "wave_report.h"
#include "runner.h"
#include <relift/atrac9.h>
#include <relift/audio.h>
#include <relift/finish.h>
#include <relift/menu.h>
#include <relift/pad_audio.h>
#include "png.h"
#include "present.h"
#include <relift/settings.h>
#include <relift/window.h>

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(__linux__)
#include <linux/stat.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#endif

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#else
#include <dirent.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

enum { CODE = 0x400000, DATA = 0x404000, SLOTS = DATA, MSG = DATA + 0x400, ARGV_PROBE = DATA + 0x500, TDATA = DATA + 0x600 };

TEST(orbis_image_lookup_uses_original_segment_bounds)
{
    const rl_orbis_image_segment main_segments[] = {
        { CODE + 0x100, 0x180, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC },
        { DATA + 0x200, 0x140, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE },
    };
    const rl_orbis_image_segment companion_segments[] = {
        { 0x800080, 0x120, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC },
        { 0x802000, 0, RL_ORBIS_PROT_READ },
        { UINT64_MAX - 3, 8, RL_ORBIS_PROT_READ },
    };
    const rl_orbis_image images[] = {
        { CODE, main_segments, 2, { CODE + 0x220, 0x10 }, { CODE + 0x230, 0x40 } },
        { 0x800000, companion_segments, 3, { 0x8000a0, 0x20 }, { 0x8000c0, 0x60 } },
    };
    const rl_orbis_program program = { .images = images, .image_count = 2 };
    const rl_orbis_program empty = {0};

    CHECK(rl_orbis_find_image(&program, CODE + 0x100) == &images[0]);
    CHECK(rl_orbis_find_image(&program, CODE + 0x27f) == &images[0]);
    CHECK(rl_orbis_find_image(&program, DATA + 0x33f) == &images[0]);
    CHECK(rl_orbis_find_image(&program, CODE + 0xff) == NULL);
    CHECK(rl_orbis_find_image(&program, CODE + 0x280) == NULL);
    CHECK(rl_orbis_find_image(&program, DATA + 0x340) == NULL);
    CHECK(rl_orbis_find_image(&program, 0x800000) == NULL);
    const rl_orbis_image *companion = rl_orbis_find_image(&program, 0x800080);
    CHECK(companion == &images[1]);
    CHECK_EQ(companion->eh_frame_hdr.addr, 0x8000a0);
    CHECK_EQ(companion->eh_frame_hdr.size, 0x20);
    CHECK_EQ(companion->eh_frame.addr, 0x8000c0);
    CHECK_EQ(companion->eh_frame.size, 0x60);
    CHECK(rl_orbis_find_image(&program, 0x8001a0) == NULL);
    CHECK(rl_orbis_find_image(&program, 0x802000) == NULL);
    CHECK(rl_orbis_find_image(&program, UINT64_MAX - 4) == NULL);
    CHECK(rl_orbis_find_image(&program, UINT64_MAX) == &images[1]);
    CHECK(rl_orbis_find_image(&program, 0) == NULL);
    CHECK(rl_orbis_find_image(&empty, CODE + 0x100) == NULL);
    CHECK(rl_orbis_find_image(NULL, CODE + 0x100) == NULL);
    CHECK(rl_orbis_staged_image(CODE + 0x100) == NULL);
}

#if defined(__linux__) && defined(__x86_64__) && defined(RL_NATIVE_EXEC)
TEST(orbis_native_identity_collision_uses_the_lifted_window)
{
    const uint64_t page = RL_ORBIS_PAGE;
    rl_guest_desc guest = { .name = "occupied", .page_size = page, .address_bits = 40, .tick_hz = 1 };
    rl_vm occupied;
    CHECK_EQ(rl_core_init(&guest, rl_x64_cpu()), 0);
    CHECK_EQ(rl_vm_init_identity(&occupied, 1ull << 36, 1ull << 37, page), 0);
    CHECK_EQ(rl_vm_set(&occupied, 1ull << 36, page, RL_VM_RW, 1, RL_VM_FRESH), 0);
    volatile uint64_t *value = (volatile uint64_t *)(uintptr_t)(1ull << 36);
    *value = 123;
    CHECK_EQ(rl_orbis_init_space(NULL, true), 0);
    CHECK(!rl_orbis_vm()->native_exec && rl_orbis_mem());
    CHECK_EQ(*value, 123);
    rl_vm_destroy(&occupied);
}

TEST(orbis_native_identity_shares_image_stack_heap_and_direct_views)
{
    const uint64_t page = RL_ORBIS_PAGE;
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_init_space(NULL, true), 0);
    rl_vm *vm = rl_orbis_vm();
    CHECK(vm->native_exec);
    CHECK_EQ(vm->host_page, page);
    CHECK_EQ(rl_orbis_map_fixed(CODE, page, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC), 0);
    uint32_t writable, anonymous;
    CHECK_EQ(rl_vm_exec_audit(vm, &writable, &anonymous), 0);
    CHECK_EQ(writable, 0);
    CHECK_EQ(anonymous, 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, page, rw), 0);
    uint64_t stack = rl_orbis_stack_alloc(page), heap = rl_orbis_kernel_alloc(page);
    CHECK(stack && heap);
    CHECK_EQ(rl_vm_query(vm, stack - page).perm, RL_VM_NONE);
    *(volatile uint64_t *)(uintptr_t)DATA = 123;
    *(volatile uint64_t *)(uintptr_t)stack = rl_orbis_ld64(DATA) + 1;
    *(volatile uint64_t *)(uintptr_t)heap = rl_orbis_ld64(stack) + 1;
    CHECK_EQ(rl_orbis_ld64(heap), 125);
    CHECK_EQ(rl_orbis_direct_allocate(0, page, page, page, RL_ORBIS_DIRECT_CACHED_SHARED, DATA), 0);
    CHECK_EQ(rl_orbis_direct_map(DATA + 8, page, rw, 0, 0, page), 0);
    CHECK_EQ(rl_orbis_direct_map(DATA + 16, page, rw, 0, 0, page), 0);
    uint64_t a = rl_orbis_ld64(DATA + 8), b = rl_orbis_ld64(DATA + 16);
    CHECK(a && b && a != b);
    *(volatile uint64_t *)(uintptr_t)a = 126;
    CHECK_EQ(rl_orbis_ld64(b), 126);
    CHECK_EQ(rl_orbis_munmap(a, page), 0);
    CHECK_EQ(rl_orbis_munmap(b, page), 0);
    CHECK_EQ(rl_orbis_direct_release(0, page), 0);
}
#endif

static uint64_t table_nid(const char *name)
{
    for (size_t i = 0; i < rl_orbis_hle_count; i++)
        if (!strcmp(rl_orbis_hle_table[i].name, name))
            return rl_orbis_hle_table[i].nid;
    return 0;
}

static const char *const g_imports[] = {
    "sceNpRegisterStateCallbackA",
    "sceNpUnregisterStateCallbackA",
    "sceNpRegisterNpReachabilityStateCallback",
    "sceNpUnregisterNpReachabilityStateCallback",
    "sceNpRegisterPremiumEventCallback",
    "sceNpUnregisterPremiumEventCallback",
    "sceRandomGetRandomNumber",
    "sceAmprAmmGiveDirectMemory",
    "sceAmprAprCommandBufferConstructor",
    "sceAmprAprCommandBufferReadFile",
    "sceAmprCommandBufferReset",
    "sceKernelAprSubmitCommandBuffer",
    "sceAmprCommandBufferConstructor", "sceAmprCommandBufferGetCurrentOffset",
    "sceAmprCommandBufferSetBuffer", "sceAmprCommandBufferWriteAddress_04_00",
    "sceNetCtlCheckCallback", "sceNetCtlGetInfo", "sceNetCtlGetState", "sceNetCtlRegisterCallback", "sceNetCtlUnregisterCallback",
    "sceNetErrnoLoc", "sceNetGetSockInfo", "sceNetInetPton", "sceNetSocketClose",
    "sceNetPoolCreate", "sceNetPoolDestroy", "sceNetRecv", "sceNetSend", "sceNetCtlGetResult",
    "sceNpGetAccountIdA", "sceNpGetState",
    "sceNpGetAccountCountryA", "sceNpCheckCallback", "sceNpGameIntentInitialize", "sceRtcGetCurrentNetworkTick",
    "sceNpEntitlementAccessGetAddcontEntitlementInfoList",
    "sceAvPlayerClose", "sceAvPlayerInitEx", "sceAvPlayerIsActive", "sceAvPlayerPostInit", "sceAvPlayerStop", "sceAvPlayerStreamCount",
    "sceNpUniversalDataSystemInitialize", "sceNpUniversalDataSystemCreateContext", "sceNpUniversalDataSystemCreateHandle",
    "sceNpTrophy2CreateContext", "sceNpTrophy2CreateHandle", "sceNpTrophy2DestroyContext", "sceNpTrophy2DestroyHandle",
    "sceNpUniversalDataSystemRegisterContext", "sceNpUniversalDataSystemCreateEvent", "sceNpUniversalDataSystemPostEvent",
    "sceNpUniversalDataSystemDestroyContext", "sceNpUniversalDataSystemDestroyEvent", "sceNpUniversalDataSystemTerminate",
    "sceAgcDcbSetIndexBuffer", "sceAgcDcbSetIndexCount", "sceAgcDcbSetNumInstances",
    "sceAgcDcbSetCxRegisterDirect", "sceAgcDcbSetUcRegisterDirect", "sceAgcCbSetShRegisterRangeDirect",
    "sceAgcDcbSetCxRegistersIndirect", "sceAgcDcbSetShRegistersIndirect", "sceAgcDcbSetUcRegistersIndirect",
    "sceAgcSetCxRegIndirectPatchSetAddress", "sceAgcSetUcRegIndirectPatchSetAddress",
    "sceAgcSetShRegIndirectPatchSetAddress", "sceAgcSetShRegIndirectPatchAddRegisters",
    "sceAgcSetCxRegIndirectPatchAddRegisters", "sceAgcSetUcRegIndirectPatchAddRegisters",
    "sceAgcAcbAcquireMem", "sceAgcAcbAcquireMemGetSize", "sceAgcDcbAcquireMem", "sceAgcDcbAcquireMemGetSize",
    "sceAgcAcbEventWrite", "sceAgcAcbEventWriteGetSize", "sceAgcDcbEventWrite",
    "sceAgcCreateShader",
    "sceAgcCreatePrimState",
    "sceAgcDcbSetIndexSize_0600",
    "sceAgcCbSetShRegistersDirect",
    "sceAgcFuseShaderHalves_0200",
    "sceAgcGetFusedShaderSize_0080",
    "sceAgcGetRegisterDefaults2",
    "sceAgcGetRegisterDefaults2Internal",
    "sceAgcCbNopGetSize",
    "sceAgcAcbJump",
    "sceAgcDcbJump",
    "sceAgcDcbCondExec",
    "sceAgcDcbRewind",
    "sceAgcDcbSetBaseIndirectArgs",
    "sceAgcDcbDrawIndexIndirect",
    "sceAgcDcbDrawIndexIndirectGetSize",
    "sceAgcDcbDmaData",
    "sceAgcDcbDmaDataGetSize",
    "sceAgcCbQueueEndOfPipeActionGetSize",
    "sceAgcAcbJumpGetSize",
    "sceAgcDcbJumpGetSize",
    "sceAgcDcbCondExecGetSize",
    "sceAgcDcbRewindGetSize",
    "sceAgcDcbSetIndexCountGetSize",
    "sceAgcDcbSetUcRegisterDirectGetSize",
    "sceAgcAcbDispatchIndirectGetSize",
    "sceAgcDcbDispatchIndirectGetSize",
    "sceAgcDcbDrawIndirectGetSize",
    "sceAgcDcbSetFlip",
    "sceAgcDcbWaitUntilSafeForRendering",
    "sceAgcDcbSetCxRegistersIndirectGetSize",
    "sceAgcDcbSetShRegistersIndirectGetSize",
    "sceAgcDcbSetUcRegistersIndirectGetSize",
    "sceAgcGetDataPacketPayloadAddress_0090",
    "sceAgcCbNop",
    "sceAgcDcbWriteData", "sceAgcDcbWriteDataGetSize",
    "sceAgcCbDispatch", "sceAgcAcbDispatchIndirect", "sceAgcDcbDispatchIndirect", "sceAgcDcbDrawIndirect", "sceAgcDcbDrawIndex", "sceAgcDcbDrawIndexAuto", "sceAgcCbReleaseMem", "sceAgcDcbStallCommandBufferParser", "sceAgcDcbStallCommandBufferParserGetSize",
    "sceAgcDriverRegisterOwner", "sceAgcDriverRegisterResource", "sceAgcDriverSetHsOffchipParam", "sceAgcDriverSetTFRing",
    "sceAgcDriverSubmitAcb", "sceAgcDriverSubmitDcb", "sceUserServiceInitialize", "sceUserServiceTerminate", "sceUserServiceGetInitialUser",
    "sceUserServiceGetLoginUserIdList", "sceUserServiceGetEvent", "sceVideoOutClose", "sceVideoOutOpen",
    "sceSystemServiceGetStatus", "sceSystemServiceReceiveEvent", "sceSystemServiceParamGetInt",
    "sceSystemServiceGetDisplaySafeAreaInfo", "sceSystemServiceGetHdrToneMapLuminance", "sceSystemServiceGetNoticeScreenSkipFlag",
    "sceSystemServiceDisableNoticeScreenSkipFlagAutoSet", "sceSystemServiceHideSplashScreen",
    "sceSystemServicePowerTick", "sceSystemServiceSetNoticeScreenSkipFlag",
    "sceAppContentAppParamGetInt", "sceAppContentInitialize",
    "scePlayGoInitialize",
    "sceAppContentTemporaryDataMount",
    "sceAppContentTemporaryDataMount2",
    "sceAppContentTemporaryDataFormat",
    "sceAppContentTemporaryDataUnmount",
    "sceAppContentTemporaryDataGetAvailableSpaceKb", "sceAppContentDownloadDataGetAvailableSpaceKb",
    "_ZN3sce4Json11InitializerC1Ev",
    "_ZN3sce4Json11Initializer10initializeEPKNS0_13InitParameterE",
    "_ZN3sce4Json11Initializer9terminateEv",
    "_ZN3sce4Json11InitializerD1Ev",
    "_ZN3sce4Json5Value3setENS0_9ValueTypeE",
    "_ZN3sce4Json5ValueC1Eb",
    "_ZN3sce4Json5ValueC1Ed",
    "_ZN3sce4Json5ValueC1El",
    "_ZN3sce4Json5ValueC1Ev",
    "_ZN3sce4Json5ValueD1Ev",
    "_ZN3sce4Json5ValueaSERKS1_",
    "_ZNK3sce4Json5Value10getBooleanEv",
    "_ZNK3sce4Json5Value10getIntegerEv",
    "_ZNK3sce4Json5Value7getRealEv",
    "_ZNK3sce4Json5Value7getTypeEv",
    "_ZN3sce4Json12MemAllocatorC2Ev",
    "_ZN3sce4Json12MemAllocatorD2Ev",
    "sceSaveDataDirNameSearch",
    "sceSaveDataInitialize3",
    "sceSaveDataGetEventResult", "sceSaveDataGetSaveDataMemory2", "sceSaveDataSetSaveDataMemory2", "sceSaveDataSetupSaveDataMemory2",
    "sceSaveDataSyncSaveDataMemory", "sceSaveDataTerminate",
    "sceUserServiceGetAccessibilityChatTranscription", "sceUserServiceGetAccessibilityPressAndHoldDelay",
    "sceUserServiceGetAccessibilityTriggerEffect", "sceUserServiceGetAccessibilityVibration",
    "sceUserServiceGetAccessibilityZoomEnabled", "sceUserServiceGetAccessibilityZoomFollowFocus",
    "sceUserServiceGetAgeLevel", "sceUserServiceGetGamePresets", "sceUserServiceGetUserName",
    "sceRtcFormatRFC3339", "sceRtcGetCurrentClock", "sceRtcGetCurrentClockLocalTime",
    "sceRtcGetCurrentTick", "sceRtcGetTick", "sceRtcGetTime_t",
    "sceRtcSetTick", "sceRtcSetTime_t",
    "scePadIsRemoteController",
    "scePadInit", "scePadOpen", "scePadClose", "scePadReadState",
    "sceShareInitialize", "sceShareRegisterContentEventCallback", "sceShareTerminate", "sceShareUnregisterContentEventCallback",
    "sceSigninDialogInitialize", "sceSigninDialogTerminate", "sceSigninDialogUpdateStatus",
    "sceWebBrowserDialogInitialize", "sceWebBrowserDialogOpen",
    "sceErrorDialogClose", "sceErrorDialogGetStatus", "sceErrorDialogInitialize", "sceErrorDialogOpen",
    "sceErrorDialogTerminate", "sceErrorDialogUpdateStatus",
    "sceContentSearchInit",
    "sceCommonDialogInitialize", "sceImeDialogGetStatus", "sceImeDialogTerm", "sceImeDialogGetResult", "sceImeDialogInit",
    "sceImeKeyboardOpen", "sceImeKeyboardClose", "sceImeUpdate",
    "sceGnmSubmitCommandBuffers", "sceVideoOutRegisterBuffers",
    "sceVideoOutGetFlipStatus", "sceVideoOutGetOutputStatus", "sceVideoOutRegisterBuffers2", "sceVideoOutSetBufferAttribute2",
    "sceVideoOutSetFlipMaster", "sceVideoOutSetFlipRate", "sceVideoOutSubmitChangeBufferAttribute2",
    "sceVideoOutSubmitFlip", "sceVideoOutWaitVblank",
    "scePadGetControllerInformation",
    "sceVideoOutAddFlipEvent", "sceVideoOutDeleteFlipEvent", "sceVideoOutGetEventCount", "sceVideoOutGetEventData", "sceVideoOutGetEventId",
    "sceKernelAprResolveFilepathsWithPrefixToIdsAndFileSizes",
    "sceKernelOpen", "sceKernelClose", "sceKernelStat", "sceKernelFstat", "sceKernelRead", "sceKernelGetdents", "sceKernelPread",
    "sceKernelUnlink", "sceKernelRename", "sceKernelUtimes", "sceKernelMkdir",
    "sceKernelRmdir", "rmdir", "unlink",
    "stat",
    "_open", "_read", "_close", "_nanosleep", "_sigprocmask",
    "__tls_get_addr",
    "_sceKernelSetThreadDtors",
    "sceLibcHeapGetTraceInfo",
    "sceKernelGetModuleInfoFromAddr",
    "memcpy", "memset", "strcmp", "strlen", "printf", "snprintf",
    "sceLibcMspaceCreate", "sceLibcMspaceDestroy", "sceLibcMspaceMalloc", "sceLibcMspaceFree", "sceLibcMspaceRealloc",
    "strncat", "strncmp", "strncpy", "strstr",
    "__cxa_atexit", "__cxa_finalize",
    "sceSslInit", "sceSslTerm", "sceHttp2Init", "sceHttp2Term",
    "sceHttpUriEscape",
    "sceNpWebApi2Initialize",
    "sceNpWebApi2Terminate",
    "sceNpWebApi2CreateUserContext",
    "sceNpWebApi2DeleteUserContext",
    "sceNpWebApi2PushEventCreateHandle",
    "sceNpWebApi2PushEventDeleteHandle",
    "sceNpWebApi2PushEventCreateFilter",
    "sceNpWebApi2PushEventDeleteFilter",
    "sceNpWebApi2PushEventRegisterCallback",
    "sceNpWebApi2PushEventUnregisterCallback",
    "sceNpWebApi2CreateRequest",
    "sceNpWebApi2AbortRequest",
    "sceNpWebApi2DeleteRequest",
    "sceSysmoduleIsLoaded", "sceSysmoduleLoadModule", "sceSysmoduleUnloadModule",
    "scePadSetVibration", "scePadSetLightBar", "scePadResetLightBar", "scePadSetTriggerEffect", "scePadGetTriggerEffectState",
    "getargc", "getargv", "clock_gettime", "clock_getres", "sceKernelClockGetres", "gettimeofday", "sceKernelGetProcParam",
    "sceKernelHasTrinityMode", "sceKernelIsTrinityMode", "sceAgcGetIsTrinityMode",
    "sceKernelUsleep", "sysconf", "open", "__error", "mmap", "sigprocmask", "fstat", "close", "_writev", "_write", "_ioctl", "nanosleep",
    "lseek", "sigaction", "signal", "_exit", "pthread_cond_broadcast", "pthread_rwlock_wrlock", "pthread_cond_destroy", "pthread_rwlock_rdlock",
    "pthread_setspecific", "pthread_equal", "pthread_mutex_unlock", "pthread_cond_timedwait", "poll", "pthread_rwlock_unlock",
    "pthread_detach", "pthread_mutexattr_init", "pthread_mutex_lock", "munmap", "pthread_mutex_destroy", "pthread_mutex_trylock",
    "sched_yield", "pthread_join", "pthread_getspecific", "pthread_mutexattr_destroy", "pthread_self", "pthread_mutexattr_settype",
    "pthread_getschedparam", "pthread_setschedparam",
    "pthread_key_create", "pthread_mutex_init", "madvise", "pthread_once", "pthread_cond_wait", "raise", "pthread_cond_signal",
    "scePthreadAttrDestroy", "scePthreadAttrGetschedparam", "scePthreadAttrInit", "scePthreadAttrSetinheritsched",
    "scePthreadAttrSetschedparam", "scePthreadAttrSetstacksize", "scePthreadCondBroadcast", "scePthreadCondDestroy",
    "scePthreadCondInit", "scePthreadCondSignal", "scePthreadCondTimedwait", "scePthreadCondWait",
    "scePthreadCreate", "scePthreadDetach", "scePthreadGetname", "scePthreadGetthreadid", "scePthreadJoin", "__stack_chk_fail",
    "scePthreadGetspecific", "scePthreadKeyCreate", "scePthreadKeyDelete", "scePthreadSetspecific",
    "scePthreadMutexDestroy", "scePthreadMutexInit", "scePthreadMutexLock", "scePthreadMutexTrylock",
    "scePthreadMutexUnlock", "scePthreadMutexattrDestroy", "scePthreadMutexattrInit", "scePthreadMutexattrSettype",
    "scePthreadRwlockRdlock", "scePthreadRwlockUnlock", "scePthreadRwlockWrlock", "scePthreadSelf",
    "scePthreadRwlockInit", "scePthreadRwlockDestroy", "scePthreadRwlockTryrdlock", "scePthreadRwlockTrywrlock",
    "scePthreadMutexTimedlock", "scePthreadRwlockTimedrdlock", "scePthreadRwlockTimedwrlock",
    "scePthreadYield", "scePthreadOnce", "scePthreadExit", "scePthreadAttrSetguardsize",
    "sceAudioOut2ContextPush",
    "sceAudioOut2SpeakerArrayCreate",
    "sceAudioOut2GetSpeakerArrayMemorySize",
    "sceAjmBatchCancel",
    "sceAjmBatchJobControlBufferRa",
    "sceAjmBatchJobRunBufferRa",
    "sceAjmBatchStartBuffer",
    "sceAjmBatchInitialize",
    "sceAjmBatchJobClearContext",
    "sceAjmBatchJobControl",
    "sceAjmBatchJobDecode",
    "sceAjmBatchJobDecodeSingle",
    "sceAjmBatchJobDecodeSplit",
    "sceAjmBatchJobGetResampleInfo",
    "sceAjmBatchJobGetStatistics",
    "sceAjmBatchJobInitialize",
    "sceAjmBatchJobInlineBuffer",
    "sceAjmBatchJobRun",
    "sceAjmBatchJobRunSplit",
    "sceAjmBatchJobRunSplitBufferRa",
    "sceAjmBatchJobSetGaplessDecode",
    "sceAjmBatchJobSetResampleParameters",
    "sceAjmBatchJobSetResampleParametersEx",
    "sceAjmBatchStart",
    "sceAjmBatchWait",
    "sceAjmFinalize",
    "sceAjmInitialize",
    "sceAjmInstanceCreate",
    "sceAjmInstanceDestroy",
    "sceAjmModuleRegister",
    "sceAjmModuleUnregister",
    "sceAudioOut2Initialize",
    "sceAudioOut2ContextCreate",
    "sceAudioOut2ContextQueryMemory",
    "sceAudioOut2ContextResetParam",
    "sceAudioOutGetLastOutputTime",
    "sceAudioOutInit", "sceAudioOutOpen", "sceAudioOutOutput", "sceAudioOutOutputs", "sceAudioOutClose", "sceAudioOutSetVolume",
    "sceAudioOutSetMixLevelPadSpk",
    "sceCoredumpRegisterCoredumpHandler",
    "sceKernelCreateEqueue", "sceKernelCreateEventFlag", "sceKernelCreateSema",
    "sceKernelDeleteEqueue", "sceKernelDeleteEventFlag", "sceKernelDeleteSema",
    "sceKernelPollEventFlag", "sceKernelPollSema", "sceKernelSetEventFlag",
    "sceKernelSignalSema", "sceKernelWaitEqueue", "sceKernelWaitEventFlag",
    "sceKernelWaitSema",
    "sceKernelMapFlexibleMemory", "sceKernelMapNamedFlexibleMemory", "sceKernelMprotect", "sceKernelMtypeprotect",
    "sceKernelAllocateDirectMemory", "sceKernelAllocateMainDirectMemory", "sceKernelGetDirectMemorySize",
    "sceKernelMapDirectMemory", "sceKernelMapDirectMemory2", "sceKernelReleaseDirectMemory",
    "sceKernelMunmap", "sceKernelQueryMemoryProtection", "sceKernelVirtualQuery",
    "sceKernelReserveVirtualRange",
    "scePthreadAttrGet", "scePthreadAttrGetstackaddr", "scePthreadAttrGetdetachstate",
    "scePthreadAttrGetstacksize", "scePthreadAttrSetdetachstate", "scePthreadEqual",
    "scePthreadAttrGetaffinity", "scePthreadAttrGetinheritsched", "scePthreadAttrGetschedpolicy",
    "scePthreadAttrSetaffinity", "scePthreadAttrSetschedpolicy", "scePthreadGetaffinity",
    "scePthreadGetprio", "scePthreadSetaffinity", "scePthreadSetprio",
    "sceKernelClockGettime", "sceKernelGetProcessTime", "sceKernelGetProcessTimeCounter",
    "sceKernelGetProcessTimeCounterFrequency", "sceKernelGetTscFrequency", "sceKernelGettimeofday",
    "sceKernelNanosleep", "sceKernelReadTsc",
    "sceKernelLseek", "sceKernelWrite", "sceKernelPwrite", "sceKernelChmod", "sceKernelTruncate",
    "sceVoiceConnectIPortToOPort", "sceVoiceCreatePort", "sceVoiceDeletePort",
    "sceVoiceDisconnectIPortFromOPort", "sceVoiceEnd", "sceVoiceGetBitRate", "sceVoiceGetPortInfo",
    "sceVoiceInit", "sceVoiceInitHQ", "sceVoiceReadFromOPort", "sceVoiceSetThreadsParams",
    "sceVoiceStart", "sceVoiceStop", "sceVoiceWriteToIPort",
};

TEST(orbis_nid_text_matches_the_published_names)
{
    char text[12];
    rl_orbis_nid_text(table_nid("sceKernelUsleep"), text);
    CHECK(!strcmp(text, "1jfXLRVzisc"));
    uint64_t back = 0;
    CHECK(rl_orbis_nid_parse("1jfXLRVzisc", &back));
    CHECK_EQ(back, table_nid("sceKernelUsleep"));
    CHECK(!rl_orbis_nid_parse("1jfXLRVzisd", &back));
    CHECK(!rl_orbis_nid_parse("short", &back));
    CHECK(!rl_orbis_nid_parse("1jfXLRVzis!", &back));
}

TEST(orbis_nid_lookup_reaches_both_ends_of_the_import_inventory)
{
    size_t count = sizeof g_imports / sizeof g_imports[0];
    CHECK_EQ(rl_orbis_hle_count, count);
    const rl_orbis_hle *first = rl_orbis_hle_table, *last = first + count - 1;
    CHECK(rl_orbis_hle_find(first->nid) == first);
    CHECK(rl_orbis_hle_find(last->nid) == last);
}

TEST(orbis_random_number_checks_the_full_range_and_fills_only_requested_bytes)
{
    const rl_orbis_hle *h = rl_orbis_hle_find(UINT64_C(0x3c8ee32198f8a5c1));
    CHECK(h && h->profiles == RL_ORBIS_HLE_BOTH && h->library && !strcmp(h->library, "libSceRandom"));
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    uint64_t dst = DATA + RL_ORBIS_PAGE - 64;
    uint8_t first[64], second[64];
    rl_st64(rl_orbis_mem(), dst - 8, 73);
    rl_orbis_call k = { .a = { dst, 64 } };
    CHECK_EQ(h->fn(&k), 0);
    CHECK(rl_orbis_read(dst, first, sizeof first));
    CHECK_EQ(h->fn(&k), 0);
    CHECK(rl_orbis_read(dst, second, sizeof second));
    CHECK(memcmp(first, second, sizeof first));
    CHECK_EQ(rl_orbis_ld64(dst - 8), 73);
    k.a[1] = 65;
    CHECK_EQ(h->fn(&k), UINT32_C(0x817c0016));
    k.a[1] = UINT64_MAX;
    CHECK_EQ(h->fn(&k), UINT32_C(0x817c0016));
    k.a[1] = 0;
    CHECK_EQ(h->fn(&k), 0);
    k.a[0] = 0;
    CHECK_EQ(h->fn(&k), 0);
    k.a[1] = 1;
    CHECK_EQ(h->fn(&k), UINT32_C(0x817c0016));
    CHECK(rl_orbis_read(dst, first, sizeof first));
    CHECK(!memcmp(first, second, sizeof first));
}

TEST(orbis_the_nid_table_holds_the_imports_sorted)
{
    CHECK_EQ(rl_orbis_hle_count, sizeof g_imports / sizeof g_imports[0]);
    for (size_t i = 0; i < rl_orbis_hle_count; i++) {
        CHECK(rl_orbis_hle_table[i].fn != NULL);
        if (i)
            CHECK(rl_orbis_hle_table[i - 1].nid < rl_orbis_hle_table[i].nid);
        CHECK(rl_orbis_hle_find(rl_orbis_hle_table[i].nid) == &rl_orbis_hle_table[i]);
    }
    for (size_t i = 0; i < sizeof g_imports / sizeof g_imports[0]; i++)
        CHECK(table_nid(g_imports[i]) != 0);
    CHECK(rl_orbis_hle_find(0x1122334455667788ull) == NULL);
}

static const rl_orbis_hle *ampr_import(const char *text)
{
    uint64_t nid = 0;
    if (!rl_orbis_nid_parse(text, &nid))
        return NULL;
    const rl_orbis_hle *h = rl_orbis_hle_find(nid);
    return h && h->profiles == RL_ORBIS_HLE_PS5 && h->library && !strcmp(h->library, "libSceAmpr") ? h : NULL;
}

TEST(orbis_ps5_ampr_constructs_exactly_24_guest_bytes)
{
    const rl_orbis_hle *ctor = ampr_import("8aI7R7WaOlc");
    CHECK(ctor != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    uint8_t bytes[32];
    memset(bytes, 0xa5, sizeof bytes);
    CHECK(rl_orbis_write(DATA, bytes, sizeof bytes));
    rl_ctx c = {0};
    c.r[RL_X64_RAX] = UINT64_C(0xa5a512345678abcd);
    rl_orbis_call k = { .c = &c, .a = { DATA + 4 } };
    CHECK_EQ(ctor->fn(&k), c.r[RL_X64_RAX]);
    CHECK(rl_orbis_read(DATA, bytes, sizeof bytes));
    for (size_t i = 0; i < sizeof bytes; i++)
        CHECK_EQ(bytes[i], i >= 4 && i < 28 ? 0 : 0xa5);
}

TEST(orbis_ps5_apr_constructs_only_the_two_extension_slots)
{
    const rl_orbis_hle *ctor = ampr_import("a8uLzYY--tM");
    CHECK(ctor != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint64_t object = DATA + 8;
    uint8_t original[56], after[56];
    memset(original, 0xa5, sizeof original);
    CHECK(rl_orbis_write(DATA, original, sizeof original));
    rl_ctx c = {0};
    c.r[RL_X64_RAX] = UINT64_C(0xa5a512345678abcd);
    rl_orbis_call k = { .c = &c, .a = { object, object + 0x18, object + 0x20, 0, DATA + 0x100, 1 } };
    ctor->fn(&k);
    memset(original + 8 + 0x18, 0, 16);
    CHECK(rl_orbis_read(DATA, after, sizeof after));
    CHECK(!memcmp(original, after, sizeof after));
}

TEST(orbis_ps5_ampr_set_buffer_records_capacity_and_pointer)
{
    const rl_orbis_hle *set = ampr_import("N-FSPA4S3nI");
    CHECK(set != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint64_t buffer = DATA + 0x100;
    uint32_t obj[7] = {0, 0, 0, 0, 0, 0, 0xa5a5a5a5};
    CHECK(rl_orbis_write(DATA, obj, sizeof obj));
    rl_orbis_call k = { .a = { DATA, buffer, 32, UINT64_C(0x123456789abcdef0), UINT64_MAX, UINT64_C(0xa5a5a5a5a5a5a5a5) } };
    CHECK_EQ(set->fn(&k), 0);
    CHECK_EQ((uint32_t)rl_orbis_ld64(DATA + 12), 32);
    CHECK_EQ(rl_orbis_ld64(DATA + 16), buffer);
    CHECK_EQ((uint32_t)rl_orbis_ld64(DATA + 24), 0xa5a5a5a5u);
    CHECK(rl_orbis_write(DATA, obj, sizeof obj));
    k.a[2] = 0x401;
    CHECK_EQ(set->fn(&k), 0x80020016u);
    CHECK_EQ(rl_orbis_ld64(DATA + 12), 0);
    k.a[1] = DATA + 0x400;
    k.a[0] = DATA + RL_ORBIS_PAGE - 24;
    k.a[2] = 0x1000;
    CHECK_EQ(set->fn(&k), 0);
    k.a[1] += 0x1000;
    k.a[2] = 0x10;
    CHECK_EQ(set->fn(&k), 0x80020010u);
    CHECK_EQ((uint32_t)rl_orbis_ld64(k.a[0] + 12), 0x1000);
    CHECK_EQ(rl_orbis_ld64(k.a[0] + 16), DATA + 0x400);
}

TEST(orbis_ps5_ampr_get_offset_reads_used_bytes)
{
    const rl_orbis_hle *get = ampr_import("GnxKOHEawhk");
    CHECK(get != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint32_t obj[] = {0, 20, 2, 32};
    CHECK(rl_orbis_write(DATA, obj, sizeof obj));
    rl_orbis_call k = { .a = { DATA } };
    CHECK_EQ(get->fn(&k), 20);
}

TEST(orbis_ps5_ampr_reset_after_two_wide_writes_preserves_the_binding)
{
    const rl_orbis_hle *write = ampr_import("j0+3uJMxYJY");
    const rl_orbis_hle *reset = rl_orbis_hle_find(table_nid("sceAmprCommandBufferReset"));
    CHECK(write && reset);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint32_t buf = DATA + 0x100, slot = DATA + 0x1100;
    const uint32_t obj[] = {0, 0, 0, 0x1000, buf, 0, 0xa5a5a5a5};
    CHECK(rl_orbis_write(DATA, obj, sizeof obj));
    rl_orbis_call k = { .a = { DATA, slot, 0x12345678 } };
    CHECK_EQ(write->fn(&k), 0);
    CHECK_EQ(write->fn(&k), 0);
    CHECK_EQ(rl_orbis_ld64(DATA + 4), UINT64_C(0x200000018));
    uint32_t before[6], after[6], actual[7];
    CHECK(rl_orbis_read(buf, before, sizeof before));
    rl_orbis_call r = { .a = { DATA } };
    CHECK_EQ(reset->fn(&r), 0);
    CHECK(rl_orbis_read(DATA, actual, sizeof actual));
    CHECK_EQ(memcmp(actual, obj, sizeof obj), 0);
    CHECK(rl_orbis_read(buf, after, sizeof after));
    CHECK_EQ(memcmp(before, after, sizeof before), 0);
    k.a[2] = 0x87654321;
    CHECK_EQ(write->fn(&k), 0);
    CHECK_EQ(rl_orbis_ld64(DATA + 4), UINT64_C(0x10000000c));
    CHECK(rl_orbis_read(buf, after, sizeof after));
    CHECK(memcmp(before, after, 12) != 0);
    CHECK_EQ(memcmp(before + 3, after + 3, 12), 0);
}

TEST(orbis_ps5_ampr_write_address_encodes_the_full_mapped_target)
{
    const rl_orbis_hle *write = ampr_import("j0+3uJMxYJY");
    CHECK(write != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    const uint64_t high = (UINT64_C(1) << 36) | DATA;
    CHECK_EQ(rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(rl_orbis_map_fixed(high, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint32_t buf = DATA + 0x100, slot = DATA + 0x378;
    const uint32_t obj[] = {0, 0, 0, 40, buf, 0};
    CHECK(rl_orbis_write(DATA, obj, sizeof obj));
    const uint64_t other = high + 0x378;
    rl_st64(rl_orbis_mem(), slot, 11);
    rl_st64(rl_orbis_mem(), other, 22);
    rl_orbis_call k = { .a = { DATA, other, 2 } };
    CHECK_EQ(write->fn(&k), 0);
    k.a[2] = 0x81234565;
    CHECK_EQ(write->fn(&k), 0);
    k.a[1] = slot;
    CHECK_EQ(write->fn(&k), 0);
    k.a[2] = 2;
    CHECK_EQ(write->fn(&k), 0);
    const uint32_t expected[] = {0x00102105, slot, 0x00105205, slot, 0x2048d159,
                                 0x5205, slot, 0x2048d159, 0x2105, slot};
    uint32_t actual[10];
    CHECK(rl_orbis_read(buf, actual, sizeof actual));
    CHECK_EQ(memcmp(actual, expected, sizeof expected), 0);
    CHECK_EQ((uint32_t)rl_orbis_ld64(DATA + 4), sizeof expected);
    CHECK_EQ((uint32_t)rl_orbis_ld64(DATA + 8), 4);
    CHECK_EQ(rl_orbis_ld64(slot), 11);
    CHECK_EQ(rl_orbis_ld64(other), 22);
}

TEST(orbis_ps5_ampr_write_address_appends_without_executing)
{
    const rl_orbis_hle *write = ampr_import("j0+3uJMxYJY");
    CHECK(write != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint32_t buf = DATA + 0x100, slot = DATA + 0x200;
    const uint32_t obj[] = {0, 0, 0, 24, buf, 0};
    CHECK(rl_orbis_write(DATA, obj, sizeof obj));
    uint32_t actual[7];
    memset(actual, 0xa5, sizeof actual);
    CHECK(rl_orbis_write(buf, actual, sizeof actual));
    const uint64_t canary = UINT64_C(0x1234567887654321);
    CHECK(rl_orbis_write(slot, &canary, sizeof canary));
    rl_orbis_call k = { .a = { DATA, slot + 4, 0x81234565 } };
    CHECK_EQ(write->fn(&k), 0x80020016u);
    k.a[1] = slot;
    CHECK_EQ((uint32_t)rl_orbis_ld64(DATA + 4), 0);
    CHECK_EQ((uint32_t)rl_orbis_ld64(buf), 0xa5a5a5a5u);
    CHECK_EQ(write->fn(&k), 0);
    CHECK_EQ(rl_orbis_map_fixed(UINT64_C(0x634564000), RL_ORBIS_PAGE, RL_ORBIS_PROT_WRITE), 0);
    k.a[1] = UINT64_C(0x634567890);
    k.a[2] = 3;
    CHECK_EQ(write->fn(&k), 0);
    k.a[1] = slot;
    k.a[2] = 0x81234565;
    CHECK_EQ(write->fn(&k), 0x80020010u);
    CHECK_EQ((uint32_t)rl_orbis_ld64(DATA + 4), 20);
    CHECK_EQ((uint32_t)rl_orbis_ld64(DATA + 8), 2);
    CHECK_EQ(rl_orbis_ld64(slot), canary);
    CHECK(rl_orbis_read(buf, actual, sizeof actual));
    const uint32_t expected[] = {0x5205, slot, 0x2048d159, 0x00063105, 0x34567890, 0xa5a5a5a5, 0xa5a5a5a5};
    CHECK_EQ(memcmp(actual, expected, sizeof expected), 0);
}

TEST(orbis_user_service_reports_one_local_login)
{
    const char *const names[] = {
        "sceUserServiceInitialize", "sceUserServiceGetInitialUser", "sceUserServiceGetLoginUserIdList",
        "sceUserServiceGetEvent", "sceUserServiceTerminate"
    };
    const rl_orbis_hle *h[sizeof names / sizeof names[0]];
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        h[i] = rl_orbis_hle_find(table_nid(names[i]));
        CHECK(h[i] != NULL);
        CHECK(!strcmp(h[i]->name, names[i]));
    }
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    uint32_t words[] = { 0xaaaaaaaa, 0xaaaaaaaa, 0xaaaaaaaa, 0xaaaaaaaa, 0xaaaaaaaa };
    CHECK(rl_orbis_write(DATA, words, sizeof words));
    rl_orbis_call k = { .a = { DATA } };
    CHECK_EQ(h[1]->fn(&k), 0x80960002u);
    CHECK_EQ(h[2]->fn(&k), 0x80960002u);
    CHECK_EQ(h[3]->fn(&k), 0x80960002u);
    CHECK_EQ(h[4]->fn(&k), 0x80960002u);
    CHECK_EQ(h[0]->fn(&k), 0x80960005u);
    k.a[0] = 0;
    CHECK_EQ(h[0]->fn(&k), 0);
    CHECK_EQ(h[0]->fn(&k), 0x80960003u);
    k.a[0] = DATA;
    CHECK_EQ(h[3]->fn(&k), 0);
    CHECK(rl_orbis_read(DATA, words, sizeof words));
    CHECK_EQ(words[0], 0);
    CHECK_EQ(words[1], 1);
    CHECK_EQ(words[2], 0xaaaaaaaau);
    CHECK_EQ(words[3], 0xaaaaaaaau);
    CHECK_EQ(words[4], 0xaaaaaaaau);
    k.a[0] = 0;
    CHECK_EQ(h[0]->fn(&k), 0x80960003u);
    words[0] = 0xaaaaaaaau;
    words[1] = 0xaaaaaaaau;
    CHECK(rl_orbis_write(DATA, words, sizeof words));
    k.a[0] = DATA;
    CHECK_EQ(h[3]->fn(&k), 0x80960007u);
    CHECK(rl_orbis_read(DATA, words, sizeof words));
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++)
        CHECK_EQ(words[i], 0xaaaaaaaau);
    CHECK_EQ(h[1]->fn(&k), 0);
    CHECK(rl_orbis_read(DATA, words, sizeof words));
    CHECK_EQ(words[0], 1);
    CHECK_EQ(words[1], 0xaaaaaaaau);
    CHECK_EQ(h[2]->fn(&k), 0);
    CHECK(rl_orbis_read(DATA, words, sizeof words));
    CHECK_EQ(words[0], 1);
    CHECK_EQ(words[1], UINT32_MAX);
    CHECK_EQ(words[2], UINT32_MAX);
    CHECK_EQ(words[3], UINT32_MAX);
    CHECK_EQ(words[4], 0xaaaaaaaau);
    CHECK_EQ(h[4]->fn(&k), 0);
    CHECK_EQ(h[2]->fn(&k), 0x80960002u);
    const uint32_t priority = 0x2ff;
    CHECK(rl_orbis_write(DATA, &priority, sizeof priority));
    CHECK_EQ(h[0]->fn(&k), 0);
    CHECK_EQ(h[3]->fn(&k), 0);
    CHECK(rl_orbis_read(DATA, words, sizeof words));
    CHECK_EQ(words[0], 0);
    CHECK_EQ(words[1], 1);
    CHECK_EQ(h[3]->fn(&k), 0x80960007u);
    CHECK_EQ(h[4]->fn(&k), 0);
}

TEST(orbis_user_service_gets_the_local_profile_name)
{
    const rl_orbis_hle *name = rl_orbis_hle_find(table_nid("sceUserServiceGetUserName"));
    const rl_orbis_hle *init = rl_orbis_hle_find(table_nid("sceUserServiceInitialize"));
    CHECK(name != NULL && init != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    char out[19];
    memset(out, 0xa5, sizeof out);
    CHECK(rl_orbis_write(DATA, out, sizeof out));
    rl_orbis_call k = { 0 };
    CHECK_EQ(init->fn(&k), 0);
    k = (rl_orbis_call){ .a = { 1, DATA + 1, 17 } };
    CHECK_EQ(name->fn(&k), 0);
    CHECK(rl_orbis_read(DATA, out, sizeof out));
    CHECK_EQ((uint8_t)out[0], 0xa5u);
    CHECK_EQ((uint8_t)out[18], 0xa5u);
    const char expected[17] = "User1";
    CHECK_EQ(memcmp(out + 1, expected, sizeof expected), 0);
    k.a[0] = UINT32_MAX;
    CHECK_EQ(name->fn(&k), 0x80960009u);
    CHECK(rl_orbis_read(DATA, out, sizeof out));
    CHECK_EQ(memcmp(out + 1, expected, sizeof expected), 0);
}

static void check_accessibility_default(const char *name, uint32_t value)
{
    const rl_orbis_hle *h = rl_orbis_hle_find(table_nid(name));
    const rl_orbis_hle *init = rl_orbis_hle_find(table_nid("sceUserServiceInitialize"));
    CHECK(h != NULL && init != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint64_t guard = UINT64_C(0xa5a5a5a5a5a5a5a5);
    CHECK(rl_orbis_write(DATA, &guard, sizeof guard));
    rl_orbis_call k = { .a = { 1, DATA } };
    CHECK_EQ(h->fn(&k), 0x80960002u);
    CHECK_EQ(rl_orbis_ld64(DATA), guard);
    k = (rl_orbis_call){ 0 };
    CHECK_EQ(init->fn(&k), 0);
    k = (rl_orbis_call){ .a = { 1, DATA } };
    CHECK_EQ(h->fn(&k), 0);
    CHECK_EQ(rl_orbis_ld64(DATA), UINT64_C(0xa5a5a5a500000000) | value);
    k.a[0] = UINT32_MAX;
    CHECK_EQ(h->fn(&k), 0x80960009u);
    CHECK_EQ(rl_orbis_ld64(DATA), UINT64_C(0xa5a5a5a500000000) | value);
}

TEST(orbis_user_service_gets_local_accessibility_chat_transcription)
{
    check_accessibility_default("sceUserServiceGetAccessibilityChatTranscription", 0);
}

TEST(orbis_user_service_gets_local_accessibility_hold_delay)
{
    check_accessibility_default("sceUserServiceGetAccessibilityPressAndHoldDelay", 0);
}

TEST(orbis_user_service_gets_local_accessibility_trigger_effect)
{
    check_accessibility_default("sceUserServiceGetAccessibilityTriggerEffect", 1);
}

TEST(orbis_user_service_gets_local_accessibility_vibration)
{
    check_accessibility_default("sceUserServiceGetAccessibilityVibration", 1);
}

TEST(orbis_user_service_gets_local_accessibility_zoom_enabled)
{
    check_accessibility_default("sceUserServiceGetAccessibilityZoomEnabled", 0);
}

TEST(orbis_offline_netctl_reports_disconnected)
{
    const rl_orbis_hle *h = rl_orbis_hle_find(table_nid("sceNetCtlGetState"));
    CHECK(h != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint64_t guard = UINT64_C(0xa5a5a5a5a5a5a5a5);
    CHECK(rl_orbis_write(DATA, &guard, sizeof guard));
    rl_orbis_call k = { .a = { DATA } };
    CHECK_EQ(h->fn(&k), 0);
    CHECK_EQ(rl_orbis_ld64(DATA), UINT64_C(0xa5a5a5a500000000));
    k.a[0] = 0;
    CHECK_EQ(h->fn(&k), 0x80412107u);
}

TEST(orbis_offline_netctl_registers_eight_callback_slots)
{
    const rl_orbis_hle *h = rl_orbis_hle_find(table_nid("sceNetCtlRegisterCallback"));
    CHECK(h != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(CODE, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint64_t guard = UINT64_C(0xa5a5a5a5a5a5a5a5);
    CHECK(rl_orbis_write(DATA, &guard, sizeof guard));
    rl_orbis_call k = { .a = { 0, DATA + 32, DATA } };
    CHECK_EQ(h->fn(&k), 0x80412107u);
    CHECK_EQ(rl_orbis_ld64(DATA), guard);
    for (uint64_t i = 0; i < 8; i++) {
        k.a[0] = CODE;
        k.a[1] = i;
        CHECK_EQ(h->fn(&k), 0);
        CHECK_EQ(rl_orbis_ld64(DATA), UINT64_C(0xa5a5a5a500000000) | i);
    }
    k.a[1] = 9;
    CHECK_EQ(h->fn(&k), 0x80412103u);
    CHECK_EQ(rl_orbis_ld64(DATA), UINT64_C(0xa5a5a5a500000007));
}

TEST(orbis_offline_netctl_unregisters_only_live_slots)
{
    const rl_orbis_hle *h = rl_orbis_hle_find(table_nid("sceNetCtlUnregisterCallback"));
    const rl_orbis_hle *reg = rl_orbis_hle_find(table_nid("sceNetCtlRegisterCallback"));
    CHECK(h != NULL && reg != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(CODE, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    rl_orbis_call k = { .a = { CODE, 0, DATA } };
    CHECK_EQ(reg->fn(&k), 0);
    k.a[0] = rl_orbis_ld64(DATA);
    CHECK_EQ(h->fn(&k), 0);
    CHECK_EQ(h->fn(&k), 0x80412104u);
    k.a[0] = 8;
    CHECK_EQ(h->fn(&k), 0x80412105u);
}

TEST(orbis_offline_np_account_reports_signed_out)
{
    const rl_orbis_hle *h = rl_orbis_hle_find(table_nid("sceNpGetAccountIdA"));
    CHECK(h != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint64_t guard[] = { UINT64_MAX, UINT64_C(0xa5a5a5a5a5a5a5a5) };
    CHECK(rl_orbis_write(DATA, guard, sizeof guard));
    rl_orbis_call k = { .a = { 1, DATA } };
    CHECK_EQ(h->fn(&k), 0x80550006u);
    CHECK_EQ(rl_orbis_ld64(DATA), 0);
    CHECK_EQ(rl_orbis_ld64(DATA + 8), guard[1]);
}

TEST(orbis_system_service_status_writes_the_ps5_record)
{
    const rl_orbis_hle *h = rl_orbis_hle_find(table_nid("sceSystemServiceGetStatus"));
    CHECK(h != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    uint8_t bytes[138];
    memset(bytes, 0xa5, sizeof bytes);
    CHECK(rl_orbis_write(DATA, bytes, sizeof bytes));
    rl_orbis_call k = { .a = { DATA + 1 } };
    CHECK_EQ(h->fn(&k), 0);
    CHECK(rl_orbis_read(DATA, bytes, sizeof bytes));
    CHECK_EQ(bytes[0], 0xa5u);
    for (size_t i = 1; i <= 136; i++)
        CHECK_EQ(bytes[i], 0);
    CHECK_EQ(bytes[137], 0xa5u);
}

TEST(orbis_signin_dialog_tracks_the_idle_ps5_lifecycle)
{
    const rl_orbis_hle *init = rl_orbis_hle_find(UINT64_C(0x9a56067e6a84ddf4));
    const rl_orbis_hle *term = rl_orbis_hle_find(UINT64_C(0x2d79664ba3ef25d5));
    const rl_orbis_hle *update = rl_orbis_hle_find(UINT64_C(0x070df59624c54f70));
    CHECK(init && term && update);
    const rl_orbis_hle *calls[] = { init, term, update };
    for (unsigned i = 0; i < 3; ++i) {
        CHECK_EQ(calls[i]->profiles, RL_ORBIS_HLE_PS5);
        CHECK(calls[i]->library && !strcmp(calls[i]->library, "libSceSigninDialog"));
    }
    rl_orbis_call k = { 0 };
    CHECK_EQ(term->fn(&k), UINT32_C(0x81350001));
    CHECK_EQ(update->fn(&k), 0);
    CHECK_EQ(init->fn(&k), 0);
    CHECK_EQ(init->fn(&k), UINT32_C(0x81350002));
    CHECK_EQ(update->fn(&k), 1);
    CHECK_EQ(term->fn(&k), 0);
    CHECK_EQ(update->fn(&k), 0);
    CHECK_EQ(init->fn(&k), 0);
    CHECK_EQ(update->fn(&k), 1);
    CHECK_EQ(term->fn(&k), 0);
}

TEST(orbis_dialog_calls_distinguish_initialized_and_idle_state)
{
    const rl_orbis_hle *common = rl_orbis_hle_find(table_nid("sceCommonDialogInitialize"));
    const rl_orbis_hle *status = rl_orbis_hle_find(table_nid("sceImeDialogGetStatus"));
    const rl_orbis_hle *term = rl_orbis_hle_find(table_nid("sceImeDialogTerm"));
    const rl_orbis_hle *result = rl_orbis_hle_find(table_nid("sceImeDialogGetResult"));
    const rl_orbis_hle *init = rl_orbis_hle_find(table_nid("sceImeDialogInit"));
    CHECK(common && status && term && result && init);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    rl_orbis_call k = { 0 };
    CHECK_EQ(common->fn(&k), 0);
    CHECK_EQ(common->fn(&k), 0x80b80002u);
    CHECK_EQ(status->fn(&k), 0);
    CHECK_EQ(term->fn(&k), 0x80bc0107u);
    CHECK_EQ(init->fn(&k), 0x80bc0031u);
    CHECK_EQ(result->fn(&k), 0x80bc0031u);
    uint8_t bytes[16] = { 0x5a };
    CHECK(rl_orbis_write(DATA, bytes, sizeof bytes));
    k.a[0] = DATA;
    CHECK_EQ(result->fn(&k), 0x80bc0107u);
    CHECK(rl_orbis_read(DATA, bytes, sizeof bytes));
    CHECK_EQ(bytes[0], 0x5au);
    bytes[15] = 1;
    CHECK(rl_orbis_write(DATA, bytes, sizeof bytes));
    CHECK_EQ(result->fn(&k), 0x80bc0032u);
}

TEST(orbis_system_service_empty_queue_preserves_the_output)
{
    const rl_orbis_hle *h = rl_orbis_hle_find(table_nid("sceSystemServiceReceiveEvent"));
    CHECK(h != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint64_t guard = UINT64_C(0xa5a5a5a5a5a5a5a5);
    CHECK(rl_orbis_write(DATA, &guard, sizeof guard));
    rl_orbis_call k = { .a = { DATA } };
    CHECK_EQ(h->fn(&k), 0x80a10004u);
    CHECK_EQ(rl_orbis_ld64(DATA), guard);
    k.a[0] = 0;
    CHECK_EQ(h->fn(&k), 0x80a10004u);
}

TEST(orbis_rtc_date_to_ticks)
{
    const rl_orbis_hle *h = rl_orbis_hle_find(table_nid("sceRtcGetTick"));
    CHECK(h != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    uint8_t dt[] = { 0xea, 7, 10, 0, 12, 0, 12, 0, 34, 0, 56, 0, 0x14, 0x0a, 0x0c, 0 };
    CHECK(rl_orbis_write(DATA, dt, sizeof dt));
    rl_orbis_call k = { .a = { DATA, DATA + 32 } };
    CHECK_EQ(h->fn(&k), 0);
    CHECK_EQ(rl_orbis_ld64(DATA + 32), UINT64_C(0xe31da2ec20a614));
    dt[2] = 13;
    CHECK(rl_orbis_write(DATA, dt, sizeof dt));
    CHECK_EQ(h->fn(&k), 0x80b50009u);
    CHECK_EQ(rl_orbis_ld64(DATA + 32), UINT64_C(0xe31da2ec20a614));
    k.a[0] = 0;
    CHECK_EQ(h->fn(&k), 0x80b50002u);
}

TEST(orbis_rtc_ticks_to_date)
{
    const rl_orbis_hle *h = rl_orbis_hle_find(table_nid("sceRtcSetTick"));
    CHECK(h != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    uint8_t dt[18];
    memset(dt, 0xa5, sizeof dt);
    CHECK(rl_orbis_write(DATA, dt, sizeof dt));
    const uint64_t tick = UINT64_C(0xe31da2ec20a614);
    CHECK(rl_orbis_write(DATA + 32, &tick, sizeof tick));
    rl_orbis_call k = { .a = { DATA + 1, DATA + 32 } };
    CHECK_EQ(h->fn(&k), 0);
    CHECK(rl_orbis_read(DATA, dt, sizeof dt));
    const uint8_t expected[] = { 0xa5, 0xea, 7, 10, 0, 12, 0, 12, 0, 34, 0, 56, 0, 0x14, 0x0a, 0x0c, 0, 0xa5 };
    CHECK_EQ(memcmp(dt, expected, sizeof dt), 0);
    k.a[1] = 0;
    CHECK_EQ(h->fn(&k), 0x80b50002u);
}

TEST(orbis_rtc_current_clock_uses_the_explicit_offset)
{
    const rl_orbis_hle *h = rl_orbis_hle_find(table_nid("sceRtcGetCurrentClock"));
    const rl_orbis_hle *convert = rl_orbis_hle_find(table_nid("sceRtcGetTick"));
    CHECK(h != NULL && convert != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint64_t epoch = UINT64_C(62135596800000000);
    struct timespec before, after;
    rl_orbis_call k = { .a = { DATA, 60 } };
    CHECK_EQ(timespec_get(&before, TIME_UTC), TIME_UTC);
    CHECK_EQ(h->fn(&k), 0);
    CHECK_EQ(timespec_get(&after, TIME_UTC), TIME_UTC);
    k.a[1] = DATA + 32;
    CHECK_EQ(convert->fn(&k), 0);
    const uint64_t lo = epoch + ((uint64_t)before.tv_sec + 3600) * UINT64_C(1000000) + before.tv_nsec / 1000;
    const uint64_t hi = epoch + ((uint64_t)after.tv_sec + 3600) * UINT64_C(1000000) + after.tv_nsec / 1000;
    CHECK(rl_orbis_ld64(DATA + 32) >= lo && rl_orbis_ld64(DATA + 32) <= hi);
}

TEST(orbis_rtc_current_local_clock_uses_the_host_timezone)
{
    const rl_orbis_hle *h = rl_orbis_hle_find(table_nid("sceRtcGetCurrentClockLocalTime"));
    CHECK(h != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    struct timespec before, after;
    rl_orbis_call k = { .a = { DATA } };
    CHECK_EQ(timespec_get(&before, TIME_UTC), TIME_UTC);
    CHECK_EQ(h->fn(&k), 0);
    CHECK_EQ(timespec_get(&after, TIME_UTC), TIME_UTC);
    const struct tm earliest = *localtime(&before.tv_sec);
    const struct tm latest = *localtime(&after.tv_sec);
    uint16_t fields[6];
    CHECK(rl_orbis_read(DATA, fields, sizeof fields));
    const uint16_t first[] = { earliest.tm_year + 1900, earliest.tm_mon + 1,
        earliest.tm_mday, earliest.tm_hour, earliest.tm_min, earliest.tm_sec };
    const uint16_t last[] = { latest.tm_year + 1900, latest.tm_mon + 1,
        latest.tm_mday, latest.tm_hour, latest.tm_min, latest.tm_sec };
    CHECK(memcmp(fields, first, sizeof fields) == 0 || memcmp(fields, last, sizeof fields) == 0);
}

TEST(orbis_rtc_get_time_t_writes_unix_seconds)
{
    const rl_orbis_hle *h = rl_orbis_hle_find(table_nid("sceRtcGetTime_t"));
    CHECK(h != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint16_t date[] = { 1970, 1, 2, 0, 0, 1, 123, 0 };
    CHECK(rl_orbis_write(DATA, date, sizeof date));
    rl_orbis_call k = { .a = { DATA, DATA + 32 } };
    CHECK_EQ(h->fn(&k), 0);
    CHECK_EQ(rl_orbis_ld64(DATA + 32), UINT64_C(86401));
    const uint16_t pre_epoch[] = { 1969, 12, 31, 23, 59, 59, 0, 0 };
    CHECK(rl_orbis_write(DATA, pre_epoch, sizeof pre_epoch));
    CHECK_EQ(h->fn(&k), 0x80b50008u);
    CHECK_EQ(rl_orbis_ld64(DATA + 32), 0);
}

TEST(orbis_rtc_set_time_t_rejects_negative_seconds_without_writing)
{
    const rl_orbis_hle *h = rl_orbis_hle_find(table_nid("sceRtcSetTime_t"));
    CHECK(h != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint64_t sentinel[] = { UINT64_C(0xcccccccccccccccc), UINT64_C(0xcccccccccccccccc) };
    CHECK(rl_orbis_write(DATA, sentinel, sizeof sentinel));
    rl_orbis_call k = { .a = { DATA, UINT64_MAX } };
    CHECK_EQ(h->fn(&k), 0x80b50003u);
    CHECK_EQ(rl_orbis_ld64(DATA), sentinel[0]);
    CHECK_EQ(rl_orbis_ld64(DATA + 8), sentinel[1]);
}

TEST(orbis_rtc_formats_rfc3339_with_hundredths_and_offset)
{
    const rl_orbis_hle *h = rl_orbis_hle_find(table_nid("sceRtcFormatRFC3339"));
    CHECK(h != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint64_t tick = UINT64_C(0xe31da2ec20a614);
    CHECK(rl_orbis_write(DATA + 64, &tick, sizeof tick));
    rl_orbis_call k = { .a = { DATA, DATA + 64, 540 } };
    CHECK_EQ(h->fn(&k), 0);
    const char expected[] = "2026-10-12T21:34:56.78+09:00";
    char out[sizeof expected];
    CHECK(rl_orbis_read(DATA, out, sizeof out));
    CHECK_EQ(memcmp(out, expected, sizeof out), 0);
    k.a[2] = 1440;
    CHECK_EQ(h->fn(&k), 0x80b50003u);
    CHECK(rl_orbis_read(DATA, out, sizeof out));
    CHECK_EQ(memcmp(out, expected, sizeof out), 0);
}

TEST(orbis_jaguar_cpuid_hides_avx2_bmi2_adx_sha_and_xsavec)
{
    uint32_t all = 0xffffffffu;
    uint32_t ebx = rl_orbis_jaguar_cpuid(7, 0, 1, all);
    CHECK_EQ(ebx & (1u << 5), 0);
    CHECK_EQ(ebx & (1u << 8), 0);
    CHECK_EQ(ebx & (1u << 19), 0);
    CHECK_EQ(ebx & (1u << 29), 0);
    CHECK_EQ(rl_orbis_jaguar_cpuid(7, 0, 2, all), 0);
    CHECK_EQ(rl_orbis_jaguar_cpuid(7, 0, 3, all), 0);
    CHECK_EQ(rl_orbis_jaguar_cpuid(0xd, 1, 0, all) & 2u, 0);
    CHECK_EQ(rl_orbis_jaguar_cpuid(0xd, 1, 0, all) & 1u, 1);
    CHECK_EQ(rl_orbis_jaguar_cpuid(0xd, 0, 0, all), all);
    CHECK_EQ(rl_orbis_jaguar_cpuid(0, 0, 1, 0), 0x68747541u);
    CHECK_EQ(rl_orbis_jaguar_cpuid(0, 0, 3, 0), 0x69746e65u);
    CHECK_EQ(rl_orbis_jaguar_cpuid(0, 0, 2, 0), 0x444d4163u);
    CHECK_EQ(rl_orbis_jaguar_cpuid(1, 0, 0, 0), 0x00700f01u);
}

TEST(orbis_the_cpuid_hook_filters_what_lifted_code_reads)
{
    static const rl_guest_desc g = { .name = "orbis-test", .page_size = 0x4000, .address_bits = 40, .tick_hz = 1000000000 };
    CHECK_EQ(rl_core_init(&g, rl_x64_cpu()), 0);
    uint32_t edx1 = (1u << 0) | (1u << 4) | (1u << 8) | (1u << 15) | (1u << 23) | (1u << 24);
    rl_x64_set_cpuid_hook(rl_orbis_jaguar_cpuid);
    CHECK_EQ(rl_x86_cpuid(7, 0, 1, edx1, 0) & ((1u << 5) | (1u << 8) | (1u << 19) | (1u << 29)), 0);
    CHECK_EQ(rl_x86_cpuid(0xd, 1, 0, edx1, 0) & 2u, 0);
    CHECK_EQ(rl_x86_cpuid(1, 0, 0, edx1, 0), 0x00700f01u);
    CHECK_EQ(rl_x86_cpuid(0, 0, 1, edx1, 0), 0x68747541u);
    rl_x64_set_cpuid_hook(NULL);
    CHECK(rl_x86_cpuid(1, 0, 0, edx1, 0) != 0x00700f01u);
}

static uint64_t g_handler_hits, g_handler_sig, g_once_hits;
static atomic_bool g_signal_wait_entering;

static uint64_t pop64(rl_ctx *c, uint8_t *mem)
{
    uint64_t v = rl_ld64(mem, c->r[RL_X64_RSP]);
    c->r[RL_X64_RSP] += 8;
    return v;
}

static void push64(rl_ctx *c, uint8_t *mem, uint64_t v)
{
    c->r[RL_X64_RSP] -= 8;
    rl_st64(mem, c->r[RL_X64_RSP], v);
}

static uint64_t handler_fn(rl_ctx *c, uint8_t *mem)
{
    g_handler_hits++;
    g_handler_sig = c->r[RL_X64_RDI];
    return pop64(c, mem);
}

#ifndef _WIN32
enum { KSEM_RESTART_HANDLER = CODE + 0x370 };
static int64_t g_ksem_restart_destroy;
static uint64_t g_ksem_restart_fd;

static uint64_t ksem_restart_handler_fn(rl_ctx *c, uint8_t *mem)
{
    c->r[RL_X64_RAX] = 408;
    c->r[RL_X64_RDI] = g_ksem_restart_fd;
    if (rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL) != RL_OK)
        return rl_guest_fatal(c, "test", "ksem handler destroy did not return");
    g_ksem_restart_destroy = c->cf ? -(int64_t)c->r[RL_X64_RAX] : (int64_t)c->r[RL_X64_RAX];
    if (!g_ksem_restart_destroy) {
        c->r[RL_X64_RAX] = 404;
        c->r[RL_X64_RDI] = DATA + 0x140;
        c->r[RL_X64_RSI] = 1;
    } else {
        c->r[RL_X64_RAX] = 401;
        c->r[RL_X64_RDI] = g_ksem_restart_fd;
    }
    if (rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL) != RL_OK || c->cf)
        return rl_guest_fatal(c, "test", "ksem handler could not publish a permit");
    return pop64(c, mem);
}
#endif

static uint64_t signal_sender_fn(rl_ctx *c, uint8_t *mem)
{
    const uint64_t sig = c->r[RL_X64_RDI];
    const uint64_t start = rl_clock_ns();
    while (!atomic_load(&g_signal_wait_entering) && rl_clock_ns() - start < UINT64_C(1000000000))
        rl_host_yield();
    if (!atomic_load(&g_signal_wait_entering)) {
        c->r[RL_X64_RAX] = UINT64_MAX;
        return pop64(c, mem);
    }
    rl_sleep_ns(UINT64_C(15000000));
    c->r[RL_X64_RAX] = 433;
    c->r[RL_X64_RDI] = UINT64_MAX;
    c->r[RL_X64_RSI] = sig;
    if (rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL) != RL_OK || c->cf)
        c->r[RL_X64_RAX] = UINT64_MAX;
    return pop64(c, mem);
}

static uint64_t once_fn(rl_ctx *c, uint8_t *mem)
{
    g_once_hits++;
    return pop64(c, mem);
}

static uint64_t counter_fn(rl_ctx *c, uint8_t *mem)
{
    c->r[RL_X64_RAX] = c->r[RL_X64_RDI] + 100;
    return pop64(c, mem);
}

static uint64_t net_errno_probe_fn(rl_ctx *c, uint8_t *mem)
{
    const rl_orbis_hle *loc = rl_orbis_hle_find(table_nid("sceNetErrnoLoc"));
    const rl_orbis_hle *close = rl_orbis_hle_find(table_nid("sceNetSocketClose"));
    rl_orbis_call k = { .c = c, .mem = mem, .a = { 9999 } };
    const uint64_t out = c->r[RL_X64_RDI];
    if (loc && close) {
        const uint64_t address = loc->fn(&k);
        c->r[RL_X64_RAX] = close->fn(&k);
        uint32_t value;
        if (rl_orbis_read(address, &value, sizeof value)) {
            rl_st64(mem, out, address);
            rl_st64(mem, out + 8, value);
        }
    }
    return pop64(c, mem);
}

static uint64_t policy_probe_fn(rl_ctx *c, uint8_t *mem)
{
    const rl_orbis_hle *self = rl_orbis_hle_find(table_nid("scePthreadSelf"));
    const rl_orbis_hle *prio = rl_orbis_hle_find(table_nid("scePthreadGetprio"));
    const rl_orbis_hle *aff = rl_orbis_hle_find(table_nid("scePthreadGetaffinity"));
    rl_orbis_call k = { .c = c, .mem = mem };
    if (self && prio && aff) {
        k.a[0] = self->fn(&k);
        k.a[1] = c->r[RL_X64_RDI];
        uint64_t status = prio->fn(&k);
        k.a[1] += 8;
        c->r[RL_X64_RAX] = status | aff->fn(&k);
    } else {
        c->r[RL_X64_RAX] = 0xdeadbeef;
    }
    return pop64(c, mem);
}

#define CALL_SLOT(slot, ra, from)                                                       \
    do {                                                                                \
        push64(c, mem, (ra));                                                           \
        uint64_t rc_ = rl_indirect(c, rl_ld64(mem, (slot)))(c, mem);                    \
        if (RL_UNLIKELY(rc_ != (ra)))                                                   \
            return rl_x64_ret_elsewhere(c, rc_, (from));                                \
    } while (0)

enum { SLOT_WRITE = SLOTS, SLOT_ERROR = SLOTS + 8, SLOT_EXIT = SLOTS + 16, SLOT_MISSING = SLOTS + 24 };

static uint64_t start_fn(rl_ctx *c, uint8_t *mem)
{
    uint64_t block = c->r[RL_X64_RDI];
    uint64_t argc = rl_ld64(mem, block);
    uint64_t argv1 = rl_ld64(mem, block + 16);
    bool tls_ok = rl_ld64(mem, c->fs_base) == c->fs_base && rl_ld32(mem, c->fs_base - 16) == 0x04030201u;
    c->r[RL_X64_R12] = argc;
    c->r[RL_X64_R13] = argv1;
    c->r[RL_X64_R14] = tls_ok;
    c->r[RL_X64_RDI] = 1;
    c->r[RL_X64_RSI] = MSG;
    c->r[RL_X64_RDX] = 6;
    CALL_SLOT(SLOT_WRITE, CODE + 0x10, CODE);
    c->r[RL_X64_R15] = c->r[RL_X64_RAX];
    c->r[RL_X64_RDI] = 1;
    c->r[RL_X64_RSI] = c->r[RL_X64_R13];
    c->r[RL_X64_RDX] = 3;
    CALL_SLOT(SLOT_WRITE, CODE + 0x20, CODE + 0x10);
    CALL_SLOT(SLOT_ERROR, CODE + 0x30, CODE + 0x20);
    bool errno_ok = c->r[RL_X64_RAX] == c->fs_base + 0x800;
    c->r[RL_X64_RDI] = 40 + c->r[RL_X64_R12] + (c->r[RL_X64_R14] ? 10 : 0) + (errno_ok ? 100 : 0) + (c->r[RL_X64_R15] == 6 ? 1000 : 0);
    CALL_SLOT(SLOT_EXIT, CODE + 0x40, CODE + 0x30);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static uint64_t posix_time_fn(rl_ctx *c, uint8_t *mem)
{
    c->r[RL_X64_RDI] = DATA + 0x800;
    c->r[RL_X64_RSI] = 0;
    CALL_SLOT(SLOT_MISSING, CODE + 0x2e8, CODE + 0x2e0);
    uint64_t seconds = rl_ld64(mem, DATA + 0x800);
    uint64_t micros = rl_ld64(mem, DATA + 0x808);
    c->r[RL_X64_RDI] = c->r[RL_X64_RAX] == 0 && seconds != 0 && micros < 1000000 ? 46 : 92;
    CALL_SLOT(SLOT_EXIT, CODE + 0x2f0, CODE + 0x2e8);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static uint64_t coredump_register_fn(rl_ctx *c, uint8_t *mem)
{
    c->r[RL_X64_RDI] = rl_ld64(mem, DATA + 0x998);
    c->r[RL_X64_RSI] = rl_ld64(mem, DATA + 0x9a0);
    c->r[RL_X64_RDX] = UINT64_C(0x123456789abcdef0);
    CALL_SLOT(SLOT_MISSING, CODE + 0x9c8, CODE + 0x9c0);
    bool first = c->r[RL_X64_RAX] == 0;
    c->r[RL_X64_RDI] = 0;
    c->r[RL_X64_RSI] = 0;
    CALL_SLOT(SLOT_MISSING, CODE + 0x9d0, CODE + 0x9c8);
    c->r[RL_X64_RDI] = first && (uint32_t)c->r[RL_X64_RAX] == UINT32_C(0x81180002) ? 61 : 62;
    CALL_SLOT(SLOT_EXIT, CODE + 0x9d8, CODE + 0x9d0);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static uint64_t fusion_probe(rl_ctx *c, uint8_t *mem)
{
    unsigned mode = rl_ld8(mem, DATA + 0x48);
    bool size = rl_ld8(mem, DATA + 0x49) != 0;
    uint64_t a = DATA + 0x1000, b = DATA + 0x1200, out = DATA + 0x800, aux = DATA + 0xa00;
    uint64_t first[] = {
        0x1834333231, a + 208, DATA + 0x1800, 0, a + 168, a + 96, a + 144, 0,
        0x41000000120, 0xb00000000, 5, 0x500050030, 0, 0x2d5, 0x4000000000000, 0xa0000000, 0, 0x262,
        0x40c0100030900, 0x3120300021002, 0x41504, 0x433a3a0000010a, 0x740000010b, 0x30000050000014a,
        0x1d0003e000000100, 0x5624e9ee00000100, a + 264, a + 288, a + 288, a + 288, a + 288,
        0xb00000000, 0, UINT64_MAX, UINT64_MAX, 0x2ffff0000,
    };
    uint64_t second[] = {
        0x1834333231, b + 256, DATA + 0x2000, b + 224, b + 144, b + 96, 0, 0, 0xe2000000158, 0xb00000000, 0,
        0xa04070030, 0x1fe380000025b, 0x105000002d5, 0xa000000000000, 0, 0x20000029b, 0x262,
        0x5b732000000148, 0x7400000149, 0x100, 0x100, 0x312c01d10000010a, 0x6c00940000010b, 0x108, 0x109,
        0x47000df000000100, 0x8f0fcc1100000100, 0x40049000002db, 0x4170000000000286, 0x3f80000000000287,
        0xc338000002d6, b + 312, b + 336, b + 336, b + 336, b + 336, 0xb00000000, 0x200000000,
        UINT64_MAX, 0xffffffffffff0008, 0xffffffffffff, 0x80048000,
    };
    for (unsigned i = 0; i < sizeof first / 8; ++i)
        rl_st64(mem, a + 8 * i, first[i]);
    for (unsigned i = 0; i < sizeof second / 8; ++i)
        rl_st64(mem, b + 8 * i, second[i]);
    for (unsigned i = 0; i < 1024; ++i)
        rl_st8(mem, out + i, 0xcc);
    if (mode == 4)
        rl_st32(mem, a + 172, 0);
    if (mode == 5)
        rl_st8(mem, b + 92, 9);
    if (mode == 6)
        rl_st8(mem, first[2] + 0x40f, 1);
    if (mode == 7)
        rl_st64(mem, b + 32, a + 168);
    bool reverse = mode == 2 || mode == 3;
    c->r[RL_X64_RDI] = mode == 8 ? DATA + RL_ORBIS_PAGE - 8 : out;
    c->r[RL_X64_RSI] = mode == 9 ? UINT64_MAX : reverse ? b : a;
    c->r[RL_X64_RDX] = reverse ? a : b;
    c->r[RL_X64_RCX] = mode == 10 ? out : mode == 11 ? UINT64_MAX : aux;
    c->r[RL_X64_R8] = mode == 1 || mode == 3 ? 1 : mode == 12 ? 2 : 4;
    c->r[RL_X64_R9] = mode == 13;
    CALL_SLOT(SLOT_MISSING, CODE + 0x170, CODE + 0x160);
    bool ok = c->r[RL_X64_RAX] == (reverse ? 0x8a6c0008u : 0);
    if (!reverse && size)
        ok &= rl_ld64(mem, out) == 80 && rl_ld64(mem, out + 8) == 4;
    if (!reverse && !size) {
        second[1] = 0;
        second[4] = aux;
        second[11] = 0xa04030030;
        for (unsigned i = 0; i < 12; ++i)
            ok &= rl_ld64(mem, out + i * 8) == second[i];
        uint64_t pairs[] = { 0x148 | (first[2] << 24), 0x149, first[24], first[25], 0x312c01fa0000010a,
                             0x6c00b40000010b, 0x108, 0x109, second[26], second[27] };
        for (unsigned i = 0; i < 10; ++i)
            ok &= rl_ld64(mem, aux + i * 8) == pairs[i];
    }
    for (unsigned i = reverse ? 0 : size ? 16 : 96; i < 512; ++i)
        ok &= rl_ld8(mem, out + i) == 0xcc;
    for (unsigned i = reverse || size ? 0 : 80; i < 512; ++i)
        ok &= rl_ld8(mem, aux + i) == 0xcc;
    c->r[RL_X64_RDI] = ok ? 29 : 30;
    CALL_SLOT(SLOT_EXIT, CODE + 0x178, CODE + 0x170);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static uint64_t interpolant_probe(rl_ctx *c, uint8_t *mem)
{
    unsigned mode = rl_ld8(mem, DATA + 0x48);
    uint64_t vs = DATA + 0x1000, ps = DATA + 0x1200;
    for (uint64_t base = vs; base <= ps; base += 0x200) {
        rl_st64(mem, base, UINT64_C(0x1834333231));
        rl_st32(mem, base + 64, 0x100);
        rl_st8(mem, base + 90, base == vs ? 2 : 1);
    }
    if (mode) {
        rl_st16(mem, vs + 86, 2);
        rl_st32(mem, ps + 80, 2);
        rl_st64(mem, vs + 56, vs + 96);
        rl_st64(mem, ps + 48, mode == 2 ? ps + 252 : ps + 96);
        rl_st32(mem, vs + 96, 17);
        rl_st32(mem, vs + 100, 0x112);
        rl_st32(mem, ps + 96, 0x400012);
        rl_st32(mem, ps + 100, 17);
        rl_st64(mem, ps + 24, ps + 104);
        rl_st8(mem, ps + 91, 2);
        rl_st32(mem, ps + 104, 0x1b6);
        rl_st32(mem, ps + 108, 0x8002);
        rl_st32(mem, ps + 112, 0x1b3);
        rl_st32(mem, ps + 116, 2);
    }
    c->r[RL_X64_RDI] = DATA + 0x800;
    c->r[RL_X64_RSI] = mode == 3 ? UINT64_MAX : vs;
    c->r[RL_X64_RDX] = ps;
    c->r[RL_X64_RCX] = DATA + 0xa00;
    c->r[RL_X64_R8] = DATA + 0xb00;
    c->r[RL_X64_R9] = 4;
    CALL_SLOT(SLOT_MISSING, CODE + 0x150, CODE + 0x140);
    return rl_guest_fatal(c, "test", "unverified interpolant mapping returned");
}

static uint64_t missing_fn(rl_ctx *c, uint8_t *mem)
{
    c->r[RL_X64_RDI] = DATA + 0x800;
    c->r[RL_X64_RSI] = rl_ld8(mem, DATA + 0x7ff) == 0x5f ? 1 : UINT64_MAX;
    c->r[RL_X64_RDX] = 0;
    c->r[RL_X64_RCX] = DATA + RL_ORBIS_PAGE - 16;
    if (rl_ld8(mem, DATA + 0x7fe) == 0xa7)
        push64(c, mem, UINT64_C(0x1234567890abcdef));
    CALL_SLOT(SLOT_MISSING, CODE + 0x110, CODE + 0x100);
    return pop64(c, mem);
}

static uint64_t argc_fn(rl_ctx *c, uint8_t *mem)
{
    uint64_t entry_block = c->r[RL_X64_RDI];
    c->r[RL_X64_R12] = rl_ld64(mem, entry_block);
    c->r[RL_X64_R15] = entry_block + 8;
    c->r[RL_X64_RDI] = UINT64_MAX;
    CALL_SLOT(SLOT_MISSING, CODE + 0x190, CODE + 0x180);
    c->r[RL_X64_R13] = c->r[RL_X64_RAX];
    CALL_SLOT(SLOT_MISSING, CODE + 0x1a0, CODE + 0x190);
    c->r[RL_X64_R14] = c->r[RL_X64_RAX] == c->r[RL_X64_R12] && c->r[RL_X64_R13] == c->r[RL_X64_R12];
    CALL_SLOT(SLOT_ERROR, CODE + 0x1a4, CODE + 0x1a0);
    c->r[RL_X64_R13] = c->r[RL_X64_RAX];
    CALL_SLOT(SLOT_ERROR, CODE + 0x1a8, CODE + 0x1a4);
    uint64_t argv = c->r[RL_X64_RAX];
    const uint64_t argc = c->r[RL_X64_R12];
    bool good = c->r[RL_X64_R14] && argv == c->r[RL_X64_R13] && argv == c->r[RL_X64_R15] &&
                rl_ld64(mem, argv + 8 * argc) == 0;
    if (good && argc == 3)
        good = !strcmp((const char *)mem + rl_ld64(mem, argv), "sample") &&
               !strcmp((const char *)mem + rl_ld64(mem, argv + 16), "two");
    c->r[RL_X64_RDI] = good ? 23 : 1;
    CALL_SLOT(SLOT_EXIT, CODE + 0x1b0, CODE + 0x1a8);
    return rl_guest_fatal(c, "test", "_exit returned");
}

#define TEST_PROC_PARAM UINT64_C(0x100004000)

static uint64_t proc_param_fn(rl_ctx *c, uint8_t *mem)
{
    c->r[RL_X64_RDI] = UINT64_MAX;
    c->r[RL_X64_RSI] = UINT64_MAX;
    CALL_SLOT(SLOT_MISSING, CODE + 0x1d0, CODE + 0x1c0);
    uint64_t addr = c->r[RL_X64_RAX];
    c->r[RL_X64_RDI] = addr == TEST_PROC_PARAM && rl_ld64(mem, addr) == 0x12345678 ? 23 : 1;
    CALL_SLOT(SLOT_EXIT, CODE + 0x1e0, CODE + 0x1d0);
    return rl_guest_fatal(c, "test", "_exit returned");
}

#define THREAD_EXIT_VALUE UINT64_C(0xfedcba9800000007)

static uint64_t module_stop_probe_fn(rl_ctx *c, uint8_t *mem)
{
    c->r[RL_X64_RDI] = rl_ld64(mem, DATA + 0x520);
    c->r[RL_X64_RSI] = 1;
    c->r[RL_X64_RDX] = DATA + 0x500;
    CALL_SLOT(SLOT_MISSING, CODE + 0x2b0, CODE + 0x2a0);
    return rl_guest_fatal(c, "test", "unimplemented module query returned");
}

enum { MODULE_QUERY_ENTRY = CODE + 0x8e0, MODULE_QUERY_OUT = DATA + 0xa00,
       MODULE_QUERY_MODE = DATA + 0x560, MODULE_QUERY_RO = DATA + 2 * RL_ORBIS_PAGE,
       MODULE_QUERY_UNMAPPED = DATA + 4 * RL_ORBIS_PAGE,
       MODULE_QUERY_SIZE = 0x1a8, MODULE_QUERY_HANDLE = 0x108 };

static uint64_t module_handle_probe(rl_ctx *c, uint8_t *mem)
{
    const uint64_t mode = rl_ld64(mem, MODULE_QUERY_MODE);
    const uint64_t addrs[] = { CODE + 0x20, CODE + 0x90, DATA + 0x400 };
    uint32_t handles[3];
    bool good = true;
    for (size_t i = 0; i < sizeof addrs / sizeof addrs[0]; i++) {
        rl_st32(mem, MODULE_QUERY_OUT + MODULE_QUERY_HANDLE, UINT32_MAX);
        c->r[RL_X64_RDI] = mode == 3 ? DATA + 0x2100 : mode == 5 ? MODULE_QUERY_UNMAPPED : addrs[i];
        c->r[RL_X64_RSI] = mode == 2 ? 1 : 2;
        c->r[RL_X64_RDX] = mode == 4 ? MODULE_QUERY_RO : MODULE_QUERY_OUT;
        c->r[RL_X64_RAX] = UINT64_MAX;
        CALL_SLOT(SLOT_MISSING, MODULE_QUERY_ENTRY + 1, MODULE_QUERY_ENTRY);
        good &= (uint32_t)c->r[RL_X64_RAX] == 0;
        handles[i] = rl_ld32(mem, MODULE_QUERY_OUT + MODULE_QUERY_HANDLE);
        good &= handles[i] > 0 && handles[i] <= INT32_MAX;
        good &= rl_ld64(mem, MODULE_QUERY_OUT) == MODULE_QUERY_SIZE;
        for (size_t j = 8; j <= MODULE_QUERY_SIZE; j++)
            if (j < MODULE_QUERY_HANDLE || j >= MODULE_QUERY_HANDLE + sizeof(uint32_t))
                good &= rl_ld8(mem, MODULE_QUERY_OUT + j) == 0xa5;
    }
    c->r[RL_X64_RDI] = good && handles[0] == handles[1] && handles[0] != handles[2] ? 23 : 1;
    CALL_SLOT(SLOT_EXIT, MODULE_QUERY_ENTRY + 2, MODULE_QUERY_ENTRY + 1);
    return rl_guest_fatal(c, "test", "_exit returned");
}

enum { DTOR_SLOT = SLOTS + 32, DTOR_MODE = DATA + 0x530, DTOR_ENTRY = CODE + 0x840,
       DTOR_WORKER = CODE + 0x858, DTOR_CALLBACK = CODE + 0x860, DTOR_KEY_CALLBACK = CODE + 0x868,
       DTOR_KEY = DTOR_MODE + 8, DTOR_FS = DTOR_KEY + 8, DTOR_TRACE = DTOR_FS + 8 };

enum { TRACE_ENTRY = CODE + 0x8d0, TRACE_INFO = DATA + 0x570 };

static uint64_t heap_trace_probe(rl_ctx *c, uint8_t *mem)
{
    const uint64_t addr = rl_ld64(mem, DTOR_MODE);
    c->r[RL_X64_RDI] = addr;
    c->r[RL_X64_RSI] = UINT64_MAX;
    c->r[RL_X64_RAX] = 0x2517;
    CALL_SLOT(SLOT_MISSING, TRACE_ENTRY + 1, TRACE_ENTRY);
    const uint64_t mask = rl_ld64(mem, TRACE_INFO + 16), table = rl_ld64(mem, TRACE_INFO + 24);
    bool good = c->r[RL_X64_RAX] == 0x2517 && rl_ld64(mem, TRACE_INFO) == 32 &&
                rl_ld64(mem, TRACE_INFO + 8) == 0x1234 && rl_ld64(mem, TRACE_INFO + 32) == 0x5678 &&
                mask && table && table != mask && rl_orbis_guest_accessible(mask, 8, RL_VM_RW) &&
                rl_orbis_guest_accessible(table, 64 * 8, RL_VM_RW);
    if (good) {
        for (unsigned i = 0; i < 64; ++i)
            good &= rl_ld64(mem, table + 8 * i) == 0;
        good &= rl_ld64(mem, mask) == 0;
        rl_st64(mem, mask, 0x93);
        c->r[RL_X64_RDI] = addr;
        CALL_SLOT(SLOT_MISSING, TRACE_ENTRY + 2, TRACE_ENTRY + 1);
        good &= rl_ld64(mem, TRACE_INFO + 16) == mask && rl_ld64(mem, TRACE_INFO + 24) == table && rl_ld64(mem, mask) == 0x93;
    }
    c->r[RL_X64_RDI] = good ? 23 : 1;
    CALL_SLOT(SLOT_EXIT, TRACE_ENTRY + 3, TRACE_ENTRY + 2);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static uint64_t dtor_worker_probe(rl_ctx *c, uint8_t *mem)
{
    const rl_orbis_hle *set = rl_orbis_hle_find(table_nid("scePthreadSetspecific"));
    rl_orbis_call k = { .c = c, .mem = mem, .a = { rl_ld32(mem, DTOR_KEY), 1 } };
    if (!set || set->fn(&k))
        return rl_guest_fatal(c, "test", "thread destructor fixture key set failed");
    rl_st64(mem, DTOR_FS, c->fs_base);
    if (rl_ld64(mem, DTOR_MODE) != 4)
        return CODE + 0x280;
    c->r[RL_X64_RAX] = THREAD_EXIT_VALUE;
    return pop64(c, mem);
}

static uint64_t dtor_callback_probe(rl_ctx *c, uint8_t *mem)
{
    const uint64_t bit = c->fs_base == rl_ld64(mem, DTOR_FS) && !c->r[RL_X64_RDI] ? 1 : 9;
    rl_st64(mem, DTOR_TRACE, rl_ld64(mem, DTOR_TRACE) * 10 + bit);
    if (rl_ld64(mem, DTOR_MODE) == 5)
        return CODE + 0x280;
    return pop64(c, mem);
}

static uint64_t dtor_key_callback_probe(rl_ctx *c, uint8_t *mem)
{
    rl_st64(mem, DTOR_TRACE, rl_ld64(mem, DTOR_TRACE) * 10 + 2);
    return pop64(c, mem);
}

static uint64_t dtor_register_probe(rl_ctx *c, uint8_t *mem)
{
    const uint64_t mode = rl_ld64(mem, DTOR_MODE);
    c->r[RL_X64_RDI] = mode == 2 ? DATA : mode == 3 ? CODE + 0x281 : DTOR_CALLBACK;
    CALL_SLOT(DTOR_SLOT, DTOR_ENTRY + 8, DTOR_ENTRY);
    if (c->r[RL_X64_RAX] != 0)
        return rl_guest_fatal(c, "test", "thread destructor registration did not return zero");
    if (mode == 1) {
        c->r[RL_X64_RDI] = 0;
        CALL_SLOT(DTOR_SLOT, DTOR_ENTRY + 16, DTOR_ENTRY + 8);
        if (c->r[RL_X64_RAX] != 0)
            return rl_guest_fatal(c, "test", "thread destructor clear did not return zero");
    }
    const rl_orbis_hle *create = rl_orbis_hle_find(table_nid("scePthreadKeyCreate"));
    rl_orbis_call k = { .c = c, .mem = mem, .a = { DTOR_KEY, DTOR_KEY_CALLBACK } };
    if (!create || create->fn(&k))
        return rl_guest_fatal(c, "test", "thread destructor fixture key create failed");
    c->r[RL_X64_RDI] = DATA + 0x800;
    c->r[RL_X64_RSI] = 0;
    c->r[RL_X64_RDX] = DTOR_WORKER;
    c->r[RL_X64_RCX] = 0;
    c->r[RL_X64_R8] = 0;
    CALL_SLOT(SLOT_WRITE, DTOR_ENTRY + 17, DTOR_ENTRY + 16);
    if (c->r[RL_X64_RAX])
        return rl_guest_fatal(c, "test", "thread destructor fixture worker spawn failed");
    c->r[RL_X64_RDI] = rl_ld64(mem, DATA + 0x800);
    c->r[RL_X64_RSI] = DATA + 0x808;
    CALL_SLOT(SLOT_ERROR, DTOR_ENTRY + 18, DTOR_ENTRY + 17);
    const uint64_t want = mode == 1 ? 2 : mode == 5 ? 1 : 12;
    c->r[RL_X64_RDI] = !c->r[RL_X64_RAX] && rl_ld64(mem, DATA + 0x808) == THREAD_EXIT_VALUE &&
                       rl_ld64(mem, DTOR_TRACE) == want ? 23 : 1;
    CALL_SLOT(SLOT_EXIT, DTOR_ENTRY + 19, DTOR_ENTRY + 18);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static uint64_t guard_probe_fn(rl_ctx *c, uint8_t *mem)
{
    uint64_t stack = rl_orbis_self()->stack;
    uint64_t n = c->r[RL_X64_RDI];
    bool valid = rl_vm_query(rl_orbis_vm(), stack).perm == RL_VM_RW;
    for (uint64_t i = 1; i <= n; ++i) {
        rl_vm_block info = rl_vm_query(rl_orbis_vm(), stack - i * RL_ORBIS_PAGE);
        valid = valid && info.tag == RL_ORBIS_TAG_GUARD && info.perm == RL_VM_NONE;
    }
    valid = valid && rl_vm_query(rl_orbis_vm(), stack - (n + 1) * RL_ORBIS_PAGE).tag != RL_ORBIS_TAG_GUARD;
    c->r[RL_X64_RAX] = valid;
    return pop64(c, mem);
}

static uint64_t exit_worker_fn(rl_ctx *c, uint8_t *mem)
{
    c->r[RL_X64_RDI] = THREAD_EXIT_VALUE;
    CALL_SLOT(SLOT_MISSING, CODE + 0x290, CODE + 0x280);
    rl_st64(mem, DATA + 0x818, 1);
    return pop64(c, mem);
}

static uint64_t exit_thread_probe_fn(rl_ctx *c, uint8_t *mem)
{
    c->r[RL_X64_RDI] = DATA + 0x800;
    c->r[RL_X64_RSI] = 0;
    c->r[RL_X64_RDX] = CODE + 0x280;
    c->r[RL_X64_RCX] = 0;
    c->r[RL_X64_R8] = 0;
    CALL_SLOT(SLOT_WRITE, CODE + 0x250, CODE + 0x240);
    if (c->r[RL_X64_RAX] != 0)
        return rl_guest_fatal(c, "test", "thread creation failed");
    c->r[RL_X64_RDI] = rl_ld64(mem, DATA + 0x800);
    c->r[RL_X64_RSI] = DATA + 0x808;
    CALL_SLOT(SLOT_ERROR, CODE + 0x260, CODE + 0x250);
    c->r[RL_X64_RDI] = !c->r[RL_X64_RAX] && rl_ld64(mem, DATA + 0x808) == THREAD_EXIT_VALUE &&
                       !rl_ld64(mem, DATA + 0x818) ? 23 : 1;
    CALL_SLOT(SLOT_EXIT, CODE + 0x270, CODE + 0x260);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static uint64_t computed_fn(rl_ctx *c, uint8_t *mem)
{
    c->r[RL_X64_RDI] = 7;
    CALL_SLOT(DATA + 0x40, CODE + 0x210, CODE + 0x200);
    c->r[RL_X64_RDI] = c->r[RL_X64_RAX];
    CALL_SLOT(SLOT_EXIT, CODE + 0x220, CODE + 0x210);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static uint64_t gpu_entry(rl_ctx *c, uint8_t *mem)
{
    bool early = rl_vkdev_made();
    (void)rl_vkdev_probe();
    c->r[RL_X64_RDI] = early ? 12 : rl_orbis_compute_require() ? 11 : 10;
    CALL_SLOT(SLOT_EXIT, CODE + 0x410, CODE + 0x400);
    return rl_guest_fatal(c, "test", "_exit returned");
}

enum { DCB = DATA + 0x100, WORDS = DATA + 0x200, SHADER = DATA + 0x800, OUTPUT = DATA + 0x900, FENCE = OUTPUT + 16 };
enum { SUBMIT_PIXEL_ARITHMETIC = 36, SUBMIT_RECTANGLE_START_STATE };

static double quad_value(int x, int y, bool reverse)
{
    double i = 2 * (reverse ? 15 - x : x) + 1, j = 2 * (reverse ? 15 - y : y) + 1;
    double a = reverse ? 197 : 22, b = reverse ? 164 : 113, c = reverse ? 61 : 212;
    return (2 * (15 - i - j) * a + i * b + j * c) / (256 * (30 - i - j));
}

static uint32_t quad_pixel(unsigned x, unsigned y, bool reverse)
{
    if (x >= 16 || (reverse ? 30 - x - y : x + y) > 6)
        return 0;
    unsigned left = x & ~1u, top = y & ~1u;
    double tl = quad_value(left, top, reverse);
    double dx = quad_value(left + 1, top, reverse) - tl;
    double dy = quad_value(left, top + 1, reverse) - tl;
    return (uint32_t)(dx * 255 + 0.5) | ((uint32_t)(dy * 255 + 0.5) << 8) |
           ((uint32_t)(tl * 255 + 0.5) << 16) | ((uint32_t)(quad_value(x, y, reverse) * 255 + 0.5) << 24);
}

static uint32_t permuted_pixel(unsigned x, unsigned y, unsigned variant)
{
    bool reverse = variant == 1;
    unsigned shift = variant == 2;
    if (x >= 16 || x < shift || (reverse ? 30 - x - y : x - shift + y) > 6)
        return 0x55555555;
    uint32_t result = 0;
    for (unsigned channel = 0; channel < 4; channel++) {
        unsigned flip = (channel + 1) & 3;
        double value = quad_value((int)(x ^ (flip & 1)) - (int)shift, y ^ (flip >> 1), reverse);
        unsigned code = value <= 0 ? 0 : value >= 1 ? 255 : (unsigned)(value * 255 + 0.5);
        result |= code << (8 * channel);
    }
    return result;
}

static uint32_t pixel_arithmetic_unorm8(int numerator, int denominator)
{
    if (numerator <= 0)
        return 0;
    if (numerator >= denominator)
        return 255;
    return (uint32_t)((numerator * 255 + denominator / 2) / denominator);
}

static uint32_t pixel_arithmetic_rgba(unsigned x, bool indexed)
{
    if (x >= 16)
        return 0x55555555u;
    int param0_x = 2 * (int)x - 9 + (indexed ? 4 : 0);
    int product = 3 * param0_x;
    int mac = 2 * param0_x + 16;
    mac = mac < 0 ? 0 : mac > 32 ? 32 : mac;
    return 0xFF000000u | (pixel_arithmetic_unorm8(mac * param0_x, 256) << 16) |
           (pixel_arithmetic_unorm8(mac, 128) << 8) | pixel_arithmetic_unorm8(product, 32);
}

static const char *perspective_fixture(unsigned submit_kind)
{
    if (submit_kind == SUBMIT_PIXEL_ARITHMETIC)
        return "pixel arithmetic";
    if (submit_kind == SUBMIT_RECTANGLE_START_STATE)
        return "rectangle startup state";
    return NULL;
}

static void perspective_fixture_stop(const char *kind, const char *text)
{
    if (strcmp(kind, "orbis-pm4") || !strstr(text, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric"))
        return;
    const rlvk_dev *dev = rl_vkdev();
    for (uint32_t i = 0; i < dev->ndevice_exts; ++i)
        if (!strcmp(dev->device_exts[i], "VK_KHR_fragment_shader_barycentric"))
            return;
    uint32_t color[1024];
    if (!rl_orbis_read(DATA + 0x1000, color, sizeof color) || rl_orbis_ld64(FENCE))
        return;
    for (unsigned i = 0; i < sizeof color / sizeof *color; ++i)
        if (color[i] != 0x55555555u)
            return;
    fprintf(stderr, "%s capability stop with unchanged target and fence: %s\n", perspective_fixture((unsigned)rl_orbis_ld64(DATA + 0x4C)), dev->name);
}

static void anisotropy_fixture_stop(const char *kind, const char *text)
{
    if (strcmp(kind, "orbis-pm4") || !strstr(text, "requires Vulkan samplerAnisotropy"))
        return;
    const rlvk_dev *device = rl_vkdev();
    VkPhysicalDevice phys = (VkPhysicalDevice)(uintptr_t)device->phys;
    PFN_vkGetPhysicalDeviceFeatures features = (PFN_vkGetPhysicalDeviceFeatures)(uintptr_t)
        device->gipa(device->instance, "vkGetPhysicalDeviceFeatures");
    PFN_vkGetPhysicalDeviceProperties props = (PFN_vkGetPhysicalDeviceProperties)(uintptr_t)
        device->gipa(device->instance, "vkGetPhysicalDeviceProperties");
    if (!features || !props)
        return;
    VkPhysicalDeviceFeatures have;
    VkPhysicalDeviceProperties limits;
    features(phys, &have);
    props(phys, &limits);
    if (have.samplerAnisotropy && limits.limits.maxSamplerAnisotropy >= 4)
        return;
    uint32_t target[1024];
    if (rl_orbis_read(DATA + 0x1000, target, sizeof target) && !memcmp(target, (uint32_t[1024]){ 0 }, sizeof target) &&
        !rl_orbis_ld64(FENCE))
        fprintf(stderr, "anisotropy unavailable with unchanged target and fence: %s\n", device->name);
}

static void quad_snapshot(const char *kind, const char *text)
{
    (void)kind;
    (void)text;
    uint8_t data[4096];
    if (rl_orbis_read(DATA + 0x1000, data, sizeof data) && !memcmp(data, (uint8_t[4096]){ 0 }, sizeof data))
        fprintf(stderr, "quad target unchanged\n");
}

static void calls_snapshot(const char *kind, const char *text)
{
    (void)kind;
    (void)text;
    if (rl_orbis_ld64(FENCE) == 0 && rl_orbis_ld64(OUTPUT) == 0)
        fprintf(stderr, "calls fence unchanged\n");
    if (rl_orbis_ld64(FENCE) == 0 && rl_orbis_ld64(OUTPUT) == 0x76543210)
        fprintf(stderr, "calls after ordinary dispatch\n");
}

static uint64_t submit_fn(rl_ctx *c, uint8_t *mem)
{
    if (rl_ld32(mem, DATA + 0x4C) == 0xACB) {
        uint32_t prot = rl_ld32(mem, DATA + 0x58);
        uint64_t fence = FENCE, gpu = 0;
        if (prot) {
            const uint64_t page = RL_ORBIS_PAGE;
            if (rl_orbis_direct_allocate(0, 2 * page, 2 * page, page, RL_ORBIS_DIRECT_CACHED_SHARED, DATA + 0x60) ||
                rl_orbis_direct_map(DATA + 0x68, page, 3, 0, page, page) ||
                rl_orbis_direct_map(DATA + 0x70, page, prot, 0, page, page))
                return rl_guest_fatal(c, "test", "direct ACB mapping failed");
            uint64_t cpu = rl_ld64(mem, DATA + 0x68);
            gpu = rl_ld64(mem, DATA + 0x70);
            if (rl_orbis_guest_accessible(gpu, page, RL_VM_R) || rl_orbis_guest_accessible(gpu, page, RL_VM_W))
                return rl_guest_fatal(c, "test", "direct ACB has CPU access");
            fence = cpu + 256;
            memcpy(mem + cpu, mem + WORDS, 20);
            memcpy(mem + fence - 4, mem + FENCE - 4, 12);
            rl_st64(mem, cpu + 8, gpu + 256);
            rl_st64(mem, DCB, gpu);
        }
        c->r[RL_X64_RDI] = rl_ld64(mem, DATA + 0x40);
        c->r[RL_X64_RSI] = rl_ld64(mem, DATA + 0x50);
        CALL_SLOT(SLOT_MISSING, CODE + 0x510, CODE + 0x500);
        bool ok = !c->r[RL_X64_RAX] && rl_ld32(mem, fence) == 0x1562abcf &&
                  rl_ld32(mem, fence - 4) == 0xa5a5a5a5 && rl_ld32(mem, fence + 4) == 0x53535353 &&
                  (!gpu || rl_vm_query(rl_orbis_vm(), gpu).perm == RL_VM_NONE);
        c->r[RL_X64_RDI] = ok ? 33 : 34;
        CALL_SLOT(SLOT_EXIT, CODE + 0x520, CODE + 0x510);
        return rl_guest_fatal(c, "test", "_exit returned");
    }
    if (rl_ld32(mem, DATA + 0x4C) == 17)
        rl_orbis_set_stop_hook(calls_snapshot);
    if (rl_ld32(mem, DATA + 0x4C) == 16)
        rl_orbis_set_stop_hook(quad_snapshot);
    if (rl_ld32(mem, DATA + 0x48)) {
        int status = rl_vkdev_probe();
        if (status != 1) {
            c->r[RL_X64_RDI] = status == 0 ? 35 : 36;
            CALL_SLOT(SLOT_EXIT, CODE + 0x528, CODE + 0x500);
            return rl_guest_fatal(c, "test", "_exit returned");
        }
    }
    if (rl_ld32(mem, DATA + 0x7C))
        rl_orbis_set_stop_hook(anisotropy_fixture_stop);
    unsigned submit_kind = rl_ld32(mem, DATA + 0x4C);
    const char *perspective_test = perspective_fixture(submit_kind);
    if (perspective_test)
        rl_orbis_set_stop_hook(perspective_fixture_stop);
    if ((submit_kind >= 31 && submit_kind <= 34) || perspective_test)
        for (unsigned i = 0; i < 1024; i++)
            rl_st32(mem, DATA + 0x1000 + 4 * i, 0x55555555);
    if (rl_ld32(mem, DATA + 0x4C) == 12) {
        for (unsigned y = 0; y < 16; y++)
            for (unsigned x = 0; x < 32; x++) {
                rl_st32(mem, DATA + 0x2000 + y * 256 + x * 4, 0x34003400);
                rl_st32(mem, DATA + 0x3000 + y * 256 + x * 4, 0x38003800);
            }
    }
    c->r[RL_X64_RDI] = rl_ld64(mem, DATA + 0x40);
    CALL_SLOT(SLOT_MISSING, CODE + 0x510, CODE + 0x500);
    bool done = c->r[RL_X64_RAX] == 0 && rl_ld32(mem, FENCE) == 0x12345678 && rl_ld32(mem, OUTPUT) == 0x76543210 &&
                rl_ld32(mem, OUTPUT + 4) == 0x76543210;
    if (rl_ld32(mem, DATA + 0x4C)) {
        done = c->r[RL_X64_RAX] == 0 && rl_ld32(mem, FENCE) == 0x12345678;
        for (unsigned y = 0; y < 16; y++) {
            for (unsigned x = 0; x < 64; x++) {
                uint32_t off = y * 256 + x * 4;
                unsigned slice = rl_ld32(mem, DATA + 0x58);
                if (slice && rl_ld32(mem, DATA + 0x50) == 0xD32) {
                    for (unsigned i = 0; i < 4; i++) {
                        uint32_t depth = rl_ld32(mem, DATA + 0x7000 + i * 0x1000 + off);
                        if (depth != (i == slice + 1 && x < 16 ? 0x3F000000u : 0))
                            done = false;
                    }
                }
                uint32_t value = rl_ld32(mem, DATA + (slice ? 0x4000 + slice * 0x1000 : 0x1000) + off);
                if (slice && (rl_ld32(mem, DATA + 0x4000 + off) || rl_ld32(mem, DATA + (slice == 1 ? 0x6000 : 0x5000) + off)))
                    done = false;
                unsigned kind = rl_ld32(mem, DATA + 0x4C);
                if (kind == SUBMIT_RECTANGLE_START_STATE) {
                    uint32_t want = x < 16 ? 0xFFFF00FFu : 0x55555555u;
                    if (value != want && done) {
                        fprintf(stderr, "rectangle startup state %u,%u: %08x != %08x\n", x, y, value, want);
                        done = false;
                    }
                    continue;
                }
                if (kind == SUBMIT_PIXEL_ARITHMETIC) {
                    bool indexed = rl_ld32(mem, DATA + 0x64) != 0;
                    unsigned column = x < 16 && rl_ld32(mem, DATA + 0x68) == 0x49504a31 ? 5 : x;
                    uint32_t want = pixel_arithmetic_rgba(column, indexed);
                    if (value != want && done) {
                        fprintf(stderr, "pixel arithmetic %s %u,%u: %08x != %08x\n",
                                indexed ? "indexed" : "AUTO", x, y, value, want);
                        done = false;
                    }
                    continue;
                }
                if (kind == 35) {
                    unsigned u = (2 * x + 1) * 8 / 32;
                    uint32_t want = x < 16 ? (u ? 0xFF000000 : 0xFF0000FF) : 0;
                    if (value != want && done) {
                        fprintf(stderr, "projected sample %u,%u: %08x != %08x\n", x, y, value, want);
                        done = false;
                    }
                    continue;
                }
                if (kind == 31) {
                    uint32_t expected = x < rl_ld32(mem, DATA + 0x6C) ? rl_ld32(mem, DATA + 0x68) : 0x55555555;
                    if (value != expected)
                        done = false;
                    continue;
                }
                if (kind == 28 || kind == 29) {
                    bool hit = x < 16 && (kind == 28 ? x + y <= 6 : x + y >= 24);
                    uint32_t want = hit ? rl_ld32(mem, DATA + 0x68) << 24 : 0x55555555;
                    if (value != want && done) {
                        fprintf(stderr, "joined quad %u,%u: %08x != %08x\n", x, y, value, want);
                        done = false;
                    }
                    continue;
                }
                if (kind >= 17 && kind <= 26) {
                    for (unsigned i = 0; i < (kind < 21 ? 1u : 4u); i++) {
                        uint32_t expected = 0;
                        for (unsigned j = 0; x < 16 && j < 4; j++) {
                            static const unsigned rounded[] = { 127, 128, 128, 255 };
                            unsigned code = kind >= 25 ? (x + 16 * y + 17 * i + 64 * j) & 255 :
                                            rounded[(kind - 17 + i + j) % 4];
                            expected |= code << (8 * j);
                        }
                        if (kind == 26 && (x < 4 || x >= 12))
                            expected = 0;
                        uint32_t got = rl_ld32(mem, DATA + (i + 1) * 0x1000 + off);
                        if (got != expected) {
                            if (done)
                                fprintf(stderr, "UNORM8 %u MRT%u %u,%u %08x != %08x\n", kind, i, x, y, got, expected);
                            done = false;
                        }
                    }
                    continue;
                }
                if (kind >= 32 && kind <= 34) {
                    uint32_t expected = permuted_pixel(x, y, kind - 32);
                    if (value != expected && done) {
                        fprintf(stderr, "quad permutation %u,%u expected=%08x actual=%08x\n", x, y, expected, value);
                        done = false;
                    }
                    continue;
                }
                if (kind == 14 || kind == 15) {
                    uint32_t expected = quad_pixel(x, y, kind == 15);
                    if (value != expected) {
                        if (done)
                            fprintf(stderr, "quad %u,%u expected=%08x actual=%08x\n", x, y, expected, value);
                        done = false;
                    }
                    continue;
                }
                if (kind == 13 || kind == 27) {
                    /** @brief At pixel center t=(2x+1)/64 is the second vertex's screen weight.
                     * Its W=2 gives u=2*(t/2)/(1-t/2); sample the 8-wide red ramp. */
                    unsigned u = 16 * (2 * x + 1) / (128 - (2 * x + 1));
                    unsigned channel = kind == 27 ? rl_ld32(mem, DATA + 0x68) : u * 32;
                    uint32_t red = x < 16 ? channel * 0x01010101u : 0;
                    /** @brief AOT half-up of 0.5 must produce 128 even on hosts that convert the tie to 127. */
                    uint32_t bypass = x < 16 ? 0x80808080u : 0;
                    if (value != red || rl_ld32(mem, DATA + 0x3000 + off) != bypass ||
                        rl_ld32(mem, DATA + 0x4000 + off) != red)
                        done = false;
                    continue;
                }
                if (kind == 11 || kind == 12) {
                    static const uint32_t dual[] = { 0x38003C00, 0xFFFF0201 };
                    static const uint32_t quad[] = { 0x3C003C00, 0x3A003A00, 0x38003800, 0x30003000 };
                    for (unsigned i = 0; i < (kind == 11 ? 2u : 4u); i++) {
                        uint32_t want = kind == 11 ? (x < 16 ? dual[i] : 0) : (x < 32 ? quad[i] : 0);
                        if (rl_ld32(mem, DATA + 0x1000 * (i + 1) + off) != want)
                            done = false;
                    }
                    continue;
                }
                uint32_t expected = kind == 1 ? 0xFFFF00FFu : kind == 3 && x % 2 ? 0x3F000000 : 0x3F800000;
                if (rl_ld32(mem, DATA + 0x64) == 7)
                    expected = UINT32_MAX;
                else if (rl_ld32(mem, DATA + 0x64) == 8)
                    expected = 0xFFFF0000u;
                else if (rl_ld32(mem, DATA + 0x64) == 6)
                    expected = x >= 3 && x < 8 && y >= 2 && y < 13 ? 0xFFFF00FFu : 0;
                else if (rl_ld32(mem, DATA + 0x64) == 5)
                    expected = 0;
                else if (rl_ld32(mem, DATA + 0x64) == 4)
                    expected = x < 8 ? 0 : 0xFFFF00FFu;
                else if (rl_ld32(mem, DATA + 0x64) == 3 || rl_ld32(mem, DATA + 0x64) == 9)
                    expected = 0xFF0000FFu;
                else if (rl_ld32(mem, DATA + 0x64) == 2)
                    expected = 0xFF00FF00u;
                else if (rl_ld32(mem, DATA + 0x64))
                    expected = x >= y ? 0xFFFF0080u : 0xFFFF0040u;
                if (kind == 10) {
                    float coordinate = ((x % 2 ? y : x / 2) + 0.5f) / 16;
                    memcpy(&expected, &coordinate, 4);
                }
                if (kind == 30)
                    expected = x % 2 ? 0x3C003800 : 0xB8004000;
                if (kind == 4)
                    expected = x % 2 ? 0x3C003C00 : 0x38003C00;
                if (kind == 5)
                    expected = x % 2 ? 0xFFFFFFFF : 0x1234FFFF;
                if (kind == 6)
                    expected = x % 2 ? 0x7FFF7FFF : 0x80017FFF;
                if (kind == 7)
                    expected = x % 2 ? 0x00078000 : 0xFFFF0000;
                if (kind == 8)
                    expected = x % 2 ? 0x00077FFF : 0xFFFF8000;
                if (kind == 9) {
                    unsigned u = !x ? 0 : x > 8 ? 7 : x - 1;
                    unsigned v = !y ? 0 : y > 8 ? 7 : y - 1;
                    if (rl_ld32(mem, DATA + 0x60)) {
                        u -= u != 0;
                        v -= v != 0;
                    }
                    expected = 0xFF220000 | (v << 13) | (u << 5);
                    unsigned filter = rl_ld32(mem, DATA + 0x5C);
                    bool volume = filter > 2;
                    if (volume)
                        filter -= 2;
                    if (filter) {
                        unsigned red = filter == 1 ? (x / 2) * 32 : !x ? 0 : x >= 15 ? 224 : x * 16 - 8;
                        unsigned green = filter == 1 ? (y / 2) * 32 : !y ? 0 : y >= 15 ? 224 : y * 16 - 8;
                        unsigned wrap = rl_ld32(mem, DATA + 0x68);
                        if (wrap) {
                            red = 32 * (wrap == 1 ? x % 8 : x < 8 ? x : 15 - x);
                            green = 32 * (wrap == 2 ? y % 8 : y < 8 ? y : 15 - y);
                        }
                        unsigned blue = 34;
                        if (volume) {
                            unsigned z = rl_ld32(mem, DATA + 0x70);
                            unsigned step = x < 4 ? 0 : x > 11 ? 128 : x * 16 - 56;
                            if (z == 1)
                                step = x < 4 ? 56 - x * 16 : x > 11 ? 312 - x * 16 : step;
                            if (z == 2)
                                step = 128 - step;
                            blue += filter == 1 ? (x >= 8 ? 128 : 0) : step;
                            if (z == 3 || z == 4)
                                blue = z == 3 && x < 8 ? 162 : 98;
                        }
                        expected = 0xFF000000u | (blue << 16) | (green << 8) | red;
                        if (wrap >= 4 && wrap < 12) {
                            bool outside = ((wrap & 1) && x >= 8) || ((wrap & 2) && y >= 8);
                            expected = outside ? (wrap & 8 ? 0xFFFFFFFFu : 0xFF000000u) :
                                       0xFF220000u | ((y % 8) << 13) | ((x % 8) << 5);
                        }
                        if (rl_ld32(mem, DATA + 0x78))
                            expected = rl_ld32(mem, DATA + 0x78);
                        unsigned bc = rl_ld32(mem, DATA + 0x6C);
                        if (bc) {
                            unsigned split = rl_ld32(mem, DATA + 0x74) == 2 ? 8 : 9;
                            expected = bc == 4 ? 0xFFFFFFFFu : 0xFF000000u | (x >= split ? 255u : 0) |
                                       (bc != 5 && y >= split ? 0xFF00u : 0);
                            if (x < split && y < split)
                                expected |= rl_ld32(mem, DATA + 0x78);
                        }
                    }
                }
                if (value != (x < (kind >= 3 && kind != 9 ? 32 : 16) ? expected : 0))
                    done = false;
            }
        }
    }
    if (done && rl_ld32(mem, DATA + 0x4C) == 1 && rl_ld32(mem, DATA + 0x74) == 0xAC01) {
        rl_st32(mem, DATA + 0xE18, 0);
        rl_st32(mem, FENCE, 0);
        c->r[RL_X64_RDI] = rl_ld64(mem, DATA + 0x40);
        CALL_SLOT(SLOT_MISSING, CODE + 0x510, CODE + 0x500);
        done = c->r[RL_X64_RAX] == 0 && rl_ld32(mem, FENCE) == 0x12345678;
        for (unsigned y = 0; y < 16; y++)
            for (unsigned x = 0; x < 64; x++)
                if (rl_ld32(mem, DATA + 0x1000 + y * 256 + x * 4) != (x < 16 ? 0xFF0000FFu : 0))
                    done = false;
    }
    if (done && perspective_test)
        fprintf(stderr, "%s exact RGBA8: %s\n", perspective_test, rl_vkdev()->name);
    if (done && rl_ld32(mem, DATA + 0x7C))
        fprintf(stderr, "anisotropy: exact 256 pixels on %s\n", rl_vkdev()->name);
    if (done && rl_ld32(mem, DATA + 0x4C) == 1 && rl_ld32(mem, DATA + 0x74) == 0x53545250)
        fprintf(stderr, "NGG automatic strip exact RGBA8: %s\n", rl_vkdev()->name);
    if (done && rl_ld32(mem, DATA + 0x4C) == 9 && rl_ld32(mem, DATA + 0x50)) {
        uint64_t texture = rl_ld32(mem, DATA + 0x50);
        uint32_t first = rl_ld32(mem, DATA + 0x58) ? 0x5000 : 0x1000;
        for (unsigned y = 0; y < 8; y++)
            for (unsigned x = 0; x < 8; x++)
                rl_st32(mem, DATA + 0x2000 + y * 256 + x * 4, 0xFF880000u | (y << 13) | (x << 5));
        for (unsigned pass = 0; pass < 2; pass++) {
            if (pass) {
                rl_st32(mem, texture, (DATA + first) >> 8);
                uint32_t base = first == 0x5000 ? 0x2000 : 0x3000;
                rl_st32(mem, rl_ld32(mem, DATA + 0x54), (DATA + base) >> 8);
            }
            rl_st32(mem, FENCE, 0);
            c->r[RL_X64_RDI] = rl_ld64(mem, DATA + 0x40);
            CALL_SLOT(SLOT_MISSING, CODE + 0x510, CODE + 0x500);
            done = done && c->r[RL_X64_RAX] == 0 && rl_ld32(mem, FENCE) == 0x12345678;
            for (unsigned y = 0; y < 16; y++) {
                for (unsigned x = 0; x < 64; x++) {
                    unsigned u = !x ? 0 : x > 8 ? 7 : x - 1;
                    unsigned v = !y ? 0 : y > 8 ? 7 : y - 1;
                    if (pass) {
                        u -= u != 0;
                        v -= v != 0;
                    }
                    uint32_t expected = 0xFF880000u | (v << 13) | (u << 5);
                    uint64_t at = DATA + (pass ? 0x3000 : first) + y * 256 + x * 4;
                    if (first == 0x5000 && (rl_ld32(mem, DATA + 0x4000 + y * 256 + x * 4) ||
                                            rl_ld32(mem, DATA + 0x6000 + y * 256 + x * 4)))
                        done = false;
                    if (rl_ld32(mem, at) != (x < 16 ? expected : 0))
                        done = false;
                }
            }
        }
    }
    if (done && rl_ld32(mem, DATA + 0x4C) == 1 && rl_ld32(mem, DATA + 0x64) >= 7)
        fprintf(stderr, "NGG table device: %s\n", rl_vkdev_active_name());
    c->r[RL_X64_RDI] = done ? 33 : 34;
    CALL_SLOT(SLOT_EXIT, CODE + 0x520, CODE + 0x510);
    return rl_guest_fatal(c, "test", "_exit returned");
}

enum { SLOT_VIDEO_OPEN = SLOTS + 0x68, SLOT_VIDEO_CLOSE = SLOTS + 0x70 };

static uint64_t video_open_fn(rl_ctx *c, uint8_t *mem)
{
    c->r[RL_X64_RDI] = 0xff;
    c->r[RL_X64_RSI] = rl_ld32(mem, DATA + 0x80);
    c->r[RL_X64_RDX] = 0;
    c->r[RL_X64_RCX] = 0;
    CALL_SLOT(SLOT_VIDEO_OPEN, CODE + 0x610, CODE + 0x600);
    uint32_t handle = (uint32_t)c->r[RL_X64_RAX];
    if (handle && handle <= INT32_MAX) {
        c->r[RL_X64_RDI] = handle;
        CALL_SLOT(SLOT_VIDEO_CLOSE, CODE + 0x620, CODE + 0x610);
        c->r[RL_X64_RDI] = 0xff;
        c->r[RL_X64_RSI] = 0;
        c->r[RL_X64_RDX] = 0;
        c->r[RL_X64_RCX] = 0;
        CALL_SLOT(SLOT_VIDEO_OPEN, CODE + 0x630, CODE + 0x620);
    }
    uint32_t reopened = (uint32_t)c->r[RL_X64_RAX];
    c->r[RL_X64_RDI] = handle && handle <= INT32_MAX && reopened && reopened <= INT32_MAX ? 37 : 38;
    CALL_SLOT(SLOT_EXIT, CODE + 0x640, CODE + 0x630);
    return rl_guest_fatal(c, "test", "_exit returned");
}

enum { SLOT_VIDEO_OUTPUT_STATUS = DATA + 0xf8, OUTPUT_STATUS = DATA + 0x480 };

static uint64_t video_output_status_fn(rl_ctx *c, uint8_t *mem)
{
    c->r[RL_X64_RDI] = 0xff;
    c->r[RL_X64_RSI] = 0;
    c->r[RL_X64_RDX] = 0;
    c->r[RL_X64_RCX] = 0;
    CALL_SLOT(SLOT_VIDEO_OPEN, CODE + 0xa10, CODE + 0xa00);
    uint32_t handle = c->r[RL_X64_RAX];
    if (!handle || handle > INT32_MAX)
        return rl_guest_fatal(c, "test", "could not open the video output");
    for (unsigned i = 0; i < 13; ++i)
        rl_st32(mem, OUTPUT_STATUS + i * 4, 0x7bc45a29);
    c->r[RL_X64_RDI] = UINT32_MAX;
    c->r[RL_X64_RSI] = OUTPUT_STATUS;
    CALL_SLOT(SLOT_VIDEO_OUTPUT_STATUS, CODE + 0xa20, CODE + 0xa10);
    if ((uint32_t)c->r[RL_X64_RAX] != 0x8029000b || rl_ld32(mem, OUTPUT_STATUS) != 0x7bc45a29)
        return rl_guest_fatal(c, "test", "wrong VideoOut output status for an invalid handle");
    c->r[RL_X64_RDI] = handle;
    c->r[RL_X64_RSI] = 0;
    CALL_SLOT(SLOT_VIDEO_OUTPUT_STATUS, CODE + 0xa30, CODE + 0xa20);
    if ((uint32_t)c->r[RL_X64_RAX] != 0x80290002)
        return rl_guest_fatal(c, "test", "wrong VideoOut output status for a null record");
    c->r[RL_X64_RDI] = handle;
    c->r[RL_X64_RSI] = OUTPUT_STATUS;
    CALL_SLOT(SLOT_VIDEO_OUTPUT_STATUS, CODE + 0xa40, CODE + 0xa30);
    if (c->r[RL_X64_RAX])
        return rl_guest_fatal(c, "test", "could not query the initial output status");
    uint32_t expected[12] = { 2, 1, 3 };
    for (unsigned i = 0; i < 12; ++i)
        if (rl_ld32(mem, OUTPUT_STATUS + i * 4) != expected[i])
            return rl_guest_fatal(c, "test", "wrong initial output status record");
    if (rl_ld32(mem, OUTPUT_STATUS + 48) != 0x7bc45a29)
        return rl_guest_fatal(c, "test", "oversized output status write");
    c->r[RL_X64_RDI] = 41;
    CALL_SLOT(SLOT_EXIT, CODE + 0xa50, CODE + 0xa40);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static uint64_t video_refusal_fn(rl_ctx *c, uint8_t *mem)
{
    const uint32_t which = rl_ld32(mem, DATA + 0x80);
    const uint32_t expected = rl_ld32(mem, DATA + 0x84);
    c->r[RL_X64_RDI] = 0xff;
    c->r[RL_X64_RSI] = 0;
    c->r[RL_X64_RDX] = 0;
    c->r[RL_X64_RCX] = 0;
    CALL_SLOT(SLOT_VIDEO_OPEN, CODE + 0xa70, CODE + 0xa60);
    uint32_t handle = (uint32_t)c->r[RL_X64_RAX];
    if (!handle || handle > INT32_MAX)
        return rl_guest_fatal(c, "test", "could not open the video output");
    if (which == 1) {
        c->r[RL_X64_RDI] = handle;
        CALL_SLOT(SLOT_VIDEO_CLOSE, CODE + 0xa80, CODE + 0xa70);
        if (c->r[RL_X64_RAX] != 0)
            return rl_guest_fatal(c, "test", "could not close the video output");
    }
    for (unsigned i = 0; i < 88; ++i)
        rl_st8(mem, OUTPUT_STATUS + i, 0x7b);
    c->r[RL_X64_RDI] = which == 2 ? UINT32_MAX : which == 3 ? 99 : handle;
    c->r[RL_X64_RSI] = rl_ld32(mem, DATA + 0x88);
    c->r[RL_X64_RDX] = OUTPUT_STATUS + 4;
    c->r[RL_X64_RCX] = rl_ld32(mem, DATA + 0x8c) ? OUTPUT_STATUS + 0x100 : 0;
    for (unsigned i = 0; i < 64; ++i)
        rl_st8(mem, OUTPUT_STATUS + 0x100 + i, 0);
    CALL_SLOT(SLOT_MISSING, CODE + 0xa90, CODE + 0xa80);
    if ((uint32_t)c->r[RL_X64_RAX] != expected)
        return rl_guest_fatal(c, "test", "wrong result from measured VideoOut refusal");
    for (unsigned i = 0; i < 88; ++i)
        if (rl_ld8(mem, OUTPUT_STATUS + i) != 0x7b)
            return rl_guest_fatal(c, "test", "VideoOut refusal wrote its input or guards");
    c->r[RL_X64_RDI] = 41;
    CALL_SLOT(SLOT_EXIT, CODE + 0xaa0, CODE + 0xa90);
    return rl_guest_fatal(c, "test", "_exit returned");
}

enum {
    SCAN_W = 1920, SCAN_H = 1080, SCAN_BASE = 0x800000, SCAN_LENGTH = 0xa00000,
    SLOT_VIDEO_ATTR = DATA + 0x88, SLOT_VIDEO_BUFFERS = DATA + 0x90,
    SLOT_VIDEO_FLIP = DATA + 0x98, SLOT_VIDEO_STATUS = DATA + 0xa0, SLOT_VIDEO_VBLANK = DATA + 0xa8,
    SLOT_QUEUE_CREATE = DATA + 0xb0, SLOT_QUEUE_WAIT = DATA + 0xb8, SLOT_QUEUE_CLOSE = DATA + 0xc0,
    SLOT_VIDEO_ADD = DATA + 0xc8, SLOT_VIDEO_DELETE = DATA + 0xd0, SLOT_VIDEO_EVENT_ID = DATA + 0xd8,
    SLOT_VIDEO_EVENT_DATA = DATA + 0xe0, SLOT_VIDEO_EVENT_COUNT = DATA + 0xe8,
    SCAN_ATTR = DATA + 0x100, SCAN_DESC = DATA + 0x180, SCAN_STATUS = DATA + 0x200,
    SCAN_QUEUE = DATA + 0x300, SCAN_QUEUE_NAME = DATA + 0x310, SCAN_EVENT = DATA + 0x320,
    SCAN_EVENT_COUNT = DATA + 0x340, SCAN_TIMEOUT = DATA + 0x344, SCAN_EVENT_DATA = DATA + 0x348,
    SLOT_SCAN_DCB = DATA + 0xf0, SCAN_DCB_DESC = DATA + 0x380, SCAN_DCB_WORDS = DATA + 0x400,
};

static uint32_t scan_color(uint32_t x, uint32_t y)
{
    return 0xff800000u | ((x >> 8) << 16) | ((y >> 8) << 19) | ((y & 255u) << 8) | (x & 255u);
}

static uint64_t scan_reference_address(uint32_t x, uint32_t y)
{
    uint32_t tile = (y / 128u) * 128u * SCAN_W + (x / 512u) * 65536u;
    uint32_t bit = (x & 3u) | ((y & 7u) << 2) | ((x & 4u) << 3) |
                   (((x ^ y) & 0x18u) << 3) | (((x ^ (y << 1)) & 0x40u) << 2) |
                   (((x ^ (y >> 1)) & 0x20u) << 4) | ((y & 8u) << 7) |
                   ((x & 16u) << 7) | ((y & 64u) << 6) | ((x & 0x1c0u) << 7);
    return SCAN_BASE + (uint64_t)(tile + bit) * 4u;
}

static bool scan_capture, scan_default_aa, scan_events;
static unsigned scan_close_after;
static unsigned scan_draws;
static bool scan_idle, scan_queue, scan_queue_released;
static pthread_mutex_t scan_queue_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t scan_queue_changed = PTHREAD_COND_INITIALIZER;
static unsigned scan_dcb_case;
static bool scan_dcb_close, scan_dcb_close_started;
static bool scan_dcb_final_entered, scan_dcb_final_returned, scan_dcb_blocked, scan_dcb_wrong_pixel;
static rl_window scan_window;
static const rl_window_backend scan_backend;

static int scan_fake_init(void) { return 0; }
static void scan_fake_wake(void) {}

static void scan_queue_unblock(bool *held)
{
    if (!*held)
        return;
    pthread_mutex_lock(&scan_queue_lock);
    scan_queue_released = true;
    pthread_cond_broadcast(&scan_queue_changed);
    pthread_mutex_unlock(&scan_queue_lock);
    *held = false;
}

static void *scan_release_wait(void *arg)
{
    unsigned mode = *(unsigned *)arg;
    rl_sleep_ns(50000000);
    if (mode == 21) {
        bool held = true;
        scan_queue_unblock(&held);
    } else if (mode == 22) {
        const rl_orbis_hle *close_port = rl_orbis_hle_find(table_nid("sceVideoOutClose"));
        close_port->fn(&(rl_orbis_call){ .a = { 1 } });
    } else {
        rl_orbis_videoout_reset();
    }
    return NULL;
}

static rl_window *scan_fake_open(const char *title, uint32_t width, uint32_t height)
{
    (void)title;
    (void)width;
    (void)height;
    scan_window = (rl_window){ .b = &scan_backend };
    return &scan_window;
}

static void scan_fake_draw(rl_window *win, const uint8_t *rgb, uint32_t w, uint32_t h, uint32_t dw, uint32_t dh)
{
    (void)win;
    (void)rgb;
    (void)w;
    (void)h;
    (void)dw;
    (void)dh;
    unsigned draws = __atomic_add_fetch(&scan_draws, 1, __ATOMIC_RELEASE);
    if (scan_dcb_case == 3) {
        if (rgb[0] != (draws - 1) % 16)
            __atomic_store_n(&scan_dcb_wrong_pixel, true, __ATOMIC_RELEASE);
        if (draws == 1) {
            uint64_t end = rl_clock_ns() + 2000000000;
            while (!__atomic_load_n(&scan_dcb_final_entered, __ATOMIC_ACQUIRE) && rl_clock_ns() < end)
                rl_sleep_ns(1000000);
            if (__atomic_load_n(&scan_dcb_final_entered, __ATOMIC_ACQUIRE)) {
                rl_sleep_ns(150000000);
                __atomic_store_n(&scan_dcb_blocked, !__atomic_load_n(&scan_dcb_final_returned, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
                if (scan_dcb_close) {
                    __atomic_store_n(&scan_dcb_close_started, true, __ATOMIC_RELEASE);
                    end = rl_clock_ns() + 2000000000;
                    while (!__atomic_load_n(&scan_dcb_final_returned, __ATOMIC_ACQUIRE) && rl_clock_ns() < end)
                        rl_sleep_ns(1000000);
                }
            }
        }
    }
    if (scan_queue && draws == 1) {
        pthread_mutex_lock(&scan_queue_lock);
        pthread_cond_broadcast(&scan_queue_changed);
        while (!scan_queue_released)
            pthread_cond_wait(&scan_queue_changed, &scan_queue_lock);
        pthread_mutex_unlock(&scan_queue_lock);
    }
    if (scan_close_after == 2 && draws == 2) {
        uint64_t end = rl_clock_ns() + 1000000000;
        while (!__atomic_load_n(&scan_window.close_requested, __ATOMIC_ACQUIRE) && rl_clock_ns() < end)
            rl_sleep_ns(1000000);
    }
}

static void scan_close_hook(uint32_t status)
{
    rl_orbis_videoout_reset();
    uint64_t end = rl_clock_ns() + 2000000000;
    while (!__atomic_load_n(&scan_dcb_final_returned, __ATOMIC_ACQUIRE) && rl_clock_ns() < end)
        rl_sleep_ns(1000000);
    if (!__atomic_load_n(&scan_dcb_final_returned, __ATOMIC_ACQUIRE))
        _Exit(43);
    fputs("command flip returned during window close\n", stderr);
    _Exit((int)status);
}

static void scan_fake_loop(bool (*done)(void *), void *user)
{
    bool fired = false;
    while (!done(user)) {
        bool idle = __atomic_load_n(&scan_idle, __ATOMIC_ACQUIRE);
        unsigned draws = __atomic_load_n(&scan_draws, __ATOMIC_ACQUIRE);
        if (scan_dcb_close && !fired && __atomic_load_n(&scan_dcb_close_started, __ATOMIC_ACQUIRE)) {
            rl_set_exit_hook(scan_close_hook);
            rl_window_emit(&scan_window, RL_WINDOW_CLOSE);
            fired = true;
        }
        if (scan_close_after && !fired && (scan_close_after == 1 ? idle : draws >= scan_close_after)) {
            fputs("fake window requested close\n", stderr);
            __atomic_store_n(&scan_window.close_requested, true, __ATOMIC_RELEASE);
            fired = true;
        }
        rl_sleep_ns(1000000);
    }
}

static const rl_window_backend scan_backend = {
    .name = "scanout-test", .init = scan_fake_init, .run = scan_fake_loop, .wake = scan_fake_wake,
    .open = scan_fake_open, .present_rgb = scan_fake_draw,
};

static uint64_t video_register_sets(rl_ctx *c, uint8_t *mem, uint64_t handle)
{
    const uint32_t sizes[][3] = { {3840, 2160, 32}, {2560, 1440, 16}, {1920, 1080, 10}, {1280, 720, 4} };
    uint64_t addr = SCAN_BASE;
    c->r[RL_X64_RSP] -= 24;
    rl_st64(mem, c->r[RL_X64_RSP], 0);
    rl_st64(mem, c->r[RL_X64_RSP] + 8, 0);
    for (unsigned set = 0; set < 4; ++set) {
        c->r[RL_X64_RDI] = SCAN_ATTR;
        c->r[RL_X64_RSI] = set == 3 && scan_dcb_case == 19 ? UINT64_C(0x8000000022000000) : UINT64_C(0x8000000000000000);
        c->r[RL_X64_RDX] = 0;
        c->r[RL_X64_RCX] = sizes[set][0];
        c->r[RL_X64_R8] = sizes[set][1];
        c->r[RL_X64_R9] = 0;
        CALL_SLOT(SLOT_VIDEO_ATTR, CODE + 0x720, CODE + 0x710);
        for (unsigned i = 0; i < 5; ++i) {
            rl_st64(mem, DATA + 0xa00 + i * 32, addr);
            addr += sizes[set][2] << 20;
        }
        c->r[RL_X64_RDI] = handle;
        c->r[RL_X64_RSI] = set;
        c->r[RL_X64_RDX] = set * 5 + (set == 1 && scan_dcb_case == 20);
        c->r[RL_X64_RCX] = DATA + 0xa00;
        c->r[RL_X64_R8] = 5;
        c->r[RL_X64_R9] = SCAN_ATTR;
        CALL_SLOT(SLOT_VIDEO_BUFFERS, CODE + 0x730, CODE + 0x720);
        if (c->r[RL_X64_RAX] != (set == 3 ? 0x80290001u : 0))
            return rl_guest_fatal(c, "test", "register set %u", set);
        for (unsigned i = 0; i < 16; ++i)
            if (!rl_orbis_videoout_wait_buffer(i) != (i < 15 && i < (set + 1) * 5))
                return rl_guest_fatal(c, "test", "set %u changed wrong slot %u", set, i);
    }
    c->r[RL_X64_RSP] += 24;
    c->r[RL_X64_RDI] = 39;
    CALL_SLOT(SLOT_EXIT, CODE + 0x7e0, CODE + 0x730);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static uint64_t video_scanout_fn(rl_ctx *c, uint8_t *mem)
{
    const uint64_t marker = scan_events ? UINT64_C(0xffffffff87654321) : UINT64_C(0x123456789abcdef0);
    const uint64_t cookie = UINT64_C(0x1234abcdfedc5678);
    uint64_t queue = 0;
    uint64_t stack = c->r[RL_X64_RSP];
    c->r[RL_X64_RDI] = 0xff;
    c->r[RL_X64_RSI] = 0;
    c->r[RL_X64_RDX] = 0;
    c->r[RL_X64_RCX] = 0;
    CALL_SLOT(SLOT_VIDEO_OPEN, CODE + 0x710, CODE + 0x700);
    uint64_t handle = c->r[RL_X64_RAX];
    if (scan_dcb_case >= 18 && scan_dcb_case <= 20)
        return video_register_sets(c, mem, handle);
    c->r[RL_X64_RDI] = SCAN_ATTR;
    c->r[RL_X64_RSI] = UINT64_C(0x8000000022000000);
    c->r[RL_X64_RDX] = 0;
    bool reuse = scan_dcb_case >= 21 && scan_dcb_case <= 23;
    bool burst = scan_dcb_case == 3 || reuse;
    c->r[RL_X64_RCX] = SCAN_W;
    c->r[RL_X64_R8] = SCAN_H;
    c->r[RL_X64_R9] = 0;
    c->r[RL_X64_RSP] = stack - 24;
    rl_st64(mem, stack - 24, 0);
    rl_st64(mem, stack - 16, 0);
    for (unsigned i = 0; i < 96; ++i)
        rl_st8(mem, SCAN_ATTR + i, 0x5a);
    CALL_SLOT(SLOT_VIDEO_ATTR, CODE + 0x720, CODE + 0x710);
    if (rl_ld32(mem, SCAN_ATTR + 4) != 0 || rl_ld32(mem, SCAN_ATTR + 12) != SCAN_W ||
        rl_ld32(mem, SCAN_ATTR + 16) != SCAN_H || rl_ld64(mem, SCAN_ATTR + 32) != UINT64_C(0x8000000022000000))
        return rl_guest_fatal(c, "test", "buffer attribute fields are misplaced");
    for (unsigned i = 80; i < 96; ++i)
        if (rl_ld8(mem, SCAN_ATTR + i) != 0x5a)
            return rl_guest_fatal(c, "test", "buffer attribute overwrote its 80-byte record");
    c->r[RL_X64_RDI] = handle;
    c->r[RL_X64_RSI] = 0;
    bool encode = scan_dcb_case >= 11;
    uint32_t index = encode ? (uint32_t)(scan_dcb_case == 12) : burst ? 0 : scan_dcb_case ? 4 : 2;
    if (scan_dcb_case >= 15 && scan_dcb_case <= 17)
        index = scan_dcb_case - 13;
    c->r[RL_X64_RDX] = index;
    c->r[RL_X64_RCX] = SCAN_DESC;
    c->r[RL_X64_R8] = burst ? 16 : 1;
    c->r[RL_X64_R9] = SCAN_ATTR;
    for (unsigned i = 0; i < c->r[RL_X64_R8]; ++i)
        rl_st64(mem, (burst ? DATA + 0xa00 : SCAN_DESC) + i * 32u, SCAN_BASE + i * 0x40000u);
    if (burst)
        c->r[RL_X64_RCX] = DATA + 0xa00;
    CALL_SLOT(SLOT_VIDEO_BUFFERS, CODE + 0x730, CODE + 0x720);
    c->r[RL_X64_RSP] = stack;
    if (c->r[RL_X64_RAX] != 0)
        return rl_guest_fatal(c, "test", "sceVideoOutRegisterBuffers2 failed");
    if (scan_dcb_case >= 7 && index != 2 && index != 3) {
        const uint32_t expected[] = {
            0xc0017904, 0x342, 0xcb000000 | index, 0xc0079300, 0x06000113, 0x800040a0 + 8 * index, 0xc, 0,
            0, UINT32_MAX, UINT32_MAX, 0x40, 0xc0017904, 0x342, 0xcb000020 | index, 0xc00f1000,
        };
        for (unsigned i = 0; i < 4; ++i)
            rl_st64(mem, SCAN_DCB_DESC + i * 8, SCAN_DCB_WORDS + (i % 2 ? 128 : 0));
        for (unsigned i = 0; i <= 32; ++i)
            rl_st32(mem, SCAN_DCB_WORDS + i * 4, 0xa5a5a5a5);
        c->r[RL_X64_RDI] = SCAN_DCB_DESC;
        c->r[RL_X64_RSI] = handle;
        c->r[RL_X64_RDX] = index;
        c->r[RL_X64_RCX] = c->r[RL_X64_R8] = c->r[RL_X64_R9] = 0;
        CALL_SLOT(DATA + 0x360, CODE + 0x740, CODE + 0x730);
        if (c->r[RL_X64_RAX] != SCAN_DCB_WORDS || rl_ld64(mem, SCAN_DCB_DESC + 16) != SCAN_DCB_WORDS + 128)
            return rl_guest_fatal(c, "test", "AGC wait cursor");
        for (unsigned i = 0; i <= 32; ++i)
            if (rl_ld32(mem, SCAN_DCB_WORDS + i * 4) != (i < 16 ? expected[i] : 0xa5a5a5a5))
                return rl_guest_fatal(c, "test", "AGC wait word %u", i);
        pthread_t release;
        bool held __attribute__((cleanup(scan_queue_unblock))) = scan_dcb_case == 21;
        if (reuse) {
            if (rl_orbis_videoout_command_flip(1, 1) || rl_orbis_videoout_command_flip(0, 2) ||
                rl_orbis_videoout_command_flip(1, 3) || rl_orbis_videoout_wait_buffer(4))
                return rl_guest_fatal(c, "test", "available buffer blocked by unrelated flips");
            if (pthread_create(&release, NULL, scan_release_wait, &scan_dcb_case))
                return rl_guest_fatal(c, "test", "cannot release buffer wait");
            if (scan_dcb_case != 21) {
                uint64_t start = rl_clock_ns();
                const char *failure = rl_orbis_videoout_wait_buffer(1);
                if (pthread_join(release, NULL) || !failure || !strstr(failure, "port closure") ||
                    rl_clock_ns() - start >= UINT64_C(2000000000))
                    return rl_guest_fatal(c, "test", "buffer wait not cancelled by close or shutdown");
                c->r[RL_X64_RDI] = 39;
                CALL_SLOT(SLOT_EXIT, CODE + 0x7e0, CODE + 0x7c0);
                return rl_guest_fatal(c, "test", "_exit returned");
            }
        }
        if (scan_dcb_case == 10) {
            c->r[RL_X64_RDI] = handle;
            c->r[RL_X64_RSI] = index;
            c->r[RL_X64_RDX] = 1;
            c->r[RL_X64_RCX] = marker;
            CALL_SLOT(SLOT_VIDEO_FLIP, CODE + 0x740, CODE + 0x730);
            if (c->r[RL_X64_RAX])
                return rl_guest_fatal(c, "test", "prior flip submission");
        }
        if (scan_dcb_case == 8)
            rl_st32(mem, SCAN_DCB_WORDS + 20, 0x800040a0);
        rl_st32(mem, SCAN_DCB_DESC + 8, scan_dcb_case == 9 ? 31 : 32);
        c->r[RL_X64_RDI] = SCAN_DCB_DESC;
        CALL_SLOT(SLOT_SCAN_DCB, CODE + 0x740, CODE + 0x730);
        if (c->r[RL_X64_RAX])
            return rl_guest_fatal(c, "test", "AGC wait submission");
        if (reuse) {
            c->r[RL_X64_RDI] = handle;
            c->r[RL_X64_RSI] = SCAN_STATUS;
            CALL_SLOT(SLOT_VIDEO_STATUS, CODE + 0x7a0, CODE + 0x740);
            if (pthread_join(release, NULL) || c->r[RL_X64_RAX] || rl_ld64(mem, SCAN_STATUS) != 3 ||
                rl_ld32(mem, SCAN_STATUS + 52) || rl_orbis_videoout_wait_buffer(0))
                return rl_guest_fatal(c, "test", "AGC wait did not await reuse after replacement");
            c->r[RL_X64_RDI] = 39;
            CALL_SLOT(SLOT_EXIT, CODE + 0x7e0, CODE + 0x7c0);
            return rl_guest_fatal(c, "test", "_exit returned");
        }
    }
    if (scan_dcb_case == 6) {
        c->r[RL_X64_RDI] = handle;
        c->r[RL_X64_RSI] = OUTPUT_STATUS;
        rl_st64(mem, OUTPUT_STATUS, UINT64_C(0x5af7b12c28d409e3));
        CALL_SLOT(SLOT_VIDEO_OUTPUT_STATUS, CODE + 0x765, CODE + 0x730);
        return rl_guest_fatal(c, "test", "registered output status unexpectedly returned");
    }
    if (scan_events) {
        rl_st32(mem, SCAN_QUEUE_NAME, UINT32_C(0x0074756f));
        c->r[RL_X64_RDI] = SCAN_QUEUE;
        c->r[RL_X64_RSI] = SCAN_QUEUE_NAME;
        CALL_SLOT(SLOT_QUEUE_CREATE, CODE + 0x780, CODE + 0x730);
        if (c->r[RL_X64_RAX] != 0)
            return rl_guest_fatal(c, "test", "sceKernelCreateEqueue failed");
        queue = rl_ld64(mem, SCAN_QUEUE);
        c->r[RL_X64_RDI] = queue;
        c->r[RL_X64_RSI] = handle;
        c->r[RL_X64_RDX] = cookie;
        CALL_SLOT(SLOT_VIDEO_ADD, CODE + 0x790, CODE + 0x780);
        if (c->r[RL_X64_RAX] != 0)
            return rl_guest_fatal(c, "test", "sceVideoOutAddFlipEvent failed");
    }
    if (burst) {
        for (unsigned i = 0; i < 16; ++i)
            rl_st32(mem, SCAN_BASE + i * 0x40000u, 0xff800000u | i);
    } else {
        for (uint32_t y = 0; y < SCAN_H; ++y)
            for (uint32_t x = 0; x < SCAN_W; ++x)
                rl_st32(mem, scan_reference_address(x, y), scan_color(x, y));
    }
    if (scan_dcb_case) {
        uint32_t words[64] = {
            0xc0027904, 0x342, 0xc7010121, 0,
            0xc0043704, 0x06010000, 0xc343, 0, (uint32_t)marker, (uint32_t)(marker >> 32),
            0xc0064900, 0x06200504, 0x42010000, 0x800040c0, 0xc, 1, 0, 0x0800010b,
            0xc02c1000,
        };
        if (scan_dcb_case == 2)
            words[13] += 8;
        for (unsigned flip = 0; flip < (burst ? 17u : 1u); ++flip) {
            if (burst) {
                words[2] = 0xc7010101u + 8 * (flip % 16);
                words[8] = (uint32_t)(marker + flip);
                words[13] = 0x800040a0u + 8 * (flip % 16);
                words[17] = 0x08000101u + flip;
            }
            for (unsigned i = 0; i < 64; ++i)
                rl_st32(mem, SCAN_DCB_WORDS + i * 4u, i >= 19 ? 0xdeadbeefu ^ i : words[i]);
            if (encode) {
                words[2] = 0xc7010101 + 8 * index;
                words[13] = 0x800040a0 + 8 * index;
                unsigned calls = scan_dcb_case == 13 ? 11 : 10;
                for (unsigned seq = 1; seq <= calls; ++seq) {
                    for (unsigned i = 0; i < 4; ++i)
                        rl_st64(mem, SCAN_DCB_DESC + i * 8, SCAN_DCB_WORDS + (i % 2 ? 256 : 0));
                    for (unsigned i = 0; i < 19; ++i)
                        rl_st32(mem, SCAN_DCB_WORDS + 4 * i, 0xabababab);
                    c->r[RL_X64_RDI] = SCAN_DCB_DESC;
                    c->r[RL_X64_RSI] = handle;
                    c->r[RL_X64_RDX] = index;
                    c->r[RL_X64_RCX] = scan_dcb_case == 14 ? 2 : 1;
                    c->r[RL_X64_R8] = marker;
                    c->r[RL_X64_R9] = 0;
                    CALL_SLOT(DATA + 0x368, CODE + 0x740, CODE + 0x730);
                    if (c->r[RL_X64_RAX] != SCAN_DCB_WORDS || rl_ld64(mem, SCAN_DCB_DESC + 16) != SCAN_DCB_WORDS + 256)
                        return rl_guest_fatal(c, "test", "AGC flip cursor");
                    words[17] = 0x08000100 + seq;
                    for (unsigned i = 0; i < 64; ++i)
                        if (rl_ld32(mem, SCAN_DCB_WORDS + i * 4) != (i < 19 ? words[i] : (0xdeadbeefu ^ i)))
                            return rl_guest_fatal(c, "test", "AGC flip word %u", i);
                }
            }
            rl_st64(mem, SCAN_DCB_DESC, SCAN_DCB_WORDS);
            rl_st32(mem, SCAN_DCB_DESC + 8, 64);
            if (flip == 16) {
                c->r[RL_X64_RDI] = handle;
                c->r[RL_X64_RSI] = SCAN_STATUS;
                CALL_SLOT(SLOT_VIDEO_STATUS, CODE + 0x7a0, CODE + 0x740);
                if (c->r[RL_X64_RAX] || rl_ld64(mem, SCAN_STATUS) || rl_ld32(mem, SCAN_STATUS + 52) != 16 ||
                    __atomic_load_n(&scan_draws, __ATOMIC_ACQUIRE) != 1)
                    return rl_guest_fatal(c, "test", "first present did not hold sixteen command flips: rc=%u, retired=%u, pending=%u, draws=%u",
                                          (unsigned)c->r[RL_X64_RAX], (unsigned)rl_ld64(mem, SCAN_STATUS),
                                          rl_ld32(mem, SCAN_STATUS + 52), __atomic_load_n(&scan_draws, __ATOMIC_ACQUIRE));
                __atomic_store_n(&scan_dcb_final_entered, true, __ATOMIC_RELEASE);
            }
            c->r[RL_X64_RDI] = SCAN_DCB_DESC;
            CALL_SLOT(SLOT_SCAN_DCB, CODE + 0x740, CODE + 0x730);
            if (c->r[RL_X64_RAX])
                return rl_guest_fatal(c, "test", "command flip submission failed");
            if (burst && !flip) {
                uint64_t end = rl_clock_ns() + 5000000000;
                while (!__atomic_load_n(&scan_draws, __ATOMIC_ACQUIRE) && rl_clock_ns() < end)
                    rl_sleep_ns(1000000);
            }
        }
        if (scan_dcb_case == 4) {
            const uint32_t wait_label[] = { 0xc0053c00, 0x13, words[13], words[14], 1, UINT32_MAX, 4 };
            for (unsigned i = 0; i < sizeof wait_label / sizeof wait_label[0]; ++i)
                rl_st32(mem, SCAN_DCB_WORDS + i * 4u, wait_label[i]);
            rl_st32(mem, SCAN_DCB_DESC + 8, sizeof wait_label / sizeof wait_label[0]);
            c->r[RL_X64_RDI] = SCAN_DCB_DESC;
            CALL_SLOT(SLOT_SCAN_DCB, CODE + 0x740, CODE + 0x730);
        }
    } else {
        c->r[RL_X64_RDI] = handle;
        c->r[RL_X64_RSI] = index;
        c->r[RL_X64_RDX] = 1;
        c->r[RL_X64_RCX] = marker;
        CALL_SLOT(SLOT_VIDEO_FLIP, CODE + 0x740, CODE + 0x730);
    }
    if (c->r[RL_X64_RAX] != 0)
        return rl_guest_fatal(c, "test", "sceVideoOutSubmitFlip failed");
    if (burst) {
        __atomic_store_n(&scan_dcb_final_returned, true, __ATOMIC_RELEASE);
        if (scan_dcb_close) {
            uint64_t end = rl_clock_ns() + 3000000000;
            while (rl_clock_ns() < end)
                rl_sleep_ns(1000000);
            return rl_guest_fatal(c, "test", "window close did not end the program");
        }
        uint64_t completed = 0;
        for (unsigned i = 0; i < 32 && completed < 17; ++i) {
            c->r[RL_X64_RDI] = handle;
            CALL_SLOT(SLOT_VIDEO_VBLANK, CODE + 0x7b0, CODE + 0x740);
            c->r[RL_X64_RDI] = handle;
            c->r[RL_X64_RSI] = SCAN_STATUS;
            CALL_SLOT(SLOT_VIDEO_STATUS, CODE + 0x7c0, CODE + 0x7b0);
            completed = rl_ld64(mem, SCAN_STATUS);
            if (c->r[RL_X64_RAX] || !completed || completed > 17 || rl_ld64(mem, SCAN_STATUS + 24) != marker + completed - 1)
                return rl_guest_fatal(c, "test", "command flips did not retire in order");
        }
        if (completed != 17 || rl_ld32(mem, SCAN_STATUS + 52) || __atomic_load_n(&scan_draws, __ATOMIC_ACQUIRE) != 17 ||
            !__atomic_load_n(&scan_dcb_blocked, __ATOMIC_ACQUIRE) || __atomic_load_n(&scan_dcb_wrong_pixel, __ATOMIC_ACQUIRE))
            return rl_guest_fatal(c, "test", "full command queue did not block and present every frame in order");
        c->r[RL_X64_RDI] = 39;
        CALL_SLOT(SLOT_EXIT, CODE + 0x7e0, CODE + 0x7c0);
        return rl_guest_fatal(c, "test", "_exit returned");
    }
    if (scan_queue) {
        bool held __attribute__((cleanup(scan_queue_unblock))) = true;
        pthread_mutex_lock(&scan_queue_lock);
        while (!__atomic_load_n(&scan_draws, __ATOMIC_ACQUIRE))
            pthread_cond_wait(&scan_queue_changed, &scan_queue_lock);
        pthread_mutex_unlock(&scan_queue_lock);
        for (unsigned i = 1; i <= 16; ++i) {
            c->r[RL_X64_RDI] = handle;
            c->r[RL_X64_RSI] = 2;
            c->r[RL_X64_RDX] = 1;
            c->r[RL_X64_RCX] = marker + i;
            CALL_SLOT(SLOT_VIDEO_FLIP, CODE + 0x7a0, CODE + 0x740);
            if (c->r[RL_X64_RAX] != (i == 16 ? UINT64_C(0x80290012) : 0))
                return rl_guest_fatal(c, "test", "queue accepted the wrong number of pending flips");
        }
        c->r[RL_X64_RDI] = handle;
        c->r[RL_X64_RSI] = SCAN_STATUS;
        CALL_SLOT(SLOT_VIDEO_STATUS, CODE + 0x7b0, CODE + 0x7a0);
        if (c->r[RL_X64_RAX] || rl_ld64(mem, SCAN_STATUS) != 0 || rl_ld32(mem, SCAN_STATUS + 52) != 16)
            return rl_guest_fatal(c, "test", "full pending count was not reported");
        scan_queue_unblock(&held);
        uint64_t completed = 0;
        for (unsigned i = 0; i < 24 && completed < 16; ++i) {
            c->r[RL_X64_RDI] = handle;
            CALL_SLOT(SLOT_VIDEO_VBLANK, CODE + 0x7c0, CODE + 0x7b0);
            c->r[RL_X64_RDI] = handle;
            c->r[RL_X64_RSI] = SCAN_STATUS;
            CALL_SLOT(SLOT_VIDEO_STATUS, CODE + 0x7d0, CODE + 0x7c0);
            completed = rl_ld64(mem, SCAN_STATUS);
            if (c->r[RL_X64_RAX] || completed > 16 || rl_ld32(mem, SCAN_STATUS + 52) != 16 - completed ||
                (completed && rl_ld64(mem, SCAN_STATUS + 24) != marker + completed - 1))
                return rl_guest_fatal(c, "test", "pending flips did not retire in FIFO order");
        }
        if (completed != 16)
            return rl_guest_fatal(c, "test", "pending flips did not all retire");
        c->r[RL_X64_RDI] = 39;
        CALL_SLOT(SLOT_EXIT, CODE + 0x7e0, CODE + 0x7d0);
        return rl_guest_fatal(c, "test", "_exit returned");
    }
    for (unsigned i = 0; i < 4; ++i) {
        c->r[RL_X64_RDI] = handle;
        CALL_SLOT(SLOT_VIDEO_VBLANK, CODE + 0x750, CODE + 0x740);
        if (c->r[RL_X64_RAX] != 0)
            return rl_guest_fatal(c, "test", "sceVideoOutWaitVblank failed");
    }
    for (unsigned i = 0; i < 128; ++i)
        rl_st8(mem, SCAN_STATUS + i, 0x7d);
    c->r[RL_X64_RDI] = handle;
    c->r[RL_X64_RSI] = SCAN_STATUS;
    CALL_SLOT(SLOT_VIDEO_STATUS, CODE + 0x760, CODE + 0x750);
    bool shown = c->r[RL_X64_RAX] == 0 && rl_ld64(mem, SCAN_STATUS) == 1 &&
                 rl_ld64(mem, SCAN_STATUS + 24) == marker && rl_ld32(mem, SCAN_STATUS + 52) == 0 &&
                 rl_ld32(mem, SCAN_STATUS + 56) == index;
    for (unsigned i = 64; i < 128; ++i)
        if (rl_ld8(mem, SCAN_STATUS + i) != 0x7d)
            return rl_guest_fatal(c, "test", "flip status overwrote its 64-byte record");
    if (scan_close_after) {
        if (scan_close_after == 2 && shown) {
            c->r[RL_X64_RDI] = handle;
            c->r[RL_X64_RSI] = 2;
            c->r[RL_X64_RDX] = 1;
            c->r[RL_X64_RCX] = marker;
            CALL_SLOT(SLOT_VIDEO_FLIP, CODE + 0x780, CODE + 0x760);
        } else if (scan_close_after == 1 && shown) {
            __atomic_store_n(&scan_idle, true, __ATOMIC_RELEASE);
        }
        for (unsigned i = 0; i < 16; ++i) {
            c->r[RL_X64_RDI] = handle;
            CALL_SLOT(SLOT_VIDEO_VBLANK, CODE + 0x790, CODE + 0x780);
        }
    }
    if (scan_events) {
        rl_st32(mem, SCAN_TIMEOUT, 250000);
        c->r[RL_X64_RDI] = queue;
        c->r[RL_X64_RSI] = SCAN_EVENT;
        c->r[RL_X64_RDX] = 1;
        c->r[RL_X64_RCX] = SCAN_EVENT_COUNT;
        c->r[RL_X64_R8] = SCAN_TIMEOUT;
        CALL_SLOT(SLOT_QUEUE_WAIT, CODE + 0x7a0, CODE + 0x760);
        if (c->r[RL_X64_RAX] != 0 || rl_ld32(mem, SCAN_EVENT_COUNT) != 1 ||
            rl_ld64(mem, SCAN_EVENT) != UINT64_C(0x0006010000000000) ||
            rl_ld16(mem, SCAN_EVENT + 8) != 0xfff3 || rl_ld16(mem, SCAN_EVENT + 10) != 0x20 ||
            rl_ld32(mem, SCAN_EVENT + 12) != 0 || (rl_ld64(mem, SCAN_EVENT + 16) >> 16) != (marker & UINT64_C(0xffffffffffff)) ||
            rl_ld64(mem, SCAN_EVENT + 24) != cookie)
            return rl_guest_fatal(c, "test", "flip event record was not delivered");
        c->r[RL_X64_RDI] = SCAN_EVENT;
        CALL_SLOT(SLOT_VIDEO_EVENT_ID, CODE + 0x7b0, CODE + 0x7a0);
        if (c->r[RL_X64_RAX] != 0)
            return rl_guest_fatal(c, "test", "sceVideoOutGetEventId did not return flip");
        c->r[RL_X64_RDI] = SCAN_EVENT;
        CALL_SLOT(SLOT_VIDEO_EVENT_COUNT, CODE + 0x7c0, CODE + 0x7b0);
        if (c->r[RL_X64_RAX] != 1)
            return rl_guest_fatal(c, "test", "sceVideoOutGetEventCount did not return one");
        c->r[RL_X64_RDI] = SCAN_EVENT;
        c->r[RL_X64_RSI] = SCAN_EVENT_DATA;
        CALL_SLOT(SLOT_VIDEO_EVENT_DATA, CODE + 0x7d0, CODE + 0x7c0);
        if (c->r[RL_X64_RAX] != 0 || rl_ld64(mem, SCAN_EVENT_DATA) != marker)
            return rl_guest_fatal(c, "test", "sceVideoOutGetEventData did not restore the signed flip argument");
        c->r[RL_X64_RDI] = queue;
        c->r[RL_X64_RSI] = handle;
        CALL_SLOT(SLOT_VIDEO_DELETE, CODE + 0x7e0, CODE + 0x7d0);
        if (c->r[RL_X64_RAX] != 0)
            return rl_guest_fatal(c, "test", "sceVideoOutDeleteFlipEvent failed");
        c->r[RL_X64_RDI] = handle;
        c->r[RL_X64_RSI] = 2;
        c->r[RL_X64_RDX] = 1;
        c->r[RL_X64_RCX] = 0;
        CALL_SLOT(SLOT_VIDEO_FLIP, CODE + 0x7f0, CODE + 0x7e0);
        if (c->r[RL_X64_RAX] != 0)
            return rl_guest_fatal(c, "test", "second flip did not submit");
        c->r[RL_X64_RDI] = queue;
        c->r[RL_X64_RSI] = SCAN_EVENT;
        c->r[RL_X64_RDX] = 1;
        c->r[RL_X64_RCX] = SCAN_EVENT_COUNT;
        c->r[RL_X64_R8] = SCAN_TIMEOUT;
        CALL_SLOT(SLOT_QUEUE_WAIT, CODE + 0x800, CODE + 0x7f0);
        if ((uint32_t)c->r[RL_X64_RAX] != 0x8002003c || rl_ld32(mem, SCAN_EVENT_COUNT) != 0)
            return rl_guest_fatal(c, "test", "deleted flip event still delivered");
        c->r[RL_X64_RDI] = queue;
        CALL_SLOT(SLOT_QUEUE_CLOSE, CODE + 0x810, CODE + 0x800);
        if (c->r[RL_X64_RAX] != 0)
            return rl_guest_fatal(c, "test", "sceKernelDeleteEqueue failed");
    }
    if (scan_capture && shown) {
        uint32_t w = 0, h = 0;
        uint8_t *picture = rl_present_last_picture(3000, &w, &h);
        shown = picture && w == SCAN_W && h == SCAN_H;
        free(picture);
    }
    if (scan_default_aa && rl_setting_enum("picture.aa") != (uint32_t)rl_setting_choice("picture.aa", "cmaa2"))
        shown = false;
    c->r[RL_X64_RDI] = shown ? 39 : 40;
    CALL_SLOT(SLOT_EXIT, CODE + 0x770, CODE + 0x760);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static uint64_t tls_lookup_fn(rl_ctx *c, uint8_t *mem)
{
    uint64_t index = DATA + 0xa00;
    uint8_t mode = rl_ld8(mem, DATA + 0xa20);
    rl_st64(mem, index, mode == 1 ? 99 : 1);
    rl_st64(mem, index + 8, mode == 2 ? 16 : 2);
    if (mode == 3) {
        uint64_t protected = DATA + RL_ORBIS_PAGE;
        uint64_t hidden[2] = { 1, 2 };
        if (rl_orbis_map_fixed(protected, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE) != 0 ||
            !rl_orbis_write(protected, hidden, sizeof hidden) || rl_orbis_protect(protected, RL_ORBIS_PAGE, 0) != 0)
            return rl_guest_fatal(c, "test", "could not make a protected TLS index");
        index = protected;
    } else if (mode == 4) {
        index = UINT64_MAX;
    }
    c->r[RL_X64_RDI] = index;
    CALL_SLOT(SLOT_MISSING, CODE + 0x910, CODE + 0x900);
    uint64_t addr = c->r[RL_X64_RAX];
    bool valid = addr == c->fs_base - 14 && rl_ld8(mem, addr) == 3 && rl_ld8(mem, addr + 2) == 0;
    if (!mode) {
        uint64_t dtv = rl_ld64(mem, c->fs_base + 8);
        rl_st64(mem, dtv + 8, 0);
        rl_st64(mem, dtv + 16, 0);
        c->r[RL_X64_RDI] = index;
        CALL_SLOT(SLOT_MISSING, CODE + 0x911, CODE + 0x910);
        valid &= c->r[RL_X64_RAX] == addr;
    }
    c->r[RL_X64_RDI] = valid ? 43 : 44;
    CALL_SLOT(SLOT_EXIT, CODE + 0x920, CODE + 0x910);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static uint64_t tls_worker_fn(rl_ctx *c, uint8_t *mem)
{
    uint64_t base = c->fs_base;
    uint64_t dtv = rl_ld64(mem, base + 8);
    bool valid = (base & 31) == 0 && rl_ld64(mem, dtv) == 1 && rl_ld64(mem, dtv + 8) == 3 &&
                 rl_ld64(mem, dtv + 16) == base - 16 && rl_ld64(mem, dtv + 24) == 0 &&
                 rl_ld64(mem, dtv + 32) == base - 64 && rl_ld8(mem, base - 16) == 21 &&
                 rl_ld8(mem, base - 64) == 43 && rl_ld8(mem, base - 63) == 0;
    rl_st8(mem, base - 64, 91);
    c->r[RL_X64_RAX] = valid ? 42 : 1;
    return pop64(c, mem);
}

enum { SLOT_TESS_RING = DATA + 0x700, SLOT_HS_OFFCHIP = DATA + 0x708, TESS_RING_BASE = 0x800000, TESS_RING_BYTES = 0x20000 };

static uint64_t tess_state_fn(rl_ctx *c, uint8_t *mem)
{
    rl_orbis_agc_tess_state initial = rl_orbis_agc_tess_get();
    if (!rl_ld32(mem, DATA + 0x714) &&
        (initial.factor_base != UINT64_C(0xff0000000) || initial.factor_size != 0x20000 || initial.granularity || initial.buffering))
        return rl_guest_fatal(c, "test", "wrong initial tessellation configuration");
    uint64_t base = TESS_RING_BASE + rl_ld32(mem, DATA + 0x710);
    uint32_t size = rl_ld32(mem, DATA + 0x718);
    if (!size)
        size = TESS_RING_BYTES;
    c->r[RL_X64_RDI] = base;
    c->r[RL_X64_RSI] = size;
    CALL_SLOT(SLOT_TESS_RING, CODE + 0xb10, CODE + 0xb00);
    if (c->r[RL_X64_RAX] != 0)
        return rl_guest_fatal(c, "test", "the driver did not accept the mapped tessellation factor ring");
    c->r[RL_X64_RDI] = 7;
    c->r[RL_X64_RSI] = 1023;
    CALL_SLOT(SLOT_HS_OFFCHIP, CODE + 0xb20, CODE + 0xb10);
    if (c->r[RL_X64_RAX] != 0)
        return rl_guest_fatal(c, "test", "the driver did not accept off-chip tessellation parameters");
    rl_orbis_agc_tess_state value = rl_orbis_agc_tess_get();
    if (value.factor_base != base || value.factor_size != size || value.granularity != 3 || value.buffering != 511)
        return rl_guest_fatal(c, "test", "tessellation settings were not retained");
    c->r[RL_X64_RDI] = 44;
    CALL_SLOT(SLOT_EXIT, CODE + 0xb30, CODE + 0xb20);
    return rl_guest_fatal(c, "test", "_exit returned");
}

enum { SLOT_AGC_OWNER = DATA + 0x720, SLOT_AGC_RESOURCE = DATA + 0x728, AGC_OWNER = DATA + 0x780, AGC_RESOURCE = DATA + 0x800 };

static uint64_t agc_resource_fn(rl_ctx *c, uint8_t *mem)
{
    for (unsigned i = 0; i < 128; ++i)
        rl_st8(mem, AGC_OWNER + i, 0xc7);
    c->r[RL_X64_RDI] = AGC_OWNER;
    CALL_SLOT(SLOT_AGC_OWNER, CODE + 0xc10, CODE + 0xc00);
    if ((uint32_t)c->r[RL_X64_RAX] != 0x8a6c9018u)
        return rl_guest_fatal(c, "test", "unexpected retail owner registration result");
    for (unsigned i = 0; i < 128; ++i)
        if (rl_ld8(mem, AGC_OWNER + i) != 0xc7)
            return rl_guest_fatal(c, "test", "refused owner registration changed the output record");
    c->r[RL_X64_RDI] = AGC_RESOURCE;
    c->r[RL_X64_RSI] = 0;
    c->r[RL_X64_RDX] = 0;
    c->r[RL_X64_RCX] = 0;
    c->r[RL_X64_R8] = DATA + 0x880;
    rl_st32(mem, DATA + 0x880, 0x00747374);
    CALL_SLOT(SLOT_AGC_RESOURCE, CODE + 0xc20, CODE + 0xc10);
    if ((uint32_t)c->r[RL_X64_RAX] != 0x8a6c9018u)
        return rl_guest_fatal(c, "test", "unexpected retail resource registration result");
    c->r[RL_X64_RDI] = 45;
    CALL_SLOT(SLOT_EXIT, CODE + 0xc30, CODE + 0xc20);
    return rl_guest_fatal(c, "test", "_exit returned");
}

enum {
    SLOT_DCB_INSTANCES = DATA + 0xd00, SLOT_DCB_INDEX_BASE = DATA + 0xd08, SLOT_DCB_INDEX_COUNT = DATA + 0xd10,
    SLOT_DCB_STALL = DATA + 0xd18, INSTANCE_DCB = DATA + 0xd20, SLOT_DCB_STALL_SIZE = DATA + 0xd48, INSTANCE_WORDS = DATA + 0xd80,
};

static uint64_t agc_dcb_instances_fn(rl_ctx *c, uint8_t *mem)
{
    rl_st64(mem, INSTANCE_DCB, INSTANCE_WORDS);
    rl_st64(mem, INSTANCE_DCB + 8, INSTANCE_WORDS + 48);
    rl_st64(mem, INSTANCE_DCB + 16, INSTANCE_WORDS + 4);
    rl_st64(mem, INSTANCE_DCB + 24, INSTANCE_WORDS + 48);
    for (unsigned i = 0; i < 12; ++i)
        rl_st32(mem, INSTANCE_WORDS + i * 4, 0xace00ff0u + i);
    c->r[RL_X64_RDI] = INSTANCE_DCB;
    c->r[RL_X64_RSI] = 1;
    CALL_SLOT(SLOT_DCB_INSTANCES, CODE + 0xd10, CODE + 0xd00);
    if (c->r[RL_X64_RAX] != INSTANCE_WORDS + 4 || rl_ld64(mem, INSTANCE_DCB + 16) != INSTANCE_WORDS + 12 ||
        rl_ld64(mem, INSTANCE_DCB) != INSTANCE_WORDS || rl_ld64(mem, INSTANCE_DCB + 8) != INSTANCE_WORDS + 48 ||
        rl_ld64(mem, INSTANCE_DCB + 24) != INSTANCE_WORDS + 48 || rl_ld32(mem, INSTANCE_WORDS) != 0xace00ff0u ||
        rl_ld32(mem, INSTANCE_WORDS + 4) != 0xc0002f00u || rl_ld32(mem, INSTANCE_WORDS + 8) != 1 ||
        rl_ld32(mem, INSTANCE_WORDS + 12) != 0xace00ff3u)
        return rl_guest_fatal(c, "test", "the DCB instance-count packet was written incorrectly");
    c->r[RL_X64_RDI] = INSTANCE_DCB;
    c->r[RL_X64_RSI] = 0x12345678;
    CALL_SLOT(SLOT_DCB_INDEX_BASE, CODE + 0xd20, CODE + 0xd10);
    if (c->r[RL_X64_RAX] != INSTANCE_WORDS + 12 || rl_ld32(mem, INSTANCE_WORDS + 12) != 0xc0012600u ||
        rl_ld32(mem, INSTANCE_WORDS + 16) != 0x12345678 || rl_ld32(mem, INSTANCE_WORDS + 20) ||
        rl_ld64(mem, INSTANCE_DCB + 16) != INSTANCE_WORDS + 24)
        return rl_guest_fatal(c, "test", "wrong DCB index-base packet or cursor");
    c->r[RL_X64_RDI] = INSTANCE_DCB;
    c->r[RL_X64_RSI] = 0x1003;
    CALL_SLOT(SLOT_DCB_INDEX_COUNT, CODE + 0xd30, CODE + 0xd20);
    if (c->r[RL_X64_RAX] != INSTANCE_WORDS + 24 || rl_ld32(mem, INSTANCE_WORDS + 24) != 0xc0001300u ||
        rl_ld32(mem, INSTANCE_WORDS + 28) != 0x1003 || rl_ld64(mem, INSTANCE_DCB + 16) != INSTANCE_WORDS + 32)
        return rl_guest_fatal(c, "test", "wrong DCB index-count packet or cursor");
    c->r[RL_X64_RDI] = 0;
    CALL_SLOT(SLOT_DCB_STALL_SIZE, CODE + 0xd40, CODE + 0xd30);
    if (c->r[RL_X64_RAX] != 8)
        return rl_guest_fatal(c, "test", "wrong DCB parser stall size");
    c->r[RL_X64_RDI] = INSTANCE_DCB;
    CALL_SLOT(SLOT_DCB_STALL, CODE + 0xd50, CODE + 0xd40);
    if (c->r[RL_X64_RAX] != INSTANCE_WORDS + 32 || rl_ld32(mem, INSTANCE_WORDS + 32) != 0xc0004200u ||
        rl_ld32(mem, INSTANCE_WORDS + 36) || rl_ld64(mem, INSTANCE_DCB + 16) != INSTANCE_WORDS + 40 ||
        rl_ld32(mem, INSTANCE_WORDS + 40) != 0xace00ffau)
        return rl_guest_fatal(c, "test", "wrong DCB parser stall packet or cursor");
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    if (!p)
        return rl_guest_fatal(c, "test", "could not allocate packet processor");
    bool ok = rl_orbis_pm4_run(p, INSTANCE_WORDS + 4, 9) && rl_orbis_pm4_reg(p, 0xc24d) == 1;
    rl_orbis_pm4_free(p);
    if (!ok)
        return rl_guest_fatal(c, "test", "packet processor rejected DCB state or parser stall");
    c->r[RL_X64_RDI] = 46;
    CALL_SLOT(SLOT_EXIT, CODE + 0xd60, CODE + 0xd50);
    return rl_guest_fatal(c, "test", "_exit returned");
}

enum { SLOT_DCB_CX_DIRECT = DATA + 0xe00, SLOT_DCB_UC_DIRECT = DATA + 0xe08 };

static uint64_t agc_dcb_packed_register_fn(rl_ctx *c, uint8_t *mem)
{
    rl_st64(mem, INSTANCE_DCB, INSTANCE_WORDS);
    rl_st64(mem, INSTANCE_DCB + 8, INSTANCE_WORDS + 24);
    rl_st64(mem, INSTANCE_DCB + 16, INSTANCE_WORDS);
    rl_st64(mem, INSTANCE_DCB + 24, INSTANCE_WORDS + 24);
    c->r[RL_X64_RDI] = INSTANCE_DCB;
    c->r[RL_X64_RSI] = UINT64_C(0x7654321000000200);
    CALL_SLOT(SLOT_DCB_CX_DIRECT, CODE + 0xe10, CODE + 0xe00);
    if (c->r[RL_X64_RAX] != INSTANCE_WORDS || rl_ld64(mem, INSTANCE_DCB + 16) != INSTANCE_WORDS + 12 ||
        rl_ld32(mem, INSTANCE_WORDS) != 0xc0016900u)
        return rl_guest_fatal(c, "test", "wrong packed-context packet or cursor");
    c->r[RL_X64_RDI] = INSTANCE_DCB;
    c->r[RL_X64_RSI] = UINT64_C(0x0000000400000242);
    CALL_SLOT(SLOT_DCB_UC_DIRECT, CODE + 0xe20, CODE + 0xe10);
    if (c->r[RL_X64_RAX] != INSTANCE_WORDS + 12 || rl_ld64(mem, INSTANCE_DCB + 16) != INSTANCE_WORDS + 24 ||
        rl_ld32(mem, INSTANCE_WORDS + 12) != 0xc0017900u)
        return rl_guest_fatal(c, "test", "wrong packed-uconfig packet or cursor");
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    if (!p)
        return rl_guest_fatal(c, "test", "could not allocate packet processor");
    bool ok = rl_orbis_pm4_run(p, INSTANCE_WORDS, 6) && p->packets == 2 &&
              rl_orbis_pm4_reg(p, 0xa200) == 0x76543210 && rl_orbis_pm4_reg(p, 0xc242) == 4;
    rl_orbis_pm4_free(p);
    if (!ok)
        return rl_guest_fatal(c, "test", "packet processor did not apply both emitted register writes");
    c->r[RL_X64_RDI] = 47;
    CALL_SLOT(SLOT_EXIT, CODE + 0xe30, CODE + 0xe20);
    return rl_guest_fatal(c, "test", "_exit returned");
}

enum { SLOT_CB_SH_RANGE = DATA + 0xf00, SH_RANGE_VALUES = DATA + 0xf08 };

static uint64_t agc_cb_sh_range_fn(rl_ctx *c, uint8_t *mem)
{
    rl_st64(mem, INSTANCE_DCB, INSTANCE_WORDS);
    rl_st64(mem, INSTANCE_DCB + 8, INSTANCE_WORDS + 24);
    rl_st64(mem, INSTANCE_DCB + 16, INSTANCE_WORDS + 4);
    rl_st64(mem, INSTANCE_DCB + 24, INSTANCE_WORDS + 24);
    rl_st32(mem, INSTANCE_WORDS, 0x91d);
    rl_st32(mem, INSTANCE_WORDS + 20, 0x92d);
    rl_st32(mem, SH_RANGE_VALUES, 0x11223344);
    rl_st32(mem, SH_RANGE_VALUES + 4, 0x55);
    c->r[RL_X64_RDI] = INSTANCE_DCB;
    c->r[RL_X64_RSI] = 8;
    c->r[RL_X64_RDX] = SH_RANGE_VALUES;
    c->r[RL_X64_RCX] = 2;
    CALL_SLOT(SLOT_CB_SH_RANGE, CODE + 0xf10, CODE + 0xf00);
    if (c->r[RL_X64_RAX] != INSTANCE_WORDS + 4 || rl_ld64(mem, INSTANCE_DCB + 16) != INSTANCE_WORDS + 20 ||
        rl_ld32(mem, INSTANCE_WORDS) != 0x91d || rl_ld32(mem, INSTANCE_WORDS + 20) != 0x92d ||
        rl_ld32(mem, INSTANCE_WORDS + 4) != 0xc0027600u)
        return rl_guest_fatal(c, "test", "wrong shader-register range packet or cursor");
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    if (!p)
        return rl_guest_fatal(c, "test", "could not allocate packet processor");
    bool ok = rl_orbis_pm4_run(p, INSTANCE_WORDS + 4, 4) && p->packets == 1 &&
              rl_orbis_pm4_reg(p, 0x2c08) == 0x11223344 && rl_orbis_pm4_reg(p, 0x2c09) == 0x55;
    rl_orbis_pm4_free(p);
    if (!ok)
        return rl_guest_fatal(c, "test", "packet processor did not apply the shader-register range");
    c->r[RL_X64_RDI] = 48;
    CALL_SLOT(SLOT_EXIT, CODE + 0xf20, CODE + 0xf10);
    return rl_guest_fatal(c, "test", "_exit returned");
}

enum { AV_ALLOC = CODE + 0x320, AV_FREE = CODE + 0x360, AV_CB_LOG = DATA + 0xf00 };

static uint64_t av_alloc_fn(rl_ctx *c, uint8_t *mem)
{
    uint64_t count = rl_ld64(mem, AV_CB_LOG);
    rl_st64(mem, AV_CB_LOG, count + 1);
    rl_st64(mem, AV_CB_LOG + 8, c->r[RL_X64_RDI]);
    rl_st64(mem, AV_CB_LOG + 16, c->r[RL_X64_RSI]);
    rl_st64(mem, AV_CB_LOG + 24, c->r[RL_X64_RDX]);
    c->r[RL_X64_RAX] = DATA + 0x1000 + count * 0x800;
    return pop64(c, mem);
}

static uint64_t timed_reader_fn(rl_ctx *c, uint8_t *mem)
{
    uint64_t rw = c->r[RL_X64_RDI], nid = 0;
    rl_orbis_call k = { .c = c, .mem = mem, .a = { rw, 0xdeadbeef00004e20ull } };
    const rl_orbis_hle *h = rl_orbis_nid_parse("iPtZRWICjrM", &nid) ? rl_orbis_hle_find(nid) : NULL;
    uint64_t start = rl_clock_ns();
    c->r[RL_X64_RAX] = h ? h->fn(&k) : 0xdeadbeef;
    rl_st64(mem, rw + 8, rl_clock_ns() - start);
    return pop64(c, mem);
}

static uint64_t av_free_fn(rl_ctx *c, uint8_t *mem)
{
    rl_st64(mem, AV_CB_LOG + 32, rl_ld64(mem, AV_CB_LOG + 32) + 1);
    rl_st64(mem, AV_CB_LOG + 40, c->r[RL_X64_RDI]);
    rl_st64(mem, AV_CB_LOG + 48, c->r[RL_X64_RSI]);
    return pop64(c, mem);
}

static uint64_t key_worker_fn(rl_ctx *c, uint8_t *mem);
static uint64_t key_destructor_fn(rl_ctx *c, uint8_t *mem);
static uint64_t apr_poll_data(rl_ctx *c, uint8_t *mem);
#ifndef _WIN32
static uint64_t ps5_audio_probe_fn(rl_ctx *c, uint8_t *mem);
#endif

enum { KEY_WORKER = CODE + 0x460, KEY_DESTRUCTOR = CODE + 0x470, KEY_LOG = DATA + 0x1800 };
static uint64_t data_guard_companion_fn(rl_ctx *c, uint8_t *mem)
{
    uint64_t from_main = c->r[RL_X64_RDI];
    uint64_t from_companion = rl_ld64(mem, DATA + 0x980);
    c->r[RL_X64_RAX] = from_main == from_companion &&
                       rl_ld64(mem, from_companion) != 0 && rl_ld64(mem, from_companion + 56) != 0;
    return pop64(c, mem);
}

static uint64_t data_guard_entry_fn(rl_ctx *c, uint8_t *mem)
{
    uint64_t addr = rl_ld64(mem, DATA + 0x978);
    uint64_t valid = rl_orbis_call_guest(c, CODE + 0x8b0, addr, 0, 0);
    c->r[RL_X64_RDI] = valid == 1 && rl_ld64(mem, addr) != 0 ? 43 : 44;
    CALL_SLOT(SLOT_EXIT, CODE + 0x881, CODE + 0x880);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static uint64_t data_import_entry_fn(rl_ctx *c, uint8_t *mem)
{
    uint64_t argv0 = rl_ld64(mem, c->r[RL_X64_RDI] + 8);
    uint64_t name = rl_ld64(mem, DATA + 0x970);
    uint64_t target = rl_ld64(mem, DATA + 0x988);
    uint8_t mode = rl_ld8(mem, DATA + 0x990);
    if (mode) {
        fputs("guest reached the data use\n", stderr);
        if (mode == 1)
            c->r[RL_X64_RAX] = rl_ld64(mem, target + RL_ORBIS_PAGE);
        else
            rl_st64(mem, target + 2 * RL_ORBIS_PAGE + 8, 0x55);
    }
    c->r[RL_X64_RDI] = name == argv0 && rl_ld8(mem, name) == 's' ? 45 : 46;
    CALL_SLOT(SLOT_EXIT, CODE + 0x8c1, CODE + 0x8c0);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static uint64_t wave_replacement_fn(rl_ctx *c, uint8_t *mem)
{
    const uint32_t n = rl_ld32(mem, DATA + 0x4c);
    const uint64_t init_at = WORDS + (n - 1) * 4;
    rl_st64(mem, DCB, WORDS);
    rl_st64(mem, DCB + 8, WORDS + n * 4);
    rl_st64(mem, DCB + 16, WORDS);
    rl_st64(mem, DCB + 24, WORDS + n * 4);
    c->r[RL_X64_RDI] = DCB;
    c->r[RL_X64_RSI] = n == 5 ? 1 : n == 4 ? OUTPUT : 0;
    c->r[RL_X64_RDX] = n == 5 ? 1 : 0;
    c->r[RL_X64_RCX] = n == 5 ? 1 : UINT64_C(0x1234567800008001);
    c->r[RL_X64_R8] = UINT64_C(0x1234567800008001);
    c->r[RL_X64_R9] = UINT64_C(0x1234567800000000);
    CALL_SLOT(SLOT_WRITE, CODE + 0xfa8, CODE + 0xfa0);
    if (c->r[RL_X64_RAX] != WORDS || rl_ld64(mem, DCB + 16) != WORDS + n * 4 || rl_ld32(mem, init_at) != 0x41)
        return rl_guest_fatal(c, "test", "replacement builder changed its packet or cursor");
    fputs("replacement builder emitted 0x41\n", stderr);
    rl_st32(mem, init_at, rl_ld32(mem, DATA + 0x50));
    rl_st64(mem, DCB, WORDS);
    rl_st64(mem, DCB + 8, n);
    c->r[RL_X64_RDI] = DCB;
    CALL_SLOT(SLOT_MISSING, CODE + 0xfb0, CODE + 0xfa8);
    c->r[RL_X64_RDI] = 29;
    CALL_SLOT(SLOT_EXIT, CODE + 0xfb8, CODE + 0xfb0);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static uint64_t download_mkdir_entry(rl_ctx *c, uint8_t *mem)
{
    c->r[RL_X64_RDI] = DATA + 0x100;
    c->r[RL_X64_RSI] = 0777;
    CALL_SLOT(SLOT_MISSING, CODE + 0x818, CODE + 0x810);
    c->r[RL_X64_RDI] = c->r[RL_X64_RAX] ? 93 : 27;
    CALL_SLOT(SLOT_EXIT, CODE + 0x828, CODE + 0x818);
    return rl_guest_fatal(c, "test", "_exit returned");
}

typedef struct {
    uint64_t a[6], stack[7];
    uint32_t packet[8];
    size_t words;
    const char *decode_error;
} stack_packet_case;

static const stack_packet_case *g_stack_packet;

static uint64_t stack_packet_entry(rl_ctx *c, uint8_t *mem)
{
    const stack_packet_case *t = g_stack_packet;
    const uint64_t top = c->r[RL_X64_RSP];
    const uint64_t target = rl_ld64(mem, SLOT_MISSING), ret = CODE + 0x818;
    const uint64_t end = INSTANCE_WORDS + 4 * t->words;
    rl_st64(mem, INSTANCE_DCB, INSTANCE_WORDS);
    rl_st64(mem, INSTANCE_DCB + 8, end);
    rl_st64(mem, INSTANCE_DCB + 16, INSTANCE_WORDS);
    rl_st64(mem, INSTANCE_DCB + 24, end);
    rl_st32(mem, INSTANCE_WORDS + 64, 0x12345678);
    rl_st32(mem, INSTANCE_WORDS + 68, 0x878542cf);
    rl_st32(mem, INSTANCE_WORDS - 4, 0x419);
    rl_st32(mem, end, 0x529);
    for (size_t i = 7; i > 0; --i)
        push64(c, mem, t->stack[i - 1]);
    const uint64_t args_sp = c->r[RL_X64_RSP];
    push64(c, mem, ret);
    c->r[RL_X64_RDI] = t->a[0];
    c->r[RL_X64_RSI] = t->a[1];
    c->r[RL_X64_RDX] = t->a[2];
    c->r[RL_X64_RCX] = t->a[3];
    c->r[RL_X64_R8] = t->a[4];
    c->r[RL_X64_R9] = t->a[5];
    c->pc = target;
    rl_fn f = rl_orbis_miss(c, target);
    const uint64_t next = f(c, mem);
    bool ok = next == ret && c->r[RL_X64_RSP] == args_sp && rl_ld64(mem, args_sp - 8) == ret &&
        c->r[RL_X64_RAX] == INSTANCE_WORDS && rl_ld64(mem, INSTANCE_DCB + 16) == end;
    for (size_t i = 0; i < 7; ++i)
        ok &= rl_ld64(mem, args_sp + 8 * i) == t->stack[i];
    for (size_t i = 0; i < t->words; ++i)
        ok &= rl_ld32(mem, INSTANCE_WORDS + 4 * i) == t->packet[i];
    ok &= rl_ld32(mem, INSTANCE_WORDS - 4) == 0x419 && rl_ld32(mem, end) == 0x529;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    if (p) {
        if (t->packet[0] == 0xc0055000 && t->packet[1]) {
            p->ordered_memory = true;
            ok &= rl_ld32(mem, t->packet[4]) == 0;
        }
        const bool decoded = rl_orbis_pm4_run(p, INSTANCE_WORDS, t->words);
        if (p->ordered_memory)
            ok &= rl_ld32(mem, t->packet[4]) == 0x12345678 && rl_ld32(mem, t->packet[4] + 4) == 0x878542cf;
        ok &= t->decode_error ? !decoded && strstr(p->error, t->decode_error) != NULL : decoded && p->packets == 1;
        rl_orbis_pm4_free(p);
    } else {
        ok = false;
    }
    c->r[RL_X64_RSP] = top;
    c->r[RL_X64_RDI] = ok ? 43 : 98;
    CALL_SLOT(SLOT_EXIT, CODE + 0x830, CODE + 0x818);
    return rl_guest_fatal(c, "test", "_exit returned");
}

enum { MISS_ENTRY = CODE + 0x780, MISS_SITE = MISS_ENTRY + 0x12, MISS_TARGET = CODE + 0x777 };
enum { MISS_JUMP, MISS_CALL, MISS_RET, MISS_TAIL_IMPORT, MISS_BAD_SP, MISS_HOST_RET };

static uint64_t miss_transfer_fn(rl_ctx *c, uint8_t *mem)
{
    switch (rl_ld8(mem, DATA + 0x48)) {
    case MISS_TAIL_IMPORT:
        c->r[RL_X64_RDI] = 57;
        RL_JUMP(rl_ld64(mem, SLOT_EXIT), MISS_SITE);
    case MISS_CALL:
        push64(c, mem, MISS_SITE + 2);
        RL_CALL(MISS_TARGET, MISS_SITE);
    case MISS_RET:
        push64(c, mem, CODE + 0x384);
        push64(c, mem, MISS_TARGET);
        RL_JUMP(pop64(c, mem), MISS_SITE);
    case MISS_HOST_RET:
        push64(c, mem, CODE + 0x384);
        c->pend.pc = MISS_SITE;
        return MISS_TARGET;
    case MISS_BAD_SP:
        c->r[RL_X64_RSP] = UINT64_MAX;
        RL_JUMP(MISS_TARGET, MISS_SITE);
    default:
        push64(c, mem, CODE + 0x384);
        RL_JUMP(MISS_TARGET, MISS_SITE);
    }
}

static const rl_fn_entry g_fns[] = {
    { DTOR_ENTRY, 0x18, 0, dtor_register_probe },
    { DTOR_WORKER, 8, 0, dtor_worker_probe }, { DTOR_CALLBACK, 8, 0, dtor_callback_probe },
    { DTOR_KEY_CALLBACK, 8, 0, dtor_key_callback_probe },
    { TRACE_ENTRY, 8, 0, heap_trace_probe },
    { MODULE_QUERY_ENTRY, 8, 0, module_handle_probe },
    { CODE, 0x80, 0, start_fn },        { CODE + 0x100, 0x20, 0, missing_fn }, { CODE + 0x200, 0x30, 0, computed_fn },
    { CODE + 0x160, 0x20, 0, fusion_probe },
    { CODE + 0x140, 0x20, 0, interpolant_probe },
    { CODE + 0x180, 0x40, 0, argc_fn },
    { CODE + 0x1c0, 0x30, 0, proc_param_fn },
    { CODE + 0x240, 0x38, 0, exit_thread_probe_fn }, { CODE + 0x280, 0x18, 0, exit_worker_fn },
    { CODE + 0x2a0, 0x20, 0, module_stop_probe_fn },
    { CODE + 0x2c0, 8, 0, guard_probe_fn },
    { CODE + 0x2d0, 8, 0, apr_poll_data },
    { CODE + 0x2e0, 0x18, 0, posix_time_fn },
    { CODE + 0x300, 8, 0, handler_fn },
#ifndef _WIN32
    { KSEM_RESTART_HANDLER, 8, 0, ksem_restart_handler_fn },
#endif
    { CODE + 0x340, 8, 0, once_fn }, { CODE + 0x380, 8, 0, counter_fn },
    { CODE + 0x3c0, 8, 0, policy_probe_fn },
    { CODE + 0x3e0, 8, 0, net_errno_probe_fn },
    { CODE + 0x3f0, 8, 0, timed_reader_fn },
    { CODE + 0x3f8, 8, 0, signal_sender_fn },
    { CODE + 0x400, 0x20, 0, gpu_entry },
    { KEY_WORKER, 8, 0, key_worker_fn }, { KEY_DESTRUCTOR, 8, 0, key_destructor_fn },
    { CODE + 0x500, 0x30, 0, submit_fn },
    { CODE + 0x600, 0x50, 0, video_open_fn },
    { CODE + 0x700, 0x80, 0, video_scanout_fn },
    { MISS_ENTRY, 0x20, 0, miss_transfer_fn },
    { CODE + 0x810, 0x20, 0, download_mkdir_entry },
    { CODE + 0x880, 0x10, 0, data_guard_entry_fn },
    { CODE + 0x8b0, 0x10, 0, data_guard_companion_fn },
    { CODE + 0x8c0, 0x10, 0, data_import_entry_fn },
    { CODE + 0x900, 0x30, 0, tls_lookup_fn },
    { CODE + 0x980, 0x30, 0, tls_worker_fn },
    { CODE + 0x9c0, 0x20, 0, coredump_register_fn },
    { CODE + 0xa00, 0x60, 0, video_output_status_fn },
    { CODE + 0xa60, 0x50, 0, video_refusal_fn },
    { CODE + 0xb00, 0x40, 0, tess_state_fn },
    { CODE + 0xc00, 0x40, 0, agc_resource_fn },
    { CODE + 0xd00, 0x70, 0, agc_dcb_instances_fn },
    { CODE + 0xe00, 0x40, 0, agc_dcb_packed_register_fn },
    { CODE + 0xf00, 0x30, 0, agc_cb_sh_range_fn },
    { CODE + 0xfa0, 0x20, 0, wave_replacement_fn },
#ifndef _WIN32
    { CODE + 0xfc0, 0x20, 0, ps5_audio_probe_fn },
#endif
    { AV_ALLOC, 8, 0, av_alloc_fn },
    { AV_FREE, 8, 0, av_free_fn },
};

static rl_unit g_unit;

static void make_unit(void)
{
    memset(&g_unit, 0, sizeof g_unit);
    g_unit.abi_version = RL_ABI_VERSION;
    g_unit.ctx_size = sizeof(rl_ctx);
    g_unit.fn_count = (uint32_t)(sizeof g_fns / sizeof g_fns[0]);
    g_unit.fns = g_fns;
    g_unit.name = "orbis-test";
}

static const uint8_t g_msg[] = "hello\n";
static const uint8_t g_tdata[4] = { 1, 2, 3, 4 };

static rl_orbis_program make_program(const rl_orbis_segment *segs, const rl_orbis_import *imports, size_t nimports, const char *const *argv, int argc)
{
    static const rl_unit *units[1];
    make_unit();
    units[0] = &g_unit;
    return (rl_orbis_program){
        .name = "test",
        .segments = segs,
        .segment_count = 2,
        .entry = CODE,
        .tls_init = TDATA,
        .tls_init_size = 4,
        .tls_size = 16,
        .tls_align = 8,
        .imports = imports,
        .import_count = nimports,
        .units = units,
        .unit_count = 1,
        .code_lo = CODE,
        .code_hi = CODE + 0x1000,
        .argv = argv,
        .argc = argc,
    };
}

static uint8_t g_data[0x1000];

static void fill_segments(rl_orbis_segment segs[2])
{
    memset(g_data, 0, sizeof g_data);
    memcpy(g_data + 0x400, g_msg, 6);
    memcpy(g_data + 0x600, g_tdata, 4);
    segs[0] = (rl_orbis_segment){ CODE, 0x4000, NULL, 0, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC };
    segs[1] = (rl_orbis_segment){ DATA, 0x4000, g_data, sizeof g_data, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE };
}

#ifndef _WIN32
/** @brief Runs fn in a forked child with stdout and stderr in a pipe; the output and how the child ended. */
static int in_child(int (*fn)(void *), void *arg, char *out, size_t n)
{
    int fds[2];
    if (pipe(fds) != 0)
        return -1;
    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1);
        dup2(fds[1], 2);
        int rc = fn(arg);
        fflush(NULL);
        _exit(rc);
    }
    close(fds[1]);
    size_t got = 0;
    for (;;) {
        ssize_t r = read(fds[0], out + got, n - 1 - got);
        if (r <= 0)
            break;
        got += (size_t)r;
        if (got >= n - 1)
            break;
    }
    out[got] = 0;
    close(fds[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1000 + WTERMSIG(st);
}

static int random_unwritable(void *arg)
{
    (void)arg;
    const rl_orbis_hle *h = rl_orbis_hle_find(UINT64_C(0x3c8ee32198f8a5c1));
    rl_orbis_call k = { .a = { DATA + RL_ORBIS_PAGE - 1, 2 } };
    return (int)h->fn(&k);
}

TEST(orbis_random_number_stops_at_an_unwritable_tail)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    char out[2048];
    CHECK_EQ(in_child(random_unwritable, NULL, out, sizeof out), 70);
    CHECK(strstr(out, "sceRandomGetRandomNumber: unwritable destination"));
}

#ifdef __linux__
#include <sched.h>

static _Thread_local bool g_first_submit;
static _Atomic(pthread_mutex_t *) g_submit_gate;
static atomic_bool g_submit_inside, g_submit_contended, g_submit_overlap;
static pthread_t g_submit_worker;
static bool g_exit_during_submit;
static const rl_orbis_hle *g_submit_import;
static _Thread_local int g_wave_lock_notify = -1;

int __real_pthread_mutex_lock(pthread_mutex_t *lock);
int __wrap_pthread_mutex_lock(pthread_mutex_t *lock);
uint64_t __real_rl_orbis_gnm_submit(const rl_orbis_program *p, rl_orbis_call *k);
uint64_t __wrap_rl_orbis_gnm_submit(const rl_orbis_program *p, rl_orbis_call *k);
void __real_rl_orbis_wave_end(void);
void __wrap_rl_orbis_wave_end(void);

/** @brief Release the paused submit only after a contender reaches its still-owned lock. */
int __wrap_pthread_mutex_lock(pthread_mutex_t *lock)
{
    if (g_wave_lock_notify >= 0) {
        int rc = __real_pthread_mutex_lock(lock);
        if (rc)
            return rc;
        (void)write(g_wave_lock_notify, "L", 1);
        for (;;)
            pause();
    }
    if (g_first_submit && !g_submit_gate)
        g_submit_gate = lock;
    else if (g_submit_inside && g_submit_gate == lock) {
        int r = pthread_mutex_trylock(lock);
        if (!r)
            pthread_mutex_unlock(lock);
        if (r == EBUSY)
            g_submit_contended = true;
        else
            g_submit_overlap = true;
    }
    return __real_pthread_mutex_lock(lock);
}

uint64_t __wrap_rl_orbis_gnm_submit(const rl_orbis_program *p, rl_orbis_call *k)
{
    if (!g_first_submit) {
        if (g_submit_inside)
            g_submit_overlap = true;
        return __real_rl_orbis_gnm_submit(p, k);
    }
    g_first_submit = false;
    uint64_t result = __real_rl_orbis_gnm_submit(p, k);
    g_submit_inside = true;
    while (!g_submit_contended && !g_submit_overlap)
        sched_yield();
    g_submit_inside = false;
    return result;
}

void __wrap_rl_orbis_wave_end(void)
{
    if (g_submit_inside)
        g_submit_overlap = true;
    __real_rl_orbis_wave_end();
}

static void *submit_nop(void *arg)
{
    g_first_submit = arg != NULL;
    rl_orbis_call k = { .a = { 1, DCB, DCB + 8 } };
    return g_submit_import->fn(&k) ? &g_submit_worker : NULL;
}

static uint64_t submit_entry(rl_ctx *c, uint8_t *mem)
{
    rl_st64(mem, DCB, WORDS);
    rl_st32(mem, DCB + 8, 4);
    rl_st32(mem, WORDS, 0x80000000);
    if (pthread_create(&g_submit_worker, NULL, submit_nop, &g_submit_worker))
        return rl_guest_fatal(c, "test", "cannot start GNM worker");
    while (!g_submit_inside)
        sched_yield();
    if (!g_exit_during_submit && submit_nop(NULL))
        return rl_guest_fatal(c, "test", "second GNM submit failed");
    c->pend.kind = RL_PEND_RETURN;
    return RL_PENDING;
}

static int run_submit_race(void *arg)
{
    alarm(10);
    g_exit_during_submit = arg != NULL;
    g_submit_import = rl_orbis_hle_find(table_nid("sceGnmSubmitCommandBuffers"));
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_program p = make_program(segs, NULL, 0, NULL, 0);
    const rl_fn_entry entry = { CODE, 0x10, 0, submit_entry };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    void *result;
    if (!g_submit_import || rl_orbis_run(&p) != 1 || pthread_join(g_submit_worker, &result) || result)
        return 1;
    return g_submit_overlap ? 2 : g_submit_contended ? 0 : 3;
}

TEST(orbis_gnm_serializes_submits)
{
    char out[4096];
    int rc = in_child(run_submit_race, NULL, out, sizeof out);
    if (rc)
        fprintf(stderr, "%s", out);
    CHECK_EQ(rc, 0);
}

TEST(orbis_gnm_serializes_exit)
{
    char out[4096];
    int rc = in_child(run_submit_race, out, out, sizeof out);
    if (rc)
        fprintf(stderr, "%s", out);
    CHECK_EQ(rc, 0);
}
#endif

static int gnm_index_access(void *arg)
{
    unsigned which = *(unsigned *)arg;
    const uint64_t dcb = DATA + 32;
    const uint32_t edge = DATA + RL_ORBIS_PAGE;
    uint32_t packets[] = { 0xc0002a00, which == 2, 0xc0042700, which == 5 ? 2 : 3,
                           edge - (which == 3 ? 7 : which == 4 ? 4 : 6), 0, 3, 0 };
    unsigned first = which == 1 ? 2 : 0;
    uint32_t bytes = sizeof packets - first * 4;
    if (rl_orbis_init_space(NULL, false) ||
        rl_orbis_map_fixed(DATA, 2 * RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE) ||
        rl_orbis_protect(edge, RL_ORBIS_PAGE, 0) || !rl_orbis_write(DATA, &dcb, sizeof dcb) ||
        !rl_orbis_write(DATA + 8, &bytes, sizeof bytes) || !rl_orbis_write(dcb, packets + first, bytes))
        return 1;
    rl_orbis_call k = { .a = { 1, DATA, DATA + 8 } };
    rl_orbis_program program = { 0 };
    return (int)rl_orbis_gnm_submit(&program, &k);
}

TEST(orbis_gnm_validates_index_packets_before_render_state)
{
    static const char *const reasons[] = {
        "unsupported CI register", "missing CI INDEX_TYPE", "expected CI 16-bit little-endian indices",
        "misaligned CI index address", "unreadable CI index range", "CI index count exceeds MAX_SIZE",
    };
    for (unsigned i = 0; i < sizeof reasons / sizeof reasons[0]; ++i) {
        char out[4096];
        int rc = in_child(gnm_index_access, &i, out, sizeof out);
        CHECK(rc != 0 && strstr(out, "orbis-pm4") && strstr(out, reasons[i]));
    }
}

static int gnm_array_access(void *arg)
{
    const uint64_t base = DATA, size = DATA + RL_ORBIS_PAGE, dcb = size + RL_ORBIS_PAGE;
    const uint32_t bytes = 4, nop = 0x80000000;
    if (rl_orbis_init_space(NULL, false) ||
        rl_orbis_map_fixed(base, 3 * RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE) ||
        !rl_orbis_write(base, &dcb, sizeof dcb) || !rl_orbis_write(size, &bytes, sizeof bytes) ||
        !rl_orbis_write(dcb, &nop, sizeof nop))
        return 1;
    unsigned which = *(unsigned *)arg;
    if (which && rl_orbis_protect(which == 1 ? base : size, RL_ORBIS_PAGE, 0))
        return 2;
    rl_orbis_call k = { .a = { 1, base, size } };
    rl_orbis_program program = { 0 };
    return (int)rl_orbis_gnm_submit(&program, &k);
}

TEST(orbis_gnm_rejects_unreadable_submit_arrays)
{
    char out[4096];
    for (unsigned i = 0; i < 3; ++i) {
        int rc = in_child(gnm_array_access, &i, out, sizeof out);
        if (!i) {
            CHECK_EQ(rc, 0);
        } else {
            CHECK(rc != 0 && strstr(out, "orbis-gnm") && strstr(out, "unreadable submit array"));
        }
    }
}

typedef struct ampr_guard {
    const char *nid, *reason;
    uint64_t args[6];
    uint32_t used, count, capacity;
    uint64_t buffer;
} ampr_guard;

static uint64_t ampr_before[3];
static const uint64_t ampr_guard_buffer = DATA + 0x800;
static const uint64_t ampr_guard_canary = UINT64_C(0xa5a5a5a5a5a5a5a5);

static void ampr_guard_snapshot(const char *kind, const char *text)
{
    (void)kind;
    (void)text;
    uint64_t obj[3];
    uint64_t words[2];
    if (!rl_orbis_read(DATA, obj, sizeof obj) || memcmp(obj, ampr_before, sizeof obj) ||
        !rl_orbis_read(ampr_guard_buffer, words, sizeof words) ||
        words[0] != ampr_guard_canary || words[1] != ampr_guard_canary)
        _exit(93);
}

static int ampr_guard_child(void *argument)
{
    const ampr_guard *g = argument;
    const rl_orbis_hle *h = ampr_import(g->nid);
    if (!h || rl_orbis_init(NULL) != 0 ||
        rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE) != 0)
        return 91;
    ampr_before[0] = (uint64_t)g->used << 32;
    ampr_before[1] = (uint64_t)g->capacity << 32 | g->count;
    ampr_before[2] = g->buffer;
    const uint64_t words[] = {ampr_guard_canary, ampr_guard_canary};
    if (!rl_orbis_write(DATA, ampr_before, sizeof ampr_before) ||
        !rl_orbis_write(ampr_guard_buffer, words, sizeof words))
        return 92;
    rl_orbis_set_stop_hook(ampr_guard_snapshot);
    rl_orbis_call k = {0};
    memcpy(k.a, g->args, sizeof k.a);
    uint64_t result = h->fn(&k);
    printf("returned 0x%" PRIx64 "\n", result);
    return 94;
}

static void ampr_guard_case(ampr_guard g, const char *name)
{
    char out[4096];
    const int status = in_child(ampr_guard_child, &g, out, sizeof out);
    if (status != 70 || !strstr(out, g.reason))
        fprintf(stderr, "%s: expected %s; child status %d: %s", name, g.reason, status, out);
    CHECK_EQ(status, 70);
    CHECK(strstr(out, "orbis-ampr") && strstr(out, name) && strstr(out, g.reason));
}

TEST(orbis_ps5_amm_give_refuses_only_the_measured_zero_tuple)
{
    const rl_orbis_hle *give = ampr_import("Q07J7XpvhrU");
    CHECK(give != NULL);
    rl_orbis_call k = {0};
    CHECK_EQ(give->fn(&k), UINT32_C(0x80020016));
    for (unsigned i = 0; i < 6; ++i) {
        ampr_guard g = { .nid = "Q07J7XpvhrU", .reason = "unverified direct-memory donation" };
        g.args[i] = i == 5 ? DATA : 1;
        ampr_guard_case(g, "sceAmprAmmGiveDirectMemory");
    }
}

TEST(orbis_ps5_ampr_stops_for_unmeasured_write_operands)
{
    ampr_guard g = { "j0+3uJMxYJY", "unsupported immediate encoding",
                     {DATA, DATA + 0x400}, 0, 0, 32, DATA + 0x800 };
    static const uint32_t values[] = {4, 0x0fffffff, 0xf0000000, 0xfffffffd, UINT32_MAX};
    const char *name = "sceAmprCommandBufferWriteAddress_04_00";
    for (size_t i = 0; i < sizeof values / sizeof values[0]; ++i) {
        g.args[2] = values[i];
        ampr_guard_case(g, name);
    }
    g.args[2] = 0x81234565;
    g.args[3] = 1;
    g.reason = "unsupported write mode";
    ampr_guard_case(g, name);
    g.args[3] = 0;
    g.reason = "unsupported target address";
    g.args[1] = (UINT64_C(1) << 48) | (DATA + 0x400);
    ampr_guard_case(g, name);
    g.args[1] = UINT64_C(1) << 35;
    ampr_guard_case(g, name);
    g.args[1] = 0;
    ampr_guard_case(g, name);
    g.args[1] = DATA + 0x401;
    ampr_guard_case(g, name);
}

TEST(orbis_ps5_ampr_stops_for_unmeasured_write_buffer_state)
{
    const char *name = "sceAmprCommandBufferWriteAddress_04_00";
    ampr_guard g = { "j0+3uJMxYJY", "invalid object address",
                     {0, DATA + 0x400, 0x81234565}, 0, 0, 32, DATA + 0x800 };
    ampr_guard_case(g, name);
    g.args[0] = DATA;
    g.reason = "command buffer is not configured";
    g.buffer = 0;
    ampr_guard_case(g, name);
    g.buffer = DATA + 0x800;
    g.reason = "invalid command buffer state";
    g.used = 36;
    ampr_guard_case(g, name);
    g.used = 2;
    ampr_guard_case(g, name);
    g.used = 0;
    g.count = UINT32_MAX;
    g.reason = "command count would overflow";
    ampr_guard_case(g, name);
    g.count = 0;
    g.buffer = DATA;
    g.reason = "command bytes overlap the object";
    ampr_guard_case(g, name);
    g.buffer = DATA + RL_ORBIS_PAGE;
    g.reason = "command bytes are not writable";
    ampr_guard_case(g, name);
}

TEST(orbis_ps5_ampr_stops_for_unmeasured_set_buffer_inputs)
{
    const char *name = "sceAmprCommandBufferSetBuffer";
    ampr_guard g = { "N-FSPA4S3nI", "invalid object address", {0, DATA + 0x800, 32}, 0, 0, 0, 0 };
    ampr_guard_case(g, name);
    g.args[0] = DATA;
    g.args[1] = DATA;
    g.reason = "backing buffer overlaps the object";
    ampr_guard_case(g, name);
    g.args[1] = DATA + RL_ORBIS_PAGE;
    g.reason = "backing buffer is not writable";
    ampr_guard_case(g, name);
    g.args[1] = DATA + 0x800;
    g.args[2] = 0;
    g.reason = "unsupported capacity";
    ampr_guard_case(g, name);
    g.args[2] = 36;
    ampr_guard_case(g, name);
    g.args[2] = 32;
    g.args[1] = 0;
    g.reason = "unsupported backing buffer address";
    ampr_guard_case(g, name);
    g.args[1] = DATA + 0x801;
    ampr_guard_case(g, name);
    g.args[1] = DATA + 0x800;
    g.buffer = DATA + 0x400;
    g.capacity = 32;
    g.reason = "unsupported buffer replacement";
    ampr_guard_case(g, name);
}

typedef struct run_args {
    const rl_orbis_program *p;
    const char *reports;
} run_args;

static int run_it(void *a)
{
    const run_args *r = a;
    if (r->reports)
        rl_report_set_dir(r->reports);
    return rl_orbis_run(r->p);
}

enum { COMP_A = CODE + 0x10000, COMP_B = CODE + 0x20000, COMP_LOG = DATA + 0xbf0, COMP_MODE = COMP_LOG + 8 };

static uint64_t companion_a_init(rl_ctx *c, uint8_t *mem)
{
    const bool zero_args = !c->r[RL_X64_RDI] && !c->r[RL_X64_RSI] && !c->r[RL_X64_RDX];
    rl_st64(mem, COMP_LOG, rl_ld64(mem, COMP_LOG) * 10 + (zero_args ? 1 : 9));
    c->r[RL_X64_RAX] = 0;
    return pop64(c, mem);
}

static uint64_t companion_b_init(rl_ctx *c, uint8_t *mem)
{
    rl_st64(mem, COMP_LOG, rl_ld64(mem, COMP_LOG) * 10 + 2);
    c->r[RL_X64_RAX] = rl_ld64(mem, COMP_MODE) == 1 ? 17 : 0;
    return pop64(c, mem);
}

static uint64_t companion_b_tls_init(rl_ctx *c, uint8_t *mem)
{
    const uint64_t dtv = rl_ld64(mem, c->fs_base + 8);
    const uint64_t tls = rl_ld64(mem, dtv + 32);
    const bool copied = tls == c->fs_base - 64 && rl_ld8(mem, tls + 2) == 57 && rl_ld8(mem, tls + 3) == 0;
    if (copied)
        rl_st64(mem, COMP_LOG, rl_ld64(mem, COMP_LOG) * 10 + 2);
    c->r[RL_X64_RAX] = copied ? 0 : 17;
    return pop64(c, mem);
}

static uint64_t companion_main(rl_ctx *c, uint8_t *mem)
{
    const uint64_t mode = rl_ld64(mem, COMP_MODE);
    if (mode == 5 || mode == 6 || mode == 12 || mode == 13 || mode == 14) {
        const rl_orbis_hle *load = rl_orbis_hle_find(table_nid("sceSysmoduleLoadModule"));
        rl_orbis_call call = { .c = c, .mem = mem, .a = { 0x0115 } };
        bool loaded = (mode != 14 || rl_ld64(mem, COMP_LOG) == 2) && load && load->fn(&call) == 0;
        if (loaded && (mode == 12 || mode == 14)) {
            const rl_orbis_hle *status = rl_orbis_hle_find(table_nid("sceSysmoduleIsLoaded"));
            loaded = status && status->fn(&call) == 0 && load->fn(&call) == 0 && rl_ld64(mem, COMP_LOG) == (mode == 14 ? 2 : 12);
        }
        c->r[RL_X64_RDI] = loaded ? 43 : 44;
    } else {
        const uint64_t expected = mode < 2 || mode == 15 || mode == 18 ? 12 : mode == 2 || mode == 4 || mode >= 9 ? 1 : 0;
        c->r[RL_X64_RDI] = rl_ld64(mem, COMP_LOG) == expected ? 43 : 44;
    }
    CALL_SLOT(SLOT_EXIT, CODE + 1, CODE);
    return rl_guest_fatal(c, "test", "_exit returned");
}

typedef struct companion_test_run {
    const rl_orbis_program *program;
    const rl_orbis_companion *rows;
    size_t count;
} companion_test_run;

static int run_companion_test(void *arg)
{
    const companion_test_run *run = arg;
    return rl_orbis_run_with_companions(run->program, run->rows, run->count);
}

TEST(orbis_companions_initialize_dependency_first_before_main)
{
    rl_orbis_segment segs[4];
    fill_segments(segs);
    segs[2] = (rl_orbis_segment){ COMP_A, 0x4000, NULL, 0, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC };
    uint8_t b_image[0x110] = { [0x102] = 57 };
    rl_st64(b_image, 0x108, COMP_B);
    segs[3] = (rl_orbis_segment){ COMP_B, 0x4000, b_image, sizeof b_image, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC };
    const rl_fn_entry fns[] = {
        { CODE, 0x10, 0, companion_main }, { COMP_A, 0x10, 0, companion_a_init }, { COMP_B, 0x10, 0, companion_b_init },
        { COMP_B + 0x20, 0x10, RL_FN_FRAGMENT, companion_b_init },
        { COMP_B + 0x40, 0x10, RL_FN_RANGE, companion_b_init },
        { COMP_B + 0x60, 0x10, 0, companion_b_tls_init },
    };
    const rl_unit unit = { .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx),
        .fn_count = sizeof fns / sizeof fns[0], .fns = fns, .name = "companions" };
    const rl_unit *const units[] = { &unit };
    const rl_orbis_import imports[] = { { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" } };
    rl_orbis_program p = make_program(segs, imports, 1, NULL, 0);
    p.segment_count = 4;
    p.units = units;
    p.unit_count = 1;
    p.code_hi = COMP_B + 0x4000;
    const rl_orbis_image_segment ranges[] = {
        { CODE, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC },
        { COMP_A, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC },
        { COMP_B, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC },
    };
    const rl_orbis_image images[] = {
        { .base = CODE, .segments = &ranges[0], .segment_count = 1 },
        { .base = COMP_A, .segments = &ranges[1], .segment_count = 1 },
        { .base = COMP_B, .segments = &ranges[2], .segment_count = 1 },
    };
    p.images = images;
    p.image_count = sizeof images / sizeof images[0];
    const size_t a_dep = 0, b_dep = 1;
    const char *const expected[] = { NULL, "b: initializer returned 17", NULL, "companion dependency cycle",
        "b: initializer is not a mapped lifted entry", "sceSysmoduleLoadModule: bundled module start is not verified",
        "bundled module start is not verified", "a: companion TLS is not initialized", "encrypted or compressed",
        "b: initializer is not a mapped lifted entry", "b: initializer is not a mapped lifted entry",
        "b: init array is not readable companion storage", NULL, "bundled module start is not verified", "a: companion TLS is not initialized",
        NULL, "b: companion TLS is not initialized", "b: companion TLS is not initialized",
        "b: ignoring shared object DT_PREINIT_ARRAY", "b: companion TLS is not initialized" };
    for (size_t i = 0; i < sizeof expected / sizeof expected[0]; i++) {
        rl_orbis_companion rows[] = {
            { .name = "b", .image_base = COMP_B, .entry = COMP_B, .dependencies = &b_dep, .dependency_count = 1, .startup = true },
            { .name = "a", .image_base = COMP_A, .init = COMP_A, .startup = true },
        };
        rl_orbis_tls_template tls[] = {
            { TDATA, 4, 16, 16 }, { COMP_A, 1, 16, 32 }, { COMP_B + 0x100, 3, 32, 64 },
        };
        if (i == 2)
            rows[0].entry = 0;
        else if (i == 3) {
            rows[1].dependencies = &a_dep;
            rows[1].dependency_count = 1;
        } else if (i == 4)
            rows[0].entry++;
        else if (i == 5 || i == 12 || i == 14) {
            rows[0].name = "libSceNpCppWebApi";
            rows[0].sysmodule_id = 0x0115;
            rows[0].startup = i == 14;
            rows[0].entry = 0;
            rows[0].init = COMP_B;
            rows[0].needs_tls = i == 5;
            if (i == 14) {
                rows[0].dependencies = NULL;
                rows[0].dependency_count = 0;
                rows[1].needs_tls = true;
            }
        } else if (i == 7)
            rows[1].needs_tls = true;
        else if (i == 8)
            rows[1].unavailable = "encrypted or compressed";
        else if (i == 9)
            rows[0].entry = COMP_B + 0x20;
        else if (i == 10)
            rows[0].entry = COMP_B + 0x41;
        else if (i == 11) {
            rows[0].entry = 0;
            rows[0].init_array = (rl_orbis_image_range){ COMP_MODE + 8, 8 };
        } else if (i >= 15) {
            rows[0].entry = COMP_B + 0x60;
            rows[0].needs_tls = true;
            rows[0].tls_module_id = i == 16 ? 2 : 3;
            if (i == 17)
                tls[2] = (rl_orbis_tls_template){0};
            else if (i == 18)
                rows[0].preinit = (rl_orbis_image_range){ COMP_B + 0x108, 8 };
            else if (i == 19)
                tls[2].addr = COMP_A;
            p.tls_templates = tls;
            p.tls_count = sizeof tls / sizeof tls[0];
            p.tls_extent = 64;
            p.tls_max_align = 32;
        }
        p.gfx10 = i == 18;
        rl_st64(g_data, COMP_MODE - DATA, i);
        rl_st64(g_data, COMP_MODE + 8 - DATA, COMP_B);
        companion_test_run a = { &p, rows, i == 13 ? 0 : 2 };
        char out[8192];
        int status = in_child(run_companion_test, &a, out, sizeof out);
        const int expected_status = i == 5 || i == 6 || i == 13 ? 70 : 43;
        if (status != expected_status || (expected[i] && !strstr(out, expected[i])))
            fprintf(stderr, "companion test mode %zu\n%s", i, out);
        CHECK_EQ(status, expected_status);
        CHECK(expected[i] ? strstr(out, expected[i]) != NULL : strstr(out, "warn orbis-companion") == NULL);
    }
}

TEST(orbis_ps5_stack_guard_is_initialized_before_both_modules_read_it)
{
    rl_orbis_segment segs[3];
    fill_segments(segs);
    const uint64_t guard = DATA + 2 * RL_ORBIS_PAGE;
    segs[2] = (rl_orbis_segment){ .addr = guard, .size = RL_ORBIS_PAGE, .prot = RL_ORBIS_PROT_READ };
    rl_st64(g_data, 0x978, guard);
    rl_st64(g_data, 0x980, guard);
    const rl_orbis_import imports[] = { { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" } };
    rl_orbis_program p = make_program(segs, imports, 1, NULL, 0);
    p.entry = CODE + 0x880;
    p.segment_count = 3;
    p.stack_guard = guard;
    run_args a = { &p, NULL };
    char out[4096];
    int status = in_child(run_it, &a, out, sizeof out);
    rl_st64(g_data, 0x978, 0);
    rl_st64(g_data, 0x980, 0);
    CHECK_EQ(status, 43);
}

TEST(orbis_ps5_unresolved_data_stops_only_when_accessed)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const uint64_t missing = DATA + 2 * RL_ORBIS_PAGE;
    const uint64_t name = DATA + 0x970;
    const char msg[] = "orbis-data: unresolved data import missing_alpha (api/absent)\n";
    const char other[] = "orbis-data: unresolved data import missing_beta (api/absent)\n";
    const rl_orbis_missing_data objects[] = {
        { missing, 2 * RL_ORBIS_PAGE, msg, sizeof msg - 1 },
        { missing + 2 * RL_ORBIS_PAGE, RL_ORBIS_PAGE, other, sizeof other - 1 },
    };
    const rl_orbis_import imports[] = { { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" } };
    const char *argv[] = { "sample" };
    rl_orbis_program p = make_program(segs, imports, 1, argv, 1);
    p.entry = CODE + 0x8c0;
    p.progname = name;
    p.missing_data = objects;
    p.missing_data_count = sizeof objects / sizeof objects[0];
    run_args a = { &p, NULL };
    char out[4096];
    rl_st64(g_data, 0x988, missing);
    int statuses[3];
    bool named_stop[2];
    for (uint8_t mode = 0; mode < 3; mode++) {
        T_SCOPED_DIR(dir);
        CHECK(t_scoped_dir_make(&dir, "orbis-data-XXXXXX"));
        a.reports = dir.path;
        g_data[0x990] = mode;
        statuses[mode] = in_child(run_it, &a, out, sizeof out);
        if (mode) {
            bool stop_report = false;
            DIR *files = opendir(dir.path);
            CHECK(files != NULL);
            struct dirent *e;
            while ((e = readdir(files))) {
                if (strncmp(e->d_name, "relift-stop-", 12) != 0)
                    continue;
                char path[PATH_MAX + 256], text[1024];
                snprintf(path, sizeof path, "%s/%s", dir.path, e->d_name);
                FILE *file = fopen(path, "rb");
                if (!file)
                    continue;
                text[fread(text, 1, sizeof text - 1, file)] = 0;
                fclose(file);
                stop_report |= strstr(text, mode == 1 ? msg : other) != NULL;
            }
            closedir(files);
            named_stop[mode - 1] = strstr(out, "guest reached the data use") && stop_report;
        }
    }
    rl_st64(g_data, 0x988, 0);
    g_data[0x990] = 0;
    CHECK_EQ(statuses[0], 45);
    CHECK_EQ(statuses[1], 70);
    CHECK_EQ(statuses[2], 70);
    CHECK(named_stop[0] && named_stop[1]);
}

TEST(orbis_ps5_agc_appends_dcb_packets_in_order_at_the_cursor)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import imports[] = {
        { SLOT_DCB_INSTANCES, UINT64_C(0xb520718403f2cad4), "libSceAgc", "libSceAgc" },
        { SLOT_DCB_INDEX_BASE, UINT64_C(0x9787ccf4afcbca4b), "libSceAgc", "libSceAgc" },
        { SLOT_DCB_INDEX_COUNT, UINT64_C(0xf0ddad993de3982f), "libSceAgc", "libSceAgc" },
        { SLOT_DCB_STALL, UINT64_C(0xbb64f60e20398512), "libSceAgc", "libSceAgc" },
        { SLOT_DCB_STALL_SIZE, UINT64_C(0xfaee9d2922d6336a), "libSceAgc", "libSceAgc" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
    p.entry = CODE + 0xd00;
    p.gfx10 = true;
    run_args a = { &p, NULL };
    char out[4096];
    int status = in_child(run_it, &a, out, sizeof out);
    if (status != 46)
        fprintf(stderr, "%s", out);
    CHECK_EQ(status, 46);
}

TEST(orbis_ps5_agc_packed_register_builders_feed_the_packet_processor)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import imports[] = {
        { SLOT_DCB_CX_DIRECT, UINT64_C(0x2c715746b9533c3f), "libSceAgc", "libSceAgc" },
        { SLOT_DCB_UC_DIRECT, UINT64_C(0xc38fddd27eb485da), "libSceAgc", "libSceAgc" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
    p.entry = CODE + 0xe00;
    p.gfx10 = true;
    run_args a = { &p, NULL };
    char out[4096];
    int status = in_child(run_it, &a, out, sizeof out);
    if (status != 47)
        fprintf(stderr, "%s", out);
    CHECK_EQ(status, 47);
}

TEST(orbis_ps5_agc_sh_register_range_builder_feeds_the_packet_processor)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import imports[] = {
        { SLOT_CB_SH_RANGE, UINT64_C(0x9f67c3e00fa96fe8), "libSceAgc", "libSceAgc" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
    p.entry = CODE + 0xf00;
    p.gfx10 = true;
    run_args a = { &p, NULL };
    char out[4096];
    int status = in_child(run_it, &a, out, sizeof out);
    if (status != 48)
        fprintf(stderr, "%s", out);
    CHECK_EQ(status, 48);
}

TEST(orbis_ps5_agc_refuses_retail_resource_registration)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import imports[] = {
        { SLOT_AGC_OWNER, UINT64_C(0x5ff366e4a2d111e8), "libSceAgcDriver", "libSceAgcDriver" },
        { SLOT_AGC_RESOURCE, UINT64_C(0x5b9cf8799ae311ab), "libSceAgcDriver", "libSceAgcDriver" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
    p.entry = CODE + 0xc00;
    p.gfx10 = true;
    run_args a = { &p, NULL };
    char out[4096];
    int status = in_child(run_it, &a, out, sizeof out);
    if (status != 45)
        fprintf(stderr, "%s", out);
    CHECK_EQ(status, 45);
    p.gfx10 = false;
    CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "orbis-nid"));
}

TEST(orbis_ps5_agc_stores_tessellation_configuration)
{
    rl_orbis_segment segs[3];
    fill_segments(segs);
    segs[2] = (rl_orbis_segment){ TESS_RING_BASE, 0x80000, NULL, 0, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE };
    const rl_orbis_import imports[] = {
        { SLOT_TESS_RING, UINT64_C(0x5e5369ee3cc688fa), "libSceAgcDriver", "libSceAgcDriver" },
        { SLOT_HS_OFFCHIP, UINT64_C(0x30ce08652118cad4), "libSceAgcDriver", "libSceAgcDriver" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
    p.entry = CODE + 0xb00;
    p.segment_count = sizeof segs / sizeof segs[0];
    p.gfx10 = true;
    run_args a = { &p, NULL };
    char out[4096];
    int status = in_child(run_it, &a, out, sizeof out);
    if (status != 44)
        fprintf(stderr, "%s", out);
    CHECK_EQ(status, 44);
    const uint32_t size[] = { 0x1b000, 0x3fff8, 0x40000 };
    for (unsigned i = 0; i < sizeof size / sizeof size[0]; ++i) {
        uint32_t offset = i == 1 ? 0x200 : 0;
        memcpy(g_data + 0x710, &offset, sizeof offset);
        memcpy(g_data + 0x718, &size[i], sizeof size[i]);
        status = in_child(run_it, &a, out, sizeof out);
        if (status != 44)
            fprintf(stderr, "%s", out);
        CHECK_EQ(status, 44);
    }
    memset(g_data + 0x710, 0, 12);
    g_data[0x710] = 4;
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 70);
    CHECK(strstr(out, "sceAgcDriverSetTFRing: unsupported ring size, alignment or mapping") != NULL);
    g_data[0x710] = 0;
    g_data[0x714] = 1;
    p.gfx10 = false;
    CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "orbis-nid"));
    g_data[0x714] = 0;
}

TEST(orbis_video_registration_uses_the_profile_specific_layout)
{
    const rl_orbis_hle *linear = rl_orbis_hle_find(table_nid("sceVideoOutRegisterBuffers"));
    const rl_orbis_hle *tiled = rl_orbis_hle_find(table_nid("sceVideoOutRegisterBuffers2"));
    CHECK(linear && linear->profiles == RL_ORBIS_HLE_PS4 && linear->library && !strcmp(linear->library, "libSceVideoOut"));
    CHECK(tiled && tiled->profiles == RL_ORBIS_HLE_PS5 && tiled->library && !strcmp(tiled->library, "libSceVideoOut"));
}

TEST(orbis_ps5_video_open_can_close_and_reopen_primary_output)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_import imports[] = {
        { SLOT_VIDEO_OPEN, 0x529dfa3d393af3b1ull, "libSceVideoOut", "libSceVideoOut" },
        { SLOT_VIDEO_CLOSE, UINT64_C(0xbaab951f8fc3bbbf), "libSceVideoOut", "libSceVideoOut" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
    p.entry = CODE + 0x600;
    p.gfx10 = true;
    run_args a = { &p, NULL };
    char out[2048];
    int status = in_child(run_it, &a, out, sizeof out);
    if (status != 37)
        fprintf(stderr, "%s", out);
    CHECK_EQ(status, 37);
    uint32_t bus = 1;
    memcpy(g_data + 0x80, &bus, sizeof bus);
    CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "orbis-videoout") && strstr(out, "bus"));
    memset(g_data + 0x80, 0, sizeof bus);
    p.gfx10 = false;
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 37);
    p.gfx10 = true;
    imports[0].library = "libSceUnknown";
    CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "orbis-nid"));
}

TEST(orbis_ps5_video_reports_the_initial_output_status)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_import imports[] = {
        { SLOT_VIDEO_OPEN, UINT64_C(0x529dfa3d393af3b1), "libSceVideoOut", "libSceVideoOut" },
        { SLOT_VIDEO_OUTPUT_STATUS, UINT64_C(0xbad3eb55dc62a3ff), "libSceVideoOut", "libSceVideoOut" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
    p.entry = CODE + 0xa00;
    p.gfx10 = true;
    run_args a = { &p, NULL };
    char out[4096];
    int status = in_child(run_it, &a, out, sizeof out);
    if (status != 41)
        fprintf(stderr, "%s", out);
    CHECK_EQ(status, 41);
}

TEST(orbis_ps5_video_refusals_match_console_probes)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_import imports[] = {
        { SLOT_VIDEO_OPEN, UINT64_C(0x529dfa3d393af3b1), "libSceVideoOut", "libSceVideoOut" },
        { SLOT_VIDEO_CLOSE, UINT64_C(0xbaab951f8fc3bbbf), "libSceVideoOut", "libSceVideoOut" },
        { SLOT_MISSING, 0, "libSceVideoOut", "libSceVideoOut" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
    p.entry = CODE + 0xa60;
    p.gfx10 = true;
    run_args a = { &p, NULL };
    const struct { uint64_t nid; uint32_t args[4]; } cases[] = {
        { UINT64_C(0x0818aee26084d430), { 0, 0x80290001, UINT32_MAX, 0 } },
        { UINT64_C(0x0818aee26084d430), { 0, 0x80290001, 30, 0 } },
        { UINT64_C(0x0818aee26084d430), { 0, 0x80290001, 60, 0 } },
        { UINT64_C(0x0818aee26084d430), { 0, 0x80290001, INT32_MAX, 0 } },
        { UINT64_C(0x0818aee26084d430), { 1, 0x8029000b, 0, 0 } },
        { UINT64_C(0x0818aee26084d430), { 2, 0x8029000b, 0, 0 } },
        { UINT64_C(0x0818aee26084d430), { 3, 0x8029000b, 0, 0 } },
        { UINT64_C(0x5a462dc8e837d1da), { 0, 0x8029000b, 0, 0 } },
        { UINT64_C(0x5a462dc8e837d1da), { 0, 0x8029000b, 1, 0 } },
        { UINT64_C(0x5a462dc8e837d1da), { 2, 0x8029000b, 0, 0 } },
        { UINT64_C(0x1ee5625b81e7acec), { 0, 0x8029000a, 0, 0 } },
        { UINT64_C(0x1ee5625b81e7acec), { 0, 0x8029000a, 3, 0 } },
        { UINT64_C(0x1ee5625b81e7acec), { 0, 0x8029000a, 4, 0 } },
        { UINT64_C(0x1ee5625b81e7acec), { 0, 0x8029000a, 100, 0 } },
        { UINT64_C(0x1ee5625b81e7acec), { 0, 0x8029000a, UINT32_MAX, 0 } },
        { UINT64_C(0x1ee5625b81e7acec), { 0, 0x8029001a, 0, 1 } },
        { UINT64_C(0x1ee5625b81e7acec), { 1, 0x8029000b, 0, 0 } },
    };
    unsigned failed = 0;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        memcpy(g_data + 0x80, cases[i].args, sizeof cases[i].args);
        imports[2].nid = cases[i].nid;
        char out[4096];
        int status = in_child(run_it, &a, out, sizeof out);
        if (status != 41) {
            fprintf(stderr, "VideoOut refusal %zu: status %d\n%s", i, status, out);
            ++failed;
        }
    }
    CHECK_EQ(failed, 0);
}

typedef struct scan_run {
    const rl_orbis_program *program;
    const char *capture;
    const char *reports;
    bool default_aa, queue, events;
    unsigned close_after, dcb_case;
} scan_run;

static int run_scanout(void *arg)
{
    const scan_run *r = arg;
    if (r->reports)
        rl_report_set_dir(r->reports);
    rl_settings_declare_runtime();
    scan_close_after = r->close_after;
    scan_queue = r->queue;
    scan_dcb_close = r->dcb_case == 5;
    scan_dcb_case = scan_dcb_close ? 3 : r->dcb_case;
    bool fake = r->close_after || r->queue || scan_dcb_case == 3;
    if (unsetenv(RL_WINDOW_ENV) != 0)
        return 41;
    if (fake)
        rl_window_set_backend(&scan_backend);
    const char *mode = fake ? "auto" : r->capture || r->default_aa ? "offscreen" : "headless";
    if (rl_settings_set("video", mode) != RL_SETTING_OK)
        return 41;
    if (r->capture && (rl_settings_set("picture.filter", "integer") != RL_SETTING_OK ||
                       rl_settings_set("picture.aa", "off") != RL_SETTING_OK ||
                       rl_settings_set("picture.upscaler", "off") != RL_SETTING_OK ||
                       rl_settings_set("present.capture", r->capture) != RL_SETTING_OK))
        return 42;
    scan_capture = r->capture != NULL || r->default_aa;
    scan_default_aa = r->default_aa;
    scan_events = r->events;
    if (r->queue) {
        sigset_t signals;
        if (sigemptyset(&signals) || sigaddset(&signals, SIGALRM) ||
            signal(SIGALRM, SIG_DFL) == SIG_ERR || pthread_sigmask(SIG_UNBLOCK, &signals, NULL)) {
            fputs("cannot arm the queue fixture child watchdog\n", stderr);
            return 44;
        }
        alarm(30);
    }
    return rl_orbis_run(r->program);
}

static void check_video_scanout(const char *capture, bool default_aa, unsigned close_after, bool queue, bool events, unsigned dcb_case)
{
    rl_orbis_segment segs[3];
    fill_segments(segs);
    uint64_t length = SCAN_LENGTH + ((dcb_case == 3 || dcb_case == 5 || dcb_case >= 21) ? 15 * 0x40000u : 0);
    if (dcb_case >= 18 && dcb_case <= 20)
        length = 310u << 20;
    segs[2] = (rl_orbis_segment){ SCAN_BASE, length, NULL, 0,
                                 RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE };
    const rl_orbis_import imports[] = {
        { SLOT_VIDEO_OPEN, UINT64_C(0x529dfa3d393af3b1), "libSceVideoOut", "libSceVideoOut" },
        { SLOT_VIDEO_ATTR, UINT64_C(0x3e34b9b804b0715f), "libSceVideoOut", "libSceVideoOut" },
        { SLOT_VIDEO_BUFFERS, UINT64_C(0xaca054b6046bb5b9), "libSceVideoOut", "libSceVideoOut" },
        { SLOT_VIDEO_FLIP, UINT64_C(0x538e8dc0e889a72b), "libSceVideoOut", "libSceVideoOut" },
        { SLOT_VIDEO_STATUS, UINT64_C(0x49b537770a7cd254), "libSceVideoOut", "libSceVideoOut" },
        { SLOT_VIDEO_VBLANK, UINT64_C(0x8fa45a01495a2efd), "libSceVideoOut", "libSceVideoOut" },
        { SLOT_QUEUE_CREATE, table_nid("sceKernelCreateEqueue"), "libkernel", "libkernel" },
        { SLOT_QUEUE_WAIT, table_nid("sceKernelWaitEqueue"), "libkernel", "libkernel" },
        { SLOT_QUEUE_CLOSE, table_nid("sceKernelDeleteEqueue"), "libkernel", "libkernel" },
        { SLOT_VIDEO_ADD, UINT64_C(0x1d7ce32bdc88df49), "libSceVideoOut", "libSceVideoOut" },
        { SLOT_VIDEO_DELETE, UINT64_C(0xfcece7d05d401518), "libSceVideoOut", "libSceVideoOut" },
        { SLOT_VIDEO_EVENT_ID, UINT64_C(0x536249b52a8d2992), "libSceVideoOut", "libSceVideoOut" },
        { SLOT_VIDEO_EVENT_DATA, UINT64_C(0xad651370a7645334), "libSceVideoOut", "libSceVideoOut" },
        { SLOT_VIDEO_EVENT_COUNT, UINT64_C(0x32de101c793190e7), "libSceVideoOut", "libSceVideoOut" },
        { SLOT_SCAN_DCB, UINT64_C(0x5209492198c6b2c3), "libSceAgcDriver", "libSceAgcDriver" },
        { DATA + 0x360, UINT64_C(0x316884952344f23f), "libSceAgc", "libSceAgc" },
        { DATA + 0x368, UINT64_C(0x6147aa9324fb9844), "libSceAgc", "libSceAgc" },
        { SLOT_VIDEO_OUTPUT_STATUS, UINT64_C(0xbad3eb55dc62a3ff), "libSceVideoOut", "libSceVideoOut" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
    p.entry = CODE + 0x700;
    p.segment_count = sizeof segs / sizeof segs[0];
    p.gfx10 = true;
    T_SCOPED_DIR(dir);
    if (dcb_case == 6)
        CHECK(t_scoped_dir_make(&dir, "registered-video-XXXXXX"));
    scan_run run = { &p, capture, dcb_case == 6 ? dir.path : NULL, default_aa, queue, events, close_after, dcb_case };
    char out[8192];
    int status = in_child(run_scanout, &run, out, sizeof out);
    if (dcb_case == 6) {
        CHECK_EQ(status, 70);
        CHECK(strstr(out, "sceVideoOutGetOutputStatus: status after buffer registration") != NULL);
        CHECK(strstr(out, "e309d4282cb1f75a") == NULL);
        DIR *files = opendir(dir.path);
        CHECK(files != NULL);
        unsigned count = 0;
        struct dirent *e;
        while ((e = readdir(files))) {
            if (strncmp(e->d_name, "relift-stop-", 12) != 0)
                continue;
            char path[PATH_MAX + 256], text[16384];
            snprintf(path, sizeof path, "%s/%s", dir.path, e->d_name);
            FILE *f = fopen(path, "rb");
            CHECK(f != NULL);
            text[fread(text, 1, sizeof text - 1, f)] = 0;
            fclose(f);
            CHECK(strstr(text, "argument rsi=0x0000000000404480 bytes=e309d4282cb1f75a") != NULL);
            count++;
        }
        closedir(files);
        CHECK_EQ(count, 1);
        return;
    }
    if (dcb_case == 19 || dcb_case == 20) {
        CHECK_EQ(status, 70);
        CHECK(strstr(out, "sceVideoOutRegisterBuffers2: unsupported set"));
        return;
    }
    if (dcb_case == 13 || dcb_case == 14) {
        CHECK_EQ(status, 70);
        CHECK(strstr(out, dcb_case == 13 ? "only ten mode-one flips measured" : "mode one and no flags"));
        return;
    }
    if (dcb_case == 10) {
        CHECK_EQ(status, 70);
        CHECK(strstr(out, "AGC wait timed out"));
        return;
    }
    if (dcb_case == 8 || dcb_case == 9) {
        CHECK_EQ(status, 70);
        CHECK(strstr(out, dcb_case == 8 ? "invalid AGC wait packet" : "truncated AGC wait reservation"));
        return;
    }
    if (dcb_case == 5) {
        if (status || !strstr(out, "command flip returned during window close"))
            fprintf(stderr, "%s", out);
        CHECK_EQ(status, 0);
        CHECK(strstr(out, "command flip returned during window close") != NULL);
        CHECK(strstr(out, "relift stop report") == NULL);
        return;
    }
    if (dcb_case == 4) {
        CHECK_EQ(status, 70);
        CHECK(strstr(out, "flip release-label wait is not implemented") != NULL);
        return;
    }
    if (dcb_case == 2) {
        CHECK_EQ(status, 70);
        CHECK(strstr(out, "inconsistent primary flip label") != NULL);
        return;
    }
    if (close_after) {
        if (status != 0)
            fprintf(stderr, "%s", out);
        CHECK(strstr(out, "fake window requested close") != NULL);
        CHECK(strstr(out, "stop report") == NULL);
        CHECK_EQ(status, 0);
        return;
    }
    if (status != 39 || capture)
        fprintf(stderr, "%s", out);
    CHECK_EQ(status, 39);
    if (!capture)
        return;
    char path[4096];
    int len = snprintf(path, sizeof path, "%s/present-000001-d000001.png", capture);
    CHECK(len > 0 && (size_t)len < sizeof path);
    FILE *file = fopen(path, "rb");
    CHECK(file != NULL);
    const size_t limit = SCAN_W * SCAN_H * 4u;
    uint8_t *png = malloc(limit);
    if (!png)
        fclose(file);
    CHECK(png != NULL);
    size_t size = fread(png, 1, limit, file);
    bool complete = !ferror(file) && feof(file);
    fclose(file);
    uint32_t w = 0, h = 0;
    uint8_t *rgba = complete ? rl_png_read_rgba(png, size, &w, &h) : NULL;
    free(png);
    CHECK(rgba != NULL);
    size_t bad = 0;
    if (w == SCAN_W && h == SCAN_H) {
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                uint32_t u = scan_color(x, y);
                const uint8_t *pixel = rgba + ((size_t)y * w + x) * 4u;
                if (pixel[0] != (uint8_t)u || pixel[1] != (uint8_t)(u >> 8) || pixel[2] != (uint8_t)(u >> 16))
                    ++bad;
            }
    }
    free(rgba);
    CHECK_EQ(w, SCAN_W);
    CHECK_EQ(h, SCAN_H);
    printf("PS5 VideoOut capture: %ux%u, %zu RGB pixel mismatches\n", w, h, bad);
    CHECK_EQ(bad, 0);
}

TEST(orbis_ps5_video_scanout_retires_the_guest_flip_headless)
{
    check_video_scanout(NULL, false, 0, false, false, 0);
}

TEST(orbis_ps5_video_closes_without_another_flip)
{
    check_video_scanout(NULL, false, 1, false, false, 0);
}

TEST(orbis_ps5_video_closes_during_a_flip)
{
    check_video_scanout(NULL, false, 2, false, false, 0);
}

TEST(orbis_ps5_video_queues_sixteen_flips_in_fifo_order)
{
    check_video_scanout(NULL, false, 0, true, false, 0);
}

TEST(orbis_ps5_video_flip_delivers_and_removes_a_kernel_event)
{
    check_video_scanout(NULL, false, 0, false, true, 0);
}

TEST(orbis_ps5_video_builds_the_first_flip_after_wait)
{
    check_video_scanout(NULL, false, 0, false, false, 11);
    check_video_scanout(NULL, false, 0, false, false, 12);
    check_video_scanout(NULL, false, 0, false, false, 13);
    check_video_scanout(NULL, false, 0, false, false, 14);
}

TEST(orbis_ps5_video_encodes_ten_flips_before_submission)
{
    for (unsigned i = 15; i <= 17; ++i)
        check_video_scanout(NULL, false, 0, false, false, i);
}

TEST(orbis_ps5_video_registers_three_measured_bgra_sets)
{
    for (unsigned i = 18; i <= 20; ++i)
        check_video_scanout(NULL, false, 0, false, false, i);
}

TEST(orbis_ps5_video_buffer_reuse)
{
    for (unsigned mode = 21; mode <= 23; ++mode)
        check_video_scanout(NULL, false, 0, mode == 21, false, mode);
}

TEST(orbis_ps5_video_first_wait_before_command_flip)
{
    for (unsigned mode = 7; mode <= 10; ++mode)
        check_video_scanout(NULL, false, 0, false, false, mode);
}

TEST(orbis_ps5_video_retires_an_agc_flip_from_a_dcb)
{
    check_video_scanout(NULL, false, 0, false, false, 1);
}

TEST(orbis_ps5_video_rejects_an_agc_flip_for_the_wrong_label)
{
    check_video_scanout(NULL, false, 0, false, false, 2);
}

TEST(orbis_ps5_video_waits_for_a_free_command_flip_slot)
{
    check_video_scanout(NULL, false, 0, false, false, 3);
}

TEST(orbis_ps5_video_closes_with_a_command_flip_waiting)
{
    check_video_scanout(NULL, false, 0, false, false, 5);
}

TEST(orbis_ps5_video_reports_an_unsupported_wait_on_a_flip_label)
{
    check_video_scanout(NULL, false, 0, false, false, 4);
}

static int scanout_probe_device(void *arg)
{
    (void)arg;
    return rl_vkdev_probe();
}

TEST(orbis_ps5_video_scanout_matches_every_gpu_pixel)
{
    char out[8192] = { 0 };
    int status = in_child(scanout_probe_device, NULL, out, sizeof out);
    if (status != 1)
        fputs(out, stderr);
    if (!T_NEED_VK(status))
        return;
    T_SCOPED_DIR(dir);
    const char *capture = getenv("RELIFT_TEST_ORBIS_SCANOUT_DIR");
    if (!capture || !*capture) {
        CHECK(t_scoped_dir_make(&dir, "orbis-scanout-XXXXXX"));
        capture = dir.path;
    }
    check_video_scanout(capture, false, 0, false, false, 0);
    check_video_scanout(NULL, true, 0, false, false, 0);
    T_SCOPED_DIR(wait_dir);
    CHECK(t_scoped_dir_make(&wait_dir, "orbis-first-wait-XXXXXX"));
    check_video_scanout(wait_dir.path, false, 0, false, false, 7);
    T_SCOPED_DIR(flip_dir);
    CHECK(t_scoped_dir_make(&flip_dir, "orbis-set-flip-XXXXXX"));
    check_video_scanout(flip_dir.path, false, 0, false, false, 11);
}

TEST(orbis_only_gfx10_registers_compute_before_guest_entry)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_import imports[] = { { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" } };
    rl_orbis_program p = make_program(segs, imports, 1, NULL, 0);
    p.entry = CODE + 0x400;
    run_args a = { &p, NULL };
    char out[1024];
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 10);
    p.gfx10 = true;
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 11);
    (void)rl_vkdev_probe();
    CHECK_EQ(rl_orbis_run(&p), 64 + 9);
}

static void private_gpu_report(const char *dir, char *text, size_t capacity);

TEST(orbis_gfx10_submit_dcb_import)
{
    static const uint32_t code[] = { 0x7e080202, 0xdc708000, 0x00000400, 0xbf810000 };
    static const uint32_t spv[] = {
#include "compute_spv.inc"
    };
    static const rl_orbis_compute kernel = {
        .code = code, .code_bytes = sizeof code, .spv = spv, .spv_bytes = sizeof spv, .rsrc2 = 6, .threads = { 1, 1, 1 }, .rsrc1_mode = 0x8f0000, .base = OUTPUT, .bytes = 16
    };
    static const uint32_t commands[] = {
        0xc0067602, 0x204, 0, 0, 0, 1, 1, 1,
        0xc0027602, 0x20c, SHADER >> 8, 0,
        0xc0027602, 0x212, 0x8f0000, 6,
        0xc0037602, 0x240, OUTPUT, 0, 0x76543210,
        0xc0031502, 1, 1, 1, 0x8001,
        0xc0004600, 0x407,
        0xc0037602, 0x240, OUTPUT + 4, 0, 0,
        0xc0036300, OUTPUT - 4, 0, 0x80000000, 1,
        0xc0031502, 1, 1, 1, 0x8001,
        0xc0064900, 0x514, 1u << 29, FENCE, 0, 0x12345678, 0, 0,
    };
    rl_orbis_segment segs[2];
    fill_segments(segs);
    uint64_t nid;
    CHECK(rl_orbis_nid_parse("UglJIZjGssM", &nid));
    rl_orbis_import imports[] = { { SLOT_MISSING, nid, "libSceAgcDriver", "libSceAgcDriver" },
                                  { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" } };
    rl_orbis_program p = make_program(segs, imports, 2, NULL, 0);
    p.entry = CODE + 0x500;
    p.gfx10 = true;
    p.kernels = &kernel;
    p.kernel_count = 1;
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbisXXXXXX"));
    run_args a = { &p, dir.path };
    char out[4096];
    memcpy(g_data + (WORDS - DATA), commands, sizeof commands);
    memcpy(g_data + (SHADER - DATA), code, sizeof code);
    uint32_t user2 = 0x242;
    memcpy(g_data + (OUTPUT - DATA) - 4, &user2, 4);
    const uint32_t n = sizeof commands / 4;
    const struct { uint64_t record, addr; uint32_t count; uint8_t flag; const char *error; } cases[] = {
        { 0, WORDS, n, 0, "descriptor" }, { DCB, WORDS, 0, 0, "count" }, { DCB, WORDS, 0x100000, 0, "count" },
        { DCB, UINT64_MAX - 3, n, 0, "buffer" }, { DCB, DATA + 0x3ffc, n, 0, "buffer" },
        { DCB, WORDS, n, 2, "flags" }, { DCB, WORDS, n, 0, NULL },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        memcpy(g_data + 0x40, &cases[i].record, 8);
        memcpy(g_data + (DCB - DATA), &cases[i].addr, 8);
        memcpy(g_data + (DCB - DATA) + 8, &cases[i].count, 4);
        g_data[DCB - DATA + 12] = cases[i].flag;
        if (!cases[i].error)
            break;
        int st = in_child(run_it, &a, out, sizeof out);
        CHECK(st > 0 && st < 256);
        CHECK(strstr(out, "orbis-agc") && strstr(out, cases[i].error));
    }
    p.gfx10 = false;
    CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "orbis-nid"));
    p.gfx10 = true;
    imports[0].library = "libSceGnmDriver";
    CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "orbis-nid"));
    imports[0].library = "libSceAgcDriver";
    g_data[WORDS - DATA + 1] = 0xff;
    CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "orbis-pm4"));
    memcpy(g_data + (WORDS - DATA), commands, sizeof commands);
    g_data[SHADER - DATA] ^= 1;
    T_SCOPED_DIR(miss_dir);
    CHECK(t_scoped_dir_make(&miss_dir, "missXXXXXX"));
    run_args miss = { &p, miss_dir.path };
    CHECK(in_child(run_it, &miss, out, sizeof out) > 0 && strstr(out, "AOT shader"));
    CHECK(!strstr(out, "fnv1a64") && !strstr(out, "compute at") && !strstr(out, "dispatch at") && !strstr(out, "RSRC1"));
    char report[16384] = { 0 };
    private_gpu_report(miss_dir.path, report, sizeof report);
    CHECK(strstr(report, "compute at") && strstr(report, "code hash fnv1a64=") && strstr(report, "dispatch at") &&
          strstr(report, "RSRC1") && strstr(report, "RSRC2"));
    g_data[SHADER - DATA] ^= 1;
    rl_orbis_compute table[] = { kernel, kernel };
    p.kernels = table;
    p.kernel_count = 2;
    CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "AOT shader"));
    table[0].rsrc2 = 8;
    g_data[0x48] = 1;
    int rc = in_child(run_it, &a, out, sizeof out);
    if (rc == 35 || rc == 36) {
        (void)T_NEED_VK(rc == 35 ? 0 : -1);
        return;
    }
    CHECK_EQ(rc, 33);
    g_data[DCB - DATA + 12] = 1;
    rc = in_child(run_it, &a, out, sizeof out);
    if (rc != 33)
        fprintf(stderr, "%s", out);
    CHECK_EQ(rc, 33);
}

TEST(orbis_ps5_submit_acb_single_label)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import imports[] = {
        { SLOT_MISSING, UINT64_C(0x812467afbf45f2d4), "libSceAgcDriver", "libSceAgcDriver" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, 2, NULL, 0);
    p.entry = CODE + 0x500;
    p.gfx10 = true;
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "acb-XXXXXX"));
    run_args a = { &p, dir.path };
    char out[4096];
    rl_st32(g_data, 0x4c, 0xACB);
    rl_st64(g_data, 0x50, DCB);
    rl_st64(g_data, DCB - DATA, WORDS);
    rl_st32(g_data, DCB - DATA + 8, 5);
    rl_st32(g_data, FENCE - DATA - 4, 0xa5a5a5a5);
    rl_st32(g_data, FENCE - DATA + 4, 0x53535353);
    const uint32_t label[] = { 0xc0033700, 0x100200, FENCE, 0, 0x1562abcf };
    memcpy(g_data + (WORDS - DATA), label, sizeof label);
    const uint32_t queues[] = { 0x20, 0x30, 0x40, 0x50, 0x57, 0x58 };
    for (size_t i = 0; i < sizeof queues / sizeof *queues; ++i) {
        rl_st64(g_data, 0x40, UINT64_C(0x987600000000) | queues[i]);
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
    }
    const struct { uint32_t offset, value; const char *reason; } refused[] = {
        { 0x40, 0x1f, "queue" }, { 0x40, 0x21, "queue" }, { 0x40, 0x59, "queue" },
        { 0x50, 0, "descriptor" }, { DCB - DATA + 8, 6, "count" }, { DCB - DATA + 12, 1, "flags" },
        { DCB - DATA, WORDS + 1, "buffer" }, { WORDS - DATA, 0xc0031500, "packet" },
        { WORDS - DATA + 4, 0x100201, "packet" }, { WORDS - DATA + 8, CODE, "destination" },
        { WORDS - DATA + 8, FENCE + 1, "destination" }, { WORDS - DATA + 12, UINT32_MAX, "destination" },
    };
    for (size_t i = 0; i < sizeof refused / sizeof *refused; ++i) {
        uint32_t offset = refused[i].offset, saved = rl_ld32(g_data, offset);
        rl_st32(g_data, offset, refused[i].value);
        int status = in_child(run_it, &a, out, sizeof out);
        if (status != 70)
            fprintf(stderr, "ACB refusal %zu: %s\n", i, out);
        CHECK_EQ(status, 70);
        CHECK(strstr(out, "sceAgcDriverSubmitAcb") && strstr(out, refused[i].reason));
        rl_st32(g_data, offset, saved);
    }
    for (unsigned prot = 0x30; prot; prot -= 0x10) {
        rl_st32(g_data, 0x58, prot);
        int status = in_child(run_it, &a, out, sizeof out);
        if (prot == 0x30) {
            if (status != 33)
                fprintf(stderr, "ACB direct: %s\n", out);
            CHECK_EQ(status, 33);
        } else {
            CHECK_EQ(status, 70);
            CHECK(strstr(out, prot == 0x10 ? "invalid ACB label destination" : "invalid ACB command buffer"));
        }
    }
}

TEST(orbis_ps5_call_capture_private_before_fence)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import imports[] = {
        { SLOT_MISSING, table_nid("sceAgcDriverSubmitDcb"), "libSceAgcDriver", "libSceAgcDriver" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, 2, NULL, 0);
    p.entry = CODE + 0x500;
    p.gfx10 = true;
    static const uint32_t code[] = { 0x7e080202, 0xdc708000, 0x00000400, 0xbf810000 };
    static const uint32_t spv[] = {
#include "compute_spv.inc"
    };
    static const rl_orbis_compute kernel = {
        .code = code, .code_bytes = sizeof code, .spv = spv, .spv_bytes = sizeof spv, .rsrc2 = 6, .threads = { 1, 1, 1 }, .rsrc1_mode = 0x8f0000, .base = OUTPUT, .bytes = 16
    };
    p.kernels = &kernel;
    p.kernel_count = 1;
    const uint32_t first[] = {
        0xc0067602, 0x204, 0, 0, 0, 1, 1, 1,
        0xc0027602, 0x20c, (DATA + 0xd00) >> 8, 0,
        0xc0027602, 0x212, 0x8f0000, 6,
        0xc0037602, 0x240, OUTPUT, 0, 0x76543210,
        0xc0031502, 1, 1, 1, 0x8001,
    };
    memcpy(g_data + 0xd00, code, sizeof code);
    enum { A = DATA + 0xb00, B = DATA + 0xc00 };
    const uint32_t caller[] = { 0xbe8e0400, 0xbe8e210e, 0xbe8e0402, 0xbe8e210e, 0xbf810000 };
    const uint32_t one[] = { 0xbe820380, 0xbe80200e }, two[] = { 0xbe80200e };
    const uint32_t cmds[] = {
        0xc0067602, 0x204, 0, 0, 0, 1, 1, 1,
        0xc0027602, 0x20c, SHADER >> 8, 0,
        0xc0027602, 0x212, 0xc0000, 0x88,
        0xc0047602, 0x240, A, 0, B, 0,
        0xc0031500, 1, 1, 1, 0x41,
        0xc0064900, 0x514, 1u << 29, FENCE, 0, 0x12345678, 0, 0,
    };
    rl_st64(g_data, 0x40, DCB);
    rl_st32(g_data, 0x4c, 17);
    rl_st64(g_data, DCB - DATA, WORDS);
    rl_st32(g_data, DCB - DATA + 8, sizeof cmds / 4);
    memcpy(g_data + (WORDS - DATA), cmds, sizeof cmds);
    memcpy(g_data + (SHADER - DATA), caller, sizeof caller);
    memcpy(g_data + (A - DATA), one, sizeof one);
    memcpy(g_data + (B - DATA), two, sizeof two);
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "callsXXXXXX"));
    run_args args = { &p, dir.path };
    char out[4096], path[PATH_MAX + 32], result[PATH_MAX + 32];
    snprintf(path, sizeof path, "%s/calls", dir.path);
    CHECK_EQ(mkdir(path, 0700), 0);
    snprintf(path, sizeof path, "%s/calls/request", dir.path);
    uint8_t digest[32];
    rl_data_sha256_state sha;
    rl_data_sha256_init(&sha);
    rl_data_sha256_add(&sha, (const uint8_t *)caller, sizeof caller);
    rl_data_sha256_final(&sha, digest);
    snprintf(result, sizeof result, "%s/launch", dir.path);
    CHECK_EQ(in_child(run_it, &args, out, sizeof out), 70);
    CHECK(strstr(out, "AOT shader") && access(result, F_OK) != 0);
    for (unsigned mode = 0; mode < 7; ++mode) {
        const uint64_t hdr[] = { 0x31514552, 5, 2 };
        const uint64_t rows[] = { 1, 0, mode ? A : 0, mode ? 2 : 0, 3, 1, mode == 3 ? A : mode ? B : 0, mode ? 1 : 0 };
        FILE *f = fopen(path, "wb");
        CHECK(f && fchmod(fileno(f), 0600) == 0);
        CHECK(fwrite(hdr, sizeof hdr, 1, f) == 1 && fwrite((uint8_t[32]){0}, 32, 1, f) == 1 &&
              fwrite(rows, sizeof rows, 1, f) == 1 && fwrite(hdr, sizeof hdr, 1, f) == 1 &&
              fwrite(digest, sizeof digest, 1, f) == 1 &&
              fwrite(rows, sizeof rows, 1, f) == 1 && fclose(f) == 0);
        size_t preceding = mode ? 0 : sizeof first;
        memcpy(g_data + (WORDS - DATA), first, preceding);
        memcpy(g_data + (WORDS - DATA) + preceding, cmds, sizeof cmds);
        rl_st32(g_data, DCB - DATA + 8, (sizeof cmds + preceding) / 4);
        if (mode == 4)
            CHECK_EQ(chmod(path, 0644), 0);
        if (mode == 5)
            g_data[SHADER - DATA] ^= 1;
        if (mode == 6) {
            g_data[SHADER - DATA] ^= 1;
            rl_st32(g_data, WORDS - DATA + 15 * 4, 4);
        }
        CHECK_EQ(setenv("RELIFT_ORBIS_CALLS", dir.path, 1), 0);
        if (mode >= 2)
            CHECK_EQ(setenv("RELIFT_ORBIS_CALL_BYTES", "1", 1), 0);
        int rc = in_child(run_it, &args, out, sizeof out);
        unsetenv("RELIFT_ORBIS_CALLS");
        unsetenv("RELIFT_ORBIS_CALL_BYTES");
        CHECK_EQ(rc, 70);
        CHECK(strstr(out, mode ? "calls fence unchanged" : "calls after ordinary dispatch") && !strstr(out, "be8e") && !strstr(out, "404b00"));
        if (mode == 1 || mode >= 3) {
            const char *why = mode == 5 ? "AOT shader" : mode == 4 ? "call manifest refused" : "matched call capture refused";
            CHECK(strstr(out, why) && access(result, F_OK) != 0);
            continue;
        }
        CHECK(strstr(out, "call capture complete"));
        struct stat st;
        CHECK_EQ(stat(result, &st), 0);
        CHECK_EQ(st.st_mode & 0777, 0600);
        CHECK_EQ(st.st_size, (off_t)(8 * (20 + 2 * 10) + (mode ? 32 : 0)));
        f = fopen(result, "rb");
        uint64_t record[40];
        CHECK(f && fread(record, sizeof record, 1, f) == 1);
        CHECK_EQ(record[0], 0x314c4143);
        CHECK(!memcmp(record + 16, digest, sizeof digest));
        CHECK_EQ(record[22], A);
        CHECK_EQ(record[32], B);
        CHECK_EQ(record[23], WORDS + preceding + 18 * 4);
        CHECK_EQ(record[24], WORDS + preceding + 19 * 4);
        CHECK(record[5] && record[25] <= A && record[26] >= A + sizeof one - record[25]);
        if (mode) {
            uint32_t data[8];
            CHECK(fread(data, sizeof data, 1, f) == 1 && !memcmp(data, caller, sizeof caller) &&
                  !memcmp(data + 5, one, sizeof one) && !memcmp(data + 7, two, sizeof two));
        }
        fclose(f);
        CHECK_EQ(unlink(result), 0);
    }
}

TEST(orbis_ps5_wave_report_observes_original_dispatch_before_refusal)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import imports[] = {
        { SLOT_MISSING, table_nid("sceAgcDriverSubmitDcb"), "libSceAgcDriver", "libSceAgcDriver" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    static const rl_orbis_compute kernels[] = { { .source = SHADER }, { .source = SHADER + 256 } };
    rl_orbis_program p = make_program(segs, imports, 2, NULL, 0);
    p.entry = CODE + 0x500;
    p.gfx10 = true;
    p.kernels = kernels;
    p.kernel_count = 2;
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "waveXXXXXX"));
    run_args a = { &p, dir.path };
    const uint64_t record = DCB, addr = WORDS;
    memcpy(g_data + 0x40, &record, sizeof record);
    memcpy(g_data + (DCB - DATA), &addr, sizeof addr);
    const struct { uint32_t n, words[5]; const char *row, *stop; } cases[] = {
        { 5, { 0xc0031500, 1, 1, 1, 0x8041 }, "direct 1 0 0", "wave32 COMPUTE_NUM_THREAD_X" },
        { 3, { 0xc0011600, 0, 0x41 }, "gfx-indirect 0 1 0", "group counts" },
        { 4, { 0xc0021600, WORDS, 0, 0x8041 }, "mec-indirect 1 0 0", "MEC DISPATCH_INDIRECT" },
        { 5, { 0xc0031500, 1, 1, 1, 0x8000 }, "direct 0 0 1", "COMPUTE_DISPATCH_INITIATOR" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const uint32_t bind[] = { 0xc0027602, 0x20c, SHADER >> 8, 0 };
        const uint32_t n = 4 + cases[i].n;
        memcpy(g_data + (DCB - DATA) + 8, &n, sizeof n);
        memcpy(g_data + (WORDS - DATA), bind, sizeof bind);
        memcpy(g_data + (WORDS - DATA) + sizeof bind, cases[i].words, cases[i].n * 4);
        char path[PATH_MAX + 32], out[8192];
        snprintf(path, sizeof path, "%s/wave%zu", dir.path, i);
        CHECK_EQ(setenv("RELIFT_ORBIS_WAVE_REPORT", path, 1), 0);
        int rc = in_child(run_it, &a, out, sizeof out);
        unsetenv("RELIFT_ORBIS_WAVE_REPORT");
        CHECK_EQ(rc, 70);
        CHECK(strstr(out, cases[i].stop));
        struct stat st;
        CHECK_EQ(stat(path, &st), 0);
        CHECK_EQ(st.st_mode & 0777, 0600);
        FILE *f = fopen(path, "r");
        CHECK(f != NULL);
        char text[4096];
        text[fread(text, 1, sizeof text - 1, f)] = 0;
        fclose(f);
        CHECK(strstr(text, cases[i].row));
        CHECK(strstr(out, cases[i].row));
        CHECK(strstr(text, " pgm ") && !strstr(out, " pgm "));
        CHECK(strstr(text, "absent 1") && strstr(out, "unresolved 0"));
    }
}

TEST(orbis_ps5_wave_report_classifies_replacements_and_ignored_arguments)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_import imports[] = {
        { SLOT_MISSING, table_nid("sceAgcDriverSubmitDcb"), "libSceAgcDriver", "libSceAgcDriver" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
        { SLOT_WRITE, 0, "libSceAgc", "libSceAgc" },
    };
    rl_orbis_program p = make_program(segs, imports, 3, NULL, 0);
    p.entry = CODE + 0xfa0;
    p.gfx10 = true;
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "waveXXXXXX"));
    run_args a = { &p, dir.path };
    const struct { const char *name; uint32_t n, init; const char *counts, *args; } cases[] = {
        { "sceAgcCbDispatch", 5, 0x41, "1 0 0 0", "direct a4 0 1 0 a5 0 0 1" },
        { "sceAgcCbDispatch", 5, 0x8041, "0 1 0 0", "direct a4 0 1 0 a5 0 0 1" },
        { "sceAgcDcbDispatchIndirect", 3, 0x1, "0 0 1 0", "gfx-indirect a2 1 0 0 a3 0 1 0 a4 0 1 0 a5 0 0 1" },
        { "sceAgcAcbDispatchIndirect", 4, 0x8000, "0 0 0 1", "mec-indirect a2 1 0 0 a3 0 1 0 a4 0 1 0 a5 0 0 1" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        imports[2].nid = table_nid(cases[i].name);
        memcpy(g_data + 0x4c, &cases[i].n, sizeof cases[i].n);
        memcpy(g_data + 0x50, &cases[i].init, sizeof cases[i].init);
        char path[PATH_MAX + 32], out[8192], baseline[8192], row[128];
        snprintf(path, sizeof path, "%s/wave%zu", dir.path, i);
        int expected = in_child(run_it, &a, baseline, sizeof baseline);
        CHECK(expected == 70 || expected == 29);
        CHECK(strstr(baseline, "replacement builder emitted 0x41"));
        CHECK_EQ(setenv("RELIFT_ORBIS_WAVE_REPORT", path, 1), 0);
        int rc = in_child(run_it, &a, out, sizeof out);
        unsetenv("RELIFT_ORBIS_WAVE_REPORT");
        CHECK_EQ(rc, expected);
        CHECK(strstr(out, "replacement builder emitted 0x41"));
        struct stat st;
        CHECK_EQ(stat(path, &st), 0);
        CHECK_EQ(st.st_mode & 0777, 0600);
        FILE *f = fopen(path, "r");
        CHECK(f != NULL);
        char text[8192];
        text[fread(text, 1, sizeof text - 1, f)] = 0;
        fclose(f);
        snprintf(row, sizeof row, "replacement 1 unchanged/changed-W32/changed-W64/other %s", cases[i].counts);
        CHECK(strstr(text, row) && strstr(out, row));
        CHECK(strstr(text, cases[i].args) && strstr(out, cases[i].args));
        CHECK(strstr(text, "direct 0 0 0; gfx-indirect 0 0 0; mec-indirect 0 0 0"));
        CHECK(strstr(text, "1234567800008001") && !strstr(out, "1234567800008001"));
        CHECK(strstr(text, "1234567800000000") && !strstr(out, "1234567800000000"));
    }
}

static void private_gpu_report(const char *dir, char *text, size_t capacity)
{
    DIR *files = opendir(dir);
    CHECK(files != NULL);
    unsigned count = 0;
    struct dirent *e;
    while ((e = readdir(files))) {
        if (strncmp(e->d_name, "relift-stop-", 12))
            continue;
        char path[PATH_MAX + 256];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        CHECK_EQ(stat(path, &st), 0);
        CHECK_EQ(st.st_mode & 0777, 0600);
        FILE *file = fopen(path, "rb");
        CHECK(file != NULL);
        text[fread(text, 1, capacity - 1, file)] = 0;
        fclose(file);
        count++;
    }
    closedir(files);
    CHECK_EQ(count, 1);
}

static const uint8_t *join_memory;
static unsigned join_reads;

static bool join_read(uint64_t addr, void *dst, size_t size)
{
    if (addr < DATA || size > 0x1000 || addr - DATA > 0x1000 - size) {
        join_reads++;
        return false;
    }
    memcpy(dst, join_memory + (addr - DATA), size);
    return true;
}

static int join_probe(void *arg)
{
    rl_orbis_pm4 *probe = arg;
    uint32_t count;
    memcpy(&count, join_memory + (DCB - DATA) + 8, 4);
    if (rl_orbis_pm4_run(probe, WORDS, count))
        return 1;
    if (!join_reads && strstr(probe->error, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric"))
        return 21;
    if (join_reads == 1 && strstr(probe->error, "indirect descriptor unreadable"))
        return 22;
    return 2;
}

static bool unordered_read(uint64_t addr, void *dst, size_t size)
{
    if (addr < DATA || size > sizeof g_data || addr - DATA > sizeof g_data - size)
        return false;
    memcpy(dst, g_data + (addr - DATA), size);
    return true;
}

static bool unordered_draw(void *user, rl_orbis_pm4 *pm, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d)
{
    return rl_orbis_draw_catalog(user, pm, k, d);
}

static void check_perspective_result(int rc, const char *out, const char *draw)
{
    const char *result = rc == 33 ? strstr(out, " exact RGBA8:") :
                         rc == 70 && strstr(out, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric") ?
                         strstr(out, " capability stop with unchanged target and fence:") : NULL;
    if (result) {
        fprintf(stderr, "%s%.*s\n", draw, (int)strcspn(result, "\n"), result);
    } else {
        fprintf(stderr, "%s: unexpected perspective draw exit %d: %s\n", draw, rc, out);
        CHECK(false);
    }
}

/** @brief Synthetic stages and SPIR-V from cargo run -p relift-gpu-amdgpu --example orbis_graphics. */
enum graphics_feature {
    GFX_MRT_UNORM8,
    GFX_NGG,
    GFX_VERTEX_WAVES,
    GFX_VERTEX_WINDOWS,
    GFX_VERTEX_IMAGE,
    GFX_FLAT_RAW,
    GFX_PERSPECTIVE,
    GFX_PROJECTED_SAMPLE,
    GFX_MULTIPLIER,
    GFX_RECTANGLE_START_STATE,
    GFX_RECTANGLE_VRS_START,
    GFX_PIXEL_ARITHMETIC,
    GFX_TABLES,
    GFX_INDEXED_TABLES,
    GFX_INDEXED_GLOBAL,
    GFX_QUADS,
    GFX_EXPORTS,
    GFX_GUARDED,
    GFX_WALK_CLEAR,
    GFX_WALK_SET,
    GFX_INDIRECT,
    GFX_SAMPLED_DCC,
    GFX_ANISOTROPY,
    GFX_SAMPLED_FORMATS,
    GFX_BLOCK_COMPRESSION,
    GFX_FILTERS_VOLUME,
    GFX_COHERENCY,
};

/** @brief Two AOT modules from the same synthetic shader. Only the DX10_CLAMP operand differs. */
static void walk_row(unsigned clamp, bool packed, rl_orbis_graphics *row, rl_orbis_indirect *proof)
{
#include "walk_spv.inc"
    static const uint32_t packed_code[] = {
    0xbfa00001,0xbefc0306,0xbea0047e,0xbefe0a7e,0xbf070280,0xc8080000,0xc80c0100,0x7e082804,
    0xc8090001,0xc80d0101,0x100808ff,0x3b808081,0xbf840045,0x7e0a0280,0x906a8805,0xf40c0400,
    0xfa000000,0x8f6a856a,0x876bff05,0x000000ff,0xbf8cc07f,0xf42c060a,0xd4000000,0xbf8cc07f,
    0xf0380308,0x00060505,0x8f6b846b,0xf4280008,0xd6000000,0xbf8cc07f,0xf0800109,0x00060702,
    0xbf8c3f71,0x7e0a0b05,0x7e0c0b06,0xbf8c3f70,0xd5410007,0x03c60ef2,0x10100b03,0x10120d02,
    0x7e1402fa,0xff080007,0x7e1602fa,0xff080008,0x7e1802fa,0xff080009,0x081a16fa,0xff085508,
    0x081c16fa,0xff08aa08,0x081e18fa,0xff085509,0x082018fa,0xff08aa09,0x061a1cf9,0x2626060d,
    0x082214fa,0xff085507,0x061e20f9,0x2626060f,0x082414fa,0xff08aa07,0xd554000d,0x04361ef0,
    0x062224f9,0x26260611,0x10221af9,0x0606c611,0xd5570011,0x03fe22f0,0x3f001234,0x102422f4,
    0x06262307,0x102424f2,0x102626f9,0x06062612,0x102826f9,0x06160613,0x422a26f4,0x3f011234,
    0x102c2904,0x3e082d15,0x7e0a2204,0x7e0c2404,0x7e0e2604,0xbe8003ff,0x3b808081,0x876aff04,
    0x000001ff,0x42100a00,0x3d432345,0x42120c00,0x3d432345,0x42140e00,0x3d432345,0x93ebff04,
    0x00080008,0x9382ff04,0x00080010,0x101010f2,0x101212f2,0x101414f2,0xbf0b8a6a,0x100a0aff,
    0x39123456,0x101010ff,0x4019999a,0x101212ff,0x4019999a,0x101414ff,0x4019999a,0x100c0cff,
    0x39123456,0x100e0eff,0x39123456,0x101010f2,0x101212f2,0x101414f2,0x8580807e,0xbf0b8a6b,
    0xd5010005,0x00020b08,0x8580807e,0xbf0b8a02,0xd5010006,0x00020d09,0x85ea807e,0x020e0f0a,
    0x5e0a0d05,0x5e0e0907,0xbefe0420,0xf8001c0f,0x00000705,0xbf810000,
    };
    static uint32_t set[sizeof ps_spv0 / 4];
    if (clamp) {
        CHECK_EQ(ps_spv0[7736], 1345);
        memcpy(set, ps_spv0, sizeof set);
        set[7736] = 20;
    }
    *row = (rl_orbis_graphics){ .code = ps_code0, .code_bytes = sizeof ps_code0,
        .spv = clamp ? set : ps_spv0, .spv_bytes = sizeof ps_spv0, .stage = 1, .user_sgprs = 6,
        .rsrc1_mode = 0xC0000 | (clamp << 21), .ps_input_addr = 2, .color_format = 4, .wave_size = 64,
        .source = 0x100, .requirements = 15634, .dx10_clamp_key = 1 + clamp };
    if (packed) {
        row->code = packed_code;
        row->code_bytes = sizeof packed_code;
        *proof = (rl_orbis_indirect){ .row = 0, .version = 1, .image = { 0, 0, 4, 0, 8, 2, 5, 0, 8, 5 },
            .sampler = { 0, 0, 0, 0, 4, 1, 5, 255, 0, 4 }, .guard = 3, .guard_value = 0 };
        return;
    }
    *proof = (rl_orbis_indirect){ .row = 0, .version = 1, .image = { 0, 32, 0, 16, 8, 2, 2, 0, 4, 5 },
        .sampler = { 0, 32, 4, 16, 4, 1, 2, 291, 0, 4 }, .guard = 3, .guard_value = 0 };
}

static void submit_graphics(enum graphics_feature feature)
{
#include "graphics_spv.inc"
#include "integer_spv.inc"
#include "point_spv.inc"
    static const uint32_t vs[] = {
        0x36020081, 0x2c040081, 0x4c020280, 0x4c040480, 0x360202ff, 0xffc00000, 0x360404ff, 0xffc00000,
        0x3a0202f3, 0x3a0404f3, 0x7e060280, 0x7e0802f2, 0xf80008cf, 0x04030201, 0xbf810000,
    };
    static const uint32_t ps[] = { 0x7e000200, 0x7e020201, 0x7e040202, 0x7e060203, 0xf800180f, 0x03020100, 0xbf810000 };
    static const rl_orbis_graphics catalog[] = {
        { vs, Vertex, sizeof vs, sizeof Vertex, 3, 0, 0x8F0000, 0, 0, 32, .source = SHADER },
        { ps, Pixel, sizeof ps, sizeof Pixel, 1, 4, 0x8F0000, 0, 9, 32, .source = SHADER + 0x200 },
    };
    static const uint32_t commands[] = {
        0xC0002F00, 1, 0xC0017A00, 0x10000242, 4,
        0xC0047600, 0x48, SHADER >> 8, 0, 0x8F0000, 0,
        0xC0047600, 8, (SHADER + 0x200) >> 8, 0, 0x8F0000, 8,
        0xC0047600, 0x0C, 0x3F800000, 0, 0x3F800000, 0x3F800000,
        0xC0016900, 0x2D5, 1u << 23, 0xC0016900, 0x1B6, 1u << 15, 0xC0016900, 0x1C5, 9,
        0xC0036900, 0x204, 1u << 19, 0, 0x43F,
        0xC0066900, 0x10F, 0x41000000, 0x41000000, 0x41000000, 0x41000000, 0x3F800000, 0,
        0xC0026900, 0x0C, 0, 0x00100010, 0xC0026900, 0x81, 0x80000000, 0x00100010,
        0xC0026900, 0x90, 0x80000000, 0x00100010, 0xC0016900, 0x202, 0xCC0010,
        0xC0026900, 0x8E, 15, 15, 0xC0016900, 0x318, (DATA + 0x1000) >> 8,
        0xC0016900, 0x31C, 10 << 2, 0xC0016900, 0x3B0, (15 << 14) | 15,
        0xC0016900, 0x3B8, 1 << 24, 0xC0012D00, 3, 2,
        0xC0064900, 0x514, 1u << 29, FENCE, 0, 0x12345678, 0, 0,
    };
    rl_orbis_segment segs[2];
    fill_segments(segs);
    uint64_t nid;
    CHECK(rl_orbis_nid_parse("UglJIZjGssM", &nid));
    rl_orbis_import imports[] = { { SLOT_MISSING, nid, "libSceAgcDriver", "libSceAgcDriver" },
                                  { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" } };
    rl_orbis_program p = make_program(segs, imports, 2, NULL, 0);
    p.entry = CODE + 0x500;
    p.gfx10 = true;
    p.graphics = catalog;
    p.graphics_count = 2;
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbisXXXXXX"));
    run_args a = { &p, dir.path };
    char out[4096];
    const uint64_t addr = WORDS, record = DCB;
    const uint32_t count = sizeof commands / 4;
    memcpy(g_data + 0x40, &record, 8);
    memcpy(g_data + (DCB - DATA), &addr, 8);
    memcpy(g_data + (DCB - DATA) + 8, &count, 4);
    memcpy(g_data + (WORDS - DATA), commands, sizeof commands);
    memcpy(g_data + (SHADER - DATA), vs, sizeof vs);
    memcpy(g_data + (SHADER - DATA) + 0x200, ps, sizeof ps);
    g_data[0x4C] = 1;
    g_data[SHADER - DATA] ^= 1;
    CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "no AOT code match: vertex"));
    g_data[SHADER - DATA] ^= 1;
    g_data[0x48] = 1;
    int rc = in_child(run_it, &a, out, sizeof out);
    if (rc == 35 || rc == 36) {
        (void)T_NEED_VK(rc == 35 ? 0 : -1);
        return;
    }
    if (rc != 33)
        fprintf(stderr, "%s", out);
    CHECK_EQ(rc, 33);
#include "flat_spv.inc"
    if (feature == GFX_VERTEX_WAVES || feature == GFX_VERTEX_WINDOWS || feature == GFX_VERTEX_IMAGE) {
#include "vertex_waves.inc"
        const rl_orbis_graphics variants[] = {
            { packed_code, packed_spv, sizeof packed_code, sizeof packed_spv, 3, 0, 0xC0000, 0, 0, 32, .requirements = 26 },
            { projected_code, projected_spv, sizeof projected_code, sizeof projected_spv, 3, 0, 0xC0000, 0, 0, 32, .requirements = 10 },
        };
        rl_orbis_graphics pair[] = { variants[0], catalog[1] };
        pair[1].spv = FlatPixel;
        pair[1].spv_bytes = sizeof FlatPixel;
        pair[1].ps_input_addr = 2;
        pair[1].requirements = RL_ORBIS_PS_FLAT_PARAM0 | RL_ORBIS_PS_PARAM0_ZW;
        p.graphics = pair;
        g_data[0x64] = 3;
        const uint32_t state[] = {
            0xC0017600, 0x4A, 0xC0000, 0xC0016900, 0x1C3, 4, 0xC0016900, 0x1B1, 2,
            0xC0016900, 0x191, 1u << 10, 0xC0016900, 0x1B6, 0x8001, 0xC0026900, 0x1B3, 2, 2,
        };
        const uint16_t indices[] = { 2, 0, 1 };
        memcpy(g_data + (SHADER - DATA) + 0x300, indices, sizeof indices);
        const uint32_t indexed[] = { 0xC0017A00, 0x20000243, 0, 0xC0042700, 3, SHADER + 0x300, 0, 3, 0 };
        uint8_t *tail = g_data + (WORDS - DATA) + 4 * (count - 11);
        memcpy(tail, state, sizeof state);
        tail += sizeof state;
        if (feature == GFX_VERTEX_IMAGE) {
#include "vertex_image.inc"
            pair[0] = VertexImage[0];
            memcpy(g_data + (SHADER - DATA), pair[0].code, pair[0].code_bytes);
            const float vertices[3][4] = { { -1, -1, 0.5f, 1 }, { 3, -1, 0.5f, 1 }, { -1, 3, 0.5f, 1 } };
            memcpy(g_data + 0xE00, vertices, sizeof vertices);
            uint32_t users[] = { 0xC0097600, 0x4B, 16, (DATA + 0xD00) >> 8, 0x84D00000, 0x80004000,
                                 0x90000FAC, 15, 0, 0, 0 };
            uint32_t length = count + (sizeof state + sizeof users) / 4;
            memcpy(g_data + (DCB - DATA) + 8, &length, 4);
            memcpy(tail, users, sizeof users);
            memcpy(tail + sizeof users, commands + count - 11, 44);
            rc = in_child(run_it, &a, out, sizeof out);
            if (rc != 33)
                fprintf(stderr, "%s", out);
            CHECK_EQ(rc, 33);
            users[7] = 1;
            memcpy(tail, users, sizeof users);
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "VS image pitch"));
            users[7] = 15;
            users[9] = 1u << 21;
            memcpy(tail, users, sizeof users);
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "VS image descriptor"));
            users[9] = 0;
            users[3] = (DATA + 0x1000) >> 8;
            memcpy(tail, users, sizeof users);
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "overlaps"));
            return;
        }
        if (feature == GFX_VERTEX_WINDOWS) {
#include "raw_spv.inc"
            enum { base = DATA + 0xD00 };
            pair[0] = catalog[0];
            pair[0].rsrc1_mode = 0xC0000;
            pair[0].spv = RawVertex;
            pair[0].spv_bytes = sizeof RawVertex;
            pair[0].requirements = RL_ORBIS_GS_RAW_BUFFER | RL_ORBIS_GS_PARAM0 | RL_ORBIS_GS_PARAM0_ZW;
            pair[0].user_sgprs = 32;
            pair[0].raw_pair = 9;
            pair[0].raw_size_word = 11;
            pair[0].raw_quads = 0x84;
            g_data[0x64] = 0;
            const uint32_t rgb[] = { 0x3F800000, 0, 0x3F800000, 0xDECAFBAD };
            memcpy(g_data + (base - DATA), rgb, sizeof rgb);
            uint32_t users[35] = { 0xC0217600, 0x4B, 1u << 27, 0, 0, base >> 4, 0xDEAD0000, 39,
                                   [11] = base, 0, 16, 0, [31] = base + 20, 0, 4, 0 };
            uint32_t length = count + (sizeof state + sizeof users) / 4;
            memcpy(g_data + (DCB - DATA) + 8, &length, 4);
            memcpy(tail + sizeof users, commands + count - 11, 44);
            const struct {
                uint32_t first, size, last, hi, bytes, mask;
                const char *error;
            } cases[] = {
                { base, 16, base + 20, 0, 4, 0x84, "V# gap" },
                { base + 8, 8, base, 0, 8, 0x84, NULL },
                { base, 12, base + 8, 0, 8, 0x84, NULL },
                { base + 12, 4, base, 0, 4, 0x94, NULL },
                { base, 16, base + 1, 0, 4, 0x84, "V# span" },
                { base, 16, base, 0, 5, 0x84, "V# span" },
                { base, 16, base, 0, 0, 0x84, "V# span" },
                { base, 16, 0xFFFFFFFC, 0xFFFF, 8, 0x84, "V# span" },
                { base, 0x300, base + 0x300, 0, 4, 0x84, "V# overlaps" },
                { 4, 0xFFFFFFFC, 0, 1, 4, 0x84, "V# union exceeds" },
                { base, 16, base, 0, 4, 0x184, "V# mask" },
                { base, 16, base, 0, 4, 0x04, "V# mask" },
                { base, 16, base, 0, 4, 0x85, "V# first" },
            };
            uint32_t *sgpr = users + 3;
            sgpr[16] = base + 4;
            sgpr[18] = 8;
            for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
                sgpr[8] = cases[i].first;
                sgpr[10] = cases[i].size;
                sgpr[28] = cases[i].last;
                sgpr[29] = cases[i].hi;
                sgpr[30] = cases[i].bytes;
                pair[0].raw_quads = cases[i].mask;
                memcpy(tail, users, sizeof users);
                rc = in_child(run_it, &a, out, sizeof out);
                bool ok = cases[i].error ? rc > 0 && strstr(out, cases[i].error) : rc == 33;
                if (!ok)
                    fprintf(stderr, "V# case %u expected %s, rc=%d %s", i, cases[i].error ? cases[i].error : "magenta", rc, out);
                CHECK(ok);
            }
            pair[0].raw_quads = 0x84;
            pair[0].raw_size_word = 12;
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "V# first"));
            pair[0].raw_size_word = 11;
            pair[0].raw_base_lshift = 1;
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "V# shift"));
            pair[0].raw_base_lshift = 0;
            pair[1].raw_quads = 3;
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "unexpected V#"));
            pair[1].raw_quads = 0;
            g_data[0xD0C] ^= 1;
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "vertex shader fault 0x4"));
            return;
        }
        for (unsigned v = 0; v < 2; v++) {
            pair[0] = variants[v];
            memcpy(g_data + (SHADER - DATA), pair[0].code, pair[0].code_bytes);
            for (unsigned draw = 0; draw < (v ? 4u : 3u); draw++) {
                uint32_t instances = draw == 1 || draw == 3 ? 2 : 1;
                uint32_t rsrc1 = 0xC0000 | (draw == 1 ? 3u << 24 : 0);
                memcpy(tail - sizeof state + 8, &rsrc1, 4);
                memcpy(g_data + (WORDS - DATA) + 4, &instances, 4);
                size_t bytes = draw == 2 ? sizeof indexed : 12;
                memcpy(tail, draw == 2 ? indexed : commands + count - 11, bytes);
                memcpy(tail + bytes, commands + count - 8, 32);
                uint32_t length = count - 3 + (sizeof state + bytes) / 4;
                memcpy(g_data + (DCB - DATA) + 8, &length, 4);
                rc = in_child(run_it, &a, out, sizeof out);
                if (draw == 3) {
                    CHECK(rc > 0 && strstr(out, "VGPR_COMP_CNT=3"));
                } else if (!v && draw) {
                    CHECK(strstr(out, "vertex order is observable"));
                    CHECK(rc > 0 && strstr(out, draw == 1 ? "packed VS requires one instance" : "packed VS requires non-indexed"));
                } else {
                    if (rc != 33)
                        fprintf(stderr, "%s", out);
                    CHECK_EQ(rc, 33);
                }
            }
        }
#include "two_params.inc"
        pair[0] = variants[1];
        pair[0].requirements |= RL_ORBIS_VS_PARAM1;
        g_data[0x64] = 0;
        pair[1].code = PairCode;
        pair[1].code_bytes = sizeof PairCode;
        pair[1].spv = PairPixel;
        pair[1].spv_bytes = sizeof PairPixel;
        pair[1].requirements = RL_ORBIS_PS_FLAT_PARAM0 | RL_ORBIS_PS_PARAM1;
        memcpy(g_data + (SHADER - DATA) + 0x200, PairCode, sizeof PairCode);
        memcpy(g_data + (WORDS - DATA) + 4, commands + 1, 4);
        memcpy(tail - sizeof state, state, sizeof state);
        uint32_t link[] = { 0xC0016900, 0x192, 1025, 0xC0016900, 0x1B6, 0x8002 };
        uint32_t size = count + (sizeof state + sizeof link) / 4;
        memcpy(g_data + (DCB - DATA) + 8, &size, 4);
        memcpy(tail, link, sizeof link);
        memcpy(tail + sizeof link, commands + count - 11, 44);
        rc = in_child(run_it, &a, out, sizeof out);
        if (rc != 33)
            fprintf(stderr, "%s", out);
        CHECK_EQ(rc, 33);
        pair[0].requirements &= ~RL_ORBIS_VS_PARAM1;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "PARAM1 missing"));
        pair[0].requirements |= RL_ORBIS_VS_PARAM1;
        link[2] = 1024;
        memcpy(tail, link, sizeof link);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "SPI_PS_INPUT_CNTL_1"));
        uint32_t point_vs[sizeof projected_code / 4 + 2];
        size_t pos = sizeof projected_code / 4 - 7;
        CHECK_EQ(projected_code[pos], 0xF80008CF);
        memcpy(point_vs, projected_code, pos * 4);
        point_vs[pos] = 0xF80000CF;
        point_vs[pos + 1] = projected_code[pos + 1];
        point_vs[pos + 2] = 0xF80008D1;
        point_vs[pos + 3] = 7;
        memcpy(point_vs + pos + 4, projected_code + pos + 2, 20);
        pair[0].code = point_vs;
        pair[0].code_bytes = sizeof point_vs;
        pair[0].requirements |= RL_ORBIS_VS_POINT_SIZE;
        memcpy(g_data + (SHADER - DATA), point_vs, sizeof point_vs);
        uint32_t point_state[] = { 0xC0016900, 0x1C3, 0x44, 0xC0016900, 0x207, 0x01210000 };
        link[2] = 1025;
        memcpy(tail, link, sizeof link);
        tail += sizeof link;
        size += sizeof point_state / 4;
        memcpy(g_data + (DCB - DATA) + 8, &size, 4);
        memcpy(tail, point_state, sizeof point_state);
        memcpy(tail + sizeof point_state, commands + count - 11, 44);
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        point_state[5] |= 1;
        memcpy(tail, point_state, sizeof point_state);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "PA_CL_VS_OUT_CNTL"));
        uint32_t extra_vs[sizeof point_vs / 4 + 1];
        memcpy(extra_vs, point_vs, pos * 4);
        memcpy(extra_vs + pos + 1, point_vs + pos, sizeof point_vs - pos * 4);
        pair[0].code = extra_vs;
        pair[0].code_bytes = sizeof extra_vs;
        uint32_t controls[] = { 0x00400101, 0x00400100, 0x01240000, 0x01280000, 0x012C0000 };
        for (unsigned n = 0; n < 5; n++) {
            extra_vs[pos] = n < 2 ? 0x7E1002F2 : 0x7E100280;
            extra_vs[pos + 3] = n < 2 ? 0xF80008D1 : 0xF80008D4;
            extra_vs[pos + 4] = 0x08080808;
            pair[0].requirements = variants[1].requirements | RL_ORBIS_VS_PARAM1 | ((n + 1) << 16);
            memcpy(g_data + (SHADER - DATA), extra_vs, sizeof extra_vs);
            point_state[5] = controls[n];
            memcpy(tail, point_state, sizeof point_state);
            CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
            point_state[5] ^= 1;
            memcpy(tail, point_state, sizeof point_state);
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "PA_CL_VS_OUT_CNTL"));
        }
#include "distances.inc"
        const uint32_t *modules[] = { ClipX, CullX, CullNegative };
        uint32_t lengths[] = { sizeof ClipX, sizeof CullX, sizeof CullNegative };
        for (unsigned n = 0; n < 3; n++) {
            point_vs[pos + 3] = 4;
            extra_vs[pos] = 0x7E1002F3;
            extra_vs[pos + 3] = 0xF80008D1;
            extra_vs[pos + 4] = 8;
            pair[0].code = n == 2 ? extra_vs : point_vs;
            pair[0].code_bytes = n == 2 ? sizeof extra_vs : sizeof point_vs;
            pair[0].spv = modules[n];
            pair[0].spv_bytes = lengths[n];
            pair[0].requirements = variants[1].requirements | RL_ORBIS_VS_PARAM1 | ((n ? 2u : 1u) << 16);
            memcpy(g_data + (SHADER - DATA), pair[0].code, pair[0].code_bytes);
            point_state[5] = controls[n != 0];
            memcpy(tail, point_state, sizeof point_state);
            g_data[0x64] = n == 2 ? 5 : n == 0 ? 4 : 0;
            rc = in_child(run_it, &a, out, sizeof out);
            if (rc != 33)
                fprintf(stderr, "distance %u: %s", n, out);
            CHECK_EQ(rc, 33);
        }
        segs[1].size = 0x8000;
        g_data[0x58] = 1;
        g_data[0x64] = 6;
        uint32_t routed[sizeof extra_vs / 4 + 1];
        memcpy(routed, extra_vs, pos * 4);
        routed[pos] = 0x7E1002FF;
        routed[pos + 1] = 0x00010001;
        memcpy(routed + pos + 2, extra_vs + pos + 1, sizeof extra_vs - 4 * (pos + 1));
        routed[pos + 4] = 0xF80008D4;
        routed[pos + 5] = 0x08080808;
        pair[0] = variants[1];
        pair[0].code = routed;
        pair[0].code_bytes = sizeof routed;
        pair[0].requirements |= RL_ORBIS_VS_PARAM1 | (5u << 16) | (1u << 19) | (1u << 27);
        memcpy(g_data + (SHADER - DATA), routed, sizeof routed);
        point_state[5] = controls[4];
        memcpy(tail, point_state, sizeof point_state);
        tail += sizeof point_state;
        uint32_t route[] = {
            0xC0016900, 0x318, (DATA + 0x4000) >> 8, 0xC0016900, 0x31B, 2 << 13,
            0xC0016900, 0x3B8, (1 << 24) | 2, 0xC0016900, 0x292, 2,
            0xC0066900, 0x115, 0x40800000, 0x40800000, 0x41000000, 0x41000000, 0x3F800000, 0,
            0xC0026900, 0x96, 0x80020003, 0x000D000C,
        };
        size += sizeof route / 4;
        memcpy(g_data + (DCB - DATA) + 8, &size, 4);
        memcpy(tail, route, sizeof route);
        memcpy(tail + sizeof route, commands + count - 11, 44);
        rc = in_child(run_it, &a, out, sizeof out);
        if (rc != 33)
            fprintf(stderr, "routed: %s", out);
        CHECK_EQ(rc, 33);
        route[5] = 0;
        memcpy(tail, route, sizeof route);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "layer outside CB_COLOR0_VIEW"));
        route[5] = 2 << 13;
        route[21] = 0x98;
        memcpy(tail, route, sizeof route);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "missing viewport scissor"));
        route[21] = 0x96;
        memcpy(tail, route, sizeof route);
        tail += sizeof route;
        extra_vs[pos] = 0x7E100201;
        extra_vs[pos + 3] = 0xF80008D4;
        extra_vs[pos + 4] = 0x08080808;
        pair[0].code = extra_vs;
        pair[0].code_bytes = sizeof extra_vs;
        pair[0].user_sgprs = 2;
        pair[0].requirements = variants[1].requirements | RL_ORBIS_VS_PARAM1 | 0x800D0000u;
        memcpy(g_data + (SHADER - DATA), extra_vs, sizeof extra_vs);
        uint32_t dynamic[] = { 0xC0026900, 0x94, 0x80000000, 0x00100010, 0xC0037600, 0x4B, 4, 0xFFFFFFFF, 0x10001 };
        size += sizeof dynamic / 4;
        memcpy(g_data + (DCB - DATA) + 8, &size, 4);
        memcpy(tail + sizeof dynamic, commands + count - 11, 44);
        memcpy(tail, dynamic, sizeof dynamic);
        rc = in_child(run_it, &a, out, sizeof out);
        if (rc != 33)
            fprintf(stderr, "uniform route: %s", out);
        CHECK_EQ(rc, 33);
        dynamic[8] = 2;
        g_data[0x58] = 2;
        g_data[0x64] = 0;
        memcpy(tail, dynamic, sizeof dynamic);
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        dynamic[8] = 3;
        memcpy(tail, dynamic, sizeof dynamic);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "layer outside CB_COLOR0_VIEW"));
        dynamic[8] = 0x20001;
        memcpy(tail, dynamic, sizeof dynamic);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "missing viewport transform"));
        dynamic[8] = 0x100000;
        memcpy(tail, dynamic, sizeof dynamic);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "unsupported POS1.z route bits"));
        dynamic[8] = 2;
        memcpy(tail, dynamic, sizeof dynamic);
        tail += sizeof dynamic;
        segs[1].size = 0xC000;
        uint32_t zbase = (DATA + 0x7000) >> 8, marker = 0xD32;
        memcpy(g_data + 0x50, &marker, 4);
        uint32_t depth[] = {
            0xC0016900, 0x200, 0x76, 0xC0016900, 0x10, 3, 0xC0016900, 7, (15 << 16) | 15,
            0xC0016900, 0x12, zbase, 0xC0016900, 0x14, zbase, 0xC0026900, 0x113, 0, 0x3F000000,
            0xC0016900, 2, 1 | (3 << 13),
        };
        size += sizeof depth / 4;
        memcpy(g_data + (DCB - DATA) + 8, &size, 4);
        memcpy(tail + sizeof depth, commands + count - 11, 44);
        memcpy(tail, depth, sizeof depth);
        rc = in_child(run_it, &a, out, sizeof out);
        if (rc != 33)
            fprintf(stderr, "depth route: %s", out);
        CHECK_EQ(rc, 33);
        depth[21] = 1 | (2 << 13);
        memcpy(tail, depth, sizeof depth);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "layer outside DB_DEPTH_VIEW"));
        depth[21] = 1 | (3 << 13) | (1 << 24);
        memcpy(tail, depth, sizeof depth);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "DB_DEPTH_VIEW"));
        return;
    }
#include "unorm_spv.inc"
    if (feature == GFX_MRT_UNORM8) {
#include "mrt_spv.inc"
        rl_orbis_graphics mrt[] = { catalog[0], catalog[1] };
        p.graphics = mrt;
        segs[1].size = 0x8000;
        for (unsigned n = 2; n <= 4; n += 2) {
            bool dual = n == 2;
            g_data[0x4C] = dual ? 11 : 12;
            mrt[1].requirements = RL_ORBIS_PS_NO_LIVE_INPUTS | RL_ORBIS_PS_MRT;
            mrt[1].spv = dual ? Dual : Quad;
            mrt[1].spv_bytes = dual ? sizeof Dual : sizeof Quad;
            mrt[1].color_format = dual ? 0x74 : 0x4444;
            uint32_t targets[96] = { 0xC0016900, 0x1C5, mrt[1].color_format,
                0xC0026900, 0x8E, dual ? 0x33 : 0xF0FF, dual ? 0x33 : 0xFFFF };
            unsigned at = 7;
            for (unsigned i = 0; i < n; i++) {
                unsigned reg = 0x318 + 15 * i;
                unsigned info = dual ? (i ? 0x70414 : 0x714) : 0x730;
                uint32_t slot[] = { 0xC0016900, reg, (DATA + (i + 1) * 0x1000) >> 8,
                    0xC0016900, reg + 4, info, 0xC0016900, 0x3B0 + i, (15 << 14) | 15,
                    0xC0016900, 0x3B8 + i, 1 << 24, 0xC0016900, 0x1E0 + i, !dual && i == 1 ? 0x40000101 : 0 };
                memcpy(targets + at, slot, sizeof slot);
                at += sizeof slot / 4;
            }
            memcpy(targets + at, commands + count - 11, 44);
            uint32_t length = count + at;
            memcpy(g_data + (DCB - DATA) + 8, &length, 4);
            uint8_t *tail = g_data + (WORDS - DATA) + 4 * (count - 11);
            memcpy(tail, targets, (at + 11) * 4);
            rc = in_child(run_it, &a, out, sizeof out);
            if (rc != 33)
                fprintf(stderr, "%s", out);
            CHECK_EQ(rc, 33);
            fprintf(stderr, "GFX10 MRT %u: 256 pixels and padding matched on each attachment\n", n);
            if (!dual) {
                targets[5] = 0xFFFF;
                for (unsigned i = 0; i < 4; i++) {
                    targets[12 + i * 15] = 10 << 2;
                    targets[21 + i * 15] = 0;
                }
                memcpy(tail, targets, at * 4);
                mrt[1].spv = UnormCodes;
                mrt[1].spv_bytes = sizeof UnormCodes;
                g_data[0x4C] = 25;
                rc = in_child(run_it, &a, out, sizeof out);
                if (rc != 33)
                    fprintf(stderr, "%s", out);
                CHECK_EQ(rc, 33);
                /** @brief Same module across masks 15,5,15. Require 5 to export the ramp;
                 * the middle strip enables copy blending only on targets one and three. */
                uint32_t mixed[sizeof UnormCodes / 4];
                memcpy(mixed, UnormCodes, sizeof mixed);
                CHECK_EQ(mixed[155], 15);
                mixed[155] = 5;
                mrt[1].spv = mixed;
                uint32_t change[] = {
                    0xC0012D00, 3, 2,
                    0xC0016900, 0x1E1, 0x40000001, 0xC0016900, 0x1E3, 0x40000001,
                    0xC0026900, 0x81, 0x80000004, 0x00100010, 0xC0012D00, 3, 2,
                    0xC0016900, 0x1E1, 0, 0xC0016900, 0x1E3, 0,
                    0xC0026900, 0x81, 0x8000000C, 0x00100010,
                };
                memcpy(tail + at * 4, change, sizeof change);
                memcpy(tail + at * 4 + sizeof change, commands + count - 11, 44);
                length += sizeof change / 4;
                memcpy(g_data + (DCB - DATA) + 8, &length, 4);
                g_data[0x4C] = 26;
                rc = in_child(run_it, &a, out, sizeof out);
                if (rc != 33)
                    fprintf(stderr, "%s", out);
                CHECK_EQ(rc, 33);
                for (unsigned row = 0; row < 8; row++) {
                    bool four = row >= 4;
                    mrt[1] = four ? RoundFour[0] : RoundOne[0];
                    memcpy(g_data + (SHADER - DATA) + 0x200, mrt[1].code, mrt[1].code_bytes);
                    unsigned pos = four ? at : 0;
                    uint32_t config[] = { 0xC0016900, 0x1B6, 0, 0xC0027600, 0x0A, 0xC0000,
                        four ? 16 : 8 };
                    uint32_t users[10] = { four ? 0xC0087600 : 0xC0047600, 0x0C };
                    for (unsigned j = 0; j < (four ? 16u : 4u); j++) {
                        static const uint32_t f32[] = { 0x3EFFFFFF, 0x3F000000, 0x3F000001, 0x3F800000 };
                        static const uint32_t f16[] = { 0x37FF, 0x3800, 0x3801, 0x3C00 };
                        unsigned at_value = (row + j + j / 4) % 4;
                        if (four)
                            users[2 + j / 2] |= f16[at_value] << (16 * (j % 2));
                        else
                            users[2 + j] = f32[at_value];
                    }
                    memcpy(tail, targets, pos * 4);
                    memcpy(tail + pos * 4, config, sizeof config);
                    pos += 7;
                    memcpy(tail + pos * 4, users, four ? 40 : 24);
                    pos += four ? 10 : 6;
                    memcpy(tail + pos * 4, commands + count - 11, 44);
                    length = count + pos;
                    memcpy(g_data + (DCB - DATA) + 8, &length, 4);
                    g_data[0x4C] = 17 + row;
                    rc = in_child(run_it, &a, out, sizeof out);
                    if (rc != 33)
                        fprintf(stderr, "%s", out);
                    CHECK_EQ(rc, 33);
                }
                memcpy(g_data + (SHADER - DATA) + 0x200, ps, sizeof ps);
                fprintf(stderr, "GFX10 UNORM8: every byte and both sides of half matched, single and MRT4\n");
            }
            if (dual) {
                const struct { unsigned index, value; const char *reason; } invalid[] = {
                    { 24, targets[9], "overlapping color targets" },
                    { 27, 0, "export without CB_COLOR1" },
                    { 27, 0x714, "incompatible with CB_COLOR1" },
                    { 30, 15, "CB_COLOR1 size mismatch" },
                    { 36, 0x40000001, "CB_BLEND1_CONTROL" },
                    { 6, 3, "CB_SHADER_MASK" },
                    { 5, 0x133, "extra color target 2" },
                };
                for (unsigned i = 0; i < sizeof invalid / sizeof invalid[0]; i++) {
                    memcpy(tail + 4 * invalid[i].index, &invalid[i].value, 4);
                    CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, invalid[i].reason));
                    memcpy(tail + 4 * invalid[i].index, targets + invalid[i].index, 4);
                }
                uint32_t alias[] = { 0xC0016900, 0x200, 0x76, 0xC0016900, 0x10, 3,
                    0xC0016900, 7, (15 << 16) | 15, 0xC0016900, 0x12, targets[24], 0xC0016900, 0x14, targets[24] };
                memcpy(tail + 4 * at, alias, sizeof alias);
                memcpy(tail + 4 * at + sizeof alias, commands + count - 11, 44);
                length += sizeof alias / 4;
                memcpy(g_data + (DCB - DATA) + 8, &length, 4);
                CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "overlapping color and depth"));
            }
        }
        return;
    }
    g_data[0x4C] = 1;
    segs[1].size = 0x4000;
    /** @brief Synthetic NGG passthrough from the Orbis stage triangle fixture. */
#include "prim_spv.inc"
#include "filtered_spv.inc"
#include "volume.inc"
    rl_orbis_graphics stages[] = { { PrimCode, Prim, sizeof PrimCode, sizeof Prim, 2, 0, 0, 0, 0, 32, .source = SHADER }, catalog[1] };
    memcpy(g_data + (SHADER - DATA), PrimCode, sizeof PrimCode);
    p.graphics = stages;
    static const uint32_t launch[] = {
        0xC0016900, 0x2D5, (1u << 25) | (1u << 22) | (1u << 13) | (2u << 3),
        0xC0016900, 0x1B1, 0x80, 0xC0026900, 0x1C2, 1, 0x44,
        0xC0016900, 0x207, (1u << 18) | (1u << 21) | (1u << 24),
        0xC0016900, 0x2D3, 1, 0xC0027600, 0xC8, SHADER >> 8, 0,
        0xC0016900, 0x1FF, 3, 0xC0017900, 0x25B, (3 << 9) | 1,
        0xC0027600, 0x8A, 3u << 29, 3u << 16,
    };
    const uint32_t prefix = count - 11;
    const uint32_t extended = count + sizeof launch / 4;
    memcpy(g_data + (DCB - DATA) + 8, &extended, 4);
    memcpy(g_data + (WORDS - DATA) + 4 * prefix, launch, sizeof launch);
    memcpy(g_data + (WORDS - DATA) + 4 * prefix + sizeof launch, commands + prefix, 44);
    uint8_t *draw = g_data + (WORDS - DATA) + 4 * prefix + sizeof launch;
    uint32_t group[] = {
        0xC0017900, 0x25B, (32 << 9) | 32, 0xC0016900, 0x1FF, 32,
        0xC0016900, 0x291, 32 | (32 << 11) | (32 << 22),
        0xC0016900, 0x1E0, 0x40000101, 0xC0017600, 0x0C, 0x3E800000,
    };
    if (feature == GFX_NGG) {
        uint32_t errors[] = { 0xC0016900, 0x205, 1u << 20, 0xC0016900, 0x1C4, 1, 0xC0016900, 0x2E5, 1 };
        uint32_t combined = extended + sizeof errors / 4;
        uint8_t *bad_state = g_data + (WORDS - DATA) + 4 * prefix + sizeof launch;
        memcpy(g_data + (DCB - DATA) + 8, &combined, 4);
        memcpy(bad_state, errors, sizeof errors);
        memcpy(bad_state + sizeof errors, commands + prefix, 44);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "PERSP_CORR_DIS") &&
              strstr(out, "SPI_SHADER_Z_FORMAT") && strstr(out, "VGT_STRMOUT_CONFIG") && !strstr(out, "fnv1a64") &&
              !strstr(out, "VGT_SHADER_STAGES_EN=") && !strstr(out, "wave="));
        memcpy(g_data + (DCB - DATA) + 8, &extended, 4);
        memcpy(bad_state, commands + prefix, 44);
        g_data[WORDS - DATA + 4] = 2;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "NGG layer"));
        g_data[WORDS - DATA + 4] = 1;
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        draw[4] = 6;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "NGG single triangle"));
        stages[0].requirements = 1u << 31;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "NGG requirements"));
        stages[0].requirements = RL_ORBIS_GS_VERTEX_PASSTHROUGH;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "GE_CNTL") && !strstr(out, "GE_CNTL 0x") &&
              !strstr(out, "vertices wave"));
        uint32_t grouped = extended + sizeof group / 4;
        memcpy(g_data + (DCB - DATA) + 8, &grouped, 4);
        memcpy(draw, group, sizeof group);
        memcpy(draw + sizeof group, commands + prefix, 44);
        draw[sizeof group + 4] = 6;
        g_data[0x64] = 1;
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        g_data[0x64] = 0;
        draw[sizeof group + 4] = 33;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "GE_CNTL"));
        draw[sizeof group + 4] = 5;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "triangle list"));
        draw[sizeof group + 4] = 6;
        draw[32] = 31;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "VGT_GS_ONCHIP_CNTL"));
        draw[32] = 32;
        draw[20] = 31;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "GE_MAX_OUTPUT_PER_SUBGROUP"));
        uint32_t code[sizeof PrimCode / 4 + 1];
        memcpy(code, PrimCode, 24 * 4);
        code[24] = 0x7E100209;
        memcpy(code + 25, PrimCode + 24, sizeof PrimCode - 24 * 4);
        memcpy(g_data + (SHADER - DATA), code, sizeof code);
        stages[0].code = code;
        stages[0].code_bytes = sizeof code;
        stages[0].user_sgprs = 2;
        stages[0].requirements = 0x800D0001;
        segs[1].size = 0x8000;
        g_data[0x58] = 1;
        g_data[0x64] = 6;
        uint32_t route[] = {
            0xC0016900, 0x318, (DATA + 0x4000) >> 8, 0xC0016900, 0x31B, 2 << 13,
            0xC0016900, 0x3B8, (1 << 24) | 2, 0xC0016900, 0x292, 2,
            0xC0066900, 0x115, 0x40800000, 0x40800000, 0x41000000, 0x41000000, 0x3F800000, 0,
            0xC0026900, 0x96, 0x80020003, 0x000D000C, 0xC0026900, 0x94, 0x80000000, 0x00100010,
            0xC0016900, 0x207, 0x012C0000, 0xC0037600, 0x8B, (3 << 16) | 4, 0xFFFFFFFF, 0x10001,
        };
        uint32_t total = extended + 9 + sizeof route / 4;
        memcpy(g_data + (DCB - DATA) + 8, &total, 4);
        memcpy(draw, group, 36);
        memcpy(draw + 36, route, sizeof route);
        memcpy(draw + 36 + sizeof route, commands + prefix, 44);
        int routed = in_child(run_it, &a, out, sizeof out);
        if (routed != 33)
            fprintf(stderr, "ngg route: %s", out);
        CHECK_EQ(routed, 33);
        route[sizeof route / 4 - 1] = 2;
        memcpy(draw + 36, route, sizeof route);
        g_data[0x58] = 2;
        g_data[0x64] = 0;
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        return;
    }
    stages[0].requirements = RL_ORBIS_GS_VERTEX_PASSTHROUGH;

    rl_orbis_graphics flat[] = { stages[0], stages[1] };
    flat[0].spv = FlatVertex;
    flat[0].spv_bytes = sizeof FlatVertex;
    flat[0].requirements = RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_FLAT_PARAM0 | RL_ORBIS_GS_PARAM0_ZW;
    flat[1].spv = FlatPixel;
    flat[1].spv_bytes = sizeof FlatPixel;
    flat[1].ps_input_addr = 2;
    flat[1].requirements = RL_ORBIS_PS_FLAT_PARAM0 | RL_ORBIS_PS_PARAM0_ZW;
    p.graphics = flat;
    uint32_t params[] = {
        0xC0016900, 0x207, 0, 0xC0016900, 0x1C3, 4, 0xC0016900, 0x1B1, 0,
        0xC0016900, 0x191, 1u << 10, 0xC0016900, 0x1B6, 0x8001, 0xC0026900, 0x1B3, 2, 2,
    };
    uint32_t flat_count = extended + 9 + sizeof params / 4;
    memcpy(g_data + (DCB - DATA) + 8, &flat_count, 4);
    memcpy(draw, group, 36);
    memcpy(draw + 36, params, sizeof params);
    memcpy(draw + 36 + sizeof params, commands + prefix, 44);
    uint8_t *regs = draw + 36 + sizeof params;
    if (feature == GFX_INDEXED_GLOBAL) {
#include "ngg_global_rows.inc"
        flat[0] = graphics[0];
        memcpy(g_data + (SHADER - DATA), flat[0].code, flat[0].code_bytes);
        flat[1].source = SHADER + 0x300;
        const uint32_t pixel_pc = flat[1].source >> 8;
        memcpy(g_data + (WORDS - DATA) + 13 * 4, &pixel_pc, 4);
        memcpy(g_data + (SHADER - DATA) + 0x300, ps, sizeof ps);
        const uint32_t state[] = {
            0xC0017600, 0x8A, (3u << 29) | 0xC0000,
            0xC0097600, 0x8B, (3u << 16) | 16, 0, 0, DATA + 0xF20, 0, DATA + 0xC00, 0, DATA + 0xC80, 0,
            0xC0016900, 0x1B1, 2,
            0xC0017A00, 0x20000243, 0x400,
            0xC0042700, 6, DATA + 0xE00, 0, 6, 0,
        };
        const uint32_t descriptor[][4] = {
            { DATA + 0xD00, 32 << 16, 3, 0x11038FAC },
            { DATA + 0xD00, 32 << 16, 3, 0x1104DFAC },
            { DATA + 0xD00, 32 << 16, 3, 0x11040FAC },
        };
        const uint32_t layout[] = { 0, 1 | (12 << 14), 2 | (4 << 14) };
        const uint16_t ids[] = { 0, 1, 2, 0, 1, 2 };
        const float pos[3][4] = { { -1, -1, .5f, 1 }, { 3, -1, .5f, 1 }, { -1, 3, .5f, 1 } };
        const uint32_t colors[3][4] = {
            { 0, 0, 0, 0x3F800000 },
            { 0, 0, 0, 0x3F800000 },
            { 0x00400000, 0xFE800000, 0x3F800000, 0x3F800000 },
        };
        const uint64_t base = DATA + 0xF40;
        memcpy(g_data + 0xC00, descriptor, sizeof descriptor);
        memcpy(g_data + 0xC80, layout, sizeof layout);
        memcpy(g_data + 0xE00, ids, sizeof ids);
        memcpy(g_data + 0xF20, &base, sizeof base);
        memcpy(g_data + 0xF40, colors, sizeof colors);
        for (unsigned n = 0; n < 3; n++) {
            const uint32_t packed = 0x00FF0000;
            memcpy(g_data + 0xD00 + 32 * n, &packed, sizeof packed);
            memcpy(g_data + 0xD0C + 32 * n, pos[n], sizeof pos[n]);
        }
        memcpy(regs, state, sizeof state);
        memcpy(regs + sizeof state, commands + prefix + 3, 32);
        uint32_t length = flat_count + sizeof state / 4 - 3;
        memcpy(g_data + (DCB - DATA) + 8, &length, 4);
        rc = in_child(run_it, &a, out, sizeof out);
        if (rc != 33)
            fprintf(stderr, "%s", out);
        CHECK_EQ(rc, 33);
        const uint64_t missing = DATA + 0x4000;
        memcpy(g_data + 0xF20, &missing, sizeof missing);
        rc = in_child(run_it, &a, out, sizeof out);
        CHECK(rc > 0 && strstr(out, "NGG GLOBAL unreadable snapshot"));
        return;
    }
    if (feature == GFX_TABLES || feature == GFX_INDEXED_TABLES) {
        {
#include "ngg_tables.inc"
            flat[0] = graphics[0];
        }
        flat[1].source = SHADER + 0x300;
        const uint32_t pixel_pc = flat[1].source >> 8;
        CHECK_EQ(commands[13], (SHADER + 0x200) >> 8);
        memcpy(g_data + (WORDS - DATA) + 13 * 4, &pixel_pc, 4);
        memcpy(g_data + (SHADER - DATA) + 0x300, ps, sizeof ps);
        memcpy(g_data + (SHADER - DATA), flat[0].code, flat[0].code_bytes);
        const uint32_t tables[] = {
            0xC0057600, 0x8B, (3u << 16) | 8, DATA + 0xC00, 0, DATA + 0xC80, 0,
            0xC0016900, 0x1B1, 2,
        };
        const uint32_t descriptors[] = {
            DATA + 0xCFC, 12 << 16, 3, 0x11000000,
            DATA + 0xD1C, 8 << 16, 3, 0x11040FAC,
            DATA + 0xD30, 16 << 16, 3, 0x11000000,
        };
        uint32_t attrs[] = { (74 << 7) | (4 << 14), 2 | (77 << 7) | (12 << 14) | (1 << 26), 1 | (8 << 14) };
        const float stream[] = {
            -1, -1, 0.5f, 3, -1, 0.5f, -1, 3, 0.5f,
            0, 0, 0, 0, 0, 0,
            1, 0, 1, 1, 0, 1, 0, 1, 0, 1, 0, 1,
        };
        memcpy(g_data + 0xC00, descriptors, sizeof descriptors);
        memcpy(g_data + 0xC80, attrs, sizeof attrs);
        memcpy(g_data + 0xD00, stream, sizeof stream);
        memcpy(regs, tables, sizeof tables);
        memcpy(regs + sizeof tables, commands + prefix, 44);
        uint32_t length = flat_count + sizeof tables / 4;
        if (feature == GFX_INDEXED_TABLES) {
            rl_orbis_vertex_tables metadata = *flat[0].tables;
            metadata.indexed = 1;
            flat[0].tables = &metadata;
            uint16_t indices[] = { 0, 1, 2, 0, 1, 2 };
            memcpy(g_data + 0xE00, indices, sizeof indices);
            const uint32_t indexed[] = { 0xC0017A00, 0x20000243, 0, 0xC0042700, 6, DATA + 0xE00, 0, 6, 0 };
            uint8_t *tail = regs + sizeof tables;
            memcpy(tail, indexed, sizeof indexed);
            memcpy(tail + sizeof indexed, commands + prefix + 3, 32);
            length += 6;
            memcpy(g_data + (DCB - DATA) + 8, &length, 4);
            rc = in_child(run_it, &a, out, sizeof out);
            if (rc != 33)
                fprintf(stderr, "%s", out);
            CHECK_EQ(rc, 33);
            const uint32_t request = 0x400, other = 0x401;
            memcpy(tail + 8, &request, 4);
            CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
            memcpy(tail + 8, &other, 4);
            rc = in_child(run_it, &a, out, sizeof out);
            CHECK(rc > 0 && strstr(out, "unsupported VGT_INDEX_TYPE"));
            memcpy(tail + 8, &request, 4);
            indices[5] = 3;
            memcpy(g_data + 0xE00, indices, sizeof indices);
            rc = in_child(run_it, &a, out, sizeof out);
            CHECK(rc > 0 && strstr(out, "NGG table record count"));
            indices[5] = 2;
            memcpy(g_data + 0xE00, indices, sizeof indices);
            metadata.indexed = 0;
            rc = in_child(run_it, &a, out, sizeof out);
            CHECK(rc > 0 && strstr(out, "NGG table draw shape"));
            return;
        }
        memcpy(g_data + (DCB - DATA) + 8, &length, 4);
        rc = in_child(run_it, &a, out, sizeof out);
        if (rc != 33)
            fprintf(stderr, "%s", out);
        CHECK_EQ(rc, 33);
        attrs[0] |= 1 << 26;
        memcpy(g_data + 0xC80, attrs, sizeof attrs);
        g_data[0x64] = 5;
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        attrs[0] ^= 1 << 26;
        memcpy(g_data + 0xC80, attrs, sizeof attrs);
        memset(g_data + 0xD44, 0, 4);
        g_data[0x64] = 3;
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        fprintf(stderr, "NGG table XYZ/XY/XYZW offsets 4/8/12: magenta, collapsed, red\n");
        const rl_orbis_graphics original = flat[0];
        for (unsigned n = 1; n <= 4; n *= 2) {
            if (n == 1) {
#include "ngg_tables_1.inc"
                flat[0] = graphics[0];
            } else if (n == 2) {
#include "ngg_tables_2.inc"
                flat[0] = graphics[0];
            } else {
#include "ngg_tables_4.inc"
                flat[0] = graphics[0];
            }
            CHECK(flat[0].code_bytes <= 0x300);
            memcpy(g_data + (SHADER - DATA), flat[0].code, flat[0].code_bytes);
            uint32_t words[4] = { 0 };
            words[n - 1] = attrs[0];
            for (unsigned i = 1; i < n; i++) {
                const unsigned offset = 4 * (i + 1);
                const unsigned start = 0xD24 + 48 * (i - 1);
                uint32_t desc[] = { DATA + start - offset, 16 << 16, 3, 0x11000000 };
                memcpy(g_data + 0xC00 + 16 * i, desc, sizeof desc);
                words[n - 1 - i] = i | (77 << 7) | (offset << 14);
                memset(g_data + start, 0, 48);
            }
            memcpy(g_data + 0xC80, words, sizeof words);
            for (unsigned c = 0; c < (n == 4 ? 3u : 1u); c++) {
                const float color[] = { 1, 0, 0, 1 };
                if (n > 1) {
                    memset(g_data + 0xD24, 0, 12);
                    memset(g_data + 0xD54, 0, 12);
                    memcpy(g_data + 0xD24 + c * 48, color, sizeof color);
                }
                g_data[0x64] = n == 1 ? 7 : n == 2 ? 9 : c == 0 ? 3 : c == 1 ? 2 : 8;
                rc = in_child(run_it, &a, out, sizeof out);
                if (rc != 33)
                    fprintf(stderr, "%s", out);
                CHECK_EQ(rc, 33);
                if (g_data[0x64] >= 7) {
                    const char *device = strstr(out, "NGG table device: ");
                    CHECK(device != NULL);
                    size_t len = strcspn(device, "\r\n");
                    CHECK(len > strlen("NGG table device: "));
                    fprintf(stderr, "%.*s (%u fetches)\n", (int)len, device, n);
                }
            }
        }
        fprintf(stderr, "NGG tables 1/2/4: white, red, independent red/green/blue\n");
        flat[0] = original;
        memcpy(g_data + (SHADER - DATA), flat[0].code, flat[0].code_bytes);
        memcpy(g_data + 0xC00, descriptors, sizeof descriptors);
        memcpy(g_data + 0xC80, attrs, sizeof attrs);
        memcpy(g_data + 0xD00, stream, sizeof stream);
        memset(g_data + 0xD44, 0, 4);
        g_data[0x64] = 3;
        const uint32_t last[] = { 0xC0016900, 0x205, 1u << 19 };
        memcpy(regs + sizeof tables, last, sizeof last);
        memcpy(regs + sizeof tables + sizeof last, commands + prefix, 44);
        length += sizeof last / 4;
        memcpy(g_data + (DCB - DATA) + 8, &length, 4);
        rc = in_child(run_it, &a, out, sizeof out);
        if (rc > 0 && strstr(out, "requires VK_EXT_provoking_vertex")) {
            const char *ci = getenv("RELIFT_CI"), *device = getenv("RELIFT_VK_DEVICE");
            const char *reason = "VK_EXT_provoking_vertex provokingVertexLast for NGG table readback";
            if (getenv("RELIFT_VK_REQUIRE") || (ci && !strcmp(ci, "1") && device && *device))
                t_fail(__FILE__, __LINE__, reason, 0, 0, 0);
            else
                (void)T_PREREQUISITE(reason, false);
            return;
        }
        CHECK_EQ(rc, 33);
        attrs[1] ^= 1 << 26;
        memcpy(g_data + 0xC80, attrs, sizeof attrs);
        g_data[0x64] = 2;
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        fprintf(stderr, "NGG table last vertex: instance red, vertex green\n");
        return;
    }
    if (feature == GFX_PIXEL_ARITHMETIC) {
#include "pixel_arithmetic_spv.inc"
        rl_orbis_graphics pair[] = {
            { .code = PixelArithmeticVs, .code_bytes = sizeof PixelArithmeticVs,
              .spv = PixelArithmeticVertex, .spv_bytes = sizeof PixelArithmeticVertex,
              .param_spv = PixelArithmeticParameters, .param_spv_bytes = sizeof PixelArithmeticParameters,
              .param_channels = { 0xffff },
              .stage = 2, .user_sgprs = 8, .wave_size = 32, .source = SHADER,
              .requirements = RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0 | RL_ORBIS_GS_PARAM0_ZW |
                              RL_ORBIS_GS_RAW_BUFFER | (3u << 8),
              .raw_pair = 1, .raw_size_word = 3, .raw_quads = 3 },
            { .code = PixelArithmeticPs, .code_bytes = sizeof PixelArithmeticPs,
              .spv = PixelArithmeticFragment, .spv_bytes = sizeof PixelArithmeticFragment,
              .stage = 1, .rsrc1_mode = 0x2C0000, .ps_input_addr = 2, .color_format = 4, .wave_size = 64,
              .source = SHADER + 0x200, .dx10_clamp_key = 2, .param_channels = { 0x1139 },
              .requirements = RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_PARAM0_ZW | RL_ORBIS_PS_PARAM1 |
                              RL_ORBIS_PS_DX10_CLAMP | RL_ORBIS_PS_ARITHMETIC | (4u << 19) | (3u << 24) },
        };
        p.graphics = pair;
        memcpy(g_data + (SHADER - DATA), pair[0].code, pair[0].code_bytes);
        memcpy(g_data + (SHADER - DATA) + 0x200, pair[1].code, pair[1].code_bytes);
        static const float positions[][4] = {
            { -1, -1, 0.5f, 1 }, { 3, -1, 0.5f, 1 }, { -1, 3, 0.5f, 1 },
            { -1, -1, 0.5f, 1 }, { 3, -1, 0.5f, 1 }, { -1, 3, 0.5f, 1 },
        };
        static const float attributes[][4] = {
            { -1.25f, 0.75f, 0.5f, 0.25f }, { 6.75f, 0.75f, 0.5f, 0.25f }, { -1.25f, 0.75f, 0.5f, 0.25f },
            { -0.75f, 0.75f, 0.5f, 0.25f }, { 7.25f, 0.75f, 0.5f, 0.25f }, { -0.75f, 0.75f, 0.5f, 0.25f },
        };
        static const uint16_t indices[] = { 5, 3, 4 };
        memcpy(g_data + 0xD00, positions, sizeof positions);
        memcpy(g_data + 0xD60, attributes, sizeof attributes);
        memcpy(g_data + 0xDC0, indices, sizeof indices);
        const uint32_t state[] = {
            0xC0097600, 0x8B, (3u << 16) | 16,
            DATA + 0xD00, 0, sizeof positions, 0x30000000,
            DATA + 0xD60, 0, sizeof attributes, 0x30000000,
            0xC0027600, 0x0A, 0x2C0000, 0,
            0xC0016900, 0x1B1, 6, 0xC0016900, 0x1B6, 4, 0xC0016900, 0x1C5, 4,
            0xC0026900, 0x292, 0, 0, 0xC0016900, 0x2F8, 0,
            0xC0026900, 0x200, 0, 0, 0xC0016900, 0x2DC, 0, 0xC0016900, 0x019, 0,
            0xC0016900, 0x212, 0, 0xC0016900, 0x1C4, 0, 0xC0016900, 0x000, 0,
            0xC0016900, 0x203, 0x10, 0xC0016900, 0x1B8, 1u << 24, 0xC0016900, 0x31D, 0,
            0xC0017900, 0x263, 0,
        };
        const uint32_t indexed[] = { 0xC0017A00, 0x20000243, 0, 0xC0042700, 3, DATA + 0xDC0, 0, 3, 0 };
        const uint32_t link[] = { 0xC0046900, 0x191, 0, 1, 2, 3 };
        memcpy(regs, state, sizeof state);
        uint8_t *link_at = regs + sizeof state;
        memcpy(link_at, link, sizeof link);
        uint8_t *tail = link_at + sizeof link;
        uint32_t length = flat_count + (sizeof state + sizeof link) / 4;
        g_data[0x4C] = SUBMIT_PIXEL_ARITHMETIC;
        for (unsigned i = 0; i < 2; i++) {
            uint32_t bytes = i ? sizeof indexed : 12;
            memcpy(tail, i ? indexed : commands + prefix, bytes);
            memcpy(tail + bytes, commands + prefix + 3, 32);
            uint32_t draw_length = length + (bytes - 12) / 4;
            memcpy(g_data + (DCB - DATA) + 8, &draw_length, 4);
            g_data[0x64] = i;
            rc = in_child(run_it, &a, out, sizeof out);
            check_perspective_result(rc, out, i ? "pixel arithmetic indexed" : "pixel arithmetic AUTO");
        }
        memcpy(tail, commands + prefix, 44);
        memcpy(g_data + (DCB - DATA) + 8, &length, 4);
        g_data[0x64] = 0;
        const uint32_t strip[] = { 0xC0017A00, 0x10000242, RL_ORBIS_PRIM_TRIANGLE_STRIP };
        uint32_t strip_length = length + sizeof strip / 4;
        memcpy(g_data + (DCB - DATA) + 8, &strip_length, 4);
        memcpy(tail, strip, sizeof strip);
        memcpy(tail + sizeof strip, commands + prefix, 44);
        tail[sizeof strip + 4] = 4;
        for (unsigned orientation = 0; orientation <= 8; ++orientation) {
            for (unsigned v = 0; v < 4; ++v) {
                unsigned corner = (orientation & 1) ? (v >> 1) | ((v & 1) << 1) : v;
                corner ^= (orientation >> 1) & 3;
                float w = orientation == 8 ? 1.0f : (float)(1u << ((v + orientation) & 3));
                float pos[4] = { corner & 1 ? w : -w, corner & 2 ? w : -w, 0.5f * w, w };
                float attr[4] = { orientation == 8 ? (corner & 1 ? 2.75f : -1.25f) : 0.125f, 0.75f, 0.5f, 0.25f };
                memcpy(g_data + 0xD00 + v * 16, pos, sizeof pos);
                memcpy(g_data + 0xD60 + v * 16, attr, sizeof attr);
            }
            uint32_t constant = orientation == 8 ? 0 : 0x49504a31;
            memcpy(g_data + 0x68, &constant, 4);
            rc = in_child(run_it, &a, out, sizeof out);
            check_perspective_result(rc, out, "ordered center strip");
            if (rc == 33)
                CHECK(strstr(out, "partial ordered center strip") != NULL);
        }
        memcpy(g_data + 0xD00, positions, sizeof positions);
        memcpy(g_data + 0xD60, attributes, sizeof attributes);
        memcpy(tail, commands + prefix, 44);
        memcpy(g_data + (DCB - DATA) + 8, &length, 4);
        memcpy(link_at + 4 * 4, (uint32_t[]){ 3 }, 4);
        rc = in_child(run_it, &a, out, sizeof out);
        if (rc <= 0 || !strstr(out, "SPI_PS_INPUT_CNTL_2"))
            fprintf(stderr, "pixel arithmetic PARAM2 routing: %s", out);
        CHECK(rc > 0 && strstr(out, "SPI_PS_INPUT_CNTL_2"));
        memcpy(link_at, link, sizeof link);
        pair[0].param_spv = NULL;
        pair[0].param_error = "NGG additional parameters require all channels";
        rc = in_child(run_it, &a, out, sizeof out);
        CHECK(rc > 0 && strstr(out, "missing NGG parameter module") && strstr(out, pair[0].param_error));
        pair[0].param_spv = PixelArithmeticParameters;
        pair[0].param_error = NULL;
        pair[1].requirements |= RL_ORBIS_PS_TEXTURE;
        rc = in_child(run_it, &a, out, sizeof out);
        CHECK(rc > 0 && strstr(out, "PS arithmetic requirements"));
        pair[1].requirements &= ~RL_ORBIS_PS_TEXTURE;
        const uint32_t rectangle[] = {
            0xC0017A00, 0x10000242, RL_ORBIS_PRIM_RECTANGLES, 0xC0016900, 0x29B, 3,
        };
        memcpy(tail, rectangle, sizeof rectangle);
        memcpy(tail + sizeof rectangle, commands + prefix, 44);
        length += sizeof rectangle / 4;
        memcpy(g_data + (DCB - DATA) + 8, &length, 4);
        rc = in_child(run_it, &a, out, sizeof out);
        if (rc <= 0 || !strstr(out, "rectangle requires NGG perspective PARAM0"))
            fprintf(stderr, "pixel arithmetic rectangle: %s", out);
        CHECK(rc > 0 && strstr(out, "rectangle requires NGG perspective PARAM0"));
        memcpy(tail, commands + prefix, 44);
        length -= sizeof rectangle / 4;
        memcpy(g_data + (DCB - DATA) + 8, &length, 4);
        pair[0].code = PixelArithmeticPartialVs;
        pair[0].code_bytes = sizeof PixelArithmeticPartialVs;
        pair[0].param_spv = PixelArithmeticPartial;
        pair[0].param_spv_bytes = sizeof PixelArithmeticPartial;
        pair[0].param_channels[0] = 0xff3f;
        memcpy(g_data + (SHADER - DATA), pair[0].code, pair[0].code_bytes);
        rc = in_child(run_it, &a, out, sizeof out);
        check_perspective_result(rc, out, "pixel arithmetic partial PARAM1");
        pair[0].param_channels[0] = 0xff1f;
        pair[0].code = PixelArithmeticMissingVs;
        pair[0].code_bytes = sizeof PixelArithmeticMissingVs;
        memcpy(g_data + (SHADER - DATA), pair[0].code, pair[0].code_bytes);
        rc = in_child(run_it, &a, out, sizeof out);
        CHECK(rc > 0 && strstr(out, "PARAM1 shader reads unexported components 0x2"));
        return;
    }
    if (feature == GFX_MULTIPLIER || feature == GFX_RECTANGLE_START_STATE || feature == GFX_RECTANGLE_VRS_START) {
#include "ngg_windows.inc"
#include "ps_multiplier.inc"
        rl_orbis_graphics pair[] = { NggWindows[0], graphics[0] };
        p.graphics = pair;
        memcpy(g_data + (SHADER - DATA), pair[0].code, pair[0].code_bytes);
        memcpy(g_data + (SHADER - DATA) + 0x200, pair[1].code, pair[1].code_bytes);
        float vertices[6][4] = {
            { -1, -1, 0.5f, 1 }, { 3, -1, 0.5f, 1 }, { -1, 3, 0.5f, 1 },
            { 1, 1, 1, 1 }, { 1, 1, 1, 1 }, { 1, 1, 1, 1 },
        };
        if (feature != GFX_MULTIPLIER)
            vertices[1][0] = vertices[2][1] = 1;
        memcpy(g_data + 0xD00, vertices, sizeof vertices);
        uint32_t state[] = {
            0xC0097600, 0x8B, (3u << 16) | 16, DATA + 0xD00, 0, 48, 0x30000000,
            DATA + 0xD30, 0, 48, 0x30000000,
            0xC0016900, 0x191, 0, 0xC0016900, 0x1B6, 1, 0xC0016900, 0x1C5, 4,
            0xC0047600, 0x0A, 0xC0000, 8, DATA + 0xDF0, 0,
        };
        memcpy(regs, state, sizeof state);
        uint32_t length = flat_count + sizeof state / 4;
        const unsigned controls[] = { 0x292, 0x293, 0x2F8, 0x201, 0x200, 0x2DC, 0x019, 0x212,
                                      0x1C4, 0x000, 0x203, 0x1B8, 0x31D, 0x2A6 };
        if (feature != GFX_MULTIPLIER) {
            const uint32_t rectangle[] = { 0xC0017A00, 0x10000242, RL_ORBIS_PRIM_RECTANGLES, 0xC0016900, 0x29B, 3 };
            const uint32_t vrs[][3] = { { 0xC0016900, 0x019, 0 }, { 0xC0016900, 0x212, 0 }, { 0xC0017900, 0x263, 0 } };
            const uint64_t base = DATA + 0xE00;
            memcpy(g_data + 0xDF8, &base, 8);
            memcpy(g_data + 0xE10, (float[]){ 1, 0, 1, 1 }, 16);
            g_data[0x4C] = SUBMIT_RECTANGLE_START_STATE;
            uint8_t *next = regs + sizeof state;
            memcpy(next, rectangle, sizeof rectangle);
            uint8_t *rate = next + sizeof rectangle;
            memcpy(rate, vrs, sizeof vrs);
            next = rate + sizeof vrs;
            if (feature == GFX_RECTANGLE_VRS_START) {
                const uint32_t nop[] = { 0xC0011000, 0, 0 };
                memcpy(rate, nop, sizeof nop);
                memcpy(rate + sizeof nop, nop, sizeof nop);
                memcpy(next, commands + prefix, 12);
                next += 12;
                length += 3;
            }
            memcpy(next, commands + prefix, 44);
            length += (sizeof rectangle + sizeof vrs) / 4;
            memcpy(g_data + (DCB - DATA) + 8, &length, 4);
            rc = in_child(run_it, &a, out, sizeof out);
            check_perspective_result(rc, out, "rectangle startup state");
            if (feature == GFX_RECTANGLE_VRS_START) {
                const char *const notice = "assuming unwritten PS5 VRS start state is 1x1 with no override";
                const char *reported = strstr(out, notice);
                CHECK(reported && !strstr(reported + strlen(notice), notice));
                const struct { uint32_t reg, value; const char *field; } bad_vrs[] = {
                    { 0x019, 7, "DB_VRS_OVERRIDE_CNTL.VRS_OVERRIDE_RATE_COMBINER_MODE" },
                    { 0x019, 1u << 4, "DB_VRS_OVERRIDE_CNTL.VRS_OVERRIDE_RATE_X" },
                    { 0x019, 1u << 6, "DB_VRS_OVERRIDE_CNTL.VRS_OVERRIDE_RATE_Y" },
                    { 0x019, 1u << 3, "DB_VRS_OVERRIDE_CNTL reserved bits" },
                    { 0x212, 7, "PA_CL_VRS_CNTL.VERTEX_RATE_COMBINER_MODE" },
                    { 0x212, 1u << 3, "PA_CL_VRS_CNTL.PRIMITIVE_RATE_COMBINER_MODE" },
                    { 0x212, 1u << 6, "PA_CL_VRS_CNTL.HTILE_RATE_COMBINER_MODE" },
                    { 0x212, 1u << 9, "PA_CL_VRS_CNTL.SAMPLE_ITER_COMBINER_MODE" },
                    { 0x212, 1u << 13, "PA_CL_VRS_CNTL.EXPOSE_VRS_PIXELS_MASK" },
                    { 0x212, 1u << 14, "PA_CL_VRS_CNTL.CMASK_RATE_HINT_FORCE_ZERO" },
                    { 0x212, 1u << 12, "PA_CL_VRS_CNTL reserved bits" },
                    { 0x2AF, 1u << 19, "DB_HTILE_SURFACE.VRS_HTILE_ENCODING" },
                    { 0x010, 1u << 29, "DB_Z_INFO.TILE_SURFACE_ENABLE" },
                    { 0x2A6, 1u << 6, "VGT_DRAW_PAYLOAD_CNTL.EN_VRS_RATE" },
                    { 0x2A6, 1u << 3, "VGT_DRAW_PAYLOAD_CNTL.EN_PRIM_PAYLOAD" },
                    { 0x207, 1u << 28, "PA_CL_VS_OUT_CNTL.USE_VTX_VRS_RATE" },
                    { 0x293, 1u << 16, "PA_SC_MODE_CNTL_1.PS_ITER_SAMPLE" },
                    { 0x2F8, 1, "PA_SC_AA_CONFIG.MSAA_NUM_SAMPLES" },
                };
                for (unsigned i = 0; i < sizeof bad_vrs / sizeof *bad_vrs; ++i) {
                    memcpy(rate, (uint32_t[]){ 0xC0016900, bad_vrs[i].reg, bad_vrs[i].value }, 12);
                    rc = in_child(run_it, &a, out, sizeof out);
                    if (rc != 70 || !strstr(out, bad_vrs[i].field))
                        fprintf(stderr, "rectangle VRS near miss %s: %s\n", bad_vrs[i].field, out);
                    CHECK(rc == 70 && strstr(out, bad_vrs[i].field));
                }
                const uint32_t context_packets[][3] = { { 0xC0001200, 0, 0x80000000 }, { 0xC0012800, 0, 0 } };
                const char *const unsupported[] = { "CLEAR_STATE", "CONTEXT_CONTROL" };
                for (unsigned i = 0; i < sizeof unsupported / sizeof *unsupported; ++i) {
                    memcpy(rate, (uint32_t[]){ 0xC0016900, 0x019, 0x51 }, 12);
                    memcpy(rate + 12, context_packets[i], sizeof context_packets[i]);
                    rc = in_child(run_it, &a, out, sizeof out);
                    CHECK(rc == 70 && strstr(out, unsupported[i]) && !strstr(out, notice));
                }
                return;
            }
            const struct { uint32_t reg, value; const char *field; } bad[] = {
                { 0x292, 1, "PA_SC_MODE_CNTL_0.MSAA_ENABLE" },
                { 0x293, 1u << 16, "PA_SC_MODE_CNTL_1.PS_ITER_SAMPLE" },
                { 0x2F8, 1, "PA_SC_AA_CONFIG.MSAA_NUM_SAMPLES" },
                { 0x201, 1u << 4, "DB_EQAA.PS_ITER_SAMPLES" },
                { 0x200, 4, "DB_DEPTH_CONTROL.Z_WRITE_ENABLE" },
                { 0x203, 1u << 6, "DB_SHADER_CONTROL.KILL_ENABLE" },
                { 0x2DC, 1, "DB_ALPHA_TO_MASK.ALPHA_TO_MASK_ENABLE" },
                { 0x000, 1, "DB_RENDER_CONTROL" },
            };
            uint32_t one_more = length + 3;
            memcpy(g_data + (DCB - DATA) + 8, &one_more, 4);
            memcpy(next + 12, commands + prefix, 44);
            for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
                memcpy(next, (uint32_t[]){ 0xC0016900, bad[i].reg, bad[i].value }, 12);
                rc = in_child(run_it, &a, out, sizeof out);
                if (rc <= 0 || !strstr(out, bad[i].field))
                    fprintf(stderr, "rectangle startup near miss %s: %s\n", bad[i].field, out);
                CHECK(rc > 0 && strstr(out, bad[i].field));
            }
            memcpy(next, commands + prefix, 44);
            memcpy(g_data + (DCB - DATA) + 8, &length, 4);
            memcpy(rate + 24, (uint32_t[]){ 0xC0011000, 0, 0 }, 12);
            rc = in_child(run_it, &a, out, sizeof out);
            CHECK(rc == 70 && strstr(out, "GE_VRS_RATE"));
            return;
        }
        for (unsigned j = 0; j < sizeof controls / sizeof *controls; j++) {
            uint32_t packet[] = { 0xC0016900, controls[j], 0 };
            memcpy(g_data + (WORDS - DATA) + (length - 11) * 4, packet, sizeof packet);
            length += 3;
        }
        uint8_t *tail = g_data + (WORDS - DATA) + (length - 11) * 4;
        memcpy(tail, commands + prefix, 44);
        memcpy(g_data + (DCB - DATA) + 8, &length, 4);
        const uint64_t base = DATA + 0xE00;
        memcpy(g_data + 0xDF8, &base, 8);
        memcpy(g_data + 0xE10, (float[]){ 1, 0, 1, 1 }, 16);
        rl_orbis_pm4_callbacks callbacks = { .user = &p, .draw = unordered_draw };
        rl_orbis_pm4 *probe = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, callbacks);
        CHECK(probe);
        probe->read = unordered_read;
        CHECK(!rl_orbis_pm4_run(probe, WORDS, length));
        if (!strstr(probe->error, "PS multiplier missing ordered user pair"))
            fprintf(stderr, "%s\n", probe->error);
        CHECK(strstr(probe->error, "PS multiplier missing ordered user pair"));
        uint32_t dma[] = { 0xC0055000, 0, 0, 0, 0, 0, 4 };
        memcpy(g_data + 0xF00, dma, sizeof dma);
        probe->ordered_memory = true;
        CHECK(!rl_orbis_pm4_run(probe, DATA + 0xF00, sizeof dma / 4));
        CHECK(strstr(probe->error, "opcode 0x50"));
        rl_orbis_pm4_free(probe);
        const struct { uint64_t pointer; const char *reason; } refused[] = {
            { DATA + 0x4000, "PS multiplier requires one readable block" },
            { DATA + 0x4000 - 24, "PS multiplier address or alignment" },
            { DATA + 0x1000 - 16, "descriptor overlaps color" },
            { DATA + 0xDE0, "pointer overlaps values" },
        };
        for (unsigned i = 0; i < sizeof refused / sizeof *refused; i++) {
            memcpy(g_data + 0xDF8, &refused[i].pointer, 8);
            rc = in_child(run_it, &a, out, sizeof out);
            if (!strstr(out, refused[i].reason))
                fprintf(stderr, "expected %s: %s", refused[i].reason, out);
            CHECK(rc > 0 && strstr(out, refused[i].reason));
        }
        memcpy(g_data + 0xDF8, &base, 8);
        memcpy(g_data + 0x74, (uint32_t[]){ 0xAC01 }, 4);
        rc = in_child(run_it, &a, out, sizeof out);
        if (rc != 33)
            fprintf(stderr, "%s", out);
        if (rc > 0 && strstr(out, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric"))
            return;
        CHECK_EQ(rc, 33);
        fprintf(stderr, "PS multiplier CPU between submits: magenta then red\n");
        memset(g_data + 0x74, 0, 4);
        memset(g_data + 0xE18, 0, 4);
        uint32_t write[] = { 0xC0033700, 0x00100200, DATA + 0xE18, 0, 0x3F800000 };
        memcpy(tail, write, sizeof write);
        memcpy(tail + sizeof write, commands + prefix, 44);
        uint32_t with_write = length + sizeof write / 4;
        memcpy(g_data + (DCB - DATA) + 8, &with_write, 4);
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        fprintf(stderr, "PS multiplier WRITE_DATA: magenta\n");
        static const uint32_t store_code[] = { 0x7e080202, 0xdc708000, 0x00000400, 0xbf810000 };
        static const uint32_t store_spv[] = {
#include "compute_spv.inc"
        };
        static const rl_orbis_compute store = {
            .code = store_code, .code_bytes = sizeof store_code, .spv = store_spv, .spv_bytes = sizeof store_spv,
            .rsrc2 = 6, .threads = { 1, 1, 1 }, .rsrc1_mode = 0x8F0000, .base = DATA + 0xE10, .bytes = 16,
        };
        static const uint32_t dispatch[] = {
            0xC0067602, 0x204, 0, 0, 0, 1, 1, 1,
            0xC0027602, 0x20C, (DATA + 0xC00) >> 8, 0,
            0xC0027602, 0x212, 0x8F0000, 6,
            0xC0037602, 0x240, DATA + 0xE18, 0, 0x3F800000,
            0xC0031502, 1, 1, 1, 0x8001, 0xC0004600, 0x407,
        };
        p.kernels = &store;
        p.kernel_count = 1;
        memcpy(g_data + 0xC00, store_code, sizeof store_code);
        memcpy(tail, dispatch, sizeof dispatch);
        memcpy(tail + sizeof dispatch, commands + prefix, 44);
        uint32_t with_dispatch = length + sizeof dispatch / 4;
        memcpy(g_data + (DCB - DATA) + 8, &with_dispatch, 4);
        rc = in_child(run_it, &a, out, sizeof out);
        if (rc != 33)
            fprintf(stderr, "%s", out);
        CHECK_EQ(rc, 33);
        fprintf(stderr, "PS multiplier dispatch: magenta\n");
        return;
    }
    if (feature == GFX_FLAT_RAW) {
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        uint16_t ids[66];
        for (unsigned i = 0; i < 66; i++)
            ids[i] = (i + 2) % 3;
        memcpy(g_data + (SHADER - DATA) + 0x300, ids, sizeof ids);
        uint32_t indexed[] = { 0xC0017A00, 0x20000243, 0, 0xC0042700, 66, SHADER + 0x300, 0, 66, 0 };
        uint32_t index_count = flat_count + 6;
        memcpy(g_data + (DCB - DATA) + 8, &index_count, 4);
        memcpy(regs, indexed, sizeof indexed);
        memcpy(regs + sizeof indexed, commands + prefix + 3, 32);
        g_data[0x64] = 2;
        rc = in_child(run_it, &a, out, sizeof out);
        if (rc != 33)
            fprintf(stderr, "%s", out);
        CHECK_EQ(rc, 33);
        g_data[WORDS - DATA + 4] = 2;
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        g_data[WORDS - DATA + 4] = 1;
        g_data[0x64] = 0;
        memcpy(g_data + (DCB - DATA) + 8, &flat_count, 4);
        memcpy(regs, commands + prefix, 44);
        regs[4] = 66;
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        regs[4] = 3;
        for (unsigned extra = 1; extra <= 31; extra += 30) {
            flat[0].requirements |= extra << 8;
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "SPI_VS_OUT_CONFIG"));
            draw[36 + 32] = extra * 2;
            CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
            draw[36 + 32] = 0;
            flat[0].requirements &= 0xff;
        }
        uint32_t last[] = { 0xC0016900, 0x205, 1u << 19 };
        uint32_t last_count = flat_count + 3;
        memcpy(g_data + (DCB - DATA) + 8, &last_count, 4);
        memcpy(draw + 36 + sizeof params, last, sizeof last);
        memcpy(draw + 36 + sizeof params + sizeof last, commands + prefix, 44);
        g_data[0x64] = 2;
        rc = in_child(run_it, &a, out, sizeof out);
        CHECK(rc == 33 || (rc > 0 && strstr(out, "requires VK_EXT_provoking_vertex")));
        fprintf(stderr, "GFX10 flat PARAM0: %s\n", rc == 33 ? "first magenta, last green" : "device refusal");
        g_data[0x64] = 0;
        memcpy(g_data + (DCB - DATA) + 8, &flat_count, 4);
        memcpy(draw + 36 + sizeof params, commands + prefix, 44);
        flat[0].requirements |= RL_ORBIS_GS_RAW_BUFFER;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "GS_RAW_BUFFER") && strstr(out, "V#"));
#include "raw_spv.inc"
        rl_orbis_graphics raw[] = { flat[0], flat[1] };
#include "ngg_windows.inc"
        raw[0] = NggWindows[0];
        p.graphics = raw;
        memcpy(g_data + (SHADER - DATA), raw[0].code, raw[0].code_bytes);
        const float vertices[6][4] = {
            { -1, -1, 0.5f, 1 }, { 3, -1, 0.5f, 1 }, { -1, 3, 0.5f, 1 },
            { 1, 0, 1, 1 }, { 0, 1, 0, 1 }, { 0, 1, 0, 1 },
        };
        memcpy(g_data + 0xD00, vertices, sizeof vertices);
        uint32_t direct[] = { 0xC0097600, 0x8B, (3u << 16) | 16, DATA + 0xD00, 0, 48, 0x30000000,
                              DATA + 0xD30, 0, 48, 0x30000000 };
        uint32_t direct_count = flat_count + sizeof direct / 4;
        memcpy(g_data + (DCB - DATA) + 8, &direct_count, 4);
        memcpy(regs, direct, sizeof direct);
        memcpy(regs + sizeof direct, commands + prefix, 44);
        rc = in_child(run_it, &a, out, sizeof out);
        if (rc != 33)
            fprintf(stderr, "%s", out);
        CHECK_EQ(rc, 33);
        const float strip_verts[][4] = {
            { -1, -1, 0.5f, 1 }, { 1, -1, 0.5f, 1 }, { -1, 1, 0.5f, 1 }, { 1, 1, 0.5f, 1 },
            { 1, 0, 1, 1 }, { 1, 0, 1, 1 }, { 0, 1, 0, 1 }, { 0, 1, 0, 1 },
        };
        const uint32_t topology[] = { 0xC0017A00, 0x10000242, RL_ORBIS_PRIM_TRIANGLE_STRIP };
        uint32_t strip_count = direct_count + sizeof topology / 4;
        memcpy(g_data + 0xD00, strip_verts, sizeof strip_verts);
        direct[5] = direct[9] = 64;
        direct[7] = DATA + 0xD40;
        memcpy(g_data + (DCB - DATA) + 8, &strip_count, 4);
        memcpy(regs, direct, sizeof direct);
        memcpy(regs + sizeof direct, topology, sizeof topology);
        uint8_t *strip_draw = regs + sizeof direct + sizeof topology;
        memcpy(strip_draw, commands + prefix, 44);
        strip_draw[4] = 4;
        uint32_t strip_test = 0x53545250;
        memcpy(g_data + 0x74, &strip_test, sizeof strip_test);
        rc = in_child(run_it, &a, out, sizeof out);
        strip_test = 0;
        memcpy(g_data + 0x74, &strip_test, sizeof strip_test);
        if (rc != 33)
            fprintf(stderr, "NGG automatic strip: %s", out);
        CHECK_EQ(rc, 33);
        const char *strip_device = strstr(out, "NGG automatic strip exact RGBA8:");
        CHECK(strip_device != NULL);
        fprintf(stderr, "%.*s\n", (int)strcspn(strip_device, "\n"), strip_device);
        strip_draw[4] = 3;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "unsupported NGG triangle strip"));
        strip_draw[4] = 4;
        const uint32_t last_strip[] = { 0xC0016900, 0x205, 1u << 19 };
        strip_count += sizeof last_strip / 4;
        memcpy(g_data + (DCB - DATA) + 8, &strip_count, 4);
        memcpy(strip_draw, last_strip, sizeof last_strip);
        memcpy(strip_draw + sizeof last_strip, commands + prefix, 44);
        strip_draw[sizeof last_strip + 4] = 4;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "unsupported NGG triangle strip"));
        memcpy(g_data + 0xD00, vertices, sizeof vertices);
        direct[5] = direct[9] = 48;
        direct[7] = DATA + 0xD30;
        memcpy(g_data + (DCB - DATA) + 8, &direct_count, 4);
        memcpy(regs + sizeof direct, commands + prefix, 44);
        direct[7] += 4;
        memcpy(regs, direct, sizeof direct);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "V# gap"));
        direct[7] -= 4;
        direct[10] = 0;
        memcpy(regs, direct, sizeof direct);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "NGG raw V# policy"));
        raw[0].formatted_fetch = 1;
        direct[4] = 16u << 16;
        direct[5] = 3;
        const struct {
            uint32_t word;
            const char *reason;
        } rejected[] = {
            { 0x1107FFAC, "format=127 oob=1" },
            { 0x31038FAC, "format=56 oob=3" },
            { 0x01038FA2, "format=56 oob=0" },
            { 0x11840FAC, "format=64 oob=1" },
        };
        for (unsigned i = 0; i < sizeof rejected / sizeof *rejected; i++) {
            direct[6] = rejected[i].word;
            memcpy(regs, direct, sizeof direct);
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, rejected[i].reason));
        }
        raw[0].formatted_fetch = 0;
        {
#include "ngg_fetch.inc"
            raw[0] = graphics[0];
            memcpy(g_data + (SHADER - DATA), raw[0].code, raw[0].code_bytes);
            const float xy[][2] = { { -1, -1 }, { 3, -1 }, { -1, 3 } };
            const float xyz[][3] = { { 7, 0.5f, 1 }, { 8, 0.5f, 1 }, { 9, 0.5f, 1 } };
            const uint32_t color[] = { 0xFF00FF00, 0xFFFFFFFF, 0xFFFFFFFF };
            memcpy(g_data + 0xD00, xy, sizeof xy);
            memcpy(g_data + 0xD18, xyz, sizeof xyz);
            memcpy(g_data + 0xD3C, color, sizeof color);
            uint32_t formatted[] = { 0xC00D7600, 0x8B, (3u << 16) | 24,
                                     DATA + 0xD00, 8u << 16, 3, 0x11040FAC,
                                     DATA + 0xD18, 12u << 16, 3, 0x0104AFAC,
                                     DATA + 0xD3C, 4u << 16, 3, 0x110383E5 };
            uint32_t fmt_count = flat_count + sizeof formatted / 4;
            memcpy(g_data + (DCB - DATA) + 8, &fmt_count, 4);
            memcpy(regs, formatted, sizeof formatted);
            memcpy(regs + sizeof formatted, commands + prefix, 44);
            rc = in_child(run_it, &a, out, sizeof out);
            if (rc != 33)
                fprintf(stderr, "formatted: %s", out);
            CHECK_EQ(rc, 33);
            g_data[0x64] = 2;
            formatted[14] = 0x1103822C;
            memcpy(regs, formatted, sizeof formatted);
            CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
            g_data[0x64] = 0;
            fprintf(stderr, "formatted indexed XY/XYZ/XYZW exact FFFF00FF then FF00FF00, reselected at draw time\n");
        }
        {
#include "ngg_instance.inc"
            raw[0] = graphics[0];
            memcpy(g_data + (SHADER - DATA), raw[0].code, raw[0].code_bytes);
            const float pos[][4] = { { 0, 0, 0, 0 }, { -1, -1, 0.5f, 1 }, { 3, -1, 0.5f, 1 }, { -1, 3, 0.5f, 1 } };
            const uint32_t color[] = { 0, 0, 0, 0xFFFF00FF, 0xFF00FF00 };
            memcpy(g_data + 0xD00, pos, sizeof pos);
            memcpy(g_data + 0xD40, color, sizeof color);
            uint32_t based[] = { 0xC00B7600, 0x8B, (3u << 16) | 20,
                                 DATA + 0xD00, 16u << 16, 4, 0x1104DFAC,
                                 DATA + 0xD40, 4u << 16, 5, 0x01038FAC, 1, 3 };
            uint32_t based_count = flat_count + sizeof based / 4;
            memcpy(g_data + (DCB - DATA) + 8, &based_count, 4);
            memcpy(regs, based, sizeof based);
            memcpy(regs + sizeof based, commands + prefix, 44);
            for (unsigned n = 1; n <= 2; n++) {
                g_data[WORDS - DATA + 4] = n;
                g_data[0x64] = n == 2 ? 2 : 0;
                rc = in_child(run_it, &a, out, sizeof out);
                if (rc != 33)
                    fprintf(stderr, "based %u: %s", n, out);
                CHECK_EQ(rc, 33);
                fprintf(stderr, "NGG firstVertex=1 firstInstance=3 instances=%u exact %08X\n", n, color[2 + n]);
            }
            g_data[0x64] = 0;
            g_data[WORDS - DATA + 4] = 1;
            for (unsigned components = 0; components < 3; components++) {
                based[2] = (components << 16) | 20;
                memcpy(regs, based, sizeof based);
                CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "ES_VGPR_COMP_CNT"));
            }
        }
        memcpy(g_data + (SHADER - DATA), PrimCode, sizeof PrimCode);
        raw[0] = flat[0];
        raw[0].spv = RawVertex;
        raw[0].spv_bytes = sizeof RawVertex;
        raw[0].user_sgprs = 5;
        raw[0].raw_pair = 3;
        raw[0].raw_base_lshift = 4;
        raw[0].raw_size_word = 5;
        raw[0].raw_size_rshift = 3;
        raw[0].raw_size_lshift = 2;
        p.graphics = raw;
        uint32_t rgb[] = { 0x3F800000, 0, 0x3F800000, 0xDECAFBAD };
        memcpy(g_data + 0xD00, rgb, sizeof rgb);
        uint32_t users[] = { 0xC0067600, 0x8B, (3u << 16) | 10, 0, 0, (DATA + 0xD00) >> 4, 0xDEAD0000, 39 };
        uint32_t raw_count = flat_count + sizeof users / 4;
        memcpy(g_data + (DCB - DATA) + 8, &raw_count, 4);
        memcpy(regs, users, sizeof users);
        memcpy(regs + sizeof users, commands + prefix, 44);
        rc = in_child(run_it, &a, out, sizeof out);
        if (rc != 33)
            fprintf(stderr, "%s", out);
        CHECK_EQ(rc, 33);
        g_data[0xD0C] ^= 1;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "vertex shader fault 0x4"));
        g_data[0xD0C] ^= 1;
        raw[0].raw_pair = 2;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "V# user"));
        raw[0].raw_pair = 3;
        raw[0].raw_size_word = 6;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "V# user"));
        raw[0].raw_size_word = 5;
        raw[0].raw_size_rshift = 32;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "V# shift"));
        raw[0].raw_size_lshift = 0;
        raw[0].raw_size_rshift = 0;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "V# span"));
        raw[0].raw_size_lshift = 2;
        raw[0].raw_size_rshift = 3;
        raw[1].raw_pair = 1;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "unexpected V#"));
        raw[1].raw_pair = 0;
        raw[0].requirements &= ~RL_ORBIS_GS_RAW_BUFFER;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "unexpected V#"));
        raw[0].requirements |= RL_ORBIS_GS_RAW_BUFFER;
        users[7] = 0;
        memcpy(regs, users, sizeof users);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "V# span"));
        users[7] = 39;
        users[5] = (DATA + 0x1000) >> 4;
        memcpy(regs, users, sizeof users);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "V# overlaps"));
        users[5] = 0xFFFFFFFF;
        users[6] = 0xFFFF;
        users[7] = 48;
        memcpy(regs, users, sizeof users);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "V# span"));
        users[5] = 0x7FFFFFFF;
        memcpy(regs, users, sizeof users);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "V# read"));
        memcpy(g_data + (DCB - DATA) + 8, &flat_count, 4);
        memcpy(regs, commands + prefix, 44);
        p.graphics = flat;
        flat[0].requirements &= ~RL_ORBIS_GS_RAW_BUFFER;
        flat[1].requirements |= RL_ORBIS_PS_MRT;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "multiple render targets"));
        flat[1].requirements &= ~RL_ORBIS_PS_MRT;
        flat[1].requirements |= RL_ORBIS_PS_NO_LIVE_INPUTS;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "PARAM0 requirements"));
        flat[1].requirements &= ~RL_ORBIS_PS_NO_LIVE_INPUTS;
        draw[36 + 45] = 0;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "SPI_PS_INPUT_CNTL_0"));
        draw[36 + 45] = 4;
        draw[36 + 44] = 1;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "SPI_PS_INPUT_CNTL_0"));
        draw[36 + 44] = 0;
        draw[36 + 56] = 2;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "SPI_PS_IN_CONTROL"));
        draw[36 + 56] = 1;
        flat[0].requirements &= ~RL_ORBIS_GS_PARAM0_ZW;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "PARAM0_ZW"));
        flat[1].requirements = RL_ORBIS_PS_NO_LIVE_INPUTS;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "PARAM0"));
        return;
    }
    bool unsupported = false;
#include "persp_spv.inc"
    rl_orbis_graphics center[] = { flat[0], flat[1] };
    center[0].spv = PerspVertex;
    center[0].spv_bytes = sizeof PerspVertex;
    center[0].requirements &= ~RL_ORBIS_GS_PARAM0_ZW;
    center[1].spv = PerspPixel;
    center[1].spv_bytes = sizeof PerspPixel;
    center[1].requirements = RL_ORBIS_PS_PERSP_PARAM0;
    bool walk = feature == GFX_WALK_CLEAR || feature == GFX_WALK_SET;
    if (feature == GFX_PROJECTED_SAMPLE) {
#include "projected_sample.inc"
        center[1] = ProjectedSample[0];
        p.graphics = center;
        draw[36 + 45] = 0;
        memcpy(g_data + (SHADER - DATA) + 0x200, SampleCode, sizeof SampleCode);
        uint32_t state[] = {
            0xC0016900, 0x1B6, 1, 0xC0016900, 0x1C5, 4,
            0xC00E7600, 0x0A, 0xC0000, 24, (DATA + 0xD00) >> 8, (3u << 30) | (56 << 20),
            0x80000001, 0x90000FAC, 63, 0, 0, 0, (1 << 27) | 18, 0, 0, 0,
        };
        uint32_t length = flat_count + sizeof state / 4;
        memcpy(regs, state, sizeof state);
        const unsigned controls[] = { 0x292, 0x293, 0x2F8, 0x201, 0x200, 0x2DC, 0x019, 0x212,
                                      0x1C4, 0x000, 0x203, 0x1B8, 0x31D, 0x263 };
        for (unsigned j = 0; j < sizeof controls / sizeof *controls; j++) {
            uint32_t packet[] = { controls[j] == 0x263 ? 0xC0017900 : 0xC0016900, controls[j], 0 };
            memcpy(g_data + (WORDS - DATA) + (length - 11) * 4, packet, sizeof packet);
            length += 3;
        }
        memcpy(g_data + (DCB - DATA) + 8, &length, 4);
        memcpy(g_data + (WORDS - DATA) + (length - 11) * 4, commands + prefix, 44);
        memset(g_data + 0xD00, 0, 4);
        memset(g_data + 0xD04, 255, 28);
        g_data[0x4C] = 35;
        rc = in_child(run_it, &a, out, sizeof out);
        if (rc != 33)
            fprintf(stderr, "%s", out);
        CHECK(rc == 33 || (rc > 0 && strstr(out, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric")));
        fprintf(stderr, "projected sample: %s\n", rc == 33 ? "256 pixels and padding matched" : "device refusal");
        uint32_t early = 0x10;
        memcpy(regs + sizeof state + (10 * 3 + 2) * 4, &early, sizeof early);
        int early_rc = in_child(run_it, &a, out, sizeof out);
        CHECK(early_rc == rc);
        CHECK(early_rc == 33 || strstr(out, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric"));
        fprintf(stderr, "projected early Z: %s\n", early_rc == 33 ? "256 pixels and padding matched" : "device refusal");
        state[13] |= 1u << 16;
        memcpy(regs, state, sizeof state);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "PS projected sample requires one level"));
        return;
    }
    if (feature == GFX_PERSPECTIVE || feature == GFX_QUADS || feature == GFX_GUARDED || walk) {
        p.graphics = center;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "SPI_PS_INPUT_CNTL_0"));
        draw[36 + 45] = 0;
        center[1].requirements |= RL_ORBIS_PS_FLAT_PARAM0;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "PARAM0 requirements"));
        center[1].requirements = RL_ORBIS_PS_PERSP_PARAM0;
        center[1].color_format = 2;
        center[1].rsrc1_mode = 0xC0000;
        center[1].wave_size = 64;
        uint32_t rg[] = {
            0xC0026900, 0x8E, 3, 3, 0xC0016900, 0x31C, (7 << 8) | (11 << 2),
            0xC0016900, 0x1C5, 2, 0xC0017600, 0x0A, 0xC0000, 0xC0016900, 0x1B6, 1,
        };
        uint32_t center_count = flat_count + sizeof rg / 4;
        memcpy(g_data + (DCB - DATA) + 8, &center_count, 4);
        memcpy(draw + 36 + sizeof params, rg, sizeof rg);
        memcpy(draw + 36 + sizeof params + sizeof rg, commands + prefix, 44);
        g_data[0x4C] = 10;
        rc = in_child(run_it, &a, out, sizeof out);
        unsupported = rc > 0 && strstr(out, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric");
        if (rc != 33 && !unsupported)
            fprintf(stderr, "%s", out);
        CHECK(rc == 33 || unsupported);
        fprintf(stderr, "GFX10 perspective PARAM0: %s\n", rc == 33 ? "256 RG32F pixels matched" : "device refusal");
        if (feature == GFX_PERSPECTIVE) {
            center[1].requirements |= 3u << 19;
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "SPI_PS_IN_CONTROL"));
            rg[15] = 3;
            memcpy(regs, rg, sizeof rg);
            rc = in_child(run_it, &a, out, sizeof out);
            CHECK(unsupported ? rc > 0 && strstr(out, "perspective PARAM0 requires") : rc == 33);
            fprintf(stderr, "GFX10 three declared, one live: %s\n", rc == 33 ? "256 RG32F pixels matched" : "device refusal");
            rg[15] = 1;
            memcpy(regs, rg, sizeof rg);
            center[1].requirements = RL_ORBIS_PS_PERSP_PARAM0;
            /** @brief Do not expose a different PerVertexKHR order to P0/P10/P20 on odd strip triangles. */
            uint32_t strip[] = { 0xC0017A00, 0x10000242, RL_ORBIS_PRIM_TRIANGLE_STRIP, 0xC0016900, 0x205, 1u << 19 };
            uint8_t *end = regs + sizeof rg;
            center_count += sizeof strip / 4;
            memcpy(g_data + (DCB - DATA) + 8, &center_count, 4);
            memcpy(end, strip, sizeof strip);
            memcpy(end + sizeof strip, commands + prefix, 44);
            end[sizeof strip + 4] = 6;
            rc = in_child(run_it, &a, out, sizeof out);
            if (!strstr(out, "NGG requires a complete triangle list without restart"))
                fprintf(stderr, "%s", out);
            CHECK(rc > 0 && strstr(out, "NGG requires a complete triangle list without restart") && strstr(out, "unsupported NGG triangle strip"));
            memset(end + 5 * 4, 0, 4);
            end[sizeof strip + 4] = 4;
            rc = in_child(run_it, &a, out, sizeof out);
            if (!strstr(out, "strip per-vertex pixel parameter order is unproved"))
                fprintf(stderr, "unpaired strip: %s", out);
            CHECK(rc > 0 && strstr(out, "strip per-vertex pixel parameter order is unproved"));
            return;
        }
    }
    rl_orbis_graphics edges[2];
    if (feature == GFX_QUADS || walk) {
#include "quad_spv.inc"
        if (walk) {
            edges[0] = edges[1] = center[0];
            edges[0].spv = QuadTL;
            edges[0].spv_bytes = sizeof QuadTL;
            edges[1].spv = QuadBR;
            edges[1].spv_bytes = sizeof QuadBR;
        } else {
            center[1].requirements |= RL_ORBIS_PS_QUAD_CONTROL;
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "quad SPI_SHADER_COL_FORMAT"));
            center[1].requirements &= ~RL_ORBIS_PS_QUAD_CONTROL;
            rl_orbis_graphics quad[] = { center[0], QuadRows[0] };
            p.graphics = quad;
            memcpy(g_data + (SHADER - DATA) + 0x200, ps_code0, sizeof ps_code0);
            uint32_t state[] = { 0xC0027600, 0x0A, 0xC0000, 8, 0xC0016900, 0x1B6, 1 };
            uint32_t n = flat_count + sizeof state / 4;
            memcpy(g_data + (DCB - DATA) + 8, &n, 4);
            memcpy(regs, state, sizeof state);
            memcpy(regs + sizeof state, commands + prefix, 44);
            bool refused = false;
            for (unsigned i = 0; i < 2; i++) {
                quad[0].spv = i ? QuadBR : QuadTL;
                quad[0].spv_bytes = i ? sizeof QuadBR : sizeof QuadTL;
                g_data[0x4C] = 14 + i;
                rc = in_child(run_it, &a, out, sizeof out);
                bool missing = rc > 0 && (strstr(out, "VK_KHR_shader_quad_control") ||
                    strstr(out, "VK_KHR_shader_maximal_reconvergence") || strstr(out, "fragment subgroup QUAD") ||
                    (unsupported && strstr(out, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric")));
                if (rc != 33)
                    fprintf(stderr, "quad %u: %s\n", i, out);
                CHECK(rc == 33 || missing);
                CHECK(!i || missing == refused);
                refused = missing;
            }
            if (!refused) {
                for (unsigned bit = 0; bit < 2; bit++) {
                    state[2] = 0xC0000 | (bit << 21);
                    memcpy(regs, state, sizeof state);
                    quad[1].requirements |= RL_ORBIS_PS_DX10_CLAMP;
                    quad[1].rsrc1_mode = state[2];
                    quad[1].dx10_clamp_key = 1 + bit;
                    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
                }
                quad[1] = QuadRows[0];
                state[2] = 0xC0000;
                memcpy(regs, state, sizeof state);
                uint32_t shifted[sizeof ps_spv0 / 4];
                memcpy(shifted, ps_spv0, sizeof shifted);
                /** @brief Shift the X origin from lane 0 to lane 1 in the first quad broadcast. */
                CHECK_EQ(shifted[592], 20);
                shifted[592] = 25;
                quad[1].spv = shifted;
                g_data[0x4C] = 16;
                CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "fragment quads are not at even origins") &&
                      strstr(out, "quad target unchanged"));
            }
#include "permute_spv.inc"
            quad[1] = QuadRows[0];
            quad[1].requirements = RL_ORBIS_PS_QUAD_PERMUTE | RL_ORBIS_PS_PERSP_PARAM0;
            quad[1].code = PermuteCode;
            quad[1].code_bytes = sizeof PermuteCode;
            quad[1].spv = PermuteSpv;
            quad[1].spv_bytes = sizeof PermuteSpv;
            memcpy(g_data + (SHADER - DATA) + 0x200, PermuteCode, sizeof PermuteCode);
            const unsigned controls[] = { 0x292, 0x293, 0x2F8, 0x201, 0x200, 0x2DC, 0x019, 0x212,
                                          0x1C4, 0x000, 0x203, 0x1B8, 0x31D, 0x263 };
            for (unsigned j = 0; j < sizeof controls / sizeof *controls; j++) {
                uint32_t packet[] = { controls[j] == 0x263 ? 0xC0017900 : 0xC0016900, controls[j], 0 };
                memcpy(g_data + (WORDS - DATA) + (n - 11) * 4, packet, sizeof packet);
                n += 3;
            }
            memcpy(g_data + (WORDS - DATA) + (n - 11) * 4, commands + prefix, 44);
            memcpy(g_data + (DCB - DATA) + 8, &n, 4);
            for (unsigned i = 0; i < 3; i++) {
                if (i == 2) {
                    uint32_t shift[] = { 0xC0016900, 0x110, 0x41100000 };
                    memcpy(g_data + (WORDS - DATA) + (n - 11) * 4, shift, sizeof shift);
                    n += 3;
                    memcpy(g_data + (WORDS - DATA) + (n - 11) * 4, commands + prefix, 44);
                    memcpy(g_data + (DCB - DATA) + 8, &n, 4);
                }
                quad[0].spv = i == 1 ? QuadBR : QuadTL;
                quad[0].spv_bytes = i == 1 ? sizeof QuadBR : sizeof QuadTL;
                g_data[0x4C] = 32 + i;
                rc = in_child(run_it, &a, out, sizeof out);
                if (rc != 33)
                    fprintf(stderr, "permutation %u: %s\n", i, out);
                CHECK(refused ? rc > 0 && (strstr(out, "VK_KHR_shader_quad_control") ||
                      strstr(out, "VK_KHR_shader_maximal_reconvergence") || strstr(out, "fragment subgroup QUAD") ||
                      strstr(out, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric")) : rc == 33);
            }
            fprintf(stderr, "GFX10 quad permutation: %s\n", refused ? "device refusal" : "both edges and sentinels matched");
            fprintf(stderr, "GFX10 fragment quads: %s\n", refused ? "device refusal" : "both edges and shifted origin matched");
            memcpy(g_data + (SHADER - DATA) + 0x200, ps, sizeof ps);
            return;
        }
    }
    g_data[0x4C] = 1;
    p.graphics = stages;
    stages[0].requirements = 0;
    uint8_t *tail = g_data + (WORDS - DATA) + 4 * prefix + sizeof launch;
    if (feature == GFX_EXPORTS) {
        memcpy(draw, commands + prefix, 44);
        uint32_t qualified = extended + 3;
        memcpy(g_data + (DCB - DATA) + 8, &qualified, 4);
        memcpy(draw + 12, commands + prefix, 44);
        uint32_t state[] = { 0xC0016900, 0x102, 1 };
        memcpy(draw, state, sizeof state);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "VGT_INDX_OFFSET"));
        state[1] = 0x2A5;
        memcpy(draw, state, sizeof state);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "VGT_MULTI_PRIM_IB_RESET_EN"));
        static const uint32_t unused[] = { 0xC0026900, 0x1B3, 2, 2, 0xC0016900, 0x1C5, 4 };
        const uint32_t final = extended + sizeof unused / 4;
        memcpy(g_data + (DCB - DATA) + 8, &final, 4);
        memcpy(tail, unused, sizeof unused);
        memcpy(tail + sizeof unused, commands + prefix, 44);
        stages[1].ps_input_addr = 2;
        stages[1].color_format = 4;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "live pixel inputs"));
        stages[1].requirements = 5;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "live pixel inputs"));
        stages[1].requirements = 4;
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        uint32_t opaque[] = {
            0xC0026900, 0x8E, 15, 15, 0xC0016900, 0x31C, 0x8028,
            0xC0016900, 0x1E0, 0x20010001, 0xC0016900, 0x202, 0x00CC0010,
            0xC0027600, 0x0C, 0x40000000, 0x3F000000,
        };
        uint32_t opaque_length = final + sizeof opaque / 4;
        memcpy(g_data + (DCB - DATA) + 8, &opaque_length, 4);
        memcpy(tail + sizeof unused, opaque, sizeof opaque);
        memcpy(tail + sizeof unused + sizeof opaque, commands + prefix, 44);
        uint32_t expected_opaque = 0xFFFF80FF;
        memcpy(g_data + 0x68, &expected_opaque, 4);
        g_data[0x6C] = 16;
        g_data[0x4C] = 31;
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        fprintf(stderr, "RGBA8 UNORM opaque clamp: 256 pixels and padding matched\n");
        opaque[9] |= 1u << 30;
        memcpy(tail + sizeof unused, opaque, sizeof opaque);
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        opaque[9] &= ~(1u << 30);
        opaque[6] |= 1u << 11;
        memcpy(tail + sizeof unused, opaque, sizeof opaque);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "CB_COLOR0_INFO[15]"));
        memcpy(g_data + (DCB - DATA) + 8, &final, 4);
        memcpy(tail + sizeof unused, commands + prefix, 44);
        g_data[0x4C] = 1;
        g_data[0x6C] = 0;
        memset(g_data + 0x68, 0, 4);
        tail[4 * 6] = 9;
        stages[1].color_format = 9;
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        tail[4 * 6] = 1;
        stages[1].color_format = 1;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "CB_SHADER_MASK"));
        const struct { unsigned format, export_type, write, shader, expected; } narrow[] = {
            { 1, 1, 1, 1, 0xFFFFFFFF }, { 1, 4, 1, 15, 0xFFFFFFFF },
            { 3, 4, 3, 3, 0x80FF80FF }, { 3, 4, 2, 15, 0x80558055 }, { 3, 4, 1, 1, 0x55FF55FF },
            { 1, 4, 1, 15, 0x80808080 }, { 3, 4, 3, 15, 0x80808080 },
        };
        g_data[0x4C] = 31;
        for (unsigned i = 0; i < sizeof narrow / sizeof *narrow; i++) {
            uint32_t target[] = {
                0xC0026900, 0x8E, narrow[i].write, narrow[i].shader, 0xC0016900, 0x31C, (narrow[i].format << 2) | 0x28000,
                0xC0027600, 0x0C, 0x3F800000, 0x3F008081,
            };
            /** @brief Probe the pipeline specialization separately from the legacy mask fixture.
             * RoundOne supplies float outputs with the same four user inputs and SpecId 0x554E. */
            if (i >= 5) {
                target[9] = target[10] = 0x3F000000;
                stages[1].spv = RoundOneSpv;
                stages[1].spv_bytes = sizeof RoundOneSpv;
            }
            uint32_t length = final + sizeof target / 4;
            memcpy(g_data + (DCB - DATA) + 8, &length, 4);
            memcpy(tail + sizeof unused, target, sizeof target);
            memcpy(tail + sizeof unused + sizeof target, commands + prefix, 44);
            tail[4 * 6] = narrow[i].export_type;
            stages[1].color_format = narrow[i].export_type;
            memcpy(g_data + 0x68, &narrow[i].expected, 4);
            g_data[0x6C] = narrow[i].format == 1 ? 4 : 8;
            CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
            tail[sizeof unused + 12] = narrow[i].write ^ 3;
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "CB_SHADER_MASK"));
            tail[sizeof unused + 8] = 4;
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "CB_TARGET_MASK"));
        }
        stages[1].spv = Pixel;
        stages[1].spv_bytes = sizeof Pixel;
        fprintf(stderr, "GFX10 R8/RG8: masks, half-up ties, pixels and padding matched\n");
        for (unsigned n = 1; n <= 2; n++) {
            uint32_t mask = (1u << n) - 1;
            uint32_t target[] = {
                0xC0026900, 0x8E, mask, mask, 0xC0016900, 0x31C, (7 << 8) | ((n == 1 ? 4 : 11) << 2),
                0xC0017600, 0x0D, 0x3F000000,
            };
            uint32_t length = final + sizeof target / 4;
            memcpy(g_data + (DCB - DATA) + 8, &length, 4);
            memcpy(tail + sizeof unused, target, sizeof target);
            memcpy(tail + sizeof unused + sizeof target, commands + prefix, 44);
            g_data[0x4C] = n + 1;
            tail[4 * 6] = n;
            stages[1].color_format = n;
            CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
            tail[4 * 6] = 3;
            stages[1].color_format = 3;
            tail[sizeof unused + 12] = 9;
            if (n == 1)
                CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
            else
                CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "CB_SHADER_MASK"));
            if (n == 2) {
                target[2] = target[3] = 9;
                target[6] |= 1 << 11;
                memcpy(tail + sizeof unused, target, sizeof target);
                CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "32_AR"));
                stages[1].requirements |= RL_ORBIS_PS_AR_TO_RG;
                CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
                target[2] = 3;
                memcpy(tail + sizeof unused, target, sizeof target);
                CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "CB_TARGET_MASK"));
                target[6] &= ~(1 << 11);
                memcpy(tail + sizeof unused, target, sizeof target);
                stages[1].requirements = RL_ORBIS_PS_NO_LIVE_INPUTS;
            }
            tail[sizeof unused + 12] = mask;
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "CB_SHADER_MASK"));
            tail[4 * 6] = n;
            stages[1].color_format = n;
            tail[sizeof unused + 12] ^= 1;
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "CB_SHADER_MASK"));
        }
        static const unsigned types[] = { 7, 0, 1, 4, 5 };
        for (unsigned fmt = 4; fmt <= 8; fmt++) {
            if (fmt >= 7) {
                stages[1].spv = fmt == 7 ? PixelUint : PixelSint;
                stages[1].spv_bytes = fmt == 7 ? sizeof PixelUint : sizeof PixelSint;
            }
            float green = fmt == 4 ? 0.5f : fmt == 6 ? -1.0f : 0x1234 / 65535.0f;
            uint32_t target[] = {
                0xC0026900, 0x8E, 15, 15, 0xC0016900, 0x31C, (fmt >= 7 ? 7 << 16 : 0) | (types[fmt - 4] << 8) | (12 << 2),
                0xC0017600, 0x0D, 0,
            };
            memcpy(target + 9, &green, 4);
            uint32_t length = final + sizeof target / 4;
            memcpy(g_data + (DCB - DATA) + 8, &length, 4);
            memcpy(tail + sizeof unused, target, sizeof target);
            memcpy(tail + sizeof unused + sizeof target, commands + prefix, 44);
            g_data[0x4C] = fmt;
            tail[4 * 6] = fmt;
            stages[1].color_format = fmt;
            CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
            if (fmt == 4) {
                /** @brief Subtract zero from source times (2,-1,0.5); take max for alpha. */
                uint32_t blend[] = {
                    0xC0046900, 0x105, 0x40000000, 0xBF800000, 0x3F000000, 0,
                    0xC0016900, 0x1E0, (3u << 29) | (0x161 << 16) | 0x12D,
                };
                memcpy(tail + sizeof unused + sizeof target, blend, sizeof blend);
                memcpy(tail + sizeof unused + sizeof target + sizeof blend, commands + prefix, 44);
                length += sizeof blend / 4;
                memcpy(g_data + (DCB - DATA) + 8, &length, 4);
                g_data[0x4C] = 30;
                CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
                g_data[0x4C] = fmt;
                length -= sizeof blend / 4;
                memcpy(g_data + (DCB - DATA) + 8, &length, 4);
                memcpy(tail + sizeof unused + sizeof target, commands + prefix, 44);
                fprintf(stderr, "GFX10 FP16 blend: signed constants, subtract, max and padding matched\n");
            } else {
                uint32_t blend[] = { 0xC0016900, 0x1E0, 1u << 30 };
                memcpy(tail + sizeof unused + sizeof target, blend, sizeof blend);
                memcpy(tail + sizeof unused + sizeof target + sizeof blend, commands + prefix, 44);
                length += sizeof blend / 4;
                memcpy(g_data + (DCB - DATA) + 8, &length, 4);
                CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "CB_BLEND0_CONTROL"));
                length -= sizeof blend / 4;
                memcpy(g_data + (DCB - DATA) + 8, &length, 4);
                memcpy(tail + sizeof unused + sizeof target, commands + prefix, 44);
            }
            tail[sizeof unused + 25] ^= fmt >= 6 ? 1 : 7;
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "SPI_SHADER_COL_FORMAT"));
        }
        return;
    }
    static uint8_t image[0x1C000];
    segs[1].size = sizeof image;
    memset(image, 0, sizeof image);
    segs[1].data = image;
    segs[1].data_size = sizeof image;
    stages[1].spv = Point;
    stages[1].spv_bytes = sizeof Point;
    stages[1].ps_input_addr = 0x302;
    stages[1].color_format = 4;
    stages[1].user_sgprs = 12;
    stages[1].requirements = RL_ORBIS_PS_POSITION_XY | RL_ORBIS_PS_TEXTURE;
    uint32_t sample[] = {
        0xC0026900, 0x1B3, 0x302, 0x302, 0xC0016900, 0x1C5, 4,
        0xC00D7600, 0x0B, 24, (DATA + 0x2000) >> 8, (3u << 30) | (56 << 20),
        0x80000001 | (7 << 14), 0x90000FAC, 63, 0, 0, 0, (1 << 27) | 18, 0, 0, 0,
    };
    uint32_t nwords = extended + sizeof sample / 4;
    g_data[0x4C] = 9;
    memcpy(g_data + (DCB - DATA) + 8, &nwords, 4);
    memcpy(tail, sample, sizeof sample);
    memcpy(tail + sizeof sample, commands + prefix, 44);
    memcpy(image, g_data, sizeof g_data);
    for (unsigned y = 0; y < 8; y++) {
        for (unsigned x = 0; x < 8; x++) {
            uint32_t pixel = 0xFF220000 | (y << 13) | (x << 5);
            memcpy(image + 0x2000 + y * 256 + x * 4, &pixel, 4);
        }
    }
    if (feature == GFX_COHERENCY)
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
    stages[1].spv = Filtered;
    stages[1].spv_bytes = sizeof Filtered;
    stages[1].requirements |= RL_ORBIS_PS_COMBINED_SAMPLER;
    image[0x5C] = 1;
    if (feature == GFX_GUARDED || feature == GFX_INDIRECT || feature == GFX_SAMPLED_DCC || feature == GFX_ANISOTROPY || walk) {
        stages[1].requirements |= RL_ORBIS_PS_INDIRECT;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "missing indirect descriptor metadata"));
        rl_orbis_indirect paths[2] = { {
            .row = 1, .version = 1,
            .image = { 0, 32, 0, 16, 8, 2, 2, 0, 4, 5 },
            .sampler = { 0, 32, 4, 16, 4, 1, 2, 15, 0, 4 },
        } };
        paths[1] = paths[0];
        p.indirect = paths;
        p.indirect_count = 1;
        uint32_t indirect[sizeof sample / 4];
        memcpy(indirect, sample, sizeof sample);
        memset(indirect + 10, 0, 48);
        indirect[10] = DATA + 0x6000;
        indirect[12] = 0x12;
        uint32_t table[] = { DATA + 0x6400, 0, 80, 0x31014FAC, DATA + 0x6800, 0, 64, 0x31014FAC };
        memcpy(image + 0x6020, table, sizeof table);
        memcpy(image + 0x6430, sample + 10, 32);
        memcpy(image + 0x6830, sample + 18, 16);
        memcpy(image + (tail - g_data), indirect, sizeof indirect);
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        if (feature == GFX_SAMPLED_DCC) {
            const uint32_t tiled = 0x410000, keys = DATA + 0x8000;
            const unsigned pipe_xor = 3;
            for (unsigned y = 0; y < 8; y++) {
                for (unsigned x = 0; x < 8; x++) {
                    uint64_t offset;
                    CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_R_X, 4, 128, x, y, pipe_xor, &offset));
                    memcpy(image + (tiled - DATA) + offset, image + 0x2000 + 256 * y + 4 * x, 4);
                }
            }
            uint32_t descriptor[8];
            memcpy(descriptor, sample + 10, sizeof descriptor);
            descriptor[0] = (tiled >> 8) | pipe_xor;
            descriptor[3] |= RL_ORBIS_64KB_R_X << 20;
            descriptor[4] = 0;
            memcpy(image + 0x6430, descriptor, sizeof descriptor);
            CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);

            memset(image + (keys - DATA), 0xFF, 4096);
            const struct { uint32_t metadata, control; uint8_t first, last; const char *stop; } cases[] = {
                { keys | pipe_xor << 8, 0x6B0000, 0xFF, 0xFF, NULL },
                { keys | pipe_xor << 8, 0x7B0000, 0xFF, 0xFF, "WRITE_COMPRESS_ENABLE=1" },
                { keys, 0x6B0000, 0xFF, 0xFF, "invalid sampled DCC base or pipe XOR" },
                { tiled | pipe_xor << 8, 0x6B0000, 0xFF, 0xFF, "sampled DCC metadata overlaps texture" },
                { 0x600000 | pipe_xor << 8, 0x6B0000, 0xFF, 0xFF, "sampled DCC metadata outside readable mapped memory" },
                { keys | pipe_xor << 8, 0x6B0000, 0xFF, 0x80, "DCC metadata not expanded" },
                { keys | pipe_xor << 8, 0x6B0000, 0x00, 0x00, "unsupported sampled DCC clear" },
            };
            for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
                descriptor[6] = cases[i].control | (((cases[i].metadata >> 8) & 255) << 24);
                descriptor[7] = cases[i].metadata >> 16;
                memset(image + (keys - DATA), cases[i].first, 4096);
                image[keys - DATA + 4095] = cases[i].last;
                memcpy(image + 0x6430, descriptor, sizeof descriptor);
                rc = in_child(run_it, &a, out, sizeof out);
                if (!cases[i].stop) {
                    if (rc != 33)
                        fprintf(stderr, "expanded sampled DCC: %s\n", out);
                    CHECK_EQ(rc, 33);
                } else {
                    CHECK_EQ(rc, 70);
                    CHECK(strstr(out, cases[i].stop));
                }
            }
            return;
        }
        if (feature == GFX_ANISOTROPY) {
            const uint32_t tiled = 0x410000, color = 0xFF204080;
            for (unsigned i = 0; i < 65536 / 4; i++)
                memcpy(image + (tiled - DATA) + i * 4, &color, 4);
            memcpy(image + 0x78, &color, 4);
            uint32_t descriptor[8];
            memcpy(descriptor, sample + 10, sizeof descriptor);
            descriptor[0] = tiled >> 8;
            descriptor[3] |= RL_ORBIS_64KB_R_X << 20;
            descriptor[4] = 0;
            memcpy(image + 0x6430, descriptor, sizeof descriptor);
            CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);

            uint32_t implicit[sizeof Filtered / 4];
            memcpy(implicit, Filtered, sizeof Filtered);
            size_t n = sizeof implicit / 4, at = 5;
            while (at < n && (implicit[at] & 65535u) != 88) {
                CHECK(implicit[at] >> 16);
                at += implicit[at] >> 16;
            }
            CHECK(at + 7 < n && implicit[at] == 0x70058 && implicit[at + 5] == 2);
            implicit[at] = 0x50057;
            memmove(implicit + at + 5, implicit + at + 7, (n - at - 7) * 4);
            stages[1].spv = implicit;
            stages[1].spv_bytes = sizeof implicit - 8;
            uint32_t sampler[] = { 18 | (2u << 9), 4095u << 12, (15u << 20) | (2u << 24) | (2u << 26), 0 };
            memcpy(image + 0x6830, sampler, sizeof sampler);
            image[0x7C] = 1;
            rc = in_child(run_it, &a, out, sizeof out);
            if (rc == 33) {
                const char *mark = strstr(out, "anisotropy: exact 256 pixels on ");
                CHECK(mark);
                fprintf(stderr, "%.*s\n", (int)strcspn(mark, "\n"), mark);
            } else {
                if (!strstr(out, "anisotropy unavailable with unchanged target and fence"))
                    fprintf(stderr, "anisotropy: %s\n", out);
                CHECK_EQ(rc, 70);
                CHECK(strstr(out, "anisotropy unavailable with unchanged target and fence"));
            }
            const struct { unsigned word, flip; } unsupported_aniso[] = {
                { 0, 1u << 11 }, { 0, 1u << 16 }, { 2, 1u << 20 }, { 2, 1u },
            };
            for (unsigned i = 0; i < sizeof unsupported_aniso / sizeof *unsupported_aniso; i++) {
                unsigned word = unsupported_aniso[i].word;
                sampler[word] ^= unsupported_aniso[i].flip;
                memcpy(image + 0x6830, sampler, sizeof sampler);
                CHECK_EQ(in_child(run_it, &a, out, sizeof out), 70);
                CHECK(strstr(out, "TRUNC_COORD, anisotropy or control"));
                sampler[word] ^= unsupported_aniso[i].flip;
            }
            memcpy(image + 0x6830, sampler, sizeof sampler);
            stages[1].spv = Filtered;
            stages[1].spv_bytes = sizeof Filtered;
            CHECK_EQ(in_child(run_it, &a, out, sizeof out), 70);
            CHECK(strstr(out, "anisotropic sampler requires native implicit sampling"));
            return;
        }
        if (feature == GFX_GUARDED || walk) {
#include "join_spv.inc"
            rl_orbis_graphics joined[] = { JoinRows[0], center[0] };
            joined[1].spv = WeightedVertex;
            joined[1].spv_bytes = sizeof WeightedVertex;
            memcpy(image + (SHADER - DATA) + 0x200, ps_code0, sizeof ps_code0);
            rl_orbis_indirect proof = JoinProofs[0];
            proof.guard = 0;
            p.graphics = joined;
            p.indirect = &proof;
            uint32_t setup[] = {
                0xC0016900, 0x207, 0, 0xC0016900, 0x1C3, 4, 0xC0016900, 0x1B1, 0,
                0xC0016900, 0x191, 0, 0xC0016900, 0x1B6, 1, 0xC0026900, 0x1B3, 2, 2,
                0xC0016900, 0x1C5, 4, 0xC0087600, 0x0A, 0xC0000, 12, DATA + 0x6000, 0, 17, 0x3F000000, 0, 0,
            };
            uint8_t *stream = image + (tail - g_data);
            uint32_t joined_count = extended + 9 + sizeof setup / 4;
            memcpy(image + (DCB - DATA) + 8, &joined_count, 4);
            memcpy(stream, group, 36);
            memcpy(stream + 36, setup, sizeof setup);
            memcpy(stream + 36 + sizeof setup, commands + prefix, 44);
            memcpy(image + 0x6820, sample + 18, 16);
            if (walk) {
                unsigned clamp = feature == GFX_WALK_SET;
                uint32_t bary[] = { 0xC0016900, 0x1B8, 1u << 24 };
                joined_count += sizeof bary / 4;
                memcpy(image + (DCB - DATA) + 8, &joined_count, 4);
                memcpy(stream + 36 + sizeof setup, bary, sizeof bary);
                memcpy(stream + 36 + sizeof setup + sizeof bary, commands + prefix, 44);
                setup[29] = 0;
                setup[30] = 0xFF000000;
                memset(image + 0x1000, 0x55, 4096);
                for (unsigned reverse = 0; reverse < 2; reverse++) {
                    walk_row(clamp, reverse != 0, joined, &proof);
                    memcpy(image + (SHADER - DATA) + 0x200, joined[0].code, joined[0].code_bytes);
                    setup[24] = joined[0].rsrc1_mode;
                    if (reverse) {
                        setup[31] = 0x102;
                        memcpy(image + 0x6000, table + 4, 16);
                        memcpy(image + 0x6010, table, 16);
                        memcpy(image + 0x6420, sample + 10, 32);
                        memcpy(image + 0x6820, sample + 18, 16);
                    }
                    joined[1] = edges[reverse];
                    for (unsigned pass = 0; pass < 3; pass++) {
                        image[0x4C] = 28 + reverse;
                        image[0x68] = pass == 1 ? 0 : 255;
                        setup[26] = pass ? DATA + 0x6000 : 0xF0000000;
                        setup[28] = pass ? (reverse ? 1 : 17) : 0;
                        memset(image + 0x2000, pass == 1 ? 255 : 0, 2048);
                        memcpy(stream + 36, setup, sizeof setup);
                        rc = in_child(run_it, &a, out, sizeof out);
                        if (rc != 33) {
                            fprintf(stderr, "GFX10 joined quad: %s\n", out);
                            CHECK(!pass && !reverse && rc > 0 && (strstr(out, "joined quad requires") ||
                                  strstr(out, "quad requires VK_KHR_shader_") || strstr(out, "quad requires fragment subgroup QUAD")));
                            return;
                        }
                        fprintf(stderr, "GFX10 joined quad clamp=%u reverse=%u path=%u pixels and padding matched\n", clamp, reverse, pass);
                    }
                }
                return;
            }
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "missing perspective guard"));
            proof.guard = JoinProofs[0].guard;
            const struct { unsigned word, value; } mips[] = { { 3, 1u << 12 }, { 3, 1u << 16 }, { 5, 1u << 4 } };
            for (unsigned i = 0; i < sizeof mips / sizeof mips[0]; i++) {
                unsigned word = mips[i].word;
                uint32_t changed = sample[10 + word] | mips[i].value;
                memcpy(image + 0x6430 + word * 4, &changed, 4);
                CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "perspective single-level"));
                memcpy(image + 0x6430, sample + 10, 32);
            }
            const struct { unsigned word, value; uint32_t *key; uint32_t key_value; const char *stop; } bad_join[] = {
                { 11, 1, NULL, 0, "SPI_PS_INPUT_CNTL_0" },
                { 14, 2, NULL, 0, "SPI_PS_IN_CONTROL" },
                { 14, 0x8001, &joined[0].wave_size, 32, "guarded perspective wave" },
                { 17, 0, NULL, 0, "SPI_PS_INPUT_ENA" },
                { 18, 0, &joined[0].ps_input_addr, 0, "SPI_PS_INPUT_ENA" },
                { 21, 9, &joined[0].color_format, 9, "guarded perspective SPI_SHADER_COL_FORMAT" },
                { 24, 0x8C0000, &joined[0].rsrc1_mode, 0x8C0000, "RSRC1_MODE" },
                { 24, 0xF0000, &joined[0].rsrc1_mode, 0xF0000, "RSRC1_MODE" },
                { 25, 10, &joined[0].user_sgprs, 5, "guarded perspective USER_SGPR" },
            };
            for (unsigned i = 0; i < sizeof bad_join / sizeof bad_join[0]; i++) {
                uint32_t *key = bad_join[i].key;
                uint32_t saved = key ? *key : 0;
                if (key)
                    *key = bad_join[i].key_value;
                memcpy(stream + 36 + bad_join[i].word * 4, &bad_join[i].value, 4);
                int bad_result = in_child(run_it, &a, out, sizeof out);
                if (!strstr(out, bad_join[i].stop))
                    fprintf(stderr, "join %u: %s\n", i, out);
                CHECK(bad_result > 0 && strstr(out, bad_join[i].stop));
                memcpy(stream + 36, setup, sizeof setup);
                if (key)
                    *key = saved;
            }
            for (uint32_t bit = 1; bit < RL_ORBIS_PS_GUARDED_JOIN; bit <<= 1) {
                joined[0].requirements ^= bit;
                CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "guarded perspective requirements"));
                joined[0].requirements ^= bit;
            }
            joined[1].requirements |= RL_ORBIS_GS_PARAM0_ZW;
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "guarded perspective requirements"));
            joined[1].requirements &= ~RL_ORBIS_GS_PARAM0_ZW;
            joined[0].requirements ^= RL_ORBIS_PS_GUARDED_JOIN;
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "PARAM0 requirements"));
            joined[0].requirements ^= RL_ORBIS_PS_GUARDED_JOIN;
            uint32_t again[] = {
                0xC0016900, 0x318, (DATA + 0x3000) >> 8, 0xC0037600, 0x0C, 0xF0000000, 0, 0, 0xC0012D00, 3, 2,
                0xC0016900, 0x318, (DATA + 0x4000) >> 8, 0xC0037600, 0x0C, DATA + 0x6000, 0, 17, 0xC0012D00, 3, 2,
            };
            image[0x4C] = 13;
            join_memory = image;
            for (unsigned equal = 0; equal < 2; equal++) {
                uint32_t fault[] = { 0xF0000000, 0, equal ? 0 : 17 };
                memcpy(stream + 36 + 26 * 4, fault, sizeof fault);
                join_reads = 0;
                rl_orbis_pm4_callbacks cb = { .user = &p, .draw = unordered_draw };
                rl_orbis_pm4 *probe = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
                CHECK(probe);
                probe->read = join_read;
                probe->ordered_memory = true;
                CHECK_EQ(in_child(join_probe, probe, out, sizeof out), equal ? 21 : 22);
                rl_orbis_pm4_free(probe);
            }
            join_memory = NULL;
            if (unsupported)
                CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric"));
            memcpy(stream + 36, setup, sizeof setup);
            uint8_t *next = stream + 36 + sizeof setup + 12;
            memcpy(next, again, sizeof again);
            memcpy(next + sizeof again, commands + prefix + 3, 32);
            joined_count += sizeof again / 4;
            memcpy(image + (DCB - DATA) + 8, &joined_count, 4);
            rc = in_child(run_it, &a, out, sizeof out);
            if (unsupported)
                CHECK(rc > 0 && strstr(out, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric"));
            else
                CHECK_EQ(rc, 33);
            fprintf(stderr, "GFX10 guarded perspective: %s\n", unsupported ? "device refusal" : "17/0/17 matched");
#include "size_spv.inc"
            image[0x4C] = 27;
            for (unsigned axis = 0; axis < 2; axis++) {
                joined[0] = SizeRows[axis];
                memcpy(image + (SHADER - DATA) + 0x200, joined[0].code, joined[0].code_bytes);
                uint32_t base = sample[13] | (1u << 12);
                memcpy(image + 0x643C, &base, 4);
                CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "perspective single-level"));
                memcpy(image + 0x6430, sample + 10, 32);
                if (unsupported)
                    continue;
                for (unsigned tiny = 0; tiny < 2; tiny++) {
                    uint32_t w = tiny ? 1 : 7, h = tiny ? 1 : 3;
                    uint32_t extent[] = { ((w - 1) << 30) | (56 << 20), 0x80000000u | ((w - 1) >> 2) | ((h - 1) << 14) };
                    memcpy(image + 0x6434, extent, sizeof extent);
                    image[0x68] = (axis ? h : w) * 8;
                    rc = in_child(run_it, &a, out, sizeof out);
                    fprintf(stderr, "GFX10 size %ux%u %s: %s\n", w, h, axis ? "height" : "width",
                            rc == 33 ? "17/0/17 matched" : out);
                    CHECK_EQ(rc, 33);
                }
            }
            return;
        }
        rl_orbis_pm4_callbacks callbacks = { .user = &p, .draw = unordered_draw };
        rl_orbis_pm4 *unordered = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, callbacks);
        CHECK(unordered && !unordered->ordered_memory);
        unordered->read = unordered_read;
        memcpy(tail, indirect, sizeof indirect);
        CHECK(!rl_orbis_pm4_run(unordered, WORDS, nwords));
        CHECK(strstr(unordered->error, "unordered indirect descriptor reads"));
        rl_orbis_pm4_free(unordered);
        memcpy(tail, sample, sizeof sample);
        uint8_t *packet = image + (tail - g_data);
        indirect[11] = 65536;
        memcpy(packet, indirect, sizeof indirect);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "indirect descriptor user address"));
        indirect[11] = 0;
        indirect[7] = 0xC0057600;
        indirect[14] = 0xC0061000;
        memcpy(packet, indirect, sizeof indirect);
        paths[0].guard = 5;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "unwritten indirect guard"));
        paths[0].guard = 0;
        paths[0].image.offset_user = 4;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "unwritten indirect descriptor source"));
        paths[0] = paths[1];
        indirect[7] = 0xC00D7600;
        indirect[14] = 0;
        memcpy(packet, indirect, sizeof indirect);
        uint32_t overflow[] = { 0xFFFFFFC0, 65535 };
        memcpy(image + 0x6020, overflow, sizeof overflow);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "indirect V# bounds"));
        uint32_t color_base = DATA + 0x1000 - 48;
        memcpy(image + 0x6020, table, sizeof table);
        memcpy(image + 0x6020, &color_base, 4);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "indirect descriptor overlaps color"));
        memcpy(image + 0x6020, table, sizeof table);
        const uint32_t zbase = (DATA + 0x6000) >> 8;
        uint32_t depth[] = { 0xC0016900, 0x200, 0x76, 0xC0016900, 0x10, 3, 0xC0016900, 7, (15 << 16) | 15,
                             0xC0016900, 0x12, zbase, 0xC0016900, 0x14, zbase };
        uint32_t with_depth = nwords + sizeof depth / 4;
        memcpy(packet + sizeof indirect, depth, sizeof depth);
        memcpy(packet + sizeof indirect + sizeof depth, commands + prefix, 44);
        memcpy(image + (DCB - DATA) + 8, &with_depth, 4);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "indirect descriptor overlaps depth"));
        memcpy(packet + sizeof indirect, commands + prefix, 44);
        memcpy(image + (DCB - DATA) + 8, &nwords, 4);
        image[0x6026] = 1;
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        image[0x6026] = 0;
        p.indirect_count = 2;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "duplicate indirect"));
        p.indirect_count = 1;
        paths[0].guard = 3;
        paths[0].guard_value = 0x12;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "indirect guard bypass"));
        paths[0].guard_value = 0;
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        paths[0].sampler.offset_left = 32;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "indirect offset"));
        paths[0] = paths[1];
        image[0x6028]--;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "V# bounds"));
        image[0x6028]++;
        image[0x603C] ^= 1;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "V# control"));
        image[0x603C] ^= 1;
        image[0x6830] |= 7;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "CLAMP_X"));
        memcpy(image + 0x6830, sample + 18, 16);
        static const uint32_t store_code[] = { 0x7e080202, 0xdc708000, 0x00000400, 0xbf810000 };
        static const uint32_t store_spv[] = {
#include "compute_spv.inc"
        };
        static const rl_orbis_compute store = {
            .code = store_code, .code_bytes = sizeof store_code, .spv = store_spv, .spv_bytes = sizeof store_spv,
            .rsrc2 = 6, .threads = { 1, 1, 1 }, .rsrc1_mode = 0x8F0000, .base = DATA + 0x6020, .bytes = 16,
        };
        static const uint32_t dispatch[] = {
            0xC0067602, 0x204, 0, 0, 0, 1, 1, 1,
            0xC0027602, 0x20C, (DATA + 0x7000) >> 8, 0,
            0xC0027602, 0x212, 0x8F0000, 6,
            0xC0037602, 0x240, DATA + 0x6020, 0, DATA + 0x6400,
            0xC0031502, 1, 1, 1, 0x8001, 0xC0004600, 0x407,
        };
        memset(image + 0x6020, 0, 4);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "indirect"));
        p.kernels = &store;
        p.kernel_count = 1;
        memcpy(image + 0x7000, store_code, sizeof store_code);
        uint8_t *before_draw = image + (tail - g_data) + sizeof sample;
        memcpy(before_draw, dispatch, sizeof dispatch);
        memcpy(before_draw + sizeof dispatch, commands + prefix, 44);
        uint32_t with_dispatch = nwords + sizeof dispatch / 4;
        memcpy(image + (DCB - DATA) + 8, &with_dispatch, 4);
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        fprintf(stderr, "GFX10 compute rewrite to indirect image: 256 pixels matched\n");
        return;
    }
    if (feature == GFX_SAMPLED_FORMATS) {
        uint32_t srgb[sizeof sample / 4];
        memcpy(srgb, sample, sizeof srgb);
        srgb[10] = (DATA + 0x4000) >> 8;
        srgb[11] = (3u << 30) | (130 << 20);
        memcpy(image + (tail - g_data), srgb, sizeof srgb);
        memset(image + 0x4000, 198, 2048);
        uint32_t converted = 0xC6909090;
        memcpy(image + 0x78, &converted, 4);
        stages[1].requirements &= ~RL_ORBIS_PS_COMBINED_SAMPLER;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "sRGB texture requires combined sampler"));
        stages[1].requirements |= RL_ORBIS_PS_COMBINED_SAMPLER;
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        memset(image + 0x78, 0, 4);
        memset(image + 0x4000, 0, 2048);
        static const struct {
            uint32_t format, selectors, bytes, expected;
            uint64_t texel;
        } sampled[] = {
            { 1, 0x204, 1, 0xFF000040, 0x40 },
            { 14, 0x22C, 2, 0xFF008040, 0x8040 },
            { 71, 0xFAC, 8, 0xFF00FF00, UINT64_C(0x3C0000003C000000) },
            { 36, 0x3AC, 4, 0xFFFF00FF, (15u << 27) | (15 << 6) },
        };
        for (unsigned i = 0; i < sizeof sampled / sizeof sampled[0]; i++) {
            uint32_t bytes = sampled[i].bytes;
            srgb[11] = (3u << 30) | (sampled[i].format << 20);
            srgb[13] = 0x90000000 | sampled[i].selectors;
            srgb[14] = 0;
            memcpy(image + (tail - g_data), srgb, sizeof srgb);
            for (unsigned y = 0; y < 8; y++)
                for (unsigned x = 0; x < 8; x++)
                    memcpy(image + 0x4000 + y * 256 + x * bytes, &sampled[i].texel, bytes);
            memcpy(image + 0x78, &sampled[i].expected, 4);
            CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
            fprintf(stderr, "GFX10 sampled format %u: 256 pixels matched\n", sampled[i].format);
            memset(image + 0x4000, 0, 2048);
        }
        uint32_t swizzled[sizeof sample / 4];
        memcpy(swizzled, sample, sizeof swizzled);
        swizzled[13] = 0x90000000 | 6 | (1 << 3) | (6 << 9);
        uint32_t mapped = 0x2200FF22;
        memcpy(image + 0x78, &mapped, 4);
        memcpy(image + (tail - g_data), swizzled, sizeof swizzled);
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        stages[1].requirements &= ~RL_ORBIS_PS_COMBINED_SAMPLER;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "DST_SEL"));
        stages[1].requirements |= RL_ORBIS_PS_COMBINED_SAMPLER;
        memset(image + 0x78, 0, 4);
        uint32_t bad_sample[sizeof sample / 4];
        memcpy(bad_sample, sample, sizeof sample);
        bad_sample[13] ^= 6;
        bad_sample[18] |= 7;
        bad_sample[19] = 1;
        memcpy(image + (tail - g_data), bad_sample, sizeof bad_sample);
        T_SCOPED_DIR(private_dir);
        CHECK(t_scoped_dir_make(&private_dir, "drawXXXXXX"));
        run_args refused = { &p, private_dir.path };
        CHECK(in_child(run_it, &refused, out, sizeof out) > 0 && strstr(out, "DST_SEL") && strstr(out, "CLAMP_X") &&
              strstr(out, "sampler LOD") && !strstr(out, "texture.type=") && !strstr(out, "topology=") && !strstr(out, "fnv1a64"));
        char detail[16384] = { 0 };
        private_gpu_report(private_dir.path, detail, sizeof detail);
        CHECK(!strstr(out, "GS_W32_EN=") && !strstr(out, "index_count=") && !strstr(out, "VERT_GRP_SIZE="));
        CHECK(strstr(detail, "GS_W32_EN=1") && strstr(detail, "index_count=3") && strstr(detail, "index_width=AUTO"));
        CHECK(strstr(detail, "texture.type=9 format=56 tiling=0 mip_count=1") && strstr(detail, "sampler.clamp=7,2,0") &&
              strstr(detail, "pixel.fnv1a64=") && strstr(detail, "ngg.fnv1a64=") && strstr(detail, "topology=4") &&
              strstr(detail, "target0.format=") && strstr(detail, "depth.format=") && strstr(detail, "blend0.enable="));
        memcpy(image + (tail - g_data), sample, sizeof sample);
        return;
    }
    if (feature == GFX_BLOCK_COMPRESSION) {
        static const uint32_t formats[] = { 169, 171, 173, 181, 175, 177 };
        uint32_t bc[sizeof sample / sizeof *sample];
        memcpy(bc, sample, sizeof bc);
        bc[10] = (DATA + 0x4000) >> 8;
        bc[12] = 0x80000001 | (6 << 14);
        bc[14] = 0;
        for (unsigned i = 0; i < sizeof formats / sizeof *formats; i++) {
            unsigned bytes = i == 0 || i == 4 ? 8 : 16;
            bc[13] = (sample[13] & ~0xFFFu) | (i == 4 ? 0x204 : i == 5 ? 0x22C : 0xFAC);
            bc[11] = (2u << 30) | (formats[i] << 20);
            memcpy(image + (tail - g_data), bc, sizeof bc);
            image[0x6C] = i + 1;
            for (unsigned j = 0; j < 4; j++) {
                uint8_t *block = image + 0x4000 + j / 2 * 256 + j % 2 * bytes;
                memset(block, 0, bytes);
                if (i >= 4) {
                    block[0] = j & 1 ? 255 : 0;
                    if (i == 5)
                        block[8] = j & 2 ? 255 : 0;
                } else if (i == 3) {
                    memset(block, 255, bytes);
                    block[0] = 0xC0;
                } else {
                    if (i == 1)
                        memset(block, 255, 8);
                    if (i == 2)
                        block[0] = 255;
                    uint16_t color = (j & 1 ? 0xF800 : 0) | (j & 2 ? 0x7E0 : 0);
                    memcpy(block + bytes - 8, &color, 2);
                }
            }
            int result = in_child(run_it, &a, out, sizeof out);
            if (result != 33 && strstr(out, "missing textureCompressionBC") && !getenv("RELIFT_VK_REQUIRE")) {
                fputs("BC sampling unavailable: missing textureCompressionBC\n", stderr);
                break;
            }
            CHECK_EQ(result, 33);
            fprintf(stderr, "GFX10 BC format %u: 256 pixels matched\n", formats[i]);
            if (i < 4) {
                bc[11] += 1u << 20;
                memcpy(image + (tail - g_data), bc, sizeof bc);
                if (i < 3) {
                    uint16_t red = 24 << 11;
                    memcpy(image + 0x4000 + bytes - 8, &red, 2);
                    image[0x78] = 144;
                }
                CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
                fprintf(stderr, "GFX10 BC sRGB format %u: 256 pixels matched\n", formats[i] + 1);
                bc[11] -= 1u << 20;
                if (i < 3) {
                    memset(image + 0x4000 + bytes - 8, 0, 2);
                    image[0x78] = 0;
                }
            }
            if (i == 0 || i == 5) {
                uint32_t tiled[sizeof bc / 4];
                memcpy(tiled, bc, sizeof bc);
                tiled[10] = ((DATA + 0xC000) >> 8) | 0xCF;
                tiled[13] |= RL_ORBIS_64KB_R_X << 20;
                for (unsigned level = 0; level < 2; level++) {
                    if (level) {
                        tiled[11] |= 3u << 30;
                        tiled[12] = 0x80000003 | (15 << 14);
                        tiled[13] |= 0x11000;
                        tiled[15] = 3 << 4;
                    }
                    for (unsigned j = 0; j < 4; j++) {
                        unsigned offset = ((j & 1) * bytes + (j >> 1) * 2 * bytes) ^ 0xCF00 ^ (level ? 0x400 : 0);
                        memcpy(image + 0xC000 + offset, image + 0x4000 + j / 2 * 256 + j % 2 * bytes, bytes);
                    }
                    image[0x74] = level + 1;
                    memcpy(image + (tail - g_data), tiled, sizeof tiled);
                    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
                }
                tiled[10] = (DATA + 0x5000) >> 8;
                tiled[13] &= ~(31u << 20);
                memcpy(image + 0x5200, image + 0x4000, 512);
                memcpy(image + (tail - g_data), tiled, sizeof tiled);
                CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
                image[0x74] = 0;
            }
        }
        bc[13] ^= 7;
        memcpy(image + (tail - g_data), bc, sizeof bc);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "DST_SEL"));
        bc[13] ^= 7;
        bc[14] = 63;
        memcpy(image + (tail - g_data), bc, sizeof bc);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "unsupported BC"));
        bc[14] = 0;
        bc[13] |= 26 << 20;
        memcpy(image + (tail - g_data), bc, sizeof bc);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "SW_MODE"));
        image[0x6C] = 0;
        memset(image + 0x4000, 0, 512);
        memcpy(image + (tail - g_data), sample, sizeof sample);
        return;
    }
    if (feature == GFX_FILTERS_VOLUME) {
        uint32_t filtered[sizeof sample / sizeof *sample];
        memcpy(filtered, sample, sizeof filtered);
        filtered[18] = 18;
        filtered[20] = 5 << 20;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        image[0x5C] = 2;
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        for (unsigned border = 1; border <= 2; border++) {
            filtered[21] = border << 30;
            memcpy(image + (tail - g_data), filtered, sizeof filtered);
            rc = in_child(run_it, &a, out, sizeof out);
            fprintf(stderr, "sampler border %u: %s\n", border, out);
            CHECK_EQ(rc, 33);
        }
        const uint32_t invalid_border[] = { 3u << 30, (1u << 30) | 1, (2u << 30) | (1u << 12), 1u << 29 };
        for (unsigned i = 0; i < sizeof invalid_border / sizeof *invalid_border; i++) {
            filtered[21] = invalid_border[i];
            memcpy(image + (tail - g_data), filtered, sizeof filtered);
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "border control"));
        }
        filtered[21] = 1u << 30;
        filtered[18] = 4 | (2 << 3);
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "CLAMP_X"));
        filtered[18] = 18 | (6 << 6);
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "border control"));
        filtered[18] = 18;
        filtered[21] = 0;
        filtered[19] = (3840 << 12) | 128;
        for (unsigned mip_filter = 1; mip_filter <= 2; mip_filter++) {
            filtered[20] = (5 << 20) | (mip_filter << 26);
            memcpy(image + (tail - g_data), filtered, sizeof filtered);
            CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        }
        filtered[19] = (64 << 12) | 128;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "sampler LOD"));
        filtered[19] = 256 << 12;
        filtered[20] = 5 << 20;
        filtered[13] |= 1 << 16;
        filtered[14] = 0;
        filtered[15] = 1 << 4;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "multi-level"));
        uint32_t higher[sizeof Filtered / 4];
        memcpy(higher, Filtered, sizeof higher);
        CHECK_EQ(higher[96], 0x17);
        CHECK_EQ(higher[97], 0);
        higher[97] = 0x3F800000;
        stages[1].spv = higher;
        filtered[10] = (DATA + 0x4000) >> 8;
        filtered[12] = 0x80000003 | (15 << 14);
        filtered[13] = 0x90021FAC;
        filtered[15] = 2 << 4;
        filtered[19] = 0;
        memset(image + 0x4000, 0xFF, 4 * 256);
        memcpy(image + 0x4400, image + 0x2000, 8 * 256);
        for (unsigned mip = 0; mip <= 2; mip++) {
            filtered[20] = (5 << 20) | (mip << 26);
            memcpy(image + (tail - g_data), filtered, sizeof filtered);
            rc = in_child(run_it, &a, out, sizeof out);
            fprintf(stderr, "zero-clamped mip %u: %s\n", mip, out);
            CHECK_EQ(rc, 33);
        }
        filtered[20] |= 3 << 26;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "multi-level"));
        stages[1].texture_explicit_lod = true;
        filtered[20] = (5 << 20) | (1 << 26);
        filtered[19] = 1 << 12;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        rc = in_child(run_it, &a, out, sizeof out);
        if (rc != 33)
            fprintf(stderr, "%s", out);
        CHECK_EQ(rc, 33);
        filtered[13] = 0x90031FAC;
        filtered[15] = 4 << 4;
        memset(image + 0x4000, 0xFF, 7 * 256);
        memcpy(image + 0x4700, image + 0x2000, 8 * 256);
        for (unsigned y = 0; y < 4; y++)
            for (unsigned x = 0; x < 4; x++) {
                uint32_t pixel = 0xFF112233u;
                memcpy(image + 0x4300 + y * 256 + 4 * x, &pixel, 4);
                if (x < 2 && y < 2) {
                    pixel = 0xFF334455u;
                    memcpy(image + 0x4100 + y * 256 + 4 * x, &pixel, 4);
                }
            }
        const struct { unsigned lod, mip, bounds, expected; } chain[] = {
            { 0, 1, 768 << 12, 0 }, { 0x3F800000, 1, 768 << 12, 0xFF112233u },
            { 0x40400000, 1, 768 << 12, 0xFF334455u }, { 0x3FC00000, 2, 768 << 12, 0xFF223344u },
            { 0, 1, (768 << 12) | 256, 0xFF112233u }, { 0x40000000, 2, 256 << 12, 0xFF112233u },
        };
        for (unsigned i = 0; i < sizeof chain / sizeof *chain; i++) {
            higher[97] = chain[i].lod;
            filtered[19] = chain[i].bounds;
            filtered[20] = (5 << 20) | (chain[i].mip << 26);
            memcpy(image + 0x78, &chain[i].expected, 4);
            memcpy(image + (tail - g_data), filtered, sizeof filtered);
            rc = in_child(run_it, &a, out, sizeof out);
            fprintf(stderr, "mip chain %u: %s\n", i, out);
            CHECK_EQ(rc, 33);
        }
        filtered[11] &= ~(3u << 30);
        filtered[12] = 0x80000004u | (16 << 14);
        memset(image + 0x4000, 0xFF, 10 * 256);
        memcpy(image + 0x4A00, image + 0x2000, 8 * 256);
        higher[97] = 0;
        memset(image + 0x78, 0, 4);
        filtered[19] = 768 << 12;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        rc = in_child(run_it, &a, out, sizeof out);
        fprintf(stderr, "non-power-of-two mip chain: %s\n", out);
        CHECK_EQ(rc, 33);
        filtered[13] = 0x90011FAC;
        higher[97] = 0x40000000;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        filtered[13] = 0x90031FAC;
        filtered[10] = (DATA + sizeof image - 0xA00) >> 8;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "texture mip level 1 outside readable mapped memory"));
        filtered[11] |= 3u << 30;
        filtered[12] = 0x80000003u | (15 << 14);
        filtered[10] = (DATA + 0x4000) >> 8;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        stages[1].texture_explicit_lod = false;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "unsupported mip-chain shader LOD"));
        filtered[10] = (DATA + 0x1900) >> 8;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "texture overlaps active attachment"));
        filtered[10] = (DATA + 0x4000) >> 8;
        filtered[13] |= 27 << 20;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "multi-level"));
        uint32_t implicit[sizeof Filtered / 4 - 2];
        CHECK_EQ(Filtered[101], 0x3D800000u);
        CHECK_EQ(Filtered[134], 0x70058u);
        memcpy(implicit, Filtered, 139 * sizeof *implicit);
        memcpy(implicit + 139, Filtered + 141, sizeof implicit - 139 * sizeof *implicit);
        implicit[101] = 0x3E000000u;
        implicit[134] = 0x50057u;
        stages[1].spv = implicit;
        stages[1].spv_bytes = sizeof implicit;
        filtered[13] = 0x90030FAC;
        filtered[19] = 768 << 12;
        filtered[20] = (5 << 20) | (1 << 26);
        memset(image + 0x4000, 0xFF, 31 * 256);
        const uint32_t mip_one = 0xFF445566u;
        for (unsigned y = 0; y < 8; y++)
            for (unsigned x = 0; x < 8; x++)
                memcpy(image + 0x4700 + y * 256 + 4 * x, &mip_one, 4);
        const uint32_t mip_two = 0xFF227799u;
        for (unsigned y = 0; y < 4; y++)
            for (unsigned x = 0; x < 4; x++)
                memcpy(image + 0x4300 + y * 256 + 4 * x, &mip_two, 4);
        const struct { uint32_t scale, color; } implicit_cases[] = {
            { 0x3E000000u, mip_one }, { 0x3E800000u, mip_two },
        };
        for (unsigned i = 0; i < sizeof implicit_cases / sizeof *implicit_cases; i++) {
            implicit[101] = implicit_cases[i].scale;
            memcpy(image + 0x78, &implicit_cases[i].color, 4);
            memcpy(image + (tail - g_data), filtered, sizeof filtered);
            rc = in_child(run_it, &a, out, sizeof out);
            if (rc != 33)
                fprintf(stderr, "ordinary implicit mip %u: %s", i, out);
            CHECK_EQ(rc, 33);
        }
        fprintf(stderr, "ordinary implicit derivatives picked exact mip 1 and mip 2 pixels\n");
        memset(image + 0x78, 0, 4);
        stages[1].spv = higher;
        stages[1].spv_bytes = sizeof higher;
        memcpy(filtered, sample, sizeof filtered);
        uint32_t repeated[sizeof Filtered / 4];
        memcpy(repeated, Filtered, sizeof repeated);
        CHECK_EQ(repeated[101], 0x3D800000);
        repeated[101] = 0x3E000000;
        stages[1].spv = repeated;
        for (unsigned pass = 1; pass <= 2; pass++) {
            filtered[18] = pass == 1 ? 8 : 1 | (1u << 27);
            filtered[20] = pass == 1 ? 5 << 20 : 0;
            memcpy(image + (tail - g_data), filtered, sizeof filtered);
            image[0x68] = pass;
            CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        }
        for (unsigned border = 1; border <= 2; border++) {
            filtered[21] = border << 30;
            for (unsigned axes = 1; axes <= 3; axes++) {
                filtered[18] = (1u << 27) | (axes & 1 ? 6 : 0) | (axes & 2 ? 6 << 3 : 0);
                memcpy(image + (tail - g_data), filtered, sizeof filtered);
                image[0x68] = border * 4 + axes;
                rc = in_child(run_it, &a, out, sizeof out);
                fprintf(stderr, "border %u axes %u: %s\n", border, axes, out);
                CHECK_EQ(rc, 33);
            }
        }
        for (unsigned border = 0; border <= 3; border += 3) {
            filtered[21] = border << 30;
            memcpy(image + (tail - g_data), filtered, sizeof filtered);
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "CLAMP_X"));
        }
        filtered[21] = 1u << 30;
        filtered[18] = (1u << 27) | 6 | (4 << 3);
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "CLAMP_Y"));
        filtered[21] = 0;
        stages[1].spv = Filtered;
        image[0x68] = 0;
        filtered[18] = 18;
        for (unsigned mag = 0; mag <= 1; mag++) {
            filtered[20] = (mag ? 1u : 4u) << 20;
            for (unsigned lod = 0; lod <= 1; lod++) {
                filtered[19] = (256 << 12) | (lod << 8);
                image[0x5C] = mag != lod ? 2 : 1;
                memcpy(image + (tail - g_data), filtered, sizeof filtered);
                rc = in_child(run_it, &a, out, sizeof out);
                fprintf(stderr, "mixed mag %u lod %u: %s\n", mag, lod, out);
                CHECK_EQ(rc, 33);
            }
        }
        filtered[19] = 0;
        filtered[18] |= 1 << 27;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "TRUNC_COORD"));
        filtered[18] = 18;
        image[0x5C] = 2;
        const struct { uint32_t lod, filter; const char *stop; } one_level_2d[] = {
            { 0, 0x02500000u, NULL },
            { 0xFFF000u, 0x04500000u, NULL },
            { 0xFFF000u, 0x06500000u, NULL },
            { 0xFFF000u, 0x07500000u, "FILTER" },
            { 0xFFF000u, 0x0E500000u, "FILTER" },
            { 0x1FFF000u, 0x06500000u, "LOD" },
        };
        filtered[18] = 0x92;
        for (unsigned i = 0; i < sizeof one_level_2d / sizeof *one_level_2d; i++) {
            filtered[19] = one_level_2d[i].lod;
            filtered[20] = one_level_2d[i].filter;
            memcpy(image + (tail - g_data), filtered, sizeof filtered);
            rc = in_child(run_it, &a, out, sizeof out);
            if (one_level_2d[i].stop)
                CHECK(rc > 0 && strstr(out, one_level_2d[i].stop));
            else {
                if (rc != 33)
                    fprintf(stderr, "one-level 2D sampler %u: %s", i, out);
                CHECK_EQ(rc, 33);
            }
        }
        fprintf(stderr, "one-level 2D sampler: three exact 256-pixel cases\n");
        filtered[18] = 18;
        filtered[19] = 0;
        const unsigned unsupported_filters[] = { 2, 3, 8, 12, 6, 9, 16 };
        for (unsigned i = 0; i < sizeof unsupported_filters / sizeof *unsupported_filters; i++) {
            filtered[20] = unsupported_filters[i] << 20;
            memcpy(image + (tail - g_data), filtered, sizeof filtered);
            CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "FILTER"));
        }
        stages[1].spv = Volume;
        stages[1].spv_bytes = sizeof Volume;
        stages[1].requirements |= RL_ORBIS_PS_3D;
        for (unsigned y = 0; y < 8; y++) {
            for (unsigned x = 0; x < 8; x++) {
                uint32_t pixel = 0xFFA20000u | (y << 13) | (x << 5);
                memcpy(image + 0x2800 + y * 256 + x * 4, &pixel, 4);
            }
        }
        uint32_t array[sizeof Volume / sizeof *Volume];
        memcpy(array, Volume, sizeof array);
        CHECK(array[62] == 0x90019 && array[65] == 2 && array[67] == 0);
        array[65] = 1;
        array[67] = 1;
        stages[1].spv = array;
        stages[1].requirements ^= RL_ORBIS_PS_3D | (1u << 29);
        filtered[13] = 0xD0000FAC;
        filtered[14] = 1;
        filtered[18] = (1 << 27) | 18;
        filtered[20] = 0;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        image[0x5C] = 3;
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        fprintf(stderr, "2D array: 256 pixels matched across two layers\n");
        filtered[10] = (DATA + sizeof image - 0x1800) >> 8;
        memcpy(image + sizeof image - 0x1000, image + 0x2800, 0x800);
        for (unsigned y = 0; y < 8; y++) {
            for (unsigned x = 0; x < 8; x++) {
                uint32_t pixel = 0xFF620000u | (y << 13) | (x << 5);
                memcpy(image + sizeof image - 0x800 + y * 256 + x * 4, &pixel, 4);
            }
        }
        for (unsigned first = 1; first <= 2; first++) {
            filtered[14] = (first << 16) | 2;
            memcpy(image + (tail - g_data), filtered, sizeof filtered);
            image[0x70] = first + 2;
            rc = in_child(run_it, &a, out, sizeof out);
            fprintf(stderr, "array layers %u..2: %s\n", first, out);
            CHECK_EQ(rc, 33);
        }
        image[0x70] = 0;
        filtered[14] = (1 << 16) | 3;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "guest texture read failed"));
        filtered[14] = (1 << 16) | 2 | (1 << 13);
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "reserved bits"));
        filtered[14] = (1 << 16) | 2 | (1u << 31);
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "reserved bits"));
        filtered[10] = 0xFFFFFFFFu;
        filtered[11] |= 255;
        filtered[14] = (1 << 16) | 2;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "texture address overflow"));
        filtered[10] = sample[10];
        filtered[11] = sample[11];
        filtered[14] = (2 << 16) | 1;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "BASE_ARRAY exceeds last slice"));
        filtered[14] = 1;
        filtered[13] |= 27 << 20;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "array slice stride"));
        stages[1].spv = Volume;
        stages[1].requirements ^= RL_ORBIS_PS_3D | (1u << 29);
        filtered[13] = 0xA0000FAC;
        filtered[14] = 1;
        filtered[18] = (1 << 27) | 146;
        filtered[20] = 0;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        image[0x5C] = 3;
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        filtered[18] = 146;
        filtered[20] = 5 << 20;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        image[0x5C] = 4;
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        uint32_t previous_texel;
        memcpy(&previous_texel, image + 0x2000, 4);
        const uint32_t singleton = 0xFF335577u;
        memcpy(image + 0x2000, &singleton, 4);
        memcpy(image + 0x78, &singleton, 4);
        uint32_t extent_lo = filtered[11], extent_hi = filtered[12];
        filtered[11] &= ~(3u << 30);
        filtered[12] = 0x80000000u;
        filtered[14] = 0;
        filtered[19] = 0;
        filtered[20] = 0x02500000u;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        rc = in_child(run_it, &a, out, sizeof out);
        if (rc != 33)
            fprintf(stderr, "one-level 3D Z filter: %s", out);
        CHECK_EQ(rc, 33);
        filtered[19] = 0xFFF000u;
        filtered[20] = 0x06500000u;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        filtered[14] = 1;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "FILTER"));
        fprintf(stderr, "one-level 1x1x1 sampler: two exact 256-pixel cases\n");
        memset(image + 0x78, 0, 4);
        memcpy(image + 0x2000, &previous_texel, 4);
        filtered[11] = extent_lo;
        filtered[12] = extent_hi;
        filtered[19] = 0;
        filtered[20] = 5u << 20;
        stages[1].spv = WrappedVolume;
        stages[1].spv_bytes = sizeof WrappedVolume;
        for (unsigned i = 0; i < 2; i++) {
            filtered[18] = 18 | (i << 6);
            image[0x70] = i + 1;
            memcpy(image + (tail - g_data), filtered, sizeof filtered);
            CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
        }
        image[0x70] = 0;
        filtered[18] = 18 | (3 << 6);
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "CLAMP_Z"));
        filtered[13] |= 27 << 20;
        memcpy(image + (tail - g_data), filtered, sizeof filtered);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "3D texture SW_MODE"));
        stages[1].requirements |= RL_ORBIS_PS_INLINE_SAMPLER;
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "inline sampler two-parameter launch"));
        return;
    }
    CHECK(feature == GFX_COHERENCY);
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
    stages[1].spv = Point;
    stages[1].spv_bytes = sizeof Point;
    stages[1].requirements = RL_ORBIS_PS_POSITION_XY | RL_ORBIS_PS_TEXTURE;
    image[0x5C] = 0;
    memcpy(image + (tail - g_data), sample, sizeof sample);
    uint32_t texture = DATA + (uint32_t)(tail - g_data) + 10 * 4;
    uint32_t target_address = 0;
    for (unsigned i = 0; i + 2 < prefix; i++)
        if (commands[i] == 0xC0016900 && commands[i + 1] == 0x318)
            target_address = WORDS + (i + 2) * 4;
    CHECK(target_address);
    memcpy(image + 0x50, &texture, 4);
    memcpy(image + 0x54, &target_address, 4);
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
    memset(image + 0x50, 0, 8);
    uint32_t redraw[] = {
        0xC0016900, 0x318, (DATA + 0x3000) >> 8, 0xC0012D00, 3, 2,
        0xC0004600, 0x40F, 0xC0004600, 0x410, 0xC0004600, 0x24,
        0xC0017600, 0x0C, (DATA + 0x3000) >> 8, 0xC0016900, 0x318, (DATA + 0x1000) >> 8,
    };
    uint8_t *second = image + (tail - g_data) + sizeof sample;
    uint32_t twice = nwords + sizeof redraw / 4;
    memcpy(image + (DCB - DATA) + 8, &twice, 4);
    memcpy(second, redraw, sizeof redraw);
    memcpy(second + sizeof redraw, commands + prefix, 44);
    image[0x60] = 1;
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
    image[0x60] = 0;
    memcpy(image + (DCB - DATA) + 8, &nwords, 4);
    memcpy(second, commands + prefix, 44);
    const struct { unsigned word; uint32_t value; const char *field; } invalid[] = {
        { 0, (DATA + 0x1000) >> 8, "texture overlaps" }, { 0, 0xFFFFFF, "texture read failed" },
        { 3, 0x90010FAC, "LAST_LEVEL" }, { 3, 0xA0000FAC, "texture TYPE" },
        { 4, 7, "texture PITCH" }, { 4, 1 << 16, "BASE_ARRAY" },
        { 6, 1 << 21, "COMPRESSION_EN=1 WRITE_COMPRESS_ENABLE=0 layout=0 format=56 samples=1 layers=0..0 mips=0..0 max_mip=0" },
        { 6, 1 << 20, "COMPRESSION_EN=0 WRITE_COMPRESS_ENABLE=1" },
        { 8, 1 << 27, "CLAMP_X" }, { 10, 5 << 20, "FILTER" }, { 11, 1u << 30, "border control" },
    };
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; i++) {
        uint8_t *word = image + (tail - g_data) + 4 * (10 + invalid[i].word);
        memcpy(word, &invalid[i].value, 4);
        CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, invalid[i].field));
        memcpy(word, sample + 10 + invalid[i].word, 4);
    }
    uint32_t malformed[sizeof sample / sizeof *sample];
    memcpy(malformed, sample, sizeof malformed);
    malformed[13] = 0xA0000FAC;
    malformed[16] = 1 << 21;
    malformed[18] = 0;
    malformed[20] = 5 << 20;
    memcpy(image + (tail - g_data), malformed, sizeof malformed);
    CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "texture TYPE") && strstr(out, "COMPRESSION_EN") &&
          strstr(out, "CLAMP_X") && strstr(out, "TRUNC_COORD") && strstr(out, "FILTER"));
    memcpy(image + (tail - g_data), sample, sizeof sample);
    uint32_t slice[] = {
        0xC0016900, 0x318, (DATA + 0x4000) >> 8,
        0xC0016900, 0x31B, 1 | (1 << 13),
        0xC0016900, 0x3B8, (1 << 24) | 2,
    };
    uint32_t more = nwords + sizeof slice / 4;
    memcpy(image + (DCB - DATA) + 8, &more, 4);
    uint8_t *view = image + (tail - g_data) + sizeof sample;
    memcpy(view, slice, sizeof slice);
    memcpy(view + sizeof slice, commands + prefix, 44);
    image[0x58] = 1;
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
    /** @brief PrimCode exports instance zero as the relative layer. Read slice
     * one after the fence, update its source, redraw and sample that slice
     * from another submission. Both adjacent slices must stay untouched. */
    slice[5] = 1 | (2 << 13);
    memcpy(view, slice, sizeof slice);
    target_address = DATA + (uint32_t)(view - image) + 8;
    memcpy(image + 0x50, &texture, 4);
    memcpy(image + 0x54, &target_address, 4);
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
    memset(image + 0x50, 0, 8);
    slice[5] = 2 | (1 << 13);
    memcpy(view, slice, sizeof slice);
    CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "VIEW slice"));
    slice[5] = 3 | (3 << 13);
    memcpy(view, slice, sizeof slice);
    CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "VIEW slice"));
    image[0x58] = 0;
    memcpy(image + (DCB - DATA) + 8, &nwords, 4);
    memcpy(view, commands + prefix, 44);
    uint32_t mip[sizeof sample / sizeof *sample];
    memcpy(mip, sample, sizeof mip);
    mip[10] = (DATA + 0x4000) >> 8;
    mip[12] = 0x80000003 | (15 << 14);
    mip[13] |= 0x11000;
    mip[14] = 0;
    mip[15] = 4 << 4;
    memcpy(image + (tail - g_data), mip, sizeof mip);
    memcpy(image + 0x4700, image + 0x2000, 8 * 256);
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
    mip[13] += 3 << 16;
    memcpy(image + (tail - g_data), mip, sizeof mip);
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
    mip[19] = 256u << 12;
    memcpy(image + (tail - g_data), mip, sizeof mip);
    CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "sampler LOD"));
    mip[19] = 0;
    mip[20] = 1u << 26;
    memcpy(image + (tail - g_data), mip, sizeof mip);
    CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "FILTER"));
    mip[20] = 0;
    mip[13] -= 3 << 16;
    mip[14] = 63;
    memcpy(image + (tail - g_data), mip, sizeof mip);
    CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "mip PITCH"));
    mip[14] = 0;
    mip[15] = 5 << 4;
    memcpy(image + (tail - g_data), mip, sizeof mip);
    CHECK(in_child(run_it, &a, out, sizeof out) > 0 && strstr(out, "MAX_MIP"));
    mip[10] = 0x41CF;
    mip[13] |= RL_ORBIS_64KB_R_X << 20;
    mip[15] = 4 << 4;
    memcpy(image + (tail - g_data), mip, sizeof mip);
    for (unsigned y = 0; y < 8; y++) {
        for (unsigned x = 0; x < 8; x++) {
            uint64_t offset;
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_R_X, 4, 128, x, y + 64, 0xCF, &offset));
            memcpy(image + 0xC000 + offset, image + 0x2000 + y * 256 + x * 4, 4);
        }
    }
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
    sample[10] = 0x41CF;
    sample[13] |= RL_ORBIS_64KB_R_X << 20;
    sample[14] = 0;
    memcpy(image + (tail - g_data), sample, sizeof sample);
    for (unsigned y = 0; y < 8; y++) {
        for (unsigned x = 0; x < 8; x++) {
            uint64_t offset;
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_R_X, 4, 128, x, y, 0xCF, &offset));
            memcpy(image + 0xC000 + offset, image + 0x2000 + y * 256 + x * 4, 4);
        }
    }
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 33);
}

TEST(orbis_gfx10_submit_graphics_mrt_unorm8)
{
    submit_graphics(GFX_MRT_UNORM8);
}

TEST(orbis_gfx10_submit_graphics_ngg)
{
    submit_graphics(GFX_NGG);
}

TEST(orbis_gfx10_submit_graphics_vertex_image)
{
    submit_graphics(GFX_VERTEX_IMAGE);
}

TEST(orbis_gfx10_submit_graphics_tables)
{
    submit_graphics(GFX_TABLES);
}

TEST(orbis_gfx10_submit_graphics_indexed_tables)
{
    submit_graphics(GFX_INDEXED_TABLES);
}

TEST(orbis_gfx10_submit_graphics_indexed_global)
{
    submit_graphics(GFX_INDEXED_GLOBAL);
}

TEST(orbis_gfx10_submit_graphics_multiplier)
{
    submit_graphics(GFX_MULTIPLIER);
}

TEST(orbis_gfx10_submit_rectangle_start_state)
{
    submit_graphics(GFX_RECTANGLE_START_STATE);
}

TEST(orbis_gfx10_submit_rectangle_vrs_start)
{
    submit_graphics(GFX_RECTANGLE_VRS_START);
}

TEST(orbis_gfx10_submit_graphics_pixel_arithmetic)
{
    submit_graphics(GFX_PIXEL_ARITHMETIC);
}

TEST(orbis_gfx10_submit_graphics_projected_sample)
{
    submit_graphics(GFX_PROJECTED_SAMPLE);
}

TEST(orbis_gfx10_submit_graphics_vertex_waves)
{
    submit_graphics(GFX_VERTEX_WAVES);
}

TEST(orbis_gfx10_submit_graphics_vertex_windows)
{
    submit_graphics(GFX_VERTEX_WINDOWS);
}

TEST(orbis_gfx10_submit_graphics_flat_raw)
{
    submit_graphics(GFX_FLAT_RAW);
}

TEST(orbis_gfx10_submit_graphics_perspective)
{
    submit_graphics(GFX_PERSPECTIVE);
}

TEST(orbis_gfx10_submit_graphics_quads)
{
    submit_graphics(GFX_QUADS);
}

TEST(orbis_gfx10_submit_graphics_exports)
{
    submit_graphics(GFX_EXPORTS);
}

TEST(orbis_gfx10_submit_graphics_walk_clear)
{
    submit_graphics(GFX_WALK_CLEAR);
}

TEST(orbis_gfx10_submit_graphics_walk_set)
{
    submit_graphics(GFX_WALK_SET);
}

TEST(orbis_gfx10_submit_graphics_guarded)
{
    submit_graphics(GFX_GUARDED);
}

TEST(orbis_gfx10_submit_graphics_indirect)
{
    submit_graphics(GFX_INDIRECT);
}

TEST(orbis_gfx10_submit_graphics_sampled_formats)
{
    submit_graphics(GFX_SAMPLED_FORMATS);
}

TEST(orbis_gfx10_submit_graphics_block_compression)
{
    submit_graphics(GFX_BLOCK_COMPRESSION);
}

TEST(orbis_gfx10_submit_graphics_sampled_dcc)
{
    submit_graphics(GFX_SAMPLED_DCC);
}

TEST(orbis_gfx10_submit_graphics_anisotropy)
{
    submit_graphics(GFX_ANISOTROPY);
}

TEST(orbis_gfx10_submit_graphics_filters_volume)
{
    submit_graphics(GFX_FILTERS_VOLUME);
}

TEST(orbis_gfx10_submit_graphics_coherency)
{
    submit_graphics(GFX_COHERENCY);
}

TEST(orbis_a_program_starts_writes_through_imports_and_exits)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_import imports[] = {
        { SLOT_WRITE, table_nid("_write"), "libkernel", "libkernel" },
        { SLOT_ERROR, table_nid("__error"), "libkernel", "libkernel" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    const char *argv[] = { "/app0/eboot.bin", "abc" };
    rl_orbis_program p = make_program(segs, imports, 3, argv, 2);
    run_args a = { &p, NULL };
    char out[512];
    int st = in_child(run_it, &a, out, sizeof out);
    CHECK_EQ(st, (40 + 2 + 10 + 100 + 1000) & 255);
    CHECK(strstr(out, "hello\nabc") != NULL);
}

TEST(orbis_getargv_and_getargc_return_the_staged_guest_arguments)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_import imports[] = {
        { SLOT_MISSING, UINT64_C(0x88a24c5ab02e98f1), "libkernel", "libkernel" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
        { SLOT_ERROR, UINT64_C(0x1499a09664cc76be), "libkernel", "libkernel" },
    };
    const char *argv[] = { "sample", "one", "two" };
    for (int argc = 0; argc <= 3; argc += 3) {
        rl_orbis_program p = make_program(segs, imports, 3, argv, argc);
        p.gfx10 = true;
        p.entry = CODE + 0x180;
        run_args a = { &p, NULL };
        char out[1024];
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 23);
    }
}

TEST(orbis_sce_get_proc_param_returns_main_program_pointer_or_stops_by_name)
{
    rl_orbis_segment segs[3];
    fill_segments(segs);
    const uint64_t marker = 0x12345678;
    segs[2] = (rl_orbis_segment){ .addr = TEST_PROC_PARAM, .size = RL_ORBIS_PAGE, .data = (const uint8_t *)&marker,
                                   .data_size = sizeof marker, .prot = RL_ORBIS_PROT_READ };
    const rl_orbis_import imports[] = {
        { SLOT_MISSING, UINT64_C(0xf79f6aadaccf22b8), "libkernel", "libkernel" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, 2, NULL, 0);
    p.entry = CODE + 0x1c0;
    p.gfx10 = true;
    p.segment_count = 3;
    p.proc_param = TEST_PROC_PARAM;
    run_args a = { &p, NULL };
    char out[2048];
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 23);
    p.proc_param = 0;
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 70);
    CHECK(strstr(out, "sceKernelGetProcParam: no staged process parameter") != NULL);
}

static uint64_t opus_backend_entry(rl_ctx *c, uint8_t *mem)
{
    for (unsigned i = 0; i < 2; ++i) {
        rl_opus *decoder = rl_opus_open(48000, 2, 0, 0, NULL);
        if (!decoder)
            return rl_guest_fatal(c, "test", "no decoder");
        rl_opus_close(decoder);
    }
    c->r[RL_X64_RDI] = 43;
    CALL_SLOT(SLOT_EXIT, CODE + 4, CODE);
    return rl_guest_fatal(c, "test", "_exit returned");
}

TEST(orbis_ps5_opus_default_warns_once_only_without_libopus)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import exit_import = { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" };
    rl_orbis_program p = make_program(segs, &exit_import, 1, NULL, 0);
    const rl_fn_entry entry = { CODE, 8, 0, opus_backend_entry };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    p.gfx10 = true;
    run_args a = { &p, NULL };
    char out[8192];
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 43);
    const char *warning = "this build has no Opus library; Opus audio is silent";
    const char *hit = strstr(out, warning);
#ifdef RL_HOST_OPUS
    CHECK(rl_opus_available());
    CHECK(!hit);
#else
    CHECK(!rl_opus_available());
    CHECK(hit && !strstr(hit + 1, warning));
#endif
}

static uint64_t thread_id_worker(rl_ctx *c, uint8_t *mem)
{
    CALL_SLOT(SLOT_MISSING, CODE + 0x108, CODE + 0x100);
    const uint64_t id = c->r[RL_X64_RAX];
    CALL_SLOT(SLOT_MISSING, CODE + 0x110, CODE + 0x108);
    if (c->r[RL_X64_RAX] != id)
        return rl_guest_fatal(c, "test", "worker thread ID changed");
    return pop64(c, mem);
}

static uint64_t thread_id_program(rl_ctx *c, uint8_t *mem)
{
    CALL_SLOT(SLOT_MISSING, CODE + 8, CODE);
    const uint64_t main_id = c->r[RL_X64_RAX];
    uint64_t ids[2];
    for (unsigned i = 0; i < 2; i++) {
        c->r[RL_X64_RDI] = DATA + 0x880;
        c->r[RL_X64_RSI] = 0;
        c->r[RL_X64_RDX] = CODE + 0x100;
        c->r[RL_X64_RCX] = 0;
        c->r[RL_X64_R8] = 0;
        CALL_SLOT(SLOT_WRITE, CODE + 16, CODE + 8);
        if (c->r[RL_X64_RAX])
            return rl_guest_fatal(c, "test", "could not start ID probe thread");
        c->r[RL_X64_RDI] = rl_ld64(mem, DATA + 0x880);
        c->r[RL_X64_RSI] = DATA + 0x888;
        CALL_SLOT(SLOT_ERROR, CODE + 24, CODE + 16);
        if (c->r[RL_X64_RAX])
            return rl_guest_fatal(c, "test", "could not join ID probe thread");
        ids[i] = rl_ld64(mem, DATA + 0x888);
    }
    CALL_SLOT(SLOT_MISSING, CODE + 32, CODE + 24);
    const bool ok = main_id && main_id <= INT32_MAX && c->r[RL_X64_RAX] == main_id &&
        ids[0] && ids[0] <= INT32_MAX && ids[1] && ids[1] <= INT32_MAX &&
        ids[0] != main_id && ids[1] != main_id && ids[0] != ids[1];
    c->r[RL_X64_RDI] = ok ? 43 : 44;
    CALL_SLOT(SLOT_EXIT, CODE + 40, CODE + 32);
    return rl_guest_fatal(c, "test", "_exit returned");
}

TEST(orbis_ps5_thread_id_reports_stable_distinct_guest_ids)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import imports[] = {
        { SLOT_MISSING, UINT64_C(0x108ff9fe396ad9d1), "libkernel", "libkernel" },
        { SLOT_WRITE, table_nid("scePthreadCreate"), "libkernel", "libkernel" },
        { SLOT_ERROR, table_nid("scePthreadJoin"), "libkernel", "libkernel" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
    const rl_fn_entry entries[] = { { CODE, 0x30, 0, thread_id_program }, { CODE + 0x100, 0x18, 0, thread_id_worker } };
    g_unit.fns = entries;
    g_unit.fn_count = sizeof entries / sizeof entries[0];
    p.gfx10 = true;
    run_args a = { &p, NULL };
    char out[4096];
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 43);
}

static bool raw_identity_read(rl_ctx *c, uint8_t *mem, uint64_t out)
{
    const uint32_t nr[] = { 20, 39, 24, 47 };
    for (unsigned i = 0; i < sizeof nr / sizeof nr[0]; ++i) {
        c->r[RL_X64_RAX] = nr[i];
        c->cf = 1;
        if (rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL) != RL_OK || c->cf)
            return false;
        rl_st64(mem, out + i * 8, c->r[RL_X64_RAX]);
    }
    return true;
}

static const char raw_identity_name[] = "running guest named";

static bool raw_identity_set_name(rl_ctx *c, uint8_t *mem, uint64_t id, uint64_t name, int error)
{
    c->r[RL_X64_RAX] = 464;
    c->r[RL_X64_RDI] = id;
    c->r[RL_X64_RSI] = name;
    c->cf = !error;
    return rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL) == RL_OK && c->cf == !!error &&
           c->r[RL_X64_RAX] == (uint64_t)error;
}

static bool raw_peer_wake(rl_ctx *c, uint8_t *mem, uint64_t id, int error)
{
    c->r[RL_X64_RAX] = 443;
    c->r[RL_X64_RDI] = id;
    c->cf = !error;
    return rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL) == RL_OK && c->cf == !!error &&
           c->r[RL_X64_RAX] == (uint64_t)error;
}

static bool raw_suspend_at(rl_ctx *c, uint8_t *mem, uint64_t args, int error)
{
    c->r[RL_X64_RAX] = 442;
    c->r[RL_X64_RDI] = args;
    c->cf = !error;
    return rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL) == RL_OK && c->cf == !!error &&
           c->r[RL_X64_RAX] == (uint64_t)error;
}

#ifdef __linux__
static bool raw_peer_is_parked(uint8_t *mem)
{
    const uint64_t limit = rl_clock_ns() + UINT64_C(1500000000);
    do {
        const uint64_t tid = __atomic_load_n((uint64_t *)(mem + DATA + 0xa00), __ATOMIC_ACQUIRE);
        if (tid) {
            char path[96], wait[64];
            snprintf(path, sizeof path, "/proc/self/task/%" PRIu64 "/wchan", tid);
            FILE *f = fopen(path, "r");
            if (!f)
                return false;
            const bool parked = fgets(wait, sizeof wait, f) && strstr(wait, "futex");
            fclose(f);
            if (parked)
                return true;
        }
        sched_yield();
    } while (rl_clock_ns() < limit);
    return false;
}
#endif

static uint64_t raw_thread_worker(rl_ctx *c, uint8_t *mem)
{
    if (c->r[RL_X64_RDI] != 0x12345678 || c->r[RL_X64_RSP] != DATA + 0x3fe8 || c->fs_base != DATA + 0x1000)
        return rl_guest_fatal(c, "test", "wrong thread argument, stack or FS base");
    if (rl_ld64(mem, DATA + 0x938)) {
        c->r[RL_X64_RAX] = 454;
        c->r[RL_X64_RDI] = DATA + 0x940;
        c->r[RL_X64_RSI] = 2;
        c->r[RL_X64_RDX] = 0;
        c->r[RL_X64_R8] = DATA + 0x920;
        if (rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL) != RL_OK || c->cf)
            return rl_guest_fatal(c, "test", "raw child did not receive release word");
    }
    if (rl_ld64(mem, DATA + 0x938) == 3) {
        const rl_orbis_thread *self = rl_orbis_self();
        if (!raw_identity_read(c, mem, DATA + 0x980) || !self ||
            rl_orbis_thread_getname(self->tp, DATA + 0x9c0) ||
            memcmp(mem + DATA + 0x9c0, raw_identity_name, sizeof raw_identity_name))
            return rl_guest_fatal(c, "test", "raw guest thread name or identity did not publish");
        if (!raw_identity_set_name(c, mem, self->guest_tid, 0, 0) ||
            rl_orbis_thread_getname(self->tp, DATA + 0x9c0) || mem[DATA + 0x9c0])
            return rl_guest_fatal(c, "test", "raw guest thread name did not clear");
    }
    if (rl_ld64(mem, DATA + 0x938) == 4 &&
        (!raw_suspend_at(c, mem, DATA + 0xa08, 0) ||
         !raw_suspend_at(c, mem, DATA + 0xa08, RL_ORBIS_ETIMEDOUT)))
        return rl_guest_fatal(c, "test", "peer wake token was lost or did not coalesce");
#ifdef __linux__
    if (rl_ld64(mem, DATA + 0x938) == 5) {
        __atomic_store_n((uint64_t *)(mem + DATA + 0xa00), (uint64_t)syscall(SYS_gettid), __ATOMIC_RELEASE);
        if (!raw_suspend_at(c, mem, 0, 0))
            return rl_guest_fatal(c, "test", "parked guest was not woken by its peer");
    }
#endif
    c->r[RL_X64_RAX] = 432;
    c->r[RL_X64_RDI] = DATA + 0x910;
    if (rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL) != RL_OK || c->cf)
        return rl_guest_fatal(c, "test", "raw child could not get its ID");
    c->r[RL_X64_RAX] = 431;
    c->r[RL_X64_RDI] = rl_ld64(mem, DATA + 0x930) ? CODE : DATA + 0x918;
    return rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL);
}

static uint64_t raw_thread_program(rl_ctx *c, uint8_t *mem)
{
    const uint64_t param[13] = { CODE + 0x100, 0x12345678, DATA + 0x2000, 0x1fff, DATA + 0x1000, 0x1000,
                                 DATA + 0x900, DATA + 0x908 };
    if (!rl_orbis_write(DATA + 0x800, param, sizeof param))
        return rl_guest_fatal(c, "test", "thread parameters not mapped");
    c->r[RL_X64_RAX] = 455;
    c->r[RL_X64_RDI] = DATA + 0x800;
    c->r[RL_X64_RSI] = sizeof param + 1;
    if (rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL) != RL_OK || !c->cf || c->r[RL_X64_RAX] != RL_ORBIS_EINVAL)
        return rl_guest_fatal(c, "test", "bad thread record size accepted");
    rl_st64(mem, DATA + 0x920, 2);
    const uint64_t mode = rl_ld64(mem, DATA + 0x938);
    c->r[RL_X64_RAX] = 455;
    c->r[RL_X64_RSI] = sizeof param;
    if (rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL) != RL_OK || c->cf || c->r[RL_X64_RAX])
        return rl_guest_fatal(c, "test", "thr_new failed");
    const uint64_t id = rl_ld64(mem, DATA + 0x908);
    if (mode == 3) {
        const char long_name[] = "12345678901234567890";
        if (!raw_identity_read(c, mem, DATA + 0x960) ||
            !rl_orbis_write(DATA + 0x9a0, raw_identity_name, sizeof raw_identity_name) ||
            !rl_orbis_write(DATA + 0x9e0, long_name, sizeof long_name) ||
            !raw_identity_set_name(c, mem, id, DATA + 0x9a0, 0) ||
            !raw_identity_set_name(c, mem, id, DATA + 0x9e0, RL_ORBIS_ENAMETOOLONG) ||
            !raw_identity_set_name(c, mem, UINT32_MAX, UINT64_MAX, RL_ORBIS_EFAULT))
            return rl_guest_fatal(c, "test", "raw guest thread rename setup failed");
    }
    if (mode == 1) {
        c->r[RL_X64_RAX] = 433;
        c->r[RL_X64_RDI] = id;
        c->r[RL_X64_RSI] = 0;
        if (rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL) != RL_OK || c->cf || c->r[RL_X64_RAX])
            return rl_guest_fatal(c, "test", "published raw child ID is not live");
    }
    if (mode == 4 && (!raw_peer_wake(c, mem, id, 0) || !raw_peer_wake(c, mem, id, 0)))
        return rl_guest_fatal(c, "test", "could not prewake the live peer twice");
    if (mode) {
        __atomic_store_n((uint64_t *)(mem + DATA + 0x940), 1, __ATOMIC_RELEASE);
        c->r[RL_X64_RAX] = 454;
        c->r[RL_X64_RDI] = DATA + 0x940;
        c->r[RL_X64_RSI] = 3;
        c->r[RL_X64_RDX] = 1;
        if (rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL) != RL_OK || c->cf)
            return rl_guest_fatal(c, "test", "could not wake raw child");
    }
#ifdef __linux__
    if (mode == 5 && (!raw_peer_is_parked(mem) || !raw_peer_wake(c, mem, id, 0)))
        return rl_guest_fatal(c, "test", "could not observe and wake the parked peer");
#endif
    c->r[RL_X64_RAX] = 454;
    c->r[RL_X64_RDI] = DATA + 0x918;
    c->r[RL_X64_RSI] = 2;
    c->r[RL_X64_RDX] = 0;
    c->r[RL_X64_R8] = DATA + 0x920;
    if (rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL) != RL_OK || c->cf)
        return rl_guest_fatal(c, "test", "child exit did not wake the parent");
    if (mode == 2) {
        c->r[RL_X64_RAX] = 433;
        c->r[RL_X64_RDI] = id;
        c->r[RL_X64_RSI] = 0;
        if (rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL) != RL_OK || !c->cf || c->r[RL_X64_RAX] != RL_ORBIS_ESRCH)
            return rl_guest_fatal(c, "test", "raw child remains live after exit word");
    }
    if (mode == 3 && (rl_ld64(mem, DATA + 0x960) != 1 || rl_ld64(mem, DATA + 0x968) != 0 ||
                      rl_ld64(mem, DATA + 0x970) != 1000 || rl_ld64(mem, DATA + 0x978) != 1000 ||
                      memcmp(mem + DATA + 0x960, mem + DATA + 0x980, 32) ||
                      !raw_identity_set_name(c, mem, id, 0, RL_ORBIS_ESRCH)))
        return rl_guest_fatal(c, "test", "raw guest process identity or exited thread result changed");
    if (mode >= 4 && !raw_peer_wake(c, mem, id, RL_ORBIS_ESRCH))
        return rl_guest_fatal(c, "test", "thr_wake did not reject an exited peer");
    bool ok = id && id == rl_ld64(mem, DATA + 0x900) && id == rl_ld64(mem, DATA + 0x910) &&
              rl_ld64(mem, DATA + 0x918) == 1;
    c->r[RL_X64_RAX] = 1;
    c->r[RL_X64_RDI] = ok ? 43 : 44;
    return rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL);
}

static void raw_thread_contract(bool ps5, bool read_only, unsigned mode)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    g_data[0x930] = read_only;
    g_data[0x938] = mode;
    rl_orbis_program p = make_program(segs, NULL, 0, NULL, 0);
    const rl_fn_entry entries[] = { { CODE, 0x30, 0, raw_thread_program }, { CODE + 0x100, 0x18, 0, raw_thread_worker } };
    g_unit.fns = entries;
    g_unit.fn_count = sizeof entries / sizeof entries[0];
    p.gfx10 = ps5;
    run_args a = { &p, NULL };
    char out[4096];
    int status = in_child(run_it, &a, out, sizeof out);
    if (read_only) {
        CHECK_EQ(status, 70);
        CHECK(strstr(out, "thr_exit: expected an aligned writable state word") != NULL);
    } else {
        if (status != 43)
            fprintf(stderr, "%s", out);
        CHECK_EQ(status, 43);
    }
}

TEST(orbis_ps4_raw_thread_start_and_exit) { raw_thread_contract(false, false, 0); }
TEST(orbis_ps5_raw_thread_start_and_exit) { raw_thread_contract(true, false, 0); }
TEST(orbis_ps4_raw_thread_rejects_read_only_exit_state) { raw_thread_contract(false, true, 0); }
TEST(orbis_ps5_raw_thread_rejects_read_only_exit_state) { raw_thread_contract(true, true, 0); }
TEST(orbis_ps4_raw_thread_signal_liveness_created) { raw_thread_contract(false, false, 1); }
TEST(orbis_ps5_raw_thread_signal_liveness_created) { raw_thread_contract(true, false, 1); }
TEST(orbis_ps4_raw_thread_signal_liveness_exited) { raw_thread_contract(false, false, 2); }
TEST(orbis_ps5_raw_thread_signal_liveness_exited) { raw_thread_contract(true, false, 2); }
TEST(orbis_ps4_raw_thread_identity_program) { raw_thread_contract(false, false, 3); }
TEST(orbis_ps5_raw_thread_identity_program) { raw_thread_contract(true, false, 3); }
TEST(orbis_ps4_peer_wake_program_prewake) { raw_thread_contract(false, false, 4); }
TEST(orbis_ps5_peer_wake_program_prewake) { raw_thread_contract(true, false, 4); }
#ifdef __linux__
TEST(orbis_ps4_peer_wake_program_parked) { raw_thread_contract(false, false, 5); }
TEST(orbis_ps5_peer_wake_program_parked) { raw_thread_contract(true, false, 5); }
#endif

TEST(orbis_ps5_thread_stack_guard_stops_with_the_detected_failure)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import imports[] = { { SLOT_MISSING, UINT64_C(0x3aede22f569bbe78), "libkernel", "libkernel" } };
    rl_orbis_program p = make_program(segs, imports, 1, NULL, 0);
    p.gfx10 = true;
    p.entry = CODE + 0x100;
    run_args a = { &p, NULL };
    char out[4096];
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 70);
    CHECK(strstr(out, "__stack_chk_fail: guest stack protector detected a smashed stack") != NULL);
}

TEST(orbis_sce_pthread_exit_delivers_worker_result_without_returning)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import imports[] = {
        { SLOT_MISSING, UINT64_C(0xde483bad3d0d408b), "libkernel", "libkernel" },
        { SLOT_WRITE, table_nid("scePthreadCreate"), "libkernel", "libkernel" },
        { SLOT_ERROR, table_nid("scePthreadJoin"), "libkernel", "libkernel" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, 4, NULL, 0);
    p.gfx10 = true;
    p.entry = CODE + 0x240;
    run_args a = { &p, NULL };
    char out[2048];
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 23);
    p.entry = CODE + 0x280;
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 70);
    CHECK(strstr(out, "scePthreadExit: main-thread exit") != NULL);
}

TEST(orbis_ps5_registers_and_clears_a_checked_thread_destructor)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_image_segment range = { CODE, 0x1000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC };
    const rl_orbis_image image = { .base = CODE, .segments = &range, .segment_count = 1 };
    const rl_orbis_import imports[] = {
        { DTOR_SLOT, UINT64_C(0xacd856cfe96f38c5), "libkernel", "libkernel" },
        { SLOT_MISSING, UINT64_C(0xde483bad3d0d408b), "libkernel", "libkernel" },
        { SLOT_WRITE, table_nid("scePthreadCreate"), "libkernel", "libkernel" },
        { SLOT_ERROR, table_nid("scePthreadJoin"), "libkernel", "libkernel" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
    p.gfx10 = true;
    p.entry = DTOR_ENTRY;
    p.images = &image;
    p.image_count = 1;
    run_args a = { &p, NULL };
    for (unsigned mode = 0; mode < 6; ++mode) {
        rl_st64(g_data, DTOR_MODE - DATA, mode);
        char out[4096];
        const int status = in_child(run_it, &a, out, sizeof out);
        const bool rejected = mode == 2 || mode == 3;
        if (!rejected && status != 23)
            fputs(out, stderr);
        CHECK_EQ(status, rejected ? 70 : 23);
        CHECK(strstr(out, "_sceKernelSetThreadDtors: callback not run on worker exit") == NULL);
        CHECK((strstr(out, "_sceKernelSetThreadDtors: callback not run on process exit") != NULL) == (!rejected && mode != 1));
        if (rejected)
            CHECK(strstr(out, "_sceKernelSetThreadDtors: callback is not executable lifted image code") != NULL);
    }
}

TEST(orbis_ps5_heap_trace_writes_only_its_two_output_pointers)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import imports[] = {
        { SLOT_MISSING, UINT64_C(0x356b53375d1c2731), "libSceLibcInternalExt", "libSceLibcInternal" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, 2, NULL, 0);
    p.gfx10 = true;
    p.entry = TRACE_ENTRY;
    run_args a = { &p, NULL };
    rl_st64(g_data, DTOR_MODE - DATA, TRACE_INFO);
    rl_st64(g_data, TRACE_INFO - DATA, 32);
    rl_st64(g_data, TRACE_INFO + 8 - DATA, 0x1234);
    rl_st64(g_data, TRACE_INFO + 16 - DATA, UINT64_MAX);
    rl_st64(g_data, TRACE_INFO + 24 - DATA, UINT64_MAX);
    rl_st64(g_data, TRACE_INFO + 32 - DATA, 0x5678);
    char out[4096];
    int status = in_child(run_it, &a, out, sizeof out);
    if (status != 23)
        fputs(out, stderr);
    CHECK_EQ(status, 23);
    rl_st64(g_data, TRACE_INFO - DATA, 31);
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 70);
    CHECK(strstr(out, "sceLibcHeapGetTraceInfo: expected a 32-byte trace record") != NULL);
    rl_st64(g_data, DTOR_MODE - DATA, CODE);
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 70);
    CHECK(strstr(out, "sceLibcHeapGetTraceInfo: trace record is not readable and writable") != NULL);
}

TEST(orbis_tls_lookup_uses_the_thread_pointer_and_zero_fills_tbss)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_import imports[] = {
        { SLOT_MISSING, 0xbcd7b5c387622c2bull, "libkernel", "libkernel" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, 2, NULL, 0);
    p.entry = CODE + 0x900;
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbisXXXXXX"));
    run_args a = { &p, dir.path };
    char out[4096];
    for (unsigned profile = 0; profile < 2; profile++) {
        p.gfx10 = profile != 0;
        int rc = in_child(run_it, &a, out, sizeof out);
        if (rc != 43)
            fputs(out, stderr);
        CHECK_EQ(rc, 43);
    }
    const char *const reasons[] = { "unknown module 99", "offset 16 outside module 1 TLS size 16", "unreadable index", "unreadable index" };
    for (size_t i = 0; i < sizeof reasons / sizeof reasons[0]; i++) {
        g_data[0xa20] = (uint8_t)(i + 1);
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 70);
        CHECK(strstr(out, "orbis-tls") != NULL);
        CHECK(strstr(out, reasons[i]) != NULL);
    }
    g_data[0xa20] = 0;
    imports[0].library = "libSceFake";
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 70);
    CHECK(strstr(out, "orbis-nid") != NULL);
}

TEST(orbis_later_thread_blocks_reinitialize_all_static_tls_templates)
{
    uint64_t page = DATA + 3 * RL_ORBIS_PAGE;
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(page, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    uint8_t image[] = { 21, 43 };
    CHECK(rl_orbis_write(page, image, sizeof image));
    const rl_orbis_tls_template templates[] = {
        { page, 1, 16, 16 },
        { 0, 0, 0, 0 },
        { page + 1, 1, 32, 64 },
    };
    const rl_orbis_program p = { .tls_templates = templates, .tls_count = 3, .tls_extent = 64, .tls_max_align = 32 };
    CHECK(rl_orbis_configure_tls(&p));
    rl_ctx c1 = {0}, c2 = {0};
    rl_orbis_thread t1 = { .ctx = &c1 }, t2 = { .ctx = &c2 };
    CHECK(rl_orbis_thread_block(&t1));
    uint8_t *mem = rl_orbis_mem();
    CHECK_EQ(rl_ld8(mem, c1.fs_base - 16), 21);
    CHECK_EQ(rl_ld8(mem, c1.fs_base - 64), 43);
    rl_st8(mem, c1.fs_base - 64, 92);
    CHECK(rl_orbis_thread_block(&t2));
    CHECK(c1.fs_base != c2.fs_base);
    CHECK_EQ(c2.fs_base & 31, 0);
    CHECK_EQ(rl_ld8(mem, c2.fs_base - 16), 21);
    CHECK_EQ(rl_ld8(mem, c2.fs_base - 64), 43);
    CHECK_EQ(rl_ld8(mem, c2.fs_base - 63), 0);
    CHECK_EQ(rl_ld8(mem, c1.fs_base - 64), 92);
    uint64_t dtv = rl_ld64(mem, c2.fs_base + 8);
    CHECK_EQ(rl_ld64(mem, dtv), 1);
    CHECK_EQ(rl_ld64(mem, dtv + 8), 3);
    CHECK_EQ(rl_ld64(mem, dtv + 16), c2.fs_base - 16);
    CHECK_EQ(rl_ld64(mem, dtv + 24), 0);
    CHECK_EQ(rl_ld64(mem, dtv + 32), c2.fs_base - 64);
    rl_orbis_release(t1.block, t1.block_len);
    rl_orbis_release(t2.block, t2.block_len);
    rl_orbis_release(page, RL_ORBIS_PAGE);
    rl_orbis_set_tls_template(0, 0, 0, 0);
}

TEST(orbis_pad_speaker_mix_level_stops_by_name)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_import imports[] = { { SLOT_MISSING, UINT64_C(0xc15c0f539d294b57), "libSceAudioOut", "libSceAudioOut" } };
    rl_orbis_program p = make_program(segs, imports, 1, NULL, 0);
    p.gfx10 = true;
    p.entry = CODE + 0x100;
    run_args a = { &p, NULL };
    char out[4096];
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 70);
    CHECK(strstr(out, "sceAudioOutSetMixLevelPadSpk: volume ABI is not implemented") != NULL);
}

TEST(orbis_ps5_coredump_registration_is_exact_and_validates_guest_code)
{
    static const struct { const char *library; bool ps5; uint64_t handler, stack; int status; } cases[] = {
        { "libSceCoredump", true, CODE + 0x300, 0x10000, 61 },
        { "libSceCoredump", true, CODE + 0x300, 0x4000, 61 },
        { "libSceCoredump", true, CODE + 0x300, 0x3fff, 70 },
        { "libSceCoredump", true, CODE + 0x300, 0x20000000, 70 },
        { "libSceCoredump", true, 0, 0x4000, 70 },
        { "libSceCoredump", true, DATA, 0x4000, 70 },
        { "libSceFake", true, CODE + 0x300, 0x4000, 70 },
        { "libSceCoredump", false, CODE + 0x300, 0x4000, 70 },
    };
    const rl_orbis_image_segment image_segments[] = { { CODE, 0x1000, RL_ORBIS_PROT_EXEC } };
    const rl_orbis_image images[] = { { .base = CODE, .segments = image_segments, .segment_count = 1 } };
    rl_orbis_segment segs[2];
    fill_segments(segs);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const rl_orbis_import imports[] = {
            { SLOT_MISSING, UINT64_C(0xf332d27c47d6e405), cases[i].library, "libkernel" },
            { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
        };
        rl_st64(g_data, 0x998, cases[i].handler);
        rl_st64(g_data, 0x9a0, cases[i].stack);
        rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
        p.entry = CODE + 0x9c0;
        p.gfx10 = cases[i].ps5;
        p.images = images;
        p.image_count = 1;
        run_args a = { &p, NULL };
        char out[4096];
        int rc = in_child(run_it, &a, out, sizeof out);
        if (rc != cases[i].status)
            fputs(out, stderr);
        CHECK_EQ(rc, cases[i].status);
        if (cases[i].status == 70 && cases[i].ps5 && i < 6)
            CHECK(strstr(out, "sceCoredumpRegisterCoredumpHandler: unsupported registration") != NULL);
    }
    rl_st64(g_data, 0x998, 0);
    rl_st64(g_data, 0x9a0, 0);
}

TEST(orbis_ps5_posix_gettimeofday_shares_only_the_kernel_binding)
{
    static const struct { const char *library; bool ps5; int status; } cases[] = {
        { "libkernel", true, 46 }, { "libScePosix", true, 46 },
        { "libSceFake", true, 70 }, { "libScePosix", false, 70 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        rl_orbis_segment segs[2];
        fill_segments(segs);
        const rl_orbis_import imports[] = {
            { SLOT_MISSING, UINT64_C(0x9fcf2fc770b99d6f), cases[i].library, "libkernel" },
            { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
        };
        rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
        p.entry = CODE + 0x2e0;
        p.gfx10 = cases[i].ps5;
        run_args a = { &p, NULL };
        char out[4096];
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), cases[i].status);
    }
}

TEST(orbis_ps5_posix_scheduler_binds_only_the_two_verified_libraries)
{
    const uint64_t nids[] = { UINT64_C(0x148b37fd4413f6c8), UINT64_C(0x5ecf617620fbb000) };
    static const struct { const char *library; bool ps5; int status; } cases[] = {
        { "libScePosix", true, 92 }, { "libkernel", true, 92 },
        { "libSceFake", true, 70 }, { "libScePosix", false, 70 },
    };
    for (size_t n = 0; n < sizeof nids / sizeof nids[0]; n++) {
        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            rl_orbis_segment segs[2];
            fill_segments(segs);
            const rl_orbis_import imports[] = {
                { SLOT_MISSING, nids[n], cases[i].library, "libkernel" },
                { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
            };
            rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
            p.entry = CODE + 0x2e0;
            p.gfx10 = cases[i].ps5;
            run_args a = { &p, NULL };
            char out[4096];
            CHECK_EQ(in_child(run_it, &a, out, sizeof out), cases[i].status);
        }
    }
}
TEST(orbis_ps5_stat_binds_only_the_two_verified_libraries)
{
    static const struct { const char *library; bool ps5; int status; } cases[] = {
        { "libScePosix", true, 92 }, { "libkernel", true, 92 },
        { "libSceFake", true, 70 }, { "libScePosix", false, 70 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        rl_orbis_segment segs[2];
        fill_segments(segs);
        const rl_orbis_import imports[] = {
            { SLOT_MISSING, UINT64_C(0x13a6a8df8c0fc3e5), cases[i].library, "libkernel" },
            { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
        };
        rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
        p.entry = CODE + 0x2e0;
        p.gfx10 = cases[i].ps5;
        run_args a = { &p, NULL };
        char out[4096];
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), cases[i].status);
    }
}

TEST(orbis_an_unimplemented_nid_stops_naming_it_its_library_and_module)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    uint64_t nid = 0x1122334455667788ull;
    rl_orbis_import imports[] = { { SLOT_MISSING, nid, "libSceFake", "libSceFakeModule" } };
    rl_orbis_program p = make_program(segs, imports, 1, NULL, 0);
    p.entry = CODE + 0x100;
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbisXXXXXX"));
    run_args a = { &p, dir.path };
    char out[4096], text[12];
    rl_orbis_nid_text(nid, text);
    int st = in_child(run_it, &a, out, sizeof out);
    CHECK(st != 0 && st < 1000);
    CHECK(strstr(out, "orbis-nid") != NULL);
    CHECK(strstr(out, text) != NULL);
    CHECK(strstr(out, "libSceFake") != NULL);
    CHECK(strstr(out, "libSceFakeModule") != NULL);
    CHECK(strstr(out, "not implemented") != NULL);
}

TEST(orbis_registered_video_status_stops_with_local_argument_detail)
{
    check_video_scanout(NULL, false, 0, false, false, 6);
}

static void check_fusion(bool size)
{
    for (unsigned mode = 0; mode < 14; ++mode) {
        rl_orbis_segment segs[2];
        fill_segments(segs);
        g_data[0x48] = mode;
        g_data[0x49] = size;
        uint64_t nid = size ? UINT64_C(0x76894e9961fe86e4) : UINT64_C(0x7dde41a79b464e0a);
        rl_orbis_import imports[] = { { SLOT_MISSING, nid, "libSceAgc", "libSceAgc" },
                                      { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" } };
        rl_orbis_program p = make_program(segs, imports, 2, NULL, 0);
        p.gfx10 = true;
        p.entry = CODE + 0x160;
        T_SCOPED_DIR(dir);
        CHECK(t_scoped_dir_make(&dir, "fusion-XXXXXX"));
        run_args args = { &p, dir.path };
        char text[16384];
        int rc = in_child(run_it, &args, text, sizeof text);
        if (mode < 4 && (size || mode != 1)) {
            CHECK_EQ(rc, 29);
        } else {
            CHECK_EQ(rc, 70);
            CHECK(strstr(text, size ? "sceAgcGetFusedShaderSize_0080" : "sceAgcFuseShaderHalves_0200") != NULL);
            CHECK(strstr(text, "fusion counts: headers=") != NULL);
            CHECK(strstr(text, "argument rdi=") == NULL);
            if (mode == 5)
                CHECK(strstr(text, "sh=5,9") != NULL);
        }
    }
}

TEST(orbis_measured_fusion_size) { check_fusion(true); }
TEST(orbis_measured_shader_fusion) { check_fusion(false); }

TEST(orbis_interpolant_stop_reports_only_bounded_semantic_counts_privately)
{
    const char *details[] = {
        "interpolants: out=0 in=0 matched=0 ordered=0 flat=0",
        "interpolants: out=2 in=2 matched=2 ordered=0 flat=1 control=1 vertex=2 primitive=0 barycentric=1",
        "unverified pixel input table",
        "unverified vertex header",
    };
    for (unsigned mode = 0; mode < 4; ++mode) {
        rl_orbis_segment segs[2];
        fill_segments(segs);
        g_data[0x48] = mode;
        rl_orbis_import imports[] = { { SLOT_MISSING, UINT64_C(0x75b3a559da696f8a), "libSceAgc", "libSceAgc" } };
        rl_orbis_program p = make_program(segs, imports, 1, NULL, 0);
        p.gfx10 = true;
        p.entry = CODE + 0x140;
        T_SCOPED_DIR(dir);
        CHECK(t_scoped_dir_make(&dir, "interpolants-XXXXXX"));
        run_args a = { &p, dir.path };
        char out[16384], text[16384];
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 70);
        private_gpu_report(dir.path, text, sizeof text);
        CHECK(strstr(text, "sceAgcCreateInterpolantMapping_10000") != NULL);
        CHECK(strstr(text, details[mode]) != NULL);
        CHECK(strstr(out, "interpolants:") == NULL);
        CHECK(strstr(text, "1200400011000000") == NULL);
        CHECK(strstr(text, "argument r9=") != NULL);
    }
}

static uint64_t ajm_refusal_entry(rl_ctx *c, uint8_t *mem)
{
    const uint64_t data = DATA + 0x400, sp = data + 256;
    const uint64_t stack[] = { CODE + 4, data, UINT64_MAX };
    c->pc = rl_orbis_ld64(SLOT_WRITE);
    rl_fn call = rl_orbis_miss(c, c->pc);
    if (!call || !rl_orbis_write(sp, stack, sizeof stack))
        return 94;
    c->r[RL_X64_RSP] = sp;
    c->r[RL_X64_RDI] = data;
    c->r[RL_X64_RSI] = 2;
    c->r[RL_X64_RDX] = data;
    c->r[RL_X64_RCX] = 1;
    c->r[RL_X64_R8] = data;
    c->r[RL_X64_R9] = 2;
    return call(c, mem);
}

static int ajm_refusal_child(void *arg)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import import = { SLOT_WRITE, *(uint64_t *)arg, "libSceAjm", "libSceAjm" };
    rl_orbis_program program = make_program(segs, &import, 1, NULL, 0);
    const rl_fn_entry entry = { CODE, 8, 0, ajm_refusal_entry };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    program.gfx10 = true;
    return rl_orbis_run(&program);
}

TEST(orbis_ps5_ajm_refusals_describe_all_arguments_without_dumping_data)
{
    static const struct { uint64_t nid; const char *expected; } cases[] = {
        { UINT64_C(0x326a45d57b10887c), "sceAjmBatchInitialize: buffer=mapped capacity=two info=mapped" },
        { UINT64_C(0xb89de6f0836e8a48), "sceAjmBatchJobClearContext: info=mapped instance=present result=mapped" },
        { UINT64_C(0xdfd5b1851fde3dec), "sceAjmBatchJobDecode: info=mapped instance=present input=mapped output=mapped units=bytes in=one out=two result=mapped" },
        { UINT64_C(0x489de2d035cff2f8), "sceAjmBatchJobDecodeSplit: info=mapped instance=present input=mapped output=mapped units=buffers in=one out=two result=mapped" },
        { UINT64_C(0x7b33363a1371cdc9), "sceAjmBatchJobInitialize: info=mapped instance=present parameters=mapped size=one result=mapped" },
        { UINT64_C(0xe6d39f9da0a572a3), "sceAjmBatchStart: context=unknown info=unmapped priority=other error=unmapped batch=mapped" },
        { UINT64_C(0xfea2ec7c3032c086), "sceAjmBatchWait: context=unknown batch=present timeout=finite error=unmapped" },
        { UINT64_C(0x307babeaa0ac52eb), "sceAjmFinalize: context=unknown" },
        { UINT64_C(0x031a03ac8369e09f), "sceAjmInstanceCreate: codec=aac context=unknown registered=no low=zero format=s16 extra=yes upper=no output=unmapped" },
        { UINT64_C(0x45b2dbb8abfcce1a), "sceAjmInstanceDestroy: context=unknown instance=present" },
        { UINT64_C(0x5a2ec3b652d5f8a2), "sceAjmModuleUnregister: context=unknown codec=aac registered=no" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        char out[8192];
        uint64_t nid = cases[i].nid;
        CHECK_EQ(in_child(ajm_refusal_child, &nid, out, sizeof out), 70);
        CHECK(strstr(out, cases[i].expected));
        CHECK(!strstr(out, "ffffffffffffffff"));
    }
}

TEST(orbis_ps5_ajm_additional_jobs_stop_by_exact_import_name)
{
    static const struct { const char *nid, *name; } cases[] = {
        { "NVDXiUesSbA", "sceAjmBatchCancel" },
        { "7FZsbyVRM4U", "sceAjmBatchJobControl" },
        { "5LLWbpP5xi8", "sceAjmBatchJobDecodeSingle" },
        { "JkdNCocpu1M", "sceAjmBatchJobGetResampleInfo" },
        { "3cAg7xN995U", "sceAjmBatchJobGetStatistics" },
        { "jVCWcthifr8", "sceAjmBatchJobRun" },
        { "Z9NVCesiP0Q", "sceAjmBatchJobRunSplit" },
        { "SkEwpiu3tZg", "sceAjmBatchJobSetGaplessDecode" },
        { "81HsnXFbWS4", "sceAjmBatchJobSetResampleParameters" },
        { "5ldnD16rYZw", "sceAjmBatchJobSetResampleParametersEx" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        char out[8192], expected[128];
        uint64_t nid;
        CHECK(rl_orbis_nid_parse(cases[i].nid, &nid));
        const rl_orbis_hle *binding = rl_orbis_hle_find(nid);
        CHECK(binding != NULL);
        CHECK_EQ(binding->profiles, !strcmp(cases[i].name, "sceAjmBatchCancel") ? RL_ORBIS_HLE_BOTH : RL_ORBIS_HLE_PS5);
        CHECK(strcmp(binding->library, "libSceAjm") == 0);
        CHECK_EQ(in_child(ajm_refusal_child, &nid, out, sizeof out), 70);
        snprintf(expected, sizeof expected, "%s: PS5 AJM behavior unverified", cases[i].name);
        CHECK(strstr(out, expected) != NULL);
    }
    uint64_t nid;
    const char *raw[] = { "dmDybN--Fn8", "ElslOCpOIns", "fFFkk0xfGWs", "7jdAXK+2fMo", "stlghnic3Jc" };
    for (unsigned i = 0; i < sizeof raw / sizeof raw[0]; ++i) {
        CHECK(rl_orbis_nid_parse(raw[i], &nid));
        const rl_orbis_hle *binding = rl_orbis_hle_find(nid);
        CHECK(binding != NULL);
        CHECK_EQ(binding->profiles, RL_ORBIS_HLE_PS4);
        CHECK(strcmp(binding->library, "libSceAjm") == 0);
    }
}

enum { A_INIT, A_REGISTER, A_CREATE, A_CONTROL, A_RUN, A_START, A_WAIT, A_DESTROY, A_FINALIZE, A_UNREGISTER, A_COUNT };
enum { A_SLOT = DATA + 0x100, A_ID = DATA + 0x600, A_CONFIG = DATA + 0x640, A_ARENA = DATA + 0x700,
       A_TICKET = DATA + 0x800, A_ERROR = DATA + 0x840, A_RESULT = DATA + 0x900, A_INPUT = DATA + 0xa00,
       A_PCM = DATA + 0x1000, A_STACK = DATA + 0x3000 };
static unsigned ajm_trial;

static bool ajm_invoke(rl_ctx *c, uint8_t *mem, unsigned slot, uint64_t expected, const uint64_t a[10])
{
    const unsigned regs[] = { RL_X64_RDI, RL_X64_RSI, RL_X64_RDX, RL_X64_RCX, RL_X64_R8, RL_X64_R9 };
    for (unsigned i = 0; i < 6; ++i)
        c->r[regs[i]] = a[i];
    const uint64_t stack[] = { CODE + 4, a[6], a[7], a[8], a[9], UINT64_MAX };
    for (unsigned i = 0; i < 6; ++i)
        rl_st64(mem, A_STACK + 8 * i, stack[i]);
    c->r[RL_X64_RSP] = A_STACK;
    c->pc = rl_orbis_ld64(A_SLOT + 8 * slot);
    rl_fn fn = rl_orbis_miss(c, c->pc);
    if (!fn || fn(c, mem) != CODE + 4 || c->r[RL_X64_RSP] != A_STACK + 8 || c->r[RL_X64_RAX] != expected)
        return false;
    for (unsigned i = 0; i < 6; ++i)
        if (rl_orbis_ld64(A_STACK + 8 * i) != stack[i])
            return false;
    return true;
}

#define AJM_CALL(slot, expected, ...) ajm_invoke(c, mem, slot, expected, (const uint64_t[10]){ __VA_ARGS__ })

static bool ajm_collect(rl_ctx *c, uint8_t *mem, uint32_t ctx, unsigned bytes)
{
    if (!AJM_CALL(A_START, 0, ctx, A_ARENA, bytes, 40, A_ERROR, A_TICKET))
        return false;
    uint32_t ticket = rl_ld32(mem, A_TICKET);
    if (!ticket || !AJM_CALL(A_WAIT, 0x8093000f, ctx, ticket, 0, A_ERROR))
        return false;
    if (ajm_trial == 17 && (!AJM_CALL(A_REGISTER, 0x80930009, ctx, 1, 0) ||
                            !AJM_CALL(A_UNREGISTER, 0x8093000d, ctx, 1) ||
                            !AJM_CALL(A_WAIT, 0x8093000f, ctx, ticket, 0, A_ERROR) ||
                            rl_ld64(mem, A_RESULT) != UINT64_C(0x5151515151515151)))
        return false;
    return AJM_CALL(A_WAIT, 0, ctx, ticket, 250, A_ERROR) &&
           AJM_CALL(A_WAIT, 0x80930004, ctx, ticket, 0, A_ERROR);
}

#ifdef RL_HOST_ATRAC9
static bool ajm_decode_pair(rl_ctx *c, uint8_t *mem, uint32_t ctx, uint32_t instance)
{
    static const uint8_t stream[] = {
        0x35, 0x64, 0x0d, 0x00, 0x04, 0x00, 0x11, 0x00, 0x19, 0x10, 0x01, 0x11, 0xce, 0x73, 0x9c, 0xe7,
        0x39, 0xce, 0x73, 0x96, 0x18, 0x18, 0xc6, 0x31, 0x8c, 0x63, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22,
        0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa,
        0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0x00, 0x00,
        0xb5, 0x64, 0x0d, 0x00, 0x04, 0x00, 0x11, 0x00, 0x19, 0x10, 0x01, 0x11, 0xce, 0x73, 0x9c, 0xe7,
        0x39, 0xce, 0x73, 0x96, 0x18, 0x18, 0xc6, 0x31, 0x8c, 0x63, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22,
        0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa,
        0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0x00, 0x00,
        0xb5, 0x64, 0x0d, 0x00, 0x04, 0x00, 0x11, 0x00, 0x19, 0x10, 0x01, 0x11, 0xce, 0x73, 0x9c, 0xe7,
        0x39, 0xce, 0x73, 0x96, 0x18, 0x18, 0xc6, 0x31, 0x8c, 0x63, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22,
        0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa,
        0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0x00, 0x00,
        0xb5, 0x67, 0xe7, 0x00, 0x0a, 0x80, 0x11, 0x02, 0x95, 0x10, 0xca, 0x88, 0xf9, 0xf3, 0xe7, 0x6d,
        0xb5, 0x1d, 0x1a, 0x79, 0x91, 0xe2, 0xad, 0x56, 0xab, 0x55, 0xaa, 0xd5, 0x6a, 0xb5, 0x5a, 0x78,
        0x9d, 0x15, 0xaf, 0xd1, 0xd6, 0xf3, 0xbc, 0xef, 0x3b, 0xce, 0xf3, 0xbc, 0xef, 0x3b, 0xce, 0xf3,
        0xbc, 0xee, 0xa5, 0x0c, 0xeb, 0x3a, 0xce, 0xb3, 0xac, 0xeb, 0x3a, 0xce, 0xb3, 0xac, 0xeb, 0x3a,
        0x35, 0x66, 0x03, 0x04, 0x02, 0xa8, 0xc2, 0x65, 0xb9, 0x6e, 0x65, 0x56, 0x66, 0x79, 0x85, 0x7c,
        0x3d, 0x57, 0x41, 0xd0, 0xe4, 0xb9, 0x91, 0xd3, 0x37, 0x2f, 0x97, 0x47, 0xae, 0xd9, 0x5a, 0xac,
        0xac, 0xb8, 0xb8, 0x6e, 0x1b, 0x1e, 0x2f, 0x97, 0x07, 0xaa, 0x6a, 0x6a, 0xea, 0x26, 0x2e, 0x2e,
        0x3e, 0x7c, 0xc6, 0xff, 0xf8, 0xd4, 0xf9, 0xfb, 0x8b, 0x8b, 0xab, 0x98, 0x92, 0x6a, 0x7c, 0x78,
        0xb5, 0x67, 0xf3, 0x02, 0x03, 0xd1, 0x70, 0x67, 0x96, 0xe6, 0x55, 0x66, 0x6e, 0xbd, 0x7d, 0xed,
        0x3d, 0x7a, 0xf9, 0x4b, 0x72, 0x08, 0x29, 0x8a, 0xa5, 0x90, 0x49, 0x57, 0x8a, 0xa5, 0x90, 0x49,
        0x57, 0x8a, 0xa5, 0x90, 0x49, 0x57, 0x8a, 0x53, 0xc2, 0xb3, 0xcc, 0xef, 0x0a, 0x78, 0x56, 0x79,
        0x9d, 0xe1, 0x4f, 0x0a, 0xcf, 0x33, 0xbc, 0x29, 0xa9, 0x67, 0x86, 0xc4, 0x9a, 0x96, 0x17, 0x9f,
        0xb5, 0x64, 0x0d, 0x00, 0x04, 0x00, 0x11, 0x00, 0x19, 0x10, 0x01, 0x11, 0xce, 0x73, 0x9c, 0xe7,
        0x39, 0xce, 0x73, 0x96, 0x18, 0x18, 0xc6, 0x31, 0x8c, 0x63, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22,
        0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa,
        0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0x00, 0x00,
        0xb5, 0x64, 0x0d, 0x00, 0x04, 0x00, 0x11, 0x00, 0x19, 0x10, 0x01, 0x11, 0xce, 0x73, 0x9c, 0xe7,
        0x39, 0xce, 0x73, 0x96, 0x18, 0x18, 0xc6, 0x31, 0x8c, 0x63, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22,
        0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa,
        0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0x00, 0x00,
    };
    int16_t expected[2048];
    rl_atrac9 *ref = rl_atrac9_open((const uint8_t[]){0xfe, 0x70, 7, 0xf0}, 4);
    bool decoded = ref && rl_atrac9_decode(ref, stream, 256, expected, 1024) == 1024 &&
                   rl_atrac9_decode(ref, stream + 256, 256, expected + 1024, 1024) == 1024;
    rl_atrac9_close(ref);
    if (!decoded)
        return false;
    for (unsigned i = 0; i < 2; ++i) {
        rl_st32(mem, A_PCM + 2048, 0xdeadbeef);
        rl_st32(mem, A_RESULT + 64, 0x12345678);
        if (!rl_orbis_write(A_INPUT, stream + 256 * i, 256) ||
            !AJM_CALL(A_RUN, A_ARENA + 64, A_ARENA, instance, UINT64_C(0x800000001001), A_INPUT, 256, A_PCM,
                      2048, A_RESULT, 64, 0) || !ajm_collect(c, mem, ctx, 64))
            return false;
        const uint32_t fields[] = { 0x18, 0, 256, 2048, 1024 * (i + 1), 0, 4, 0 };
        for (unsigned j = 0; j < 8; ++j)
            if (rl_ld32(mem, A_RESULT + 4 * j) != fields[j])
                return false;
        if (rl_ld32(mem, A_PCM + 2048) != 0xdeadbeef || rl_ld32(mem, A_RESULT + 64) != 0x12345678)
            return false;
        for (unsigned j = 0; j < 1024; ++j)
            if (rl_ld16(mem, A_PCM + 2 * j) != (uint16_t)expected[1024 * i + j])
                return false;
    }
    return true;
}
#endif

static uint64_t ajm_ps4_entry(rl_ctx *c, uint8_t *mem)
{
    const uint64_t saved = c->r[RL_X64_RSP];
    unsigned t = ajm_trial;
    if (t >= 37 && t <= 41) {
        uint8_t fill = t == 37 ? 0 : 0x5a;
        for (unsigned i = 0; i < 64; ++i)
            rl_st8(mem, A_ARENA + i, fill);
        for (unsigned i = 0; i < 11; ++i)
            rl_st8(mem, A_INPUT + i, 0x62 + i);
        if (!AJM_CALL(A_RUN, A_ARENA + 24, A_ARENA, A_INPUT, t == 39 ? UINT64_C(0x10000000b) : 11,
                      t == 40 ? A_ARENA + 8 : t == 41 ? 0 : A_RESULT) ||
            rl_ld32(mem, A_ARENA) != (fill ? 0x5a5a5a47 : 7) || rl_ld32(mem, A_ARENA + 4) != 16 ||
            rl_ld64(mem, A_RESULT) != A_ARENA + 8 || rl_ld8(mem, A_RESULT + 8) != 0x51)
            return 103;
        for (unsigned i = 0; i < 11; ++i)
            if (rl_ld8(mem, A_ARENA + 8 + i) != 0x62 + i || rl_ld8(mem, A_INPUT + i) != 0x62 + i)
                return 104;
        for (unsigned i = 19; i < 64; ++i)
            if (rl_ld8(mem, A_ARENA + i) != fill)
                return 105;
        c->r[RL_X64_RSP] = saved;
        c->r[RL_X64_RDI] = 43;
        CALL_SLOT(SLOT_EXIT, CODE + 2, CODE + 1);
        return rl_guest_fatal(c, "test", "_exit returned");
    }
    if (!AJM_CALL(A_INIT, 0, 0, A_ID))
        return 80;
    uint32_t ctx = rl_ld32(mem, A_ID);
    if (!ctx || !AJM_CALL(A_REGISTER, 0, ctx, 1, 0) ||
        !AJM_CALL(A_CREATE, 0, ctx, 1, t == 3 || t == 6 || t == 7 ? 9 : 0x409, A_ID + 4))
        return 81;
    uint32_t instance = rl_ld32(mem, A_ID + 4);
    if (t == 16 && (!AJM_CALL(A_REGISTER, 0x80930009, ctx, 1, 0) ||
                    !AJM_CALL(A_UNREGISTER, 0x8093000d, ctx, 1)))
        return 93;
    if (t >= 42 && t <= 44 && !AJM_CALL(A_RUN, 0x80930004, t == 44 ? UINT32_MAX : ctx,
                                         t == 43 ? UINT32_MAX - 1 : UINT32_MAX))
        return 107;
    if (t >= 24 && t <= 26) {
        rl_st64(mem, A_ERROR - 8, 0x12345678);
        rl_st64(mem, A_ERROR + 32, 0x87654321);
        if (!AJM_CALL(A_WAIT, 0x80930004, ctx, t == 25 ? UINT32_MAX - 1 : UINT32_MAX, t == 26 ? 250 : 0, A_ERROR) ||
            rl_ld64(mem, A_ERROR - 8) != 0x12345678 || rl_ld64(mem, A_ERROR + 32) != 0x87654321)
            return 94;
    }
    static const uint16_t shapes[] = {0x5f0, 0x9f0, 0x7d0, 0x810, 0x830, 0x5f0};
    unsigned shape = t >= 18 && t <= 23 ? shapes[t - 18] : t == 1 ? 0x590 : t == 2 ? 0x7e0 : t == 6 || t == 7 ? 0x580 : 0x7f0;
    const unsigned char cfg[8] = { 0xfe, 0x70, (unsigned char)(shape >> 8), (unsigned char)shape };
    unsigned length = t == 4 || t == 6 || t == 7 ? 64 : 8;
    rl_st32(mem, A_RESULT + length, 0xabababab);
    if (!instance || !rl_orbis_write(A_CONFIG, cfg, 8) ||
        !AJM_CALL(A_CONTROL, A_ARENA + 48, A_ARENA, instance, t == 5 || t == 23 ? 0x4001 : 0x6001,
                  A_CONFIG, t == 6 ? 4 : 8, A_RESULT, t == 15 ? 9 : length, 0))
        return 82;
    for (unsigned i = 0; i < 48; ++i)
        if (rl_ld8(mem, A_ARENA + i))
            return 83;
    if (t == 45)
        (void)AJM_CALL(A_RUN, 0x80930004, ctx, UINT32_MAX);
    if (t == 27) {
        rl_st32(mem, A_TICKET - 4, 0x12345678);
        rl_st32(mem, A_TICKET + 4, 0x87654321);
        rl_st64(mem, A_ERROR - 8, 0xabcdef);
        rl_st64(mem, A_ERROR + 32, 0xfedcba);
        for (unsigned i = 0; i < 2; ++i) {
            rl_st32(mem, A_TICKET, 0x51515151);
            if (!AJM_CALL(A_START, i ? 0x80930002 : 0x80930005, i ? UINT32_MAX : ctx,
                          A_ARENA, i ? 48 : 0, 40, A_ERROR, A_TICKET) ||
                rl_ld32(mem, A_TICKET) != UINT32_MAX || rl_ld32(mem, A_TICKET - 4) != 0x12345678 ||
                rl_ld32(mem, A_TICKET + 4) != 0x87654321 || rl_ld64(mem, A_ERROR - 8) != 0xabcdef ||
                rl_ld64(mem, A_ERROR + 32) != 0xfedcba || rl_ld64(mem, A_RESULT) != UINT64_C(0x5151515151515151))
                return 95;
        }
    }
    if (t == 28 || t == 29)
        (void)AJM_CALL(A_START, 0, t == 28 ? UINT32_MAX : ctx, A_ARENA, 0, 40, A_ERROR, t == 29 ? A_CONFIG : A_TICKET);
    if (t == 8)
        rl_st32(mem, A_ARENA + 44, 1);
    if (t == 9 || t == 10)
        (void)AJM_CALL(A_START, 0, ctx, t == 9 ? A_ARENA + 64 : A_ARENA, t == 10 ? 40 : 48, 40, A_ERROR, A_TICKET);
    if (t == 11) {
        if (!AJM_CALL(A_DESTROY, 0, ctx, instance) || !AJM_CALL(A_FINALIZE, 0, ctx))
            return 84;
        (void)AJM_CALL(A_START, 0, ctx, A_ARENA, 48, 40, A_ERROR, A_TICKET);
    }
    if (t == 12 && !AJM_CALL(A_CONTROL, A_ARENA + 48, A_ARENA, instance, 0x6001, A_CONFIG, 8, A_RESULT + 80, 8, 0))
        return 85;
    if (!ajm_collect(c, mem, ctx, 48))
        return 86;
    if (t == 13)
        (void)AJM_CALL(A_START, 0, ctx, A_ARENA, 48, 40, A_ERROR, A_TICKET);
    if (t == 12 && (rl_ld32(mem, A_RESULT) != 0x51515151 || rl_ld32(mem, A_RESULT + 80)))
        return 87;
    bool detail = t == 1 || t == 7 || t == 20 || t == 21;
    if (t != 12 && (rl_ld32(mem, A_RESULT) != (detail || t == 6 ? 0x80000004u : 0) ||
        rl_ld32(mem, A_RESULT + 4) != (detail ? 0xfffe7960u : 0) || rl_ld32(mem, A_RESULT + length) != 0xabababab))
        return 88;
#ifdef RL_HOST_ATRAC9
    if ((t == 30 || t == 31) && !ajm_decode_pair(c, mem, ctx, instance))
        return 96;
    if (t == 31)
        (void)AJM_CALL(A_RUN, A_ARENA + 64, A_ARENA, instance, UINT64_C(0x800000001001), A_INPUT, 256, A_PCM,
                       2048, A_RESULT, 64, 0);
    if (t == 0 || t == 14 || (t >= 32 && t <= 36)) {
        static const unsigned char encoded[] = {
            0x35, 0x66, 0x4f, 0x00, 0x0c, 0x00, 0x11, 0x00, 0x19, 0x10, 0x01, 0x11, 0xef, 0x73, 0xb5, 0xde,
            0xf7, 0x3b, 0x6f, 0xf9, 0x7d, 0x3f, 0xe5, 0xf4, 0xe6, 0x92, 0x59, 0xa4, 0x96, 0x69, 0x25, 0x9a,
            0x49, 0x66, 0x92, 0x59, 0xa4, 0x96, 0x69, 0x25, 0x9a, 0x49, 0x7b, 0x1c, 0x9e, 0xc7, 0x27, 0xa7,
            0x0e, 0x9c, 0x3a, 0x70, 0xe9, 0xca, 0xed, 0xf2, 0xbb, 0x7c, 0xae, 0xdf, 0x2b, 0xb7, 0xca, 0xaa,
            0xb5, 0x67, 0xf5, 0x0a, 0x00, 0x50, 0x00, 0x88, 0x00, 0xc8, 0x80, 0x08, 0x8f, 0x48, 0xed, 0x3d,
            0x23, 0xb4, 0xb0, 0xd3, 0x3e, 0xd0, 0xa0, 0x93, 0x92, 0x93, 0x92, 0x93, 0x92, 0x93, 0x92, 0x93,
            0x92, 0x93, 0x92, 0x93, 0x92, 0x93, 0x92, 0xcf, 0xe7, 0xb3, 0xf9, 0xec, 0xfe, 0x7b, 0x3f, 0x9e,
            0x67, 0x66, 0x67, 0x66, 0x67, 0x66, 0x67, 0x66, 0x67, 0x66, 0x67, 0x66, 0x67, 0x66, 0x67, 0x66,
            0xb5, 0x64, 0x0d, 0x00, 0x04, 0x00, 0x11, 0x00, 0x19, 0x10, 0x01, 0x11, 0xce, 0x73, 0x9c, 0xe7,
            0x39, 0xce, 0x73, 0x96, 0x18, 0x18, 0xc6, 0x31, 0x8c, 0x63, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22,
            0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa,
            0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0x00, 0x00,
            0xb5, 0x64, 0x0d, 0x00, 0x04, 0x00, 0x11, 0x00, 0x19, 0x10, 0x01, 0x11, 0xce, 0x73, 0x9c, 0xe7,
            0x39, 0xce, 0x73, 0x96, 0x18, 0x18, 0xc6, 0x31, 0x8c, 0x63, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22,
            0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa,
            0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0x00, 0x00,
        };
        rl_st32(mem, A_PCM + 2048, 0xdeadbeef);
        if (t >= 32) {
            enum { IN = DATA + 0x500, OUT = DATA + 0x540, TAIL = DATA + 0xc00, REST = DATA + 0x1a00 };
            const uint64_t desc[] = { A_INPUT, 17, TAIL, 239, A_PCM, 768, t == 34 ? A_PCM : REST, 1280 };
            for (unsigned i = 0; i < 8; ++i)
                rl_st64(mem, (i < 4 ? IN : OUT) + 8 * (i % 4), desc[i]);
            rl_st32(mem, A_PCM + 768, 0x11223344);
            rl_st32(mem, REST - 4, 0x55667788);
            rl_st32(mem, REST + 1280, 0x99aabbcc);
            if (!rl_orbis_write(A_INPUT, encoded, 17) || !rl_orbis_write(TAIL, encoded + 17, 239) ||
                !AJM_CALL(A_RUN, A_ARENA + 96, A_ARENA, instance, UINT64_C(0x800000001001), IN, 2, OUT,
                          t == 33 ? UINT64_C(0x100000002) : 2, A_RESULT, 64, 0))
                return 97;
            if (t == 35)
                rl_st64(mem, OUT + 16, REST + 8);
            if (t == 36)
                rl_st8(mem, TAIL + 238, encoded[255] ^ 1);
            if (!ajm_collect(c, mem, ctx, 96) || rl_ld32(mem, A_PCM + 768) != 0x11223344 ||
                rl_ld32(mem, REST - 4) != 0x55667788 || rl_ld32(mem, REST + 1280) != 0x99aabbcc)
                return 98;
            for (unsigned i = 0; i < 8; ++i)
                if (rl_ld64(mem, (i < 4 ? IN : OUT) + 8 * (i % 4)) != desc[i])
                    return 99;
            int16_t expected[1024];
            rl_atrac9 *ref = rl_atrac9_open(cfg, 4);
            int frames = rl_atrac9_decode(ref, encoded, sizeof encoded, expected, 1024);
            rl_atrac9_close(ref);
            if (frames != 1024)
                return 100;
            for (unsigned i = 0; i < 1024; ++i)
                if (rl_ld16(mem, i < 384 ? A_PCM + 2 * i : REST + 2 * (i - 384)) != (uint16_t)expected[i])
                    return 101;
        } else if (!rl_orbis_write(A_INPUT, encoded, sizeof encoded) ||
            !AJM_CALL(A_RUN, A_ARENA + 64, A_ARENA, instance, UINT64_C(0x800000001001), A_INPUT, 256, A_PCM,
                      t == 14 ? 2047 : 2048, A_RESULT, 64, 0) || !ajm_collect(c, mem, ctx, 64))
            return 89;
        const uint32_t fields[] = { 0x18, 0, 256, 2048, 1024, 0, 4, 0 };
        for (unsigned i = 0; i < 8; ++i)
            if (rl_ld32(mem, A_RESULT + 4 * i) != fields[i])
                return 90;
        if (rl_ld32(mem, A_PCM + 2048) != 0xdeadbeef || rl_ld16(mem, A_PCM + 640) != 18204 ||
            (t < 32 && (int16_t)rl_ld16(mem, A_PCM + 768) != -44))
            return 91;
    }
#endif
    if (!AJM_CALL(A_DESTROY, 0, ctx, instance) || !AJM_CALL(A_FINALIZE, 0, ctx))
        return 92;
    c->r[RL_X64_RSP] = saved;
    c->r[RL_X64_RDI] = 43;
    CALL_SLOT(SLOT_EXIT, CODE + 2, CODE + 1);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static uint64_t ajm_unregister_entry(rl_ctx *c, uint8_t *mem)
{
    const uint64_t saved = c->r[RL_X64_RSP];
    if (!AJM_CALL(A_INIT, 0, 0, A_ID))
        return 80;
    uint32_t ctx = rl_ld32(mem, A_ID);
    if (!ctx || !AJM_CALL(A_REGISTER, 0, ctx, 1, 0))
        return 81;
    if (ajm_trial == 0 && !AJM_CALL(A_REGISTER, 0x80930009, ctx, 1, 0))
        return 85;
    if (ajm_trial == 1)
        (void)AJM_CALL(A_UNREGISTER, 0, ctx, 2);
    if (ajm_trial == 2)
        (void)AJM_CALL(A_UNREGISTER, 0, ctx + 1, 2);
    if (!AJM_CALL(A_UNREGISTER, 0, ctx, 1))
        return 82;
    if (!AJM_CALL(A_UNREGISTER, 0x8093000a, ctx, 1))
        return 86;
    if (ajm_trial == 3)
        (void)AJM_CALL(A_REGISTER, 0, ctx, 1, 1);
    if (ajm_trial == 4)
        (void)AJM_CALL(A_CREATE, 0, ctx, 1, 9, A_ID + 4);
    if (!AJM_CALL(A_REGISTER, 0, ctx, 1, 0) || !AJM_CALL(A_CREATE, 0, ctx, 1, 9, A_ID + 4))
        return 83;
    if (ajm_trial == 5)
        (void)AJM_CALL(A_UNREGISTER, 0, ctx, 1);
    if (ajm_trial == 6)
        (void)AJM_CALL(A_REGISTER, 0, ctx, 1, 0);
    if (!AJM_CALL(A_DESTROY, 0, ctx, rl_ld32(mem, A_ID + 4)) || !AJM_CALL(A_UNREGISTER, 0, ctx, 1) ||
        !AJM_CALL(A_FINALIZE, 0, ctx))
        return 84;
    if (!AJM_CALL(A_FINALIZE, 0x80930002, ctx) || !AJM_CALL(A_INIT, 0, 0, A_ID))
        return 87;
    uint32_t next = rl_ld32(mem, A_ID);
    if (!next || next == ctx || !AJM_CALL(A_REGISTER, 0x80930002, ctx, 1, 0) ||
        !AJM_CALL(A_REGISTER, 0, next, 1, 0) || !AJM_CALL(A_UNREGISTER, 0x80930002, ctx, 1) ||
        !AJM_CALL(A_CREATE, 0, next, 1, 9, A_ID + 4))
        return 88;
    uint32_t current = rl_ld32(mem, A_ID + 4);
    if (!current || !AJM_CALL(A_DESTROY, 0x80930002, ctx, current) || !AJM_CALL(A_FINALIZE, 0x80930002, ctx) ||
        !AJM_CALL(A_DESTROY, 0, next, current) || !AJM_CALL(A_FINALIZE, 0, next))
        return 89;
    c->r[RL_X64_RSP] = saved;
    c->r[RL_X64_RDI] = 43;
    CALL_SLOT(SLOT_EXIT, CODE + 2, CODE + 1);
    return rl_guest_fatal(c, "test", "_exit returned");
}
#undef AJM_CALL

static int ajm_ps4_child(void *arg)
{
    ajm_trial = *(unsigned *)arg;
    rl_orbis_segment segs[2];
    fill_segments(segs);
    memset(g_data + (A_RESULT - DATA), 0x51, 128);
    const char *names[A_COUNT] = { "sceAjmInitialize", "sceAjmModuleRegister", "sceAjmInstanceCreate",
        "sceAjmBatchJobControlBufferRa", "sceAjmBatchJobRunBufferRa", "sceAjmBatchStartBuffer", "sceAjmBatchWait",
        "sceAjmInstanceDestroy", "sceAjmFinalize", "sceAjmModuleUnregister" };
    rl_orbis_import imports[A_COUNT + 1];
    for (unsigned i = 0; i < A_COUNT; ++i)
        imports[i] = (rl_orbis_import){ A_SLOT + 8 * i, table_nid(names[i]), "libSceAjm", "libSceAjm" };
    if (ajm_trial >= 37 && ajm_trial <= 41 && !rl_orbis_nid_parse("stlghnic3Jc", &imports[A_RUN].nid))
        return 106;
    if (ajm_trial >= 42 && ajm_trial <= 45 && !rl_orbis_nid_parse("NVDXiUesSbA", &imports[A_RUN].nid))
        return 108;
    if (ajm_trial >= 32 && ajm_trial <= 36 && !rl_orbis_nid_parse("7jdAXK+2fMo", &imports[A_RUN].nid))
        return 102;
    imports[A_COUNT] = (rl_orbis_import){ SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" };
    rl_orbis_program program = make_program(segs, imports, A_COUNT + 1, NULL, 0);
    const rl_fn_entry entry = { CODE, 8, 0, ajm_ps4_entry };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    return rl_orbis_run(&program);
}

static int ajm_unregister_child(void *arg)
{
    ajm_trial = *(unsigned *)arg;
    rl_orbis_segment segs[2];
    fill_segments(segs);
    uint64_t nid;
    if (!rl_orbis_nid_parse("Wi7DtlLV+KI", &nid))
        return 85;
    const char *lib = "libSceAjm";
    rl_orbis_import imports[] = {
        { A_SLOT + 8 * A_INIT, table_nid("sceAjmInitialize"), lib, lib },
        { A_SLOT + 8 * A_REGISTER, table_nid("sceAjmModuleRegister"), lib, lib },
        { A_SLOT + 8 * A_CREATE, table_nid("sceAjmInstanceCreate"), lib, lib },
        { A_SLOT + 8 * A_DESTROY, table_nid("sceAjmInstanceDestroy"), lib, lib },
        { A_SLOT + 8 * A_FINALIZE, table_nid("sceAjmFinalize"), lib, lib },
        { A_SLOT + 8 * A_UNREGISTER, nid, lib, lib },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program program = make_program(segs, imports, 7, NULL, 0);
    const rl_fn_entry entry = { CODE, 8, 0, ajm_unregister_entry };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    return rl_orbis_run(&program);
}

TEST(orbis_ps4_ajm_unregister_only_removes_idle_atrac9)
{
    const char *stops[] = { NULL, "sceAjmModuleUnregister:", "sceAjmModuleUnregister:", "sceAjmModuleRegister:",
                            "sceAjmInstanceCreate:", "sceAjmModuleUnregister:", "sceAjmModuleRegister:" };
    for (unsigned i = 0; i < sizeof stops / sizeof stops[0]; ++i) {
        char out[8192];
        int rc = in_child(ajm_unregister_child, &i, out, sizeof out);
        if (rc != (i ? 70 : 43))
            fputs(out, stderr);
        CHECK_EQ(rc, i ? 70 : 43);
        if (i)
            CHECK(strstr(out, stops[i]) != NULL);
    }
}

TEST(orbis_ps4_ajm_live_module_refusals_preserve_instance_and_pending_init)
{
    for (unsigned t = 16; t <= 17; ++t) {
        char out[8192];
        int rc = in_child(ajm_ps4_child, &t, out, sizeof out);
        if (rc != 43)
            fprintf(stderr, "AJM trial %u: %s\n", t, out);
        CHECK_EQ(rc, 43);
    }
}

static void check_ajm_ps4_trial(unsigned t)
{
    char out[8192];
    int rc = in_child(ajm_ps4_child, &t, out, sizeof out);
    bool stop = (t >= 8 && t <= 15 && t != 12) || t >= 22;
    if (rc != (stop ? 70 : 43))
        fprintf(stderr, "AJM trial %u: %s\n", t, out);
    CHECK_EQ(rc, stop ? 70 : 43);
    if (stop)
        CHECK(strstr(out, t == 14 ? "sceAjmBatchJobRunBufferRa:" : t >= 15 ? "sceAjmBatchJobControlBufferRa:" : "sceAjmBatchStartBuffer:") != NULL);
}

TEST(orbis_ps4_ajm_refused_starts_write_invalid_tickets_and_leave_control_reusable)
{
    for (unsigned t = 27; t <= 29 && !t_stopped(); ++t) {
        char out[8192];
        int rc = in_child(ajm_ps4_child, &t, out, sizeof out);
        if (rc != (t == 27 ? 43 : 70))
            fputs(out, stderr);
        CHECK_EQ(rc, t == 27 ? 43 : 70);
        if (t != 27)
            CHECK(strstr(out, "sceAjmBatchStartBuffer:") != NULL);
    }
}

TEST(orbis_ps4_ajm_rejects_bad_cancel_before_first_control)
{
    for (unsigned t = 42; t <= 45 && !t_stopped(); ++t) {
        char out[8192];
        int rc = in_child(ajm_ps4_child, &t, out, sizeof out);
        if (rc != (t == 42 ? 43 : 70))
            fputs(out, stderr);
        CHECK_EQ(rc, t == 42 ? 43 : 70);
        if (t != 42)
            CHECK(strstr(out, "sceAjmBatchCancel:") != NULL);
    }
}

TEST(orbis_ps4_ajm_bad_ticket_poll_before_first_control)
{
    for (unsigned t = 24; t <= 26 && !t_stopped(); ++t) {
        char out[8192];
        int rc = in_child(ajm_ps4_child, &t, out, sizeof out);
        if (rc != (t == 24 ? 43 : 70))
            fputs(out, stderr);
        CHECK_EQ(rc, t == 24 ? 43 : 70);
        if (t != 24)
            CHECK(strstr(out, "sceAjmBatchWait:") != NULL);
    }
}

TEST(orbis_ps4_ajm_four_more_measured_control_shapes)
{
    for (unsigned t = 18; t <= 23 && !t_stopped(); ++t)
        check_ajm_ps4_trial(t);
}

TEST(orbis_ps4_ajm_measured_jobs_and_arena_lifetime)
{
    for (unsigned t = 0; t <= 15 && !t_stopped(); ++t)
        if (t != 14)
            check_ajm_ps4_trial(t);
}

TEST(orbis_ps4_ajm_inline_buffer_preserves_padding_and_header_bits)
{
    for (unsigned t = 37; t <= 41 && !t_stopped(); ++t) {
        char out[8192];
        int rc = in_child(ajm_ps4_child, &t, out, sizeof out);
        if (rc != (t <= 38 ? 43 : 70))
            fputs(out, stderr);
        CHECK_EQ(rc, t <= 38 ? 43 : 70);
        if (t > 38)
            CHECK(strstr(out, "sceAjmBatchJobInlineBuffer:") != NULL);
    }
}

TEST(orbis_ps4_ajm_split_descriptors_join_one_superframe)
{
#ifdef RL_HOST_ATRAC9
    for (unsigned t = 32; t <= 36 && !t_stopped(); ++t) {
        char out[8192];
        int rc = in_child(ajm_ps4_child, &t, out, sizeof out);
        if (rc != (t == 32 ? 43 : 70))
            fputs(out, stderr);
        CHECK_EQ(rc, t == 32 ? 43 : 70);
        if (t != 32)
            CHECK(strstr(out, t < 35 ? "sceAjmBatchJobRunSplitBufferRa:" : "sceAjmBatchStartBuffer:") != NULL);
    }
#else
    const char *reason = "PS4 AJM split buffers require the ATRAC9 decoder";
    if (getenv("RELIFT_ATRAC9_REQUIRE"))
        t_fail(__FILE__, __LINE__, reason, 0, 0, 0);
    else
        T_PREREQUISITE(reason, false);
#endif
}

TEST(orbis_ps4_ajm_two_superframes_keep_overlap_and_count_samples)
{
#ifdef RL_HOST_ATRAC9
    for (unsigned t = 30; t <= 31 && !t_stopped(); ++t) {
        char out[8192];
        int rc = in_child(ajm_ps4_child, &t, out, sizeof out);
        if (rc != (t == 30 ? 43 : 70))
            fputs(out, stderr);
        CHECK_EQ(rc, t == 30 ? 43 : 70);
        if (t == 31)
            CHECK(strstr(out, "sceAjmBatchJobRunBufferRa:") != NULL);
    }
#else
    const char *reason = "PS4 AJM sequential superframes require the ATRAC9 decoder";
    if (getenv("RELIFT_ATRAC9_REQUIRE"))
        t_fail(__FILE__, __LINE__, reason, 0, 0, 0);
    else
        T_PREREQUISITE(reason, false);
#endif
}

TEST(orbis_ps4_ajm_atrac9_rejects_an_invalid_buffer)
{
#ifdef RL_HOST_ATRAC9
    check_ajm_ps4_trial(14);
#else
    const char *reason = "PS4 AJM invalid-buffer trial requires the ATRAC9 decoder";
    if (getenv("RELIFT_ATRAC9_REQUIRE"))
        t_fail(__FILE__, __LINE__, reason, 0, 0, 0);
    else
        T_PREREQUISITE(reason, false);
#endif
}

static uint64_t ajm_setup_entry(rl_ctx *c, uint8_t *mem)
{
    const uint64_t saved = c->r[RL_X64_RSP], data = DATA + 0x400, sp = data + 256, back = CODE + 4;
    uint64_t before = UINT64_MAX;
    uint32_t previous = 0;
    for (unsigned i = 0; i < 2; ++i) {
        if (!rl_orbis_write(data, &before, sizeof before))
            return 93;
        uint32_t context = 0;
        for (unsigned j = 0; j < 2; ++j) {
            uint64_t pc = rl_orbis_ld64(j ? SLOT_ERROR : SLOT_WRITE);
            rl_fn call = rl_orbis_miss(c, pc);
            if (!call || !rl_orbis_write(sp, &back, 8))
                return 94;
            c->pc = pc;
            c->r[RL_X64_RSP] = sp;
            c->r[RL_X64_RDI] = j ? context : 0;
            c->r[RL_X64_RSI] = j ? 0 : data + 2;
            c->r[RL_X64_RDX] = 0;
            if (call(c, mem) != back || c->r[RL_X64_RSP] != sp + 8 || c->r[RL_X64_RAX])
                return 95;
            if (!j)
                context = rl_ld32(mem, data + 2);
            if (!context || context == previous || rl_ld16(mem, data) != UINT16_MAX ||
                rl_ld16(mem, data + 6) != UINT16_MAX || rl_ld32(mem, data + 2) != context)
                return 96;
        }
        previous = context;
    }
    c->r[RL_X64_RSP] = saved;
    c->r[RL_X64_RDI] = 43;
    CALL_SLOT(SLOT_EXIT, CODE + 2, CODE + 1);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static int ajm_setup_child(void *arg)
{
    (void)arg;
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import imports[] = {
        { SLOT_WRITE, UINT64_C(0x765fb87874b352ee), "libSceAjm", "libSceAjm" },
        { SLOT_ERROR, UINT64_C(0x43777216ec069fae), "libSceAjm", "libSceAjm" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program program = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
    const rl_fn_entry entry = { CODE, 8, 0, ajm_setup_entry };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    program.gfx10 = true;
    return rl_orbis_run(&program);
}

TEST(orbis_ps5_ajm_separate_contexts_register_the_measured_codec)
{
    char out[8192];
    CHECK_EQ(in_child(ajm_setup_child, NULL, out, sizeof out), 43);
}

static uint64_t audio2_init_entry(rl_ctx *c, uint8_t *mem)
{
    const uint64_t saved = c->r[RL_X64_RSP], data = DATA + 0x400, sp = data + 256, back = CODE + 4;
    const uint64_t pc = rl_orbis_ld64(SLOTS);
    rl_fn call = rl_orbis_miss(c, pc);
    uint8_t before[64], after[64];
    memset(before, 0xa5, sizeof before);
    if (!call || !data || !rl_orbis_write(data, before, sizeof before))
        return 94;
    for (unsigned i = 0; i < 2; ++i) {
        if (!rl_orbis_write(sp, &back, sizeof back))
            return 95;
        c->pc = pc;
        c->r[RL_X64_RSP] = sp;
        c->r[RL_X64_RDI] = i ? UINT64_MAX : data;
        c->r[RL_X64_R9] = i;
        if (call(c, rl_orbis_mem()) != back || c->r[RL_X64_RSP] != sp + 8 ||
            c->r[RL_X64_RAX] != (i ? UINT32_C(0x80268004) : 0))
            return 96;
    }
    c->r[RL_X64_RSP] = saved;
    c->r[RL_X64_RDI] = rl_orbis_read(data, after, sizeof after) && !memcmp(before, after, sizeof before) ? 43 : 97;
    CALL_SLOT(SLOT_EXIT, CODE + 2, CODE + 1);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static int audio2_init_child(void *arg)
{
    (void)arg;
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import imports[] = {
        { SLOTS, UINT64_C(0x836b558852288471), "libSceAudioOut2", "libSceAudioOut2" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program program = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
    const rl_fn_entry entry = { CODE, 8, 0, audio2_init_entry };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    program.gfx10 = true;
    return rl_orbis_run(&program);
}

TEST(orbis_ps5_audio2_init_once_per_process)
{
    char out[8192];
    CHECK_EQ(in_child(audio2_init_child, NULL, out, sizeof out), 43);
}

static void check_selected_import_reports(const char *only)
{
    static const struct { const char *name, *lib; uint64_t nid; } cases[] = {
        { "sceAudioOut2PortCreate", "libSceAudioOut2", UINT64_C(0x24adb06a664fcf03) },
        { "sceAcmContextCreate", "libSceAcm", UINT64_C(0x6485e59f62b75cc9) },
        { "sceSaveDataMount3", "libSceSaveData_native", UINT64_C(0x64fe1eeeb9733949) },
        { "sceSaveDataUmount2", "libSceSaveData_native", UINT64_C(0xb96e2f7d3c0c415a) },
        { "sceKernelMapDirectMemory2", "libkernel", UINT64_C(0x0504278a8963f6d4) },
        { "__elf_phdr_match_addr", "libkernel", UINT64_C(0x163738fe7d7ecb68) },
        { "__pthread_cxa_finalize", "libkernel", UINT64_C(0x91bc385071d2632d) },
        { "_is_signal_return", "libkernel", UINT64_C(0x72b6f98fb9a49357) },
        { "_sceKernelRtldSetApplicationHeapAPI", "libkernel", UINT64_C(0xa7911c41e11e2401) },
        { "_sceKernelRtldThreadAtexitDecrement", "libkernel", UINT64_C(0xf0e9d65e581096fa) },
        { "_sceKernelRtldThreadAtexitIncrement", "libkernel", UINT64_C(0x4f3e113540816c62) },
        { "_sceKernelSetThreadAtexitCount", "libkernel", UINT64_C(0xa41ff2199da743da) },
        { "_sceKernelSetThreadAtexitReport", "libkernel", UINT64_C(0x5a109cd70dc48522) },
        { "getrusage", "libkernel", UINT64_C(0x8479594149e5c523) },
        { "sceAgcDcbContextStateOp_0100", "libSceAgc", UINT64_C(0xaa3ed066982bf54c) },
        { "sceAgcDcbSetIndexSize_0600", "libSceAgc", UINT64_C(0xfca47359e915d76d) },
        { "sceAmprAmmCommandBufferUnmapToPrt", "libSceAmpr", UINT64_C(0xdc0d97e8e087b670) },
        { "_ZN3sce4Json5Value11referObjectEv", "libSceJson2", UINT64_C(0xfcdc4493b5cb9036) },
        { "getsockopt", "libScePosix", UINT64_C(0xe8ef04c183a01fd6) },
        { "sceKernelSyncOnAddressWait", "libkernel", UINT64_C(0x1dce02691e8904bd) },
        { "sceKernelDebugWriteCppExceptionInfo", "libkernel", UINT64_C(0x71fc01490cabe58b) },
        { "sceKernelSyncOnAddressWake", "libkernel", UINT64_C(0xab6cbfc032155990) },
        { "sceKernelGetModuleInfoForUnwind", "libkernel", UINT64_C(0x4694092552938853) },
        { "sceKernelGetModuleInfoFromAddr", "libkernel", UINT64_C(0x7fb28139a7f2b17a) },
        { "sceKernelInternalMemoryGetModuleSegmentInfo", "libkernel", UINT64_C(0xfd84d6faa5dcdc24) },
        { "sceAppContentInitialize", "libSceAppContent", UINT64_C(0x47d940f363ab68db) },
        { "sceAppContentAppParamGetInt", "libSceAppContent", UINT64_C(0xf7d6fcd88297a47e) },
        { "sceWebBrowserDialogOpen", "libSceWebBrowserDialog", UINT64_C(0x16b68fedd79b71d8) },
        { "sceKernelAprGetFileStat", "libkernel", UINT64_C(0x0299186876fc49e9) },
        { "sceRtcGetCurrentTick", "libSceRtc", UINT64_C(0xd7c076352d72f545) },
        { "sceRtcSetTime_t", "libSceRtc", UINT64_C(0x6c311554fe1b4e34) },
        { "sceUserServiceGetAgeLevel", "libSceUserService", UINT64_C(0xc28369bbee3944b9) },
        { "sceUserServiceGetGamePresets", "libSceUserService", UINT64_C(0xfec0f4da6143061e) },
        { "sceAgcAcbWaitRegMem", "libSceAgc", UINT64_C(0x86d9f7ea03e7064e) },
        { "sceAgcAcbWriteData", "libSceAgc", UINT64_C(0x799e3ed7b390cf84) },
        { "sceAgcAcquireMemSetEngine", "libSceAgc", UINT64_C(0x5b4584ca88347fbe) },
        { "sceAgcDcbDmaData", "libSceAgc", UINT64_C(0x5a601cd8c123e88a) },
        { "sceAgcDcbWaitRegMem", "libSceAgc", UINT64_C(0x5665b44dda72e36d) },
        { "sceAgcInit_0090", "libSceAgc", UINT64_C(0xdb72d1512bd8bb53) },
        { "sceAgcJumpPatchSetTarget_0300", "libSceAgc", UINT64_C(0x2247ddb7fac8a821) },
        { "sceAgcQueueEndOfPipeActionPatchAddress", "libSceAgc", UINT64_C(0xd1f5962b9b86f6b4) },
        { "sceVideoOutLatencyControlWaitBeforeInput", "libSceVideoOut", UINT64_C(0x79bfe0bd36107286) },
        { "sceVideoOutLatencyMeasureSetStartPoint", "libSceVideoOut", UINT64_C(0x30227c4a4cec4316) },
        { "sceAgcAcbAtomicMemGetSize", "libSceAgc", UINT64_C(0x75ad529bcfd00e85) },
        { "sceAgcAcbCondExec", "libSceAgc", UINT64_C(0xab23366f16053c09) },
        { "sceAgcAcbCondExecGetSize", "libSceAgc", UINT64_C(0xa332b304fe1a922e) },
        { "sceAgcAcbRewindGetSize", "libSceAgc", UINT64_C(0xd19386d2373d9d18) },
        { "sceAgcAsyncCondExecPatchSetEnd", "libSceAgc", UINT64_C(0x93f269c91d9d6003) },
        { "sceAgcCondExecPatchSetEnd", "libSceAgc", UINT64_C(0x3915acc486e4e131) },
        { "sceAgcDcbAtomicMemGetSize", "libSceAgc", UINT64_C(0xa33eb342ad49c021) },
        { "sceAgcDcbDrawIndex", "libSceAgc", UINT64_C(0xabcf2543e18fe589) },
        { "sceAgcDcbEventWriteGetSize", "libSceAgc", UINT64_C(0x0b897d7c1d7bb7cc) },
        { "sceAgcDebugRaiseException", "libSceAgc", UINT64_C(0x4fac6e570d0a509a) },
        { "sceAgcQueueEndOfPipeActionPatchData", "libSceAgc", UINT64_C(0x325130d5f7977238) },
        { "sceAgcRewindPatchSetRewindState", "libSceAgc", UINT64_C(0xce2540df0869de9e) },
        { "sceAgcSetNop", "libSceAgc", UINT64_C(0x2b699c88d5715021) },
        { "sceAgcSuspendPoint", "libSceAgc", UINT64_C(0x87dcfafb4844c9d9) },
        { "sceAgcDriverSubmitAcb", "libSceAgcDriver", UINT64_C(0x812467afbf45f2d4) },
        { "sceVideoOutClearFlipMaster", "libSceVideoOut", UINT64_C(0x4f4ca7418de61ffd) },
        { "sceVideoOutSetFlipMaster", "libSceVideoOut", UINT64_C(0x5a462dc8e837d1da) },
        { "sceVideoOutSetGlobalBlendSpace", "libSceVideoOut", UINT64_C(0xa40f31c5ac9297b0) },
        { "sceVideoOutSubmitChangeBufferAttribute2", "libSceVideoOut", UINT64_C(0x1ee5625b81e7acec) },
        { "sceVideoOutSetFlipRate", "libSceVideoOut", UINT64_C(0x0818aee26084d430) },
        { "sceVideoOutUnregisterBuffers", "libSceVideoOut", UINT64_C(0x379283b642238c9e) },
        { "sceAmprAmmGetVirtualAddressRanges", "libSceAmpr", UINT64_C(0xc24411f7ec5314a6) },
        { "sceAmprAmmGiveDirectMemory", "libSceAmpr", UINT64_C(0x434ec9ed7a6f86b5) },
        { "sceAppContentAddcontDelete", "libSceAppContent", UINT64_C(0x662013a4ff601240) },
        { "sceImeDialogGetPanelSizeExtended", "libSceImeDialog", UINT64_C(0x0910fe8d212b1094) },
        { "sceMsgDialogGetResult", "libSceMsgDialog.native", UINT64_C(0x2ebf28bc71fd97a0) },
        { "sceNetGetMacAddress", "libSceNet", UINT64_C(0xe8e7346cbb0861ed) },
        { "sceNpAuthAbortRequest", "libSceNpAuth", UINT64_C(0x704ef022ca97759f) },
        { "sceNpCommerceDialogGetResult", "libSceNpCommerce", UINT64_C(0xaf8d9b59c41bb596) },
        { "sceNpEntitlementAccessAbortRequest", "libSceNpEntitlementAccess", UINT64_C(0x1c571097d4cc7054) },
        { "sceNpGameIntentGetPropertyValueString", "libSceNpGameIntent", UINT64_C(0xacf97420d35cfccf) },
        { "sceNpAbortRequest", "libSceNpManager", UINT64_C(0x3b32af4ef8376585) },
        { "sceNpTrophy2AbortHandle", "libSceNpTrophy2", UINT64_C(0x7d86a9580f715660) },
        { "sceNpUniversalDataSystemAbortHandle", "libSceNpUniversalDataSystem", UINT64_C(0x8d90aa58580c7a11) },
        { "sceNpWebApi2ReadData", "libSceNpWebApi2", UINT64_C(0x38e63df8e6df29e7) },
        { "sceSaveDataDialogInitialize", "libSceSaveDataDialog.native", UINT64_C(0xb3d7b7f98a519f3c) },
        { "sceSaveDataCommit", "libSceSaveData_native", UINT64_C(0x89eeea859e17d027) },
    };
    char expected[129], edge[33];
    bool found = false;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        if (only && strcmp(only, cases[i].name))
            continue;
        found = true;
        rl_orbis_segment segs[3];
        fill_segments(segs);
        segs[2] = (rl_orbis_segment){ .addr = DATA + RL_ORBIS_PAGE, .size = RL_ORBIS_PAGE };
        for (unsigned j = 0; j < 64; j++) {
            g_data[0x800 + j] = (uint8_t)(0xa0 + j);
            snprintf(expected + 2 * j, 3, "%02x", 0xa0 + j);
        }
        uint8_t edge_data[RL_ORBIS_PAGE] = {0};
        memcpy(edge_data, g_data, sizeof g_data);
        const bool rtc_set_time = strcmp(cases[i].name, "sceRtcSetTime_t") == 0;
        edge_data[0x7ff] = rtc_set_time ? 0x5f : 0;
        const bool map_direct2 = strcmp(cases[i].name, "sceKernelMapDirectMemory2") == 0;
        edge_data[0x7fe] = map_direct2 ? 0xa7 : 0;
        for (unsigned j = 0; j < 16; j++) {
            edge_data[RL_ORBIS_PAGE - 16 + j] = (uint8_t)(0x31 + j);
            snprintf(edge + j * 2, 3, "%02x", 0x31 + j);
        }
        segs[1].data = edge_data;
        segs[1].data_size = sizeof edge_data;
        rl_orbis_import imports[] = { { SLOT_MISSING, cases[i].nid, cases[i].lib, cases[i].lib } };
        rl_orbis_program p = make_program(segs, imports, 1, NULL, 0);
        p.segment_count = 3;
        p.gfx10 = true;
        p.entry = CODE + 0x100;
        T_SCOPED_DIR(dir);
        CHECK(t_scoped_dir_make(&dir, "audio-stop-XXXXXX"));
        run_args a = { &p, dir.path };
        char out[16384];
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 70);
        CHECK(strstr(out, expected) == NULL);
        CHECK(strstr(out, edge) == NULL);
        CHECK(strstr(out, "argument ") == NULL);
        CHECK(strstr(out, "1234567890abcdef") == NULL);
        DIR *files = opendir(dir.path);
        CHECK(files != NULL);
        unsigned count = 0;
        struct dirent *e;
        while ((e = readdir(files))) {
            if (strncmp(e->d_name, "relift-stop-", 12) != 0)
                continue;
            char path[PATH_MAX + 256], text[16384];
            snprintf(path, sizeof path, "%s/%s", dir.path, e->d_name);
            struct stat st;
            CHECK_EQ(stat(path, &st), 0);
            CHECK_EQ(st.st_mode & 0777, 0600);
            FILE *f = fopen(path, "rb");
            CHECK(f != NULL);
            text[fread(text, 1, sizeof text - 1, f)] = 0;
            fclose(f);
            CHECK(strstr(text, cases[i].name) != NULL);
            if (!strcmp(cases[i].name, "sceAgcDcbContextStateOp_0100"))
                CHECK(strstr(text, "unverified context operation and packet payload"));
            if (!strcmp(cases[i].name, "sceAgcDcbContextStateOp_0100") ||
                !strcmp(cases[i].name, "sceAgcDcbDmaData") || !strcmp(cases[i].name, "sceVideoOutLatencyControlWaitBeforeInput") ||
                !strcmp(cases[i].name, "sceAgcDcbEventWriteGetSize") || !strcmp(cases[i].name, "sceVideoOutSetGlobalBlendSpace")) {
                CHECK(strstr(out, "unverified ") != NULL);
                CHECK(strstr(out, "nonzero=") != NULL);
                CHECK(strstr(out, "small=") != NULL);
                CHECK(strstr(out, "0xffffffffffffffff") == NULL);
            }
            CHECK(strstr(text, "argument rdi=0x0000000000404800 bytes=") != NULL);
            CHECK(strstr(text, expected) != NULL);
            CHECK(strstr(text, rtc_set_time ? "argument rsi=0x0000000000000001 unreadable\n" :
                         "argument rsi=0xffffffffffffffff unreadable\n") != NULL);
            CHECK(strstr(text, "argument rdx=0x0000000000000000 null\n") != NULL);
            const char *edge_line = strstr(text, "argument rcx=0x0000000000407ff0 bytes=");
            CHECK(edge_line != NULL);
            edge_line = strchr(edge_line, '=') + 1;
            edge_line = strchr(edge_line, '=') + 1;
            CHECK(strncmp(edge_line, edge, 32) == 0);
            CHECK_EQ(edge_line[32], '\n');
            CHECK(strstr(text, "argument r8=") != NULL);
            CHECK(strstr(text, "argument r9=") != NULL);
            if (map_direct2) {
                CHECK(strstr(text, "alignment (stack)=0x1234567890abcdef") != NULL);
                CHECK(strstr(out, "1234567890abcdef") == NULL);
            }
            count++;
        }
        closedir(files);
        CHECK_EQ(count, 1);
    }
    CHECK(found);
}

static uint64_t playgo_entry(rl_ctx *c, uint8_t *mem)
{
    c->r[RL_X64_RDI] = DATA + 0x100;
    CALL_SLOT(SLOTS, CODE + 1, CODE);
    if (c->r[RL_X64_RAX])
        return rl_guest_fatal(c, "test", "PlayGo initialization failed");
    c->r[RL_X64_RDI] = DATA + 0x200;
    c->r[RL_X64_RSI] = 0;
    CALL_SLOT(SLOTS + 8, CODE + 2, CODE + 1);
    return rl_guest_fatal(c, "test", "PlayGo open returned");
}

static int playgo_child(void *unused)
{
    (void)unused;
    rl_orbis_segment segs[2];
    fill_segments(segs);
    segs[1].size += 0x200000;
    const uint64_t input[] = { DATA + RL_ORBIS_PAGE, 0x200000 };
    memcpy(g_data + 0x100, input, sizeof input);
    rl_orbis_import imports[] = {
        { SLOTS, UINT64_C(0xb6ce8695938a46b1), "libScePlayGo", "libScePlayGo" },
        { SLOTS + 8, UINT64_C(0x3351a66b5a1cac61), "libScePlayGo", "libScePlayGo" },
    };
    rl_orbis_program p = make_program(segs, imports, 2, NULL, 0);
    p.gfx10 = true;
    const rl_fn_entry entry = { CODE, 8, 0, playgo_entry };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    return rl_orbis_run(&p);
}

TEST(orbis_playgo_open_still_stops_after_init)
{
    char out[8192];
    CHECK_EQ(in_child(playgo_child, NULL, out, sizeof out), 70);
    CHECK(strstr(out, "scePlayGoOpen: import is not implemented"));
}

TEST(orbis_named_service_shape_keeps_private_argument_records)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    memset(g_data + 0x800, 0xab, 64);
    g_data[0x7ff] = 0;
    rl_orbis_import imports[] = { { SLOT_MISSING, UINT64_C(0xef77c5d4c154f210), "libScePlayGo", "libScePlayGo" } };
    rl_orbis_program p = make_program(segs, imports, 1, NULL, 0);
    p.gfx10 = true;
    p.entry = CODE + 0x100;
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "service-shape-XXXXXX"));
    run_args args = { &p, dir.path };
    char out[16384], text[16384];
    CHECK_EQ(in_child(run_it, &args, out, sizeof out), 70);
    private_gpu_report(dir.path, text, sizeof text);
    CHECK(strstr(text, "argument rdi=0x0000000000404800 bytes=abababababababab"));
    CHECK(strstr(text, "argument r9="));
    CHECK(!strstr(out, "abababababababab"));
    CHECK(!strstr(out, "0000000000404800"));
    CHECK(!strstr(out, "argument rdi="));
    const char *shape = "scePlayGoGetChunkId: import is not implemented; nonzero=";
    CHECK(strstr(out, shape) && strstr(text, shape));
    CHECK(strstr(out, " small=") && strstr(text, " small="));
    CHECK(strstr(out, " slots=WW0W") && strstr(text, " slots=WW0W"));
    CHECK(strstr(out, " count=0") && strstr(text, " count=0"));
}

TEST(orbis_selected_import_stops_dump_arguments_only_to_the_report_file)
{
    check_selected_import_reports(NULL);
}

TEST(orbis_report_current_tick_stop_is_private)
{
    check_selected_import_reports("sceRtcGetCurrentTick");
}

TEST(orbis_report_nonnegative_set_time_stop_is_private)
{
    check_selected_import_reports("sceRtcSetTime_t");
}

TEST(orbis_report_missing_kernel_and_apr_stops_are_private)
{
    check_selected_import_reports("sceKernelAprGetFileStat");
}

TEST(orbis_report_remaining_kernel_calls_in_private)
{
    check_selected_import_reports("__elf_phdr_match_addr");
    check_selected_import_reports("__pthread_cxa_finalize");
    check_selected_import_reports("_is_signal_return");
    check_selected_import_reports("_sceKernelRtldSetApplicationHeapAPI");
    check_selected_import_reports("_sceKernelRtldThreadAtexitDecrement");
    check_selected_import_reports("_sceKernelRtldThreadAtexitIncrement");
    check_selected_import_reports("_sceKernelSetThreadAtexitCount");
    check_selected_import_reports("_sceKernelSetThreadAtexitReport");
    check_selected_import_reports("getrusage");
    check_selected_import_reports("sceKernelGetModuleInfoForUnwind");
    check_selected_import_reports("sceKernelInternalMemoryGetModuleSegmentInfo");
}

TEST(orbis_ps5_module_query_reports_only_a_stable_image_handle)
{
    rl_orbis_segment segs[3];
    fill_segments(segs);
    static const uint64_t read_only_size = MODULE_QUERY_SIZE;
    segs[2] = (rl_orbis_segment){ MODULE_QUERY_RO, RL_ORBIS_PAGE, (const uint8_t *)&read_only_size,
                                 sizeof read_only_size, RL_ORBIS_PROT_READ };
    const rl_orbis_image_segment ranges[] = {
        { CODE, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC },
        { DATA, 0x1000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE },
        { MODULE_QUERY_UNMAPPED, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ },
    };
    const rl_orbis_image images[] = { { .base = CODE, .segments = &ranges[0], .segment_count = 1 },
                                      { .base = DATA, .segments = &ranges[1], .segment_count = 2 } };
    const rl_orbis_import imports[] = {
        { SLOT_MISSING, UINT64_C(0x7fb28139a7f2b17a), "libkernel", "libkernel" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, 2, NULL, 0);
    p.gfx10 = true;
    p.entry = MODULE_QUERY_ENTRY;
    p.images = images;
    p.image_count = 2;
    p.segment_count = 3;
    run_args a = { &p, NULL };
    const char *const reasons[] = { NULL, "expected a 424-byte module info record", "expected module info flags 2",
                                   "address is outside all staged images", "module info record is not writable",
                                   "address is not mapped" };
    for (size_t i = 0; i < sizeof reasons / sizeof reasons[0]; i++) {
        memset(g_data + MODULE_QUERY_OUT - DATA, 0xa5, MODULE_QUERY_SIZE + 1);
        rl_st64(g_data, MODULE_QUERY_OUT - DATA, i == 1 ? UINT64_C(0x1000001a8) : MODULE_QUERY_SIZE);
        rl_st64(g_data, MODULE_QUERY_MODE - DATA, i);
        char out[4096];
        int status = in_child(run_it, &a, out, sizeof out);
        if (!i && status != 23)
            fputs(out, stderr);
        CHECK_EQ(status, i ? 70 : 23);
        if (i) {
            CHECK(strstr(out, "sceKernelGetModuleInfoFromAddr:") && strstr(out, reasons[i]));
        } else {
            const char *warning = "sceKernelGetModuleInfoFromAddr: other module info fields are not filled";
            const char *first = strstr(out, warning);
            CHECK(first && !strstr(first + 1, warning));
        }
    }
}

TEST(orbis_module_query_reports_image_and_caller_size_privately)
{
    const rl_orbis_image_segment main_segments[] = { { CODE, 0x400, RL_ORBIS_PROT_EXEC } };
    const rl_orbis_image_segment companion_segments[] = {
        { DATA + 0x100, 0x100, RL_ORBIS_PROT_READ },
        { DATA + 0x800, 0x100, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE },
    };
    const rl_orbis_image images[] = {
        { .base = CODE, .segments = main_segments, .segment_count = 1 },
        { .base = DATA, .segments = companion_segments, .segment_count = 2 },
    };
    static const struct { uint64_t nid; const char *reason; bool query; } cases[] = {
        { UINT64_C(0x4694092552938853), "module name/visibility", true },
        { UINT64_C(0xfd84d6faa5dcdc24), "libkernel text address/size", false },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        rl_orbis_segment segs[2];
        fill_segments(segs);
        const uint64_t size = UINT64_C(0xaabbccdd000001a8), query = DATA + 0x820;
        memcpy(g_data + 0x500, &size, sizeof size);
        memcpy(g_data + 0x520, &query, sizeof query);
        rl_orbis_import imp = { SLOT_MISSING, cases[i].nid, "libkernel", "libkernel" };
        rl_orbis_program p = make_program(segs, &imp, 1, NULL, 0);
        p.gfx10 = true;
        p.entry = CODE + 0x2a0;
        p.images = images;
        p.image_count = 2;
        T_SCOPED_DIR(dir);
        CHECK(t_scoped_dir_make(&dir, "orbis-module-stop-XXXXXX"));
        run_args a = { &p, dir.path };
        char out[4096];
        CHECK_EQ(in_child(run_it, &a, out, sizeof out), 70);
        CHECK(strstr(out, cases[i].reason) != NULL);
        CHECK(strstr(out, "aabbccdd000001a8") == NULL);
        CHECK(strstr(out, "staged image[1]") == NULL);
        DIR *files = opendir(dir.path);
        CHECK(files != NULL);
        unsigned reports = 0;
        struct dirent *e;
        while ((e = readdir(files))) {
            if (strncmp(e->d_name, "relift-stop-", 12) != 0)
                continue;
            char path[PATH_MAX + 256], text[16384];
            snprintf(path, sizeof path, "%s/%s", dir.path, e->d_name);
            struct stat st;
            CHECK_EQ(stat(path, &st), 0);
            CHECK_EQ(st.st_mode & 0777, 0600);
            FILE *f = fopen(path, "rb");
            CHECK(f != NULL);
            text[fread(text, 1, sizeof text - 1, f)] = 0;
            fclose(f);
            CHECK((strstr(text, "staged image[1] segment[1]") != NULL) == cases[i].query);
            CHECK((strstr(text, "caller st_size=0xaabbccdd000001a8") != NULL) == cases[i].query);
            reports++;
        }
        closedir(files);
        CHECK_EQ(reports, 1);
    }
}

TEST(orbis_report_unconfigured_user_profile_stops_are_private)
{
    check_selected_import_reports("sceUserServiceGetAgeLevel");
    check_selected_import_reports("sceUserServiceGetGamePresets");
}

static void miss_transfer(unsigned mode, const char *summary, int expected)
{
    bool matched = true;
    for (unsigned ps5 = 0; ps5 < 2; ps5++) {
        rl_orbis_segment segs[2];
        fill_segments(segs);
        g_data[0x48] = (uint8_t)mode;
        rl_orbis_import imp = { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" };
        rl_orbis_program p = make_program(segs, &imp, 1, NULL, 0);
        p.entry = MISS_ENTRY;
        p.gfx10 = ps5 != 0;
        T_SCOPED_DIR(dir);
        CHECK(t_scoped_dir_make(&dir, "orbis-miss-XXXXXX"));
        run_args args = { &p, dir.path };
        char out[16384];
        int status = in_child(run_it, &args, out, sizeof out);
        bool stopped = strstr(out, "orbis-unlifted") != NULL;
        if (status != expected || stopped != (summary != NULL) || (summary && !strstr(out, summary))) {
            fprintf(stderr, "PS%u miss mode %u: status %d, expected %d and %s\n%s", ps5 ? 5 : 4, mode, status,
                    expected, summary ? summary : "no stop", out);
            matched = false;
        }
    }
    CHECK(matched);
}

TEST(orbis_miss_transfer_computed_jump)
{
    miss_transfer(MISS_JUMP, "computed jump from 0x400792 to 0x400777", 70);
}

TEST(orbis_miss_transfer_computed_call)
{
    miss_transfer(MISS_CALL, "computed call from 0x400792 to 0x400777", 70);
}

TEST(orbis_miss_transfer_trampoline_return)
{
    miss_transfer(MISS_RET, "computed jump from 0x400792 to 0x400777", 70);
}

TEST(orbis_miss_transfer_host_return)
{
    miss_transfer(MISS_HOST_RET, "transfer to 0x400777 (site unknown)", 70);
}

TEST(orbis_miss_transfer_unreadable_stack)
{
    miss_transfer(MISS_BAD_SP, "computed jump from 0x400792 to 0x400777", 70);
}

TEST(orbis_miss_transfer_tail_import)
{
    miss_transfer(MISS_TAIL_IMPORT, NULL, 57);
}

TEST(orbis_a_host_call_to_an_unlifted_target_has_no_guest_site)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    uint64_t target = CODE + 0x777;
    memcpy(g_data + 0x40, &target, 8);
    rl_orbis_import imports[] = { { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" } };
    rl_orbis_program p = make_program(segs, imports, 1, NULL, 0);
    p.entry = CODE + 0x200;
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbisXXXXXX"));
    run_args a = { &p, dir.path };
    char out[4096];
    int st = in_child(run_it, &a, out, sizeof out);
    CHECK(st != 0 && st < 1000);
    CHECK(strstr(out, "orbis-unlifted") != NULL);
    CHECK(strstr(out, "transfer to 0x400777 (site unknown)") != NULL);
}

TEST(orbis_a_computed_call_to_a_lifted_entry_binds_through_the_table)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    uint64_t target = CODE + 0x380;
    memcpy(g_data + 0x40, &target, 8);
    rl_orbis_import imports[] = { { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" } };
    rl_orbis_program p = make_program(segs, imports, 1, NULL, 0);
    p.entry = CODE + 0x200;
    run_args a = { &p, NULL };
    char out[512];
    CHECK_EQ(in_child(run_it, &a, out, sizeof out), 107);
}

#endif

static rl_ctx *boot_profile(const char *app0, bool ps5)
{
    rl_orbis_set_bits(36);
    if ((ps5 ? rl_orbis_init_ps5_space(app0, false, 0) : rl_orbis_init(app0)) != 0)
        return NULL;
    if (rl_orbis_map_fixed(CODE, 0x4000, RL_ORBIS_PROT_READ) != 0 || rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE) != 0)
        return NULL;
    make_unit();
    const rl_unit *units[] = { &g_unit };
    rl_startup *tx = rl_startup_begin();
    if (rl_startup_flat(tx, CODE, CODE + 0x1000, units, 1, NULL) != 0)
        return NULL;
    rl_orbis_thread *t = rl_orbis_main_thread(0);
    if (!t)
        return NULL;
    if (rl_startup_commit(tx) != 0)
        return NULL;
    rl_orbis_install_hooks();
    rl_orbis_set_proc_param(0);
    return rl_orbis_thread_ctx(t);
}

static rl_ctx *boot(const char *app0) { return boot_profile(app0, false); }

static rl_ctx *g_c;

TEST(orbis_interrupts_and_ud2_do_not_resume)
{
    rl_ctx *c = boot(NULL);
    CHECK(c != NULL);
    for (uint32_t i = 0; i <= 256; i++) {
        uint32_t trap = i == 256 ? RL_X64_FAULT_BASE + 6 : RL_X64_INT_BASE + i;
        rl_common(c)->pend = (rl_pending){ 0 };
        CHECK_EQ(rl_x64_trap(c, rl_orbis_mem(), trap), RL_PENDING);
        CHECK_EQ(rl_common(c)->pend.kind, RL_PEND_EXIT_PROCESS);
        CHECK_EQ(rl_common(c)->pend.code, RL_EXIT_SOFTWARE);
    }
}

static uint64_t hle(const char *name, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    const rl_orbis_hle *h = NULL;
    for (size_t i = 0; i < rl_orbis_hle_count; i++)
        if (!strcmp(rl_orbis_hle_table[i].name, name))
            h = &rl_orbis_hle_table[i];
    if (!h)
        return 0xdeadbeefull;
    rl_orbis_call k = { .c = g_c, .mem = rl_orbis_mem(), .a = { a0, a1, a2, a3, a4, a5 } };
    return h->fn(&k);
}

#define H0(n) hle(n, 0, 0, 0, 0, 0, 0)
#define H1(n, a) hle(n, (a), 0, 0, 0, 0, 0)
#define H2(n, a, b) hle(n, (a), (b), 0, 0, 0, 0)
#define H3(n, a, b, c) hle(n, (a), (b), (c), 0, 0, 0)
#define H6(n, a, b, c, d, e, f) hle(n, (a), (b), (c), (d), (e), (f))

#ifndef _WIN32
static int raw_process_exit_child(void *arg)
{
    const bool ps5 = *(const bool *)arg;
    rl_ctx *c = boot_profile(NULL, ps5);
    if (!c)
        return 97;
    puts("entered raw exit fixture");
    fflush(stdout);
    c->r[RL_X64_RAX] = 1;
    c->r[RL_X64_RDI] = UINT64_C(0xfeedbeef0000042b);
    (void)rl_x64_trap(c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL);
    puts("returned from raw exit");
    return 99;
}

static void raw_process_exit_contract(bool ps5)
{
    char log[4096];
    const int status = in_child(raw_process_exit_child, &ps5, log, sizeof log);
    CHECK(strstr(log, "entered raw exit fixture") != NULL);
    if (status != 43)
        fputs(log, stderr);
    CHECK_EQ(status, 43);
    CHECK(strstr(log, "returned from raw exit") == NULL);
}

TEST(orbis_ps4_raw_process_exit) { raw_process_exit_contract(false); }
TEST(orbis_ps5_raw_process_exit) { raw_process_exit_contract(true); }

enum wave_exit_mode { WAVE_RETURN, WAVE_EXIT, WAVE_SIGNAL, WAVE_LOCKED };
static enum wave_exit_mode g_wave_exit;

#ifdef __linux__
static void *hold_wave_writer(void *arg)
{
    const uint64_t args[6] = { 0 };
    g_wave_lock_notify = *(const int *)arg;
    rl_orbis_wave_replacement(0xa033, RL_ORBIS_WAVE_DIRECT, args);
    return NULL;
}
#endif

static uint64_t wave_tail_entry(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    const uint64_t args[6] = { 0, 0, 0, 0, 0xbeef, 0x1234 };
    rl_orbis_wave_replacement(0xa011, RL_ORBIS_WAVE_DIRECT, args);
    rl_orbis_wave_finish(false);
    rl_orbis_wave_replacement(0xa022, RL_ORBIS_WAVE_DIRECT, args);
    fputs("wave-fixture-stdout-tail", stdout);
    fputs("wave-fixture-stderr-tail", stderr);
#ifdef __linux__
    int ready[2];
    if (g_wave_exit == WAVE_LOCKED) {
        pthread_t worker;
        char marker;
        alarm(5);
        if (pipe(ready) || pthread_create(&worker, NULL, hold_wave_writer, &ready[1]) ||
            read(ready[0], &marker, 1) != 1 || marker != 'L')
            return rl_guest_fatal(c, "test", "wave writer did not acquire the report lock");
    }
#endif
    if (g_wave_exit == WAVE_EXIT || g_wave_exit == WAVE_LOCKED) {
        rl_orbis_exit(37);
        return rl_guest_fatal(c, "test", "process exit returned");
    }
    if (g_wave_exit == WAVE_SIGNAL) {
        rl_orbis_call k = { .c = c };
        if (rl_orbis_signal_post(rl_orbis_self(), 15, false) || !rl_orbis_signal_take(&k))
            return rl_guest_fatal(c, "test", "signal not pending");
        rl_orbis_signal_finish(&k);
        return rl_guest_fatal(c, "test", "fatal signal returned");
    }
    c->pend.kind = RL_PEND_RETURN;
    return RL_PENDING;
}

static int wave_tail_child(void *arg)
{
    static char output[4096], error[4096];
    if (setvbuf(stdout, output, _IOFBF, sizeof output) || setvbuf(stderr, error, _IOFBF, sizeof error))
        return 98;
    int status = run_it(arg);
    rl_orbis_wave_end();
    return rl_finish_main(status);
}

static void wave_tail_contract(enum wave_exit_mode mode, int expected)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-wave-tail-XXXXXX"));
    char path[PATH_MAX + 32], out[8192];
    snprintf(path, sizeof path, "%s/wave", dir.path);
    g_wave_exit = mode;
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_program p = make_program(segs, NULL, 0, NULL, 0);
    p.gfx10 = true;
    const rl_fn_entry entry = { CODE, 0x10, 0, wave_tail_entry };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    run_args a = { &p, dir.path };
    CHECK_EQ(setenv("RELIFT_ORBIS_WAVE_REPORT", path, 1), 0);
    const int status = in_child(wave_tail_child, &a, out, sizeof out);
    unsetenv("RELIFT_ORBIS_WAVE_REPORT");
    if (status != expected)
        fputs(out, stderr);
    CHECK_EQ(status, expected);
    CHECK(strstr(out, "wave-fixture-stdout-tail"));
    CHECK(strstr(out, "wave-fixture-stderr-tail"));
    if (mode == WAVE_LOCKED) {
        CHECK(strstr(out, "wave report may be incomplete"));
        return;
    }
    FILE *file = fopen(path, "r");
    CHECK(file != NULL);
    char report[8192];
    report[fread(report, 1, sizeof report - 1, file)] = 0;
    CHECK_EQ(fclose(file), 0);
    const char *first = strstr(report, "builder direct packet a011");
    CHECK(first != NULL);
    const char *summary = strstr(first, "submits 0 incomplete 1");
    CHECK(summary != NULL);
    const char *tail = strstr(summary, "builder direct packet a022 a4 000000000000beef a5 0000000000001234\n");
    CHECK(tail != NULL);
    CHECK(!strstr(tail + 1, "builder direct packet a022"));
}

TEST(orbis_wave_tail_process_exit) { wave_tail_contract(WAVE_EXIT, 37); }
TEST(orbis_wave_tail_default_signal) { wave_tail_contract(WAVE_SIGNAL, 143); }
TEST(orbis_wave_tail_program_return) { wave_tail_contract(WAVE_RETURN, 1); }
#ifdef __linux__
TEST(orbis_wave_tail_reports_held_lock) { wave_tail_contract(WAVE_LOCKED, 37); }
#endif
#endif

static int raw_thr_self(uint64_t address)
{
    g_c->r[RL_X64_RAX] = 432;
    g_c->r[RL_X64_RDI] = address;
    g_c->cf = 1;
    return rl_x64_trap(g_c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL);
}

static void raw_thr_self_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t out = DATA + 0x101;
    const uint8_t guard = 0xa5;
    const uint64_t sentinel = UINT64_MAX;
    CHECK(rl_orbis_write(out - 1, &guard, 1));
    CHECK(rl_orbis_write(out, &sentinel, sizeof sentinel));
    CHECK(rl_orbis_write(out + sizeof sentinel, &guard, 1));
    CHECK_EQ(raw_thr_self(out), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 0);
    const uint64_t id = rl_orbis_ld64(out);
    CHECK(id >= 10002 && id <= INT32_MAX);
    if (ps5)
        CHECK_EQ(H0("scePthreadGetthreadid"), id);
    uint8_t byte = 0;
    CHECK(rl_orbis_read(out - 1, &byte, 1));
    CHECK_EQ(byte, guard);
    CHECK(rl_orbis_read(out + sizeof sentinel, &byte, 1));
    CHECK_EQ(byte, guard);
    CHECK_EQ(raw_thr_self(out + 16), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(rl_orbis_ld64(out + 16), id);
    for (unsigned i = 0; i < 2; ++i) {
        CHECK_EQ(raw_thr_self(i ? CODE : 0), RL_OK);
        CHECK_EQ(g_c->cf, 1);
        CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EFAULT);
    }
}

TEST(orbis_ps5_raw_thr_self_stores_the_current_id) { raw_thr_self_contract(true); }
TEST(orbis_ps4_raw_thr_self_stores_the_current_id) { raw_thr_self_contract(false); }

static int indirect_syscall(uint32_t entry, uint32_t target, uint64_t a0, uint64_t timeout, uint64_t stack)
{
    g_c->r[RL_X64_RAX] = entry;
    g_c->r[RL_X64_RDI] = target;
    g_c->r[RL_X64_RSI] = a0;
    g_c->r[RL_X64_RDX] = 0;
    g_c->r[RL_X64_R10] = 0;
    g_c->r[RL_X64_R8] = 0;
    g_c->r[RL_X64_R9] = timeout;
    g_c->r[RL_X64_RSP] = stack;
    g_c->cf = 1;
    return rl_x64_trap(g_c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL);
}

static void indirect_syscall_contract(bool ps5, uint32_t entry)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t guest_sp = g_c->r[RL_X64_RSP];
    const uint64_t out = DATA + 0x100;
    const uint64_t stack = DATA + 0x200;
    const uint64_t timeout = DATA + 0x300;
    CHECK_EQ(indirect_syscall(entry, 432, out, 0, UINT64_MAX), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 0);
    CHECK(rl_orbis_ld64(out) >= 10002 && rl_orbis_ld64(out) <= INT32_MAX);
    const uint64_t handler[4] = { CODE + 0x300, 0, 0, 0 };
    CHECK(rl_orbis_write(out + 16, handler, sizeof handler));
    CHECK_EQ(H3("sigaction", 12, out + 16, 0), 0);
    g_handler_hits = 0;
    CHECK_EQ(indirect_syscall(entry, entry, 0, 0, guest_sp), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_ENOSYS);
    CHECK_EQ(g_handler_hits, 1);
    CHECK_EQ(g_handler_sig, 12);
    const uint64_t zero[2] = { 0, 0 };
    const uint64_t frame[2] = { UINT64_MAX, 0 };
    CHECK(rl_orbis_write(timeout, zero, sizeof zero));
    CHECK(rl_orbis_write(stack, frame, sizeof frame));
    CHECK_EQ(indirect_syscall(entry, 522, 0, timeout, stack), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 0);
    CHECK(rl_orbis_write(stack + 8, &timeout, sizeof timeout));
    CHECK_EQ(indirect_syscall(entry, 522, 0, timeout, stack), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_ENOSYS);
    CHECK_EQ(indirect_syscall(entry, 522, 0, timeout, UINT64_MAX - 3), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EFAULT);
}

TEST(orbis_ps5_indirect_syscall) { indirect_syscall_contract(true, 0); }
TEST(orbis_ps4_indirect_syscall) { indirect_syscall_contract(false, 0); }
TEST(orbis_ps5_indirect_syscall_quad) { indirect_syscall_contract(true, 198); }
TEST(orbis_ps4_indirect_syscall_quad) { indirect_syscall_contract(false, 198); }

static int raw_pread(uint64_t fd, uint64_t out, uint64_t count, uint64_t offset)
{
    g_c->r[RL_X64_RAX] = 475;
    g_c->r[RL_X64_RDI] = fd;
    g_c->r[RL_X64_RSI] = out;
    g_c->r[RL_X64_RDX] = count;
    g_c->r[RL_X64_R10] = offset;
    g_c->cf = 1;
    return rl_x64_trap(g_c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL);
}

static void raw_pread_contract(bool ps5)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-pread-XXXXXX"));
    char path[PATH_MAX];
    CHECK(snprintf(path, sizeof path, "%s/input", dir.path) < (int)sizeof path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fwrite("abcdef", 1, 6, f), 6);
    CHECK_EQ(fclose(f), 0);
    g_c = boot_profile(dir.path, ps5);
    CHECK(g_c != NULL);
    CHECK(rl_orbis_write(DATA, "/app0/input", sizeof "/app0/input"));
    uint64_t fd = H3("sceKernelOpen", DATA, 0, 0);
    CHECK(fd >= 3 && fd < 1024);
    uint64_t out = DATA + 0x100;
    CHECK(rl_orbis_write(out, "!!!!!!", 6));
    CHECK_EQ(raw_pread(fd, out, 6, 4), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 2);
    char buf[6];
    CHECK(rl_orbis_read(out, buf, sizeof buf));
    CHECK(!memcmp(buf, "ef!!!!", sizeof buf));
    CHECK_EQ(H3("sceKernelRead", fd, out, 1), 1);
    CHECK(rl_orbis_read(out, buf, sizeof buf));
    CHECK(!memcmp(buf, "af!!!!", sizeof buf));
    CHECK_EQ(raw_pread(fd, out, 6, 6), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 0);
    CHECK_EQ(raw_pread(fd, out, 1, UINT64_MAX), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EINVAL);
    CHECK_EQ(raw_pread(fd, CODE, 1, 0), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EFAULT);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
    CHECK_EQ(raw_pread(fd, out, 1, 0), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EBADF);
    CHECK(rl_orbis_write(DATA, "/app0", sizeof "/app0"));
    fd = H3("sceKernelOpen", DATA, 0x20000, 0);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(raw_pread(fd, out, 1, 0), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EISDIR);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
}

TEST(orbis_ps5_raw_pread_preserves_position_and_reports_bsd_errors) { raw_pread_contract(true); }
TEST(orbis_ps4_raw_pread_preserves_position_and_reports_bsd_errors) { raw_pread_contract(false); }

#ifndef _WIN32
static int run_counts_program(void *a)
{
    return rl_finish_main(run_it(a));
}

static uint64_t raw_counts_program(rl_ctx *c, uint8_t *mem)
{
    for (unsigned i = 0; i < 2; ++i) {
        c->r[RL_X64_RAX] = 89;
        c->r[RL_X64_RDI] = UINT64_C(0xabcdef9876543210);
        if (rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL) != RL_OK || c->cf)
            return rl_guest_fatal(c, "test", "getdtablesize failed");
    }
    if (rl_orbis_ld64(DATA)) {
        c->r[RL_X64_RAX] = 998;
        c->r[RL_X64_RDI] = 0;
        return rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL);
    }
    c->r[RL_X64_RDI] = 42;
    CALL_SLOT(SLOT_EXIT, CODE + 8, CODE);
    return rl_guest_fatal(c, "test", "_exit returned");
}

TEST(orbis_raw_syscall_counts_are_private_and_opt_in)
{
    const struct { bool enabled, stop; } cases[] = {{false, true}, {true, false}, {true, true}};
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        T_SCOPED_DIR(dir);
        CHECK(t_scoped_dir_make(&dir, "orbis-syscall-counts-XXXXXX"));
        rl_orbis_segment segs[2];
        fill_segments(segs);
        const rl_orbis_import exit_import = { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" };
        rl_orbis_program p = make_program(segs, &exit_import, 1, NULL, 0);
        const rl_fn_entry entry = { CODE, 0x10, 0, raw_counts_program };
        g_unit.fns = &entry;
        g_unit.fn_count = 1;
        p.gfx10 = true;
        rl_st64(g_data, 0, cases[i].stop);
        run_args a = { &p, dir.path };
        const char *env = "RELIFT_ORBIS_SYSCALL_COUNTS";
        CHECK_EQ(setenv(env, cases[i].enabled ? "1" : "0", 1), 0);
        char out[4096];
        int status = in_child(run_counts_program, &a, out, sizeof out);
        unsetenv(env);
        CHECK_EQ(status, cases[i].stop ? 1 : 42);
        if (cases[i].stop)
            CHECK(strstr(out, "unimplemented syscall 998"));
        CHECK(!strstr(out, "abcdef9876543210"));
        CHECK(!strstr(out, "89\t2"));
        DIR *files = opendir(dir.path);
        CHECK(files != NULL);
        unsigned reports = 0;
        struct dirent *e;
        while ((e = readdir(files))) {
            if (strncmp(e->d_name, "relift-syscall-counts-", sizeof "relift-syscall-counts-" - 1))
                continue;
            char path[PATH_MAX + 256], text[256];
            snprintf(path, sizeof path, "%s/%s", dir.path, e->d_name);
            struct stat st;
            CHECK_EQ(stat(path, &st), 0);
            CHECK_EQ(st.st_mode & 0777, 0600);
            FILE *f = fopen(path, "rb");
            CHECK(f != NULL);
            text[fread(text, 1, sizeof text - 1, f)] = '\0';
            fclose(f);
            CHECK(!strcmp(text, cases[i].stop
                ? "# Raw syscall traps only; imported library calls are not counted.\nnumber\tcount\n89\t2\n998\t1\n"
                : "# Raw syscall traps only; imported library calls are not counted.\nnumber\tcount\n89\t2\n"));
            ++reports;
        }
        closedir(files);
        CHECK_EQ(reports, cases[i].enabled ? 1 : 0);
    }
}
#endif

static int raw_gettimeofday(uint64_t tv, uint64_t tz)
{
    g_c->r[RL_X64_RAX] = 116;
    g_c->r[RL_X64_RDI] = tv;
    g_c->r[RL_X64_RSI] = tz;
    g_c->cf = 1;
    return rl_x64_trap(g_c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL);
}

static void raw_gettimeofday_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    CHECK_EQ(raw_gettimeofday(0, 0), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 0);
    const uint64_t tz = DATA + 0x100;
    const uint64_t sentinel = UINT64_C(0xa1b2c3d4e5f60718);
    CHECK(rl_orbis_write(tz, &sentinel, sizeof sentinel));
    CHECK(rl_orbis_write(tz + 8, &sentinel, sizeof sentinel));
    CHECK_EQ(raw_gettimeofday(0, tz), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(rl_orbis_ld64(tz), 0);
    CHECK_EQ(rl_orbis_ld64(tz + 8), sentinel);
    CHECK(rl_orbis_write(DATA + 16, &sentinel, sizeof sentinel));
    CHECK_EQ(raw_gettimeofday(DATA, 0), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK(rl_orbis_ld64(DATA) > 0);
    CHECK(rl_orbis_ld64(DATA + 8) < 1000000);
    CHECK_EQ(rl_orbis_ld64(DATA + 16), sentinel);
    CHECK(rl_orbis_write(tz, &sentinel, sizeof sentinel));
    CHECK_EQ(raw_gettimeofday(CODE, tz), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EFAULT);
    CHECK_EQ(rl_orbis_ld64(tz), sentinel);
    const uint64_t zero = 0;
    CHECK(rl_orbis_write(DATA, &zero, sizeof zero));
    CHECK_EQ(raw_gettimeofday(DATA, CODE), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EFAULT);
    CHECK(rl_orbis_ld64(DATA) > 0);
    CHECK_EQ(raw_gettimeofday(DATA, tz), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(rl_orbis_ld64(tz), 0);
}

TEST(orbis_ps5_raw_gettimeofday_uses_independent_bsd_outputs) { raw_gettimeofday_contract(true); }
TEST(orbis_ps4_raw_gettimeofday_uses_independent_bsd_outputs) { raw_gettimeofday_contract(false); }

static int raw_fd_call(uint64_t nr, uint64_t fd)
{
    g_c->r[RL_X64_RAX] = nr;
    g_c->r[RL_X64_RDI] = fd;
    g_c->cf = 1;
    return rl_x64_trap(g_c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL);
}

static void raw_fd_contract(bool ps5)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-raw-fd-XXXXXX"));
    char path[PATH_MAX];
    CHECK(snprintf(path, sizeof path, "%s/input", dir.path) < (int)sizeof path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fwrite("fixture", 1, 7, f), 7);
    CHECK_EQ(fclose(f), 0);
    g_c = boot_profile(dir.path, ps5);
    CHECK(g_c != NULL);
    CHECK_EQ(raw_fd_call(89, 0), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    const uint64_t limit = g_c->r[RL_X64_RAX];
    CHECK_EQ(limit, 1024);
    CHECK(rl_orbis_write(DATA, "/app0/input", sizeof "/app0/input"));
    const uint64_t fd = H3("sceKernelOpen", DATA, 0, 0);
    CHECK(fd < limit);
    CHECK_EQ(raw_fd_call(95, fd), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 0);
    CHECK_EQ(raw_fd_call(6, fd), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 0);
    CHECK_EQ(raw_fd_call(6, fd), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EBADF);
    CHECK_EQ(raw_fd_call(95, fd), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EBADF);
    CHECK_EQ(raw_fd_call(95, limit), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EBADF);
    CHECK_EQ(H3("sceKernelOpen", DATA, 0, 0), fd);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
}

TEST(orbis_ps5_raw_fd_reports_table_limit_syncs_and_releases_file) { raw_fd_contract(true); }
TEST(orbis_ps4_raw_fd_reports_table_limit_syncs_and_releases_file) { raw_fd_contract(false); }

static bool raw_io_result(uint64_t nr, uint64_t fd, uint64_t buf, uint64_t count, uint64_t off, int64_t expected)
{
    g_c->r[RL_X64_RAX] = nr;
    g_c->r[RL_X64_RDI] = fd;
    g_c->r[RL_X64_RSI] = buf;
    g_c->r[RL_X64_RDX] = count;
    g_c->r[RL_X64_R10] = off;
    g_c->cf = expected >= 0;
    return rl_x64_trap(g_c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL) == RL_OK &&
           g_c->cf == (expected < 0) && g_c->r[RL_X64_RAX] == (uint64_t)(expected < 0 ? -expected : expected);
}

static int positioned_fixture_open(const char *path, int mode)
{
#ifdef _WIN32
    return _open(path, mode | _O_BINARY | _O_NOINHERIT);
#else
    return open(path, mode | O_CLOEXEC);
#endif
}

static void raw_positioned_contract(bool ps5, uint32_t nr)
{
    const bool output = nr != 289, vector = nr != 476;
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-positioned-XXXXXX"));
    char path[PATH_MAX];
    CHECK(snprintf(path, sizeof path, "%s/data", dir.path) < (int)sizeof path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fwrite("ABCDE", 1, 5, f), 5);
    CHECK_EQ(fclose(f), 0);
    g_c = boot_profile(dir.path, ps5);
    CHECK(g_c != NULL);
    const int host = positioned_fixture_open(path, output ? O_WRONLY : O_RDONLY);
    CHECK(host >= 0);
    const int fd = rl_orbis_fd_install(host, output, NULL, NULL);
    CHECK_EQ(fd, 3);
    CHECK(raw_io_result(41, fd, 0, 0, 0, 4));
    CHECK(raw_io_result(478, 4, 2, 0, 0, 2));
    const uint64_t first = DATA + 0x100, second = DATA + 0x200, vec = DATA + 0x300;
    const uint64_t iov[] = { first, 2, second, nr == 290 ? 2 : 3 };
    CHECK(rl_orbis_write(vec, iov, sizeof iov));
    CHECK(rl_orbis_write(first, "xy!!!", 5));
    CHECK(rl_orbis_write(second, "!!!!!", 5));
    const uint64_t buffer = vector ? vec : first;
    CHECK(raw_io_result(nr, fd, buffer, 2, 1, nr == 476 ? 2 : 4));
    CHECK(raw_io_result(478, fd, 0, 1, 0, 2));
    CHECK(raw_io_result(478, 4, 0, 1, 0, 2));
    char got[5];
    if (!output) {
        CHECK(raw_io_result(nr, fd, buffer, 2, UINT64_C(0x100000001), 0));
        CHECK(rl_orbis_read(first, got, sizeof got));
        CHECK(!memcmp(got, "BC!!!", sizeof got));
        CHECK(rl_orbis_read(second, got, sizeof got));
        CHECK(!memcmp(got, "DE!!!", sizeof got));
    }
    CHECK(raw_io_result(nr, fd, buffer, 2, UINT64_MAX, -RL_ORBIS_EINVAL));
    CHECK_EQ(rl_orbis_fd_close(4), 0);
    CHECK_EQ(rl_orbis_fd_close(fd), 0);
    const int denied_host = positioned_fixture_open(path, output ? O_RDONLY : O_WRONLY);
    CHECK(denied_host >= 0);
    const int denied = rl_orbis_fd_install(denied_host, !output, NULL, NULL);
    CHECK_EQ(denied, fd);
    CHECK(raw_io_result(nr, denied, buffer, 2, 0, -RL_ORBIS_EBADF));
    CHECK_EQ(rl_orbis_fd_close(denied), 0);
    CHECK(raw_io_result(nr, fd, buffer, 2, 0, -RL_ORBIS_EBADF));
    f = fopen(path, "rb");
    CHECK(f != NULL);
    CHECK_EQ(fread(got, 1, sizeof got, f), sizeof got);
    CHECK(!memcmp(got, nr == 290 ? "Axy!!" : output ? "AxyDE" : "ABCDE", sizeof got));
    CHECK_EQ(fgetc(f), EOF);
    CHECK_EQ(fclose(f), 0);
}

TEST(orbis_ps4_raw_positioned_preadv) { raw_positioned_contract(false, 289); }
TEST(orbis_ps4_raw_positioned_pwrite) { raw_positioned_contract(false, 476); }
TEST(orbis_ps5_raw_positioned_preadv) { raw_positioned_contract(true, 289); }
TEST(orbis_ps5_raw_positioned_pwrite) { raw_positioned_contract(true, 476); }
TEST(orbis_ps4_raw_positioned_pwritev) { raw_positioned_contract(false, 290); }
TEST(orbis_ps5_raw_positioned_pwritev) { raw_positioned_contract(true, 290); }

static void raw_scheduler_yield_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    rl_orbis_set_errno(RL_ORBIS_EEXIST);
    CHECK(raw_io_result(321, UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX, 0));
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EEXIST);
}

TEST(orbis_ps4_raw_scheduler_yield_contract) { raw_scheduler_yield_contract(false); }
TEST(orbis_ps5_raw_scheduler_yield_contract) { raw_scheduler_yield_contract(true); }

static void raw_ksem_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = DATA + 0x100;
    const uint64_t sent = UINT64_C(0xfedcba9876543210);
    CHECK(rl_orbis_write(p, &sent, sizeof sent));
    CHECK(rl_orbis_write(p + 16, &sent, sizeof sent));
    CHECK(raw_io_result(404, p, 1, 0, 0, 0));
    const uint64_t fd = rl_orbis_ld64(p);
    CHECK_EQ(fd, 3);
    CHECK(raw_io_result(92, fd, 1, 0, 0, 1));
    CHECK(raw_io_result(407, fd, p + 16, 0, 0, 0));
    CHECK_EQ(rl_orbis_ld64(p + 16), UINT64_C(0xfedcba9800000001));
    CHECK(raw_io_result(403, fd, 0, 0, 0, 0));
    CHECK(raw_io_result(403, fd, 0, 0, 0, -RL_ORBIS_EAGAIN));
    CHECK(raw_io_result(401, fd, 0, 0, 0, 0));
    CHECK(raw_io_result(41, fd, 0, 0, 0, 4));
    CHECK(raw_io_result(403, 4, 0, 0, 0, 0));
    CHECK(raw_io_result(403, fd, 0, 0, 0, -RL_ORBIS_EAGAIN));
    CHECK(raw_io_result(407, fd, UINT64_MAX, 0, 0, -RL_ORBIS_EFAULT));
    CHECK(raw_io_result(408, fd, 0, 0, 0, 0));
    CHECK(raw_io_result(401, 4, 0, 0, 0, -RL_ORBIS_EINVAL));
    CHECK(raw_io_result(6, 4, 0, 0, 0, 0));
    CHECK(raw_io_result(404, UINT64_MAX, 1, 0, 0, -RL_ORBIS_EFAULT));
    CHECK(raw_io_result(404, p, (uint64_t)INT32_MAX + 1, 0, 0, -RL_ORBIS_EINVAL));
    CHECK(raw_io_result(404, p, INT32_MAX, 0, 0, 0));
    CHECK_EQ(rl_orbis_ld64(p), fd);
    CHECK(raw_io_result(401, fd, 0, 0, 0, -RL_ORBIS_EOVERFLOW));
    CHECK(raw_io_result(408, fd, 0, 0, 0, 0));
}

static void raw_ksem_rejects_nonspecial_fd(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = DATA + 0x100;
    const bool post = raw_io_result(401, 1, 0, 0, 0, -RL_ORBIS_EINVAL);
    const bool wait = raw_io_result(403, 1, 0, 0, 0, -RL_ORBIS_EINVAL);
    const bool value = raw_io_result(407, 1, p, 0, 0, -RL_ORBIS_EINVAL);
    const bool destroy = raw_io_result(408, 1, 0, 0, 0, -RL_ORBIS_EINVAL);
    CHECK(post && wait && value && destroy);
}

TEST(orbis_ps4_raw_ksem_contract) { raw_ksem_contract(false); }
TEST(orbis_ps5_raw_ksem_contract) { raw_ksem_contract(true); }
TEST(orbis_ps4_raw_ksem_rejects_nonspecial_fd) { raw_ksem_rejects_nonspecial_fd(false); }
TEST(orbis_ps5_raw_ksem_rejects_nonspecial_fd) { raw_ksem_rejects_nonspecial_fd(true); }

static void raw_ksem_wait_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = DATA + 0x100;
    CHECK(raw_io_result(404, p, 1, 0, 0, 0));
    const uint64_t fd = rl_orbis_ld64(p);
    CHECK(raw_io_result(402, fd, 0, 0, 0, 0));
    CHECK(raw_io_result(403, fd, 0, 0, 0, -RL_ORBIS_EAGAIN));
    CHECK(raw_io_result(402, 1, 0, 0, 0, -RL_ORBIS_EINVAL));
    CHECK(raw_io_result(408, fd, 0, 0, 0, 0));
    CHECK(raw_io_result(402, fd, 0, 0, 0, -RL_ORBIS_EINVAL));
}

static void raw_ksem_timedwait_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = DATA + 0x100;
    const int64_t expired[2] = { 0, 0 }, invalid[2] = { 0, INT64_C(1000000000) };
    CHECK(rl_orbis_write(p + 16, expired, sizeof expired));
    CHECK(rl_orbis_write(p + 32, invalid, sizeof invalid));
    CHECK(raw_io_result(404, p, 2, 0, 0, 0));
    const uint64_t fd = rl_orbis_ld64(p);
    CHECK(raw_io_result(441, fd, p + 16, 0, 0, 0));
    CHECK(raw_io_result(441, fd, 0, 0, 0, 0));
    CHECK(raw_io_result(441, fd, p + 16, 0, 0, -RL_ORBIS_ETIMEDOUT));
    CHECK(raw_io_result(441, 1, UINT64_MAX, 0, 0, -RL_ORBIS_EFAULT));
    CHECK(raw_io_result(441, 1, p + 32, 0, 0, -RL_ORBIS_EINVAL));
    CHECK(raw_io_result(441, 1, p + 16, 0, 0, -RL_ORBIS_EINVAL));
    CHECK(raw_io_result(408, fd, 0, 0, 0, 0));
}

TEST(orbis_ps4_raw_ksem_wait_contract) { raw_ksem_wait_contract(false); }
TEST(orbis_ps5_raw_ksem_wait_contract) { raw_ksem_wait_contract(true); }
TEST(orbis_ps4_raw_ksem_timedwait_contract) { raw_ksem_timedwait_contract(false); }
TEST(orbis_ps5_raw_ksem_timedwait_contract) { raw_ksem_timedwait_contract(true); }

static bool ksem_test_time_after(const uint64_t prev[2])
{
    const uint64_t start = rl_clock_ns();
    do {
        struct timespec ts;
        if (timespec_get(&ts, TIME_UTC) != TIME_UTC)
            return false;
        if ((uint64_t)ts.tv_sec > prev[0] || ((uint64_t)ts.tv_sec == prev[0] && (uint64_t)ts.tv_nsec > prev[1]))
            return true;
    } while (rl_clock_ns() - start < UINT64_C(1000000000));
    return false;
}

static bool ksem_test_time_gt(const uint64_t a[2], const uint64_t b[2])
{
    return a[0] > b[0] || (a[0] == b[0] && a[1] > b[1]);
}

static void raw_ksem_stat_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = DATA + 0x100, st = p + 0x80;
    CHECK(raw_io_result(404, p, 1, 0, 0, 0));
    const uint64_t fd = rl_orbis_ld64(p), guard = UINT64_C(0x76543210abcdefde);
    CHECK(rl_orbis_write(st + 120, &guard, sizeof guard));
    CHECK(raw_io_result(189, fd, st, 0, 0, 0));
    CHECK_EQ(rl_orbis_ld64(st + 120), guard);
    CHECK_EQ(rl_orbis_ld64(st + 8) & UINT16_C(0170000), 0100000);
    uint64_t initial[12], post[12], wait[12];
    CHECK(rl_orbis_read(st + 24, initial, sizeof initial));
    CHECK_EQ(initial[0], initial[2]);
    CHECK_EQ(initial[2], initial[4]);
    CHECK_EQ(initial[4], initial[10]);
    CHECK_EQ(initial[1], initial[3]);
    CHECK_EQ(initial[3], initial[5]);
    CHECK_EQ(initial[5], initial[11]);
    CHECK(ksem_test_time_after(initial + 4));
    CHECK(raw_io_result(401, fd, 0, 0, 0, 0));
    CHECK(raw_io_result(189, fd, st, 0, 0, 0));
    CHECK(rl_orbis_read(st + 24, post, sizeof post));
    CHECK(ksem_test_time_gt(post + 4, initial + 4));
    CHECK(!memcmp(post, initial, 4 * sizeof *initial));
    CHECK(ksem_test_time_after(post + 4));
    CHECK(raw_io_result(402, fd, 0, 0, 0, 0));
    CHECK(raw_io_result(189, fd, st, 0, 0, 0));
    CHECK(rl_orbis_read(st + 24, wait, sizeof wait));
    CHECK(ksem_test_time_gt(wait, post + 4));
    CHECK(!memcmp(wait + 2, post + 2, 10 * sizeof *post));
    CHECK(raw_io_result(189, fd, CODE, 0, 0, -RL_ORBIS_EFAULT));
    CHECK(raw_io_result(408, fd, 0, 0, 0, 0));
    CHECK(raw_io_result(189, fd, st, 0, 0, -RL_ORBIS_EBADF));
}

TEST(orbis_ps4_raw_ksem_stat) { raw_ksem_stat_contract(false); }
TEST(orbis_ps5_raw_ksem_stat) { raw_ksem_stat_contract(true); }

#ifndef _WIN32
struct raw_ksem_worker {
    uint64_t fd;
    atomic_bool done;
    bool acquired;
};

static void *raw_ksem_wait_worker(void *arg)
{
    struct raw_ksem_worker *w = arg;
    rl_ctx c = { 0 };
    c.r[RL_X64_RAX] = 402;
    c.r[RL_X64_RDI] = w->fd;
    w->acquired = rl_x64_trap(&c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL) == RL_OK &&
                  !c.cf && c.r[RL_X64_RAX] == 0;
    atomic_store(&w->done, true);
    return NULL;
}

static void raw_ksem_concurrent_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = DATA + 0x100;
    CHECK(raw_io_result(404, p, 0, 0, 0, 0));
    const uint64_t fd = rl_orbis_ld64(p), alias = fd + 1;
    CHECK(raw_io_result(41, fd, 0, 0, 0, (int64_t)alias));
    static struct raw_ksem_worker w;
    w.fd = fd;
    w.acquired = false;
    atomic_store(&w.done, false);
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, NULL, raw_ksem_wait_worker, &w), 0);
    uint64_t start = rl_clock_ns();
    while (!rl_orbis_ksem_waiters((int)alias) && !atomic_load(&w.done) &&
           rl_clock_ns() - start < UINT64_C(2000000000))
        rl_host_yield();
    const bool parked = rl_orbis_ksem_waiters((int)alias) == 1;
    const bool busy = parked && raw_io_result(408, alias, 0, 0, 0, -RL_ORBIS_EBUSY);
    const bool closed = busy && raw_io_result(6, fd, 0, 0, 0, 0);
    const bool posted = raw_io_result(401, alias, 0, 0, 0, 0);
    start = rl_clock_ns();
    while (!atomic_load(&w.done) && rl_clock_ns() - start < UINT64_C(1000000000))
        rl_host_yield();
    const bool woke = atomic_load(&w.done);
    if (posted && !woke)
        rl_orbis_wake_event();
    CHECK(posted || woke);
    CHECK_EQ(pthread_join(thread, NULL), 0);
    CHECK(parked);
    CHECK(busy);
    CHECK(closed);
    CHECK(woke);
    CHECK(w.acquired);
    CHECK(raw_io_result(403, alias, 0, 0, 0, -RL_ORBIS_EAGAIN));
    CHECK(raw_io_result(408, alias, 0, 0, 0, 0));
}

TEST(orbis_ps4_raw_ksem_concurrent_contract) { raw_ksem_concurrent_contract(false); }
TEST(orbis_ps5_raw_ksem_concurrent_contract) { raw_ksem_concurrent_contract(true); }

struct raw_ksem_sender {
    rl_orbis_thread *target;
    int fd;
    int result;
};

static void *raw_ksem_send_signal(void *arg)
{
    struct raw_ksem_sender *sender = arg;
    const uint64_t start = rl_clock_ns();
    while (!rl_orbis_ksem_waiters(sender->fd) && rl_clock_ns() - start < UINT64_C(2000000000))
        rl_host_yield();
    sender->result = rl_orbis_ksem_waiters(sender->fd) ? rl_orbis_signal_post(sender->target, 30, true) : -1;
    return NULL;
}

static void raw_ksem_signal_contract(bool ps5, bool restart)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = DATA + 0x100;
    CHECK(raw_io_result(404, p, 0, 0, 0, 0));
    const uint64_t fd = rl_orbis_ld64(p);
    struct timespec now;
    CHECK_EQ(timespec_get(&now, TIME_UTC), TIME_UTC);
    const int64_t deadline[2] = { (int64_t)now.tv_sec + 4, now.tv_nsec };
    const uint64_t action[4] = { restart ? KSEM_RESTART_HANDLER : CODE + 0x300, restart ? 2 : 0, 0, 0 };
    CHECK(rl_orbis_write(p + 16, deadline, sizeof deadline));
    CHECK(rl_orbis_write(p + 32, action, sizeof action));
    CHECK(raw_io_result(416, 30, p + 32, 0, 0, 0));
    g_handler_hits = 0;
    g_ksem_restart_destroy = -1;
    g_ksem_restart_fd = fd;
    struct raw_ksem_sender sender = { rl_orbis_self(), (int)fd, -1 };
    CHECK(sender.target != NULL);
    pthread_t peer;
    CHECK_EQ(pthread_create(&peer, NULL, raw_ksem_send_signal, &sender), 0);
    const bool returned = raw_io_result(441, fd, p + 16, 0, 0, restart ? 0 : -RL_ORBIS_EINTR);
    CHECK_EQ(pthread_join(peer, NULL), 0);
    CHECK_EQ(sender.result, 0);
    if (restart) {
        CHECK_EQ(g_ksem_restart_destroy, 0);
        CHECK_EQ(rl_orbis_ld64(p + 64), fd);
    } else {
        CHECK_EQ(g_handler_hits, 1);
    }
    CHECK(returned);
    CHECK(raw_io_result(403, fd, 0, 0, 0, -RL_ORBIS_EAGAIN));
    CHECK(raw_io_result(408, fd, 0, 0, 0, 0));
}

TEST(orbis_ps4_raw_ksem_signal_interrupt) { raw_ksem_signal_contract(false, false); }
TEST(orbis_ps5_raw_ksem_signal_interrupt) { raw_ksem_signal_contract(true, false); }
TEST(orbis_ps4_raw_ksem_signal_restart) { raw_ksem_signal_contract(false, true); }
TEST(orbis_ps5_raw_ksem_signal_restart) { raw_ksem_signal_contract(true, true); }

static void raw_io_contract(bool ps5)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-raw-io-XXXXXX"));
    char path[PATH_MAX];
    CHECK(snprintf(path, sizeof path, "%s/data", dir.path) < (int)sizeof path);
    g_c = boot_profile(dir.path, ps5);
    CHECK(g_c != NULL);
    int host = open(path, O_CREAT | O_RDWR | O_EXCL | O_CLOEXEC, 0600);
    CHECK(host >= 0);
    int fd = rl_orbis_fd_install(host, true, NULL, NULL);
    CHECK(fd >= 0);
    uint64_t first = DATA + 0x100, second = DATA + 0x200, vec = DATA + 0x300, stat_out = DATA + 0x400;
    const uint64_t iov[] = { first, 2, second, 3 };
    CHECK(rl_orbis_write(vec, iov, sizeof iov));
    CHECK(rl_orbis_write(first, "AB!!!", 5));
    CHECK(rl_orbis_write(second, "CDE!!", 5));
    CHECK(raw_io_result(4, fd, CODE, 2, 0, 2));
    CHECK(raw_io_result(121, fd, vec, 2, 0, 5));
    CHECK(raw_io_result(476, fd, first, 2, 0, 2));
    CHECK(raw_io_result(478, fd, 0, 1, 0, 7));
    CHECK(raw_io_result(480, fd, 5, 0, 0, 0));
    const uint64_t canary = UINT64_C(0xabcdef1029384756);
    CHECK(rl_orbis_write(stat_out + 120, &canary, sizeof canary));
    CHECK(raw_io_result(189, fd, stat_out, 0, 0, 0));
    CHECK_EQ(rl_orbis_ld64(stat_out + 72), 5);
    CHECK_EQ(rl_orbis_ld64(stat_out + 120), canary);
    CHECK(raw_io_result(289, fd, vec, 2, 1, 4));
    char got[5];
    CHECK(rl_orbis_read(first, got, sizeof got));
    CHECK(!memcmp(got, "BA!!!", sizeof got));
    CHECK(rl_orbis_read(second, got, sizeof got));
    CHECK(!memcmp(got, "BCE!!", sizeof got));
    CHECK(raw_io_result(478, fd, 0, 1, 0, 7));
    CHECK(raw_io_result(478, fd, 0, 0, 0, 0));
    CHECK(raw_io_result(120, fd, vec, 2, 0, 5));
    CHECK(rl_orbis_read(second, got, sizeof got));
    CHECK(!memcmp(got, "ABC!!", sizeof got));
    CHECK(raw_io_result(3, fd, first, 1, 0, 0));
    CHECK(raw_io_result(478, fd, 4, 0, 0, 4));
    CHECK(raw_io_result(3, fd, first, 2, 0, 1));
    CHECK(rl_orbis_read(first, got, sizeof got));
    CHECK_EQ(got[0], 'C');
    CHECK(raw_io_result(3, fd, CODE, 1, 0, -RL_ORBIS_EFAULT));
    CHECK(raw_io_result(4, fd, UINT64_MAX, 1, 0, -RL_ORBIS_EFAULT));
    CHECK(raw_io_result(189, fd, CODE, 0, 0, -RL_ORBIS_EFAULT));
    CHECK(raw_io_result(120, fd, UINT64_MAX, 1, 0, -RL_ORBIS_EFAULT));
    CHECK(raw_io_result(121, fd, vec, 1025, 0, -RL_ORBIS_EINVAL));
    CHECK(raw_io_result(289, fd, vec, 2, UINT64_MAX, -RL_ORBIS_EINVAL));
    CHECK(raw_io_result(476, fd, first, 1, UINT64_MAX, -RL_ORBIS_EINVAL));
    CHECK(raw_io_result(478, fd, 0, 99, 0, -RL_ORBIS_EINVAL));
    CHECK(raw_io_result(480, fd, UINT64_MAX, 0, 0, -RL_ORBIS_EINVAL));
    CHECK_EQ(rl_orbis_fd_close(fd), 0);
    const uint32_t ids[] = { 3, 4, 120, 121, 189, 289, 476, 478, 480 };
    for (size_t i = 0; i < sizeof ids / sizeof *ids; ++i)
        CHECK(raw_io_result(ids[i], fd, first, 1, 0, -RL_ORBIS_EBADF));
}

TEST(orbis_ps5_raw_guest_descriptor_io) { raw_io_contract(true); }
TEST(orbis_ps4_raw_guest_descriptor_io) { raw_io_contract(false); }

static void raw_duplicate_contract(bool ps5)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-raw-dup-XXXXXX"));
    char path[PATH_MAX];
    CHECK(snprintf(path, sizeof path, "%s/file", dir.path) < (int)sizeof path);
    g_c = boot_profile(dir.path, ps5);
    CHECK(g_c != NULL);
    int host = open(path, O_CREAT | O_RDWR | O_EXCL | O_CLOEXEC, 0600);
    CHECK(host >= 0);
    CHECK_EQ(write(host, "abc", 3), 3);
    CHECK_EQ(lseek(host, 0, SEEK_SET), 0);
    int fd = rl_orbis_fd_install(host, true, NULL, NULL);
    CHECK_EQ(fd, 3);
    CHECK(raw_io_result(92, fd, 1, 0, 0, 0));
    CHECK(raw_io_result(92, fd, 2, 1, 0, 0));
    CHECK(raw_io_result(41, fd, 0, 0, 0, 4));
    CHECK(raw_io_result(92, fd, 1, 0, 0, 1));
    CHECK(raw_io_result(92, 4, 1, 0, 0, 0));
    CHECK(raw_io_result(92, fd, 17, 7, 0, 7));
    CHECK(raw_io_result(92, 7, 1, 0, 0, 1));
    const int independent = open(path, O_RDONLY | O_CLOEXEC);
    CHECK(independent >= 0);
    const int independent_fd = rl_orbis_fd_install(independent, false, NULL, NULL);
    CHECK_EQ(independent_fd, 5);
    CHECK(raw_io_result(478, independent_fd, 2, 0, 0, 2));
    CHECK(raw_io_result(90, fd, independent_fd, 0, 0, independent_fd));
    CHECK(raw_io_result(478, independent_fd, 0, 1, 0, 0));
    CHECK(raw_io_result(90, fd, 7, 0, 0, 7));
    CHECK(raw_io_result(92, 7, 1, 0, 0, 0));
    CHECK(raw_io_result(90, fd, fd, 0, 0, fd));
    CHECK(raw_io_result(92, fd, 1, 0, 0, 1));
    CHECK(raw_io_result(92, fd, 3, 0, 0, 2));
    CHECK(raw_io_result(92, 7, 4, 12, 0, 0));
    CHECK(raw_io_result(92, fd, 3, 0, 0, 14));
    CHECK(raw_io_result(92, fd, 4, 0, 0, 0));
    CHECK(raw_io_result(92, 4, 3, 0, 0, 2));
    CHECK(raw_io_result(3, 7, DATA, 1, 0, 1));
    CHECK(raw_io_result(478, fd, 0, 1, 0, 1));
    CHECK_EQ(rl_orbis_fd_close(fd), 0);
    CHECK(raw_io_result(3, 4, DATA, 2, 0, 2));
    char got[2];
    CHECK(rl_orbis_read(DATA, got, sizeof got));
    CHECK(!memcmp(got, "bc", sizeof got));
    CHECK(raw_io_result(41, fd, 0, 0, 0, -RL_ORBIS_EBADF));
    CHECK(raw_io_result(90, 4, 1024, 0, 0, -RL_ORBIS_EBADF));
    CHECK(raw_io_result(92, 4, 0, 1024, 0, -RL_ORBIS_EINVAL));
    CHECK_EQ(rl_orbis_fd_close(4), 0);
    CHECK_EQ(rl_orbis_fd_close(7), 0);
    CHECK_EQ(rl_orbis_fd_close(independent_fd), 0);
    CHECK(rl_orbis_write(DATA, "/app0", sizeof "/app0"));
    const uint64_t root = H3("sceKernelOpen", DATA, 0x120000, 0);
    CHECK_EQ(root, 3);
    CHECK(raw_io_result(92, root, 1, 0, 0, 1));
    CHECK(raw_io_result(41, root, 0, 0, 0, 4));
    CHECK_EQ(H1("sceKernelClose", root), 0);
    CHECK_EQ(H3("sceKernelGetdents", 4, DATA, 128), 16);
    char name[5];
    CHECK(rl_orbis_read(DATA + 8, name, sizeof name));
    CHECK(!memcmp(name, "file", sizeof name));
    CHECK_EQ(rl_orbis_fd_close(4), 0);
}

TEST(orbis_ps5_raw_descriptor_duplication) { raw_duplicate_contract(true); }
TEST(orbis_ps4_raw_descriptor_duplication) { raw_duplicate_contract(false); }

TEST(orbis_ps5_raw_pipe2_bidirectional)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const uint64_t p = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), data = p + 32, out = p + 64;
    CHECK(p != 0);
    const uint64_t guard = UINT64_C(0x25c14fe82ba65d37);
    CHECK(rl_orbis_write(p + 8, &guard, sizeof guard));
    CHECK(raw_io_result(687, p, 4, 0, 0, 0));
    uint32_t fd[2];
    CHECK(rl_orbis_read(p, fd, sizeof fd));
    CHECK(fd[0] >= 3 && fd[0] < 1024 && fd[1] >= 3 && fd[1] < 1024 && fd[0] != fd[1]);
    CHECK_EQ(rl_orbis_ld64(p + 8), guard);
    CHECK(raw_io_result(687, UINT64_MAX, 4, 0, 0, -RL_ORBIS_EFAULT));
    CHECK(raw_io_result(687, p, 1, 0, 0, -RL_ORBIS_EINVAL));
    CHECK_EQ(rl_orbis_ld64(p + 8), guard);
    CHECK(raw_io_result(3, fd[0], out, 2, 0, -RL_ORBIS_EAGAIN));
    CHECK(rl_orbis_write(data, "abCD", 4));
    CHECK(raw_io_result(4, fd[0], data, 2, 0, 2));
    CHECK(raw_io_result(4, fd[1], data + 2, 2, 0, 2));
    CHECK(raw_io_result(3, fd[0], out, 2, 0, 2));
    CHECK(raw_io_result(3, fd[1], out + 2, 2, 0, 2));
    char got[4];
    CHECK(rl_orbis_read(out, got, sizeof got));
    CHECK(!memcmp(got, "CDab", sizeof got));
    CHECK(raw_io_result(687, p, 0x100004, 0, 0, 0));
    uint32_t next[2];
    CHECK(rl_orbis_read(p, next, sizeof next));
    CHECK_EQ(next[0], fd[1] + 1);
    CHECK_EQ(next[1], next[0] + 1);
    CHECK(raw_io_result(92, next[0], 1, 0, 0, 1));
    CHECK(raw_io_result(6, next[0], 0, 0, 0, 0));
    CHECK(raw_io_result(6, next[1], 0, 0, 0, 0));
    CHECK(raw_io_result(41, fd[1], 0, 0, 0, next[0]));
    CHECK(raw_io_result(6, fd[1], 0, 0, 0, 0));
    CHECK(raw_io_result(3, fd[0], out, 2, 0, -RL_ORBIS_EAGAIN));
    CHECK(raw_io_result(4, next[0], data + 2, 2, 0, 2));
    CHECK(raw_io_result(6, next[0], 0, 0, 0, 0));
    CHECK(raw_io_result(3, fd[0], out, 2, 0, 2));
    CHECK(rl_orbis_read(out, got, 2));
    CHECK(!memcmp(got, "CD", 2));
    CHECK(raw_io_result(3, fd[0], out, 2, 0, 0));
    CHECK(raw_io_result(6, fd[0], 0, 0, 0, 0));
}

typedef struct raw_pipe_blocked_io {
    rl_orbis_call call;
    bool output;
    int64_t result;
} raw_pipe_blocked_io;

static void *raw_pipe_blocked_worker(void *arg)
{
    raw_pipe_blocked_io *io = arg;
    io->result = rl_orbis_sys_transfer(&io->call, io->output, false, false);
    return NULL;
}

static bool pipe_wait_registered(int fd, unsigned count)
{
    const uint64_t start = rl_clock_ns();
    while (rl_orbis_pipe_waiters(fd) != count && rl_clock_ns() - start < UINT64_C(2000000000))
        rl_host_yield();
    return rl_orbis_pipe_waiters(fd) == count;
}

TEST(orbis_ps5_pipe_blocking_reads)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const uint64_t p = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), data = p + 32;
    CHECK(p != 0);
    CHECK(raw_io_result(687, p, 0, 0, 0, 0));
    uint32_t fd[2];
    CHECK(rl_orbis_read(p, fd, sizeof fd));
    CHECK(rl_orbis_write(data, "xy", 2));
    raw_pipe_blocked_io readers[2] = { { .call.a = { fd[0], data + 8, 1 } },
                                       { .call.a = { fd[0], data + 16, 1 } } };
    pthread_t threads[2];
    CHECK_EQ(pthread_create(&threads[0], NULL, raw_pipe_blocked_worker, &readers[0]), 0);
    CHECK(pipe_wait_registered((int)fd[0], 1));
    CHECK(raw_io_result(4, fd[1], data, 1, 0, 1));
    CHECK_EQ(pthread_join(threads[0], NULL), 0);
    CHECK_EQ(readers[0].result, 1);
    CHECK_EQ(rl_orbis_ld64(data + 8) & 255, 'x');
    CHECK_EQ(pthread_create(&threads[0], NULL, raw_pipe_blocked_worker, &readers[0]), 0);
    CHECK_EQ(pthread_create(&threads[1], NULL, raw_pipe_blocked_worker, &readers[1]), 0);
    CHECK(pipe_wait_registered((int)fd[0], 2));
    CHECK(raw_io_result(4, fd[1], data + 1, 1, 0, 1));
    CHECK(pipe_wait_registered((int)fd[0], 1));
    CHECK(raw_io_result(6, fd[1], 0, 0, 0, 0));
    CHECK_EQ(pthread_join(threads[0], NULL), 0);
    CHECK_EQ(pthread_join(threads[1], NULL), 0);
    CHECK((readers[0].result == 0 && readers[1].result == 1) ||
          (readers[0].result == 1 && readers[1].result == 0));
    CHECK_EQ(rl_orbis_ld64(data + (readers[0].result == 1 ? 8 : 16)) & 255, 'y');
    CHECK(raw_io_result(6, fd[0], 0, 0, 0, 0));
}

TEST(orbis_ps5_pipe_blocking_write_drains)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const uint64_t p = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), data = p + 32;
    CHECK(p != 0);
    CHECK(raw_io_result(687, p, 0, 0, 0, 0));
    uint32_t fd[2];
    CHECK(rl_orbis_read(p, fd, sizeof fd));
    uint8_t chunk[512];
    memset(chunk, 'a', sizeof chunk);
    CHECK(rl_orbis_write(data, chunk, sizeof chunk));
    for (unsigned i = 0; i < 32; ++i)
        CHECK(raw_io_result(4, fd[0], data, sizeof chunk, 0, sizeof chunk));
    CHECK(rl_orbis_write(data + 512, "z", 1));
    raw_pipe_blocked_io writer = { .call.a = { fd[0], data + 512, 1 }, .output = true };
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, NULL, raw_pipe_blocked_worker, &writer), 0);
    CHECK(pipe_wait_registered((int)fd[0], 1));
    CHECK(raw_io_result(3, fd[1], data, sizeof chunk, 0, sizeof chunk));
    CHECK_EQ(pthread_join(thread, NULL), 0);
    CHECK_EQ(writer.result, 1);
    for (unsigned i = 1; i < 32; ++i) {
        CHECK(raw_io_result(3, fd[1], data, sizeof chunk, 0, sizeof chunk));
        CHECK_EQ(rl_orbis_ld64(data) & 255, 'a');
    }
    CHECK(raw_io_result(3, fd[1], data, 1, 0, 1));
    CHECK_EQ(rl_orbis_ld64(data) & 255, 'z');
    CHECK(raw_io_result(6, fd[0], 0, 0, 0, 0));
    CHECK(raw_io_result(6, fd[1], 0, 0, 0, 0));
}

typedef struct raw_pipe_interrupt {
    rl_orbis_thread *target;
    int fd, peer, status;
    bool exiting, parked;
} raw_pipe_interrupt;

static void *raw_pipe_interrupt_peer(void *arg)
{
    raw_pipe_interrupt *us = arg;
    us->parked = pipe_wait_registered(us->fd, 1);
    if (!us->parked) {
        (void)rl_orbis_fd_close(us->peer);
    } else if (us->exiting) {
        rl_orbis_exit(37);
    } else {
        us->status = rl_orbis_signal_post(us->target, 30, true);
    }
    return NULL;
}

static void raw_pipe_exit_intercept(uint32_t status) { (void)status; }

static void raw_pipe_interrupt_contract(bool exiting)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const uint64_t p = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), out = p + 64;
    CHECK(p != 0);
    CHECK(raw_io_result(687, p, 0, 0, 0, 0));
    uint32_t fd[2];
    CHECK(rl_orbis_read(p, fd, sizeof fd));
    const uint64_t guard = UINT64_C(0xd705349ec21508b3);
    CHECK(rl_orbis_write(out, &guard, sizeof guard));
    if (exiting) {
        rl_set_exit_hook(raw_pipe_exit_intercept);
    } else {
        const uint64_t action[4] = { CODE + 0x300, 0, 0, 0 };
        CHECK(rl_orbis_write(p + 16, action, sizeof action));
        CHECK(raw_io_result(416, 30, p + 16, 0, 0, 0));
        g_handler_hits = 0;
    }
    raw_pipe_interrupt request = { .target = rl_orbis_self(), .fd = (int)fd[0], .peer = (int)fd[1],
                                   .status = -1, .exiting = exiting };
    CHECK(request.target != NULL);
    pthread_t peer;
    CHECK_EQ(pthread_create(&peer, NULL, raw_pipe_interrupt_peer, &request), 0);
    const bool interrupted = raw_io_result(3, fd[0], out, 1, 0, -RL_ORBIS_EINTR);
    CHECK_EQ(pthread_join(peer, NULL), 0);
    CHECK(request.parked);
    CHECK(interrupted);
    CHECK_EQ(rl_orbis_ld64(out), guard);
    CHECK_EQ(rl_orbis_pipe_waiters((int)fd[0]), 0);
    if (exiting) {
        int status = 0;
        CHECK(rl_orbis_exited(&status));
        CHECK_EQ(status, 37);
        rl_set_exit_hook(NULL);
    } else {
        CHECK_EQ(request.status, 0);
        CHECK_EQ(g_handler_hits, 1);
        CHECK_EQ(g_handler_sig, 30);
    }
    CHECK(raw_io_result(6, fd[0], 0, 0, 0, 0));
    CHECK(raw_io_result(6, fd[1], 0, 0, 0, 0));
}

TEST(orbis_ps5_pipe_blocking_caught_signal) { raw_pipe_interrupt_contract(false); }
TEST(orbis_ps5_pipe_blocking_process_exit) { raw_pipe_interrupt_contract(true); }

TEST(orbis_ps5_pipe_pressure_preserves_small_writes)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const uint64_t p = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), data = p + 64, out = p + 1024;
    CHECK(p != 0);
    CHECK(raw_io_result(687, p, 4, 0, 0, 0));
    uint32_t fd[2];
    CHECK(rl_orbis_read(p, fd, sizeof fd));
    uint8_t fill[512], incoming[600], readback[512];
    memset(fill, 'a', sizeof fill);
    memset(incoming, 'b', sizeof incoming);
    CHECK(rl_orbis_write(data, fill, sizeof fill));
    for (unsigned i = 0; i < 32; ++i)
        CHECK(raw_io_result(4, fd[0], data, sizeof fill, 0, sizeof fill));
    CHECK(raw_io_result(3, fd[1], out, 256, 0, 256));
    CHECK(rl_orbis_write(data, incoming, sizeof incoming));
    CHECK(raw_io_result(4, fd[0], data, 512, 0, -RL_ORBIS_EAGAIN));
    CHECK(raw_io_result(4, fd[0], data, sizeof incoming, 0, 256));
    CHECK(raw_io_result(4, fd[0], data, 1, 0, -RL_ORBIS_EAGAIN));
    for (unsigned i = 0; i < 31; ++i) {
        CHECK(raw_io_result(3, fd[1], out, sizeof readback, 0, sizeof readback));
        CHECK(rl_orbis_read(out, readback, sizeof readback));
        CHECK(!memcmp(readback, fill, sizeof readback));
    }
    CHECK(raw_io_result(3, fd[1], out, sizeof readback, 0, sizeof readback));
    CHECK(rl_orbis_read(out, readback, sizeof readback));
    CHECK(!memcmp(readback, fill, 256));
    CHECK(!memcmp(readback + 256, incoming, 256));
    CHECK(raw_io_result(3, fd[1], out, 1, 0, -RL_ORBIS_EAGAIN));
    CHECK(raw_io_result(4, fd[0], data, 512, 0, 512));
    CHECK(raw_io_result(3, fd[1], out, 512, 0, 512));
    CHECK(rl_orbis_read(out, readback, sizeof readback));
    CHECK(!memcmp(readback, incoming, sizeof readback));
    CHECK(raw_io_result(6, fd[0], 0, 0, 0, 0));
    CHECK(raw_io_result(6, fd[1], 0, 0, 0, 0));
}

typedef enum pipe_pressure_event { PRESSURE_DRAIN, PRESSURE_SIGNAL, PRESSURE_CLOSE } pipe_pressure_event;

typedef struct pipe_pressure_peer {
    rl_orbis_thread *target;
    rl_orbis_call reader;
    int writer_fd;
    pipe_pressure_event event;
    bool parked;
    int64_t result;
} pipe_pressure_peer;

static void *pipe_pressure_peer_step(void *arg)
{
    pipe_pressure_peer *peer = arg;
    peer->parked = pipe_wait_registered(peer->writer_fd, 1);
    if (!peer->parked || peer->event == PRESSURE_CLOSE)
        peer->result = rl_orbis_fd_close((int)peer->reader.a[0]);
    else if (peer->event == PRESSURE_SIGNAL)
        peer->result = rl_orbis_signal_post(peer->target, 30, true);
    else
        peer->result = rl_orbis_sys_transfer(&peer->reader, false, false, false);
    return NULL;
}

static void pipe_pressure_parked_write(pipe_pressure_event event, bool vector)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const uint64_t p = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), from = p + 128, out = p + 1024;
    CHECK(p != 0);
    CHECK(raw_io_result(687, p, 0, 0, 0, 0));
    uint32_t fd[2];
    CHECK(rl_orbis_read(p, fd, sizeof fd));
    uint8_t fill[512], incoming[600], actual[1024];
    memset(fill, 'x', sizeof fill);
    memset(incoming, 'y', sizeof incoming);
    CHECK(rl_orbis_write(from, fill, sizeof fill));
    for (unsigned i = 0; i < 32; ++i)
        CHECK(raw_io_result(4, fd[0], from, sizeof fill, 0, sizeof fill));
    CHECK(raw_io_result(3, fd[1], out, 256, 0, 256));
    CHECK(rl_orbis_write(from, incoming, sizeof incoming));
    if (event == PRESSURE_SIGNAL || event == PRESSURE_CLOSE) {
        const uint64_t action[4] = { CODE + 0x300, 2, 0, 0 };
        CHECK(rl_orbis_write(p + 32, action, sizeof action));
        CHECK(raw_io_result(416, event == PRESSURE_SIGNAL ? 30 : 13, p + 32, 0, 0, 0));
        g_handler_hits = 0;
    }
    const uint64_t iov[2][2] = { { from, 128 }, { from + 128, 472 } };
    CHECK(rl_orbis_write(p + 64, iov, sizeof iov));
    pipe_pressure_peer peer = { .target = rl_orbis_self(), .reader.a = { fd[1], out, sizeof fill },
        .writer_fd = (int)fd[0], .event = event, .result = -1 };
    CHECK(peer.target != NULL);
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, NULL, pipe_pressure_peer_step, &peer), 0);
    const size_t expected = event == PRESSURE_DRAIN ? sizeof incoming : 256;
    const bool wrote = vector ? raw_io_result(121, fd[0], p + 64, 2, 0, (int64_t)expected) :
                                raw_io_result(4, fd[0], from, sizeof incoming, 0, (int64_t)expected);
    CHECK_EQ(pthread_join(thread, NULL), 0);
    CHECK(peer.parked);
    CHECK(wrote);
    CHECK_EQ(peer.result, event == PRESSURE_DRAIN ? sizeof fill : 0);
    if (event == PRESSURE_SIGNAL) {
        CHECK_EQ(g_handler_hits, 1);
        CHECK_EQ(g_handler_sig, 30);
    }
    if (event == PRESSURE_CLOSE)
        CHECK_EQ(g_handler_hits, 0);
    if (event != PRESSURE_CLOSE) {
        size_t old = 32 * sizeof fill - 256 - (event == PRESSURE_DRAIN ? sizeof fill : 0);
        while (old >= sizeof fill) {
            CHECK(raw_io_result(3, fd[1], out, sizeof fill, 0, sizeof fill));
            CHECK(rl_orbis_read(out, actual, sizeof fill));
            CHECK(!memcmp(actual, fill, sizeof fill));
            old -= sizeof fill;
        }
        CHECK(raw_io_result(3, fd[1], out, old + expected, 0, old + expected));
        CHECK(rl_orbis_read(out, actual, old + expected));
        CHECK(!memcmp(actual, fill, old));
        CHECK(!memcmp(actual + old, incoming, expected));
        CHECK(raw_io_result(6, fd[1], 0, 0, 0, 0));
    }
    CHECK(raw_io_result(6, fd[0], 0, 0, 0, 0));
}

TEST(orbis_ps5_pipe_pressure_blocking_pieces) { pipe_pressure_parked_write(PRESSURE_DRAIN, false); }
TEST(orbis_ps5_pipe_pressure_signal_returns_count) { pipe_pressure_parked_write(PRESSURE_SIGNAL, false); }
TEST(orbis_ps5_pipe_pressure_close_returns_count) { pipe_pressure_parked_write(PRESSURE_CLOSE, false); }
TEST(orbis_ps5_pipe_writev_close_returns_count) { pipe_pressure_parked_write(PRESSURE_CLOSE, true); }

static void raw_pipe_vector(bool output)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const uint64_t p = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), vectors = p + 32, data = p + 128;
    CHECK(p != 0);
    CHECK(raw_io_result(687, p, 4, 0, 0, 0));
    uint32_t fd[2];
    CHECK(rl_orbis_read(p, fd, sizeof fd));
    const uint64_t iov[3][2] = { { data, 2 }, { UINT64_MAX, 0 }, { data + 8, 4 } };
    CHECK(rl_orbis_write(vectors, iov, sizeof iov));
    if (output) {
        CHECK(rl_orbis_write(data, "AB", 2));
        CHECK(rl_orbis_write(data + 8, "cdef", 4));
        CHECK(raw_io_result(121, fd[0], vectors, 3, 0, 6));
        CHECK(raw_io_result(3, fd[1], data + 32, 6, 0, 6));
        char got[6];
        CHECK(rl_orbis_read(data + 32, got, sizeof got));
        CHECK(!memcmp(got, "ABcdef", sizeof got));
    } else {
        CHECK(rl_orbis_write(data + 32, "ABC", 3));
        CHECK(rl_orbis_write(data, "--------zzzz", 12));
        CHECK(raw_io_result(4, fd[1], data + 32, 3, 0, 3));
        CHECK(raw_io_result(120, fd[0], vectors, 3, 0, 3));
        char got[12];
        CHECK(rl_orbis_read(data, got, sizeof got));
        CHECK(!memcmp(got, "AB------Czzz", sizeof got));
        CHECK(raw_io_result(120, fd[0], vectors, 3, 0, -RL_ORBIS_EAGAIN));
    }
    CHECK(raw_io_result(output ? 121 : 120, fd[0], UINT64_MAX, 0, 0, 0));
    CHECK(raw_io_result(output ? 121 : 120, fd[0], vectors, UINT32_MAX, 0, -RL_ORBIS_EINVAL));
    CHECK(raw_io_result(6, fd[0], 0, 0, 0, 0));
    CHECK(raw_io_result(6, fd[1], 0, 0, 0, 0));
}

TEST(orbis_ps5_raw_pipe2_readv) { raw_pipe_vector(false); }
TEST(orbis_ps5_raw_pipe2_writev) { raw_pipe_vector(true); }

TEST(orbis_ps5_pipe_readv_does_not_touch_unfilled_tail)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const uint64_t p = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), vectors = p + 32, data = p + 96;
    CHECK(p != 0);
    CHECK(raw_io_result(687, p, 4, 0, 0, 0));
    uint32_t fd[2];
    CHECK(rl_orbis_read(p, fd, sizeof fd));
    const uint64_t iov[2][2] = { { data, 1 }, { UINT64_MAX, 8 } };
    CHECK(rl_orbis_write(vectors, iov, sizeof iov));
    CHECK(rl_orbis_write(data + 8, "x", 1));
    CHECK(raw_io_result(4, fd[0], data + 8, 1, 0, 1));
    CHECK(raw_io_result(120, fd[1], vectors, 2, 0, 1));
    CHECK_EQ(rl_orbis_ld64(data) & 255, 'x');
    CHECK(raw_io_result(6, fd[0], 0, 0, 0, 0));
    CHECK(raw_io_result(6, fd[1], 0, 0, 0, 0));
}

TEST(orbis_ps5_pipe_writev_pressure_is_atomic_across_entries)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const uint64_t p = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), vectors = p + 32, data = p + 128, out = p + 1024;
    CHECK(p != 0);
    CHECK(raw_io_result(687, p, 4, 0, 0, 0));
    uint32_t fd[2];
    CHECK(rl_orbis_read(p, fd, sizeof fd));
    uint8_t item[512];
    memset(item, 'a', sizeof item);
    CHECK(rl_orbis_write(data, item, sizeof item));
    for (unsigned i = 0; i < 32; ++i)
        CHECK(raw_io_result(4, fd[0], data, sizeof item, 0, sizeof item));
    CHECK(raw_io_result(3, fd[1], out, 256, 0, 256));
    memset(item, 'b', sizeof item);
    CHECK(rl_orbis_write(data, item, sizeof item));
    const uint64_t iov[2][2] = { { data, 128 }, { data + 128, 384 } };
    CHECK(rl_orbis_write(vectors, iov, sizeof iov));
    CHECK(raw_io_result(121, fd[0], vectors, 2, 0, -RL_ORBIS_EAGAIN));
    CHECK(raw_io_result(3, fd[1], out, 256, 0, 256));
    CHECK(raw_io_result(121, fd[0], vectors, 2, 0, 512));
    for (unsigned i = 0; i < 31; ++i)
        CHECK(raw_io_result(3, fd[1], out, 512, 0, 512));
    CHECK(raw_io_result(3, fd[1], out, 512, 0, 512));
    uint8_t actual[512];
    CHECK(rl_orbis_read(out, actual, sizeof actual));
    CHECK(!memcmp(actual, item, sizeof actual));
    CHECK(raw_io_result(3, fd[1], out, 1, 0, -RL_ORBIS_EAGAIN));
    CHECK(raw_io_result(6, fd[0], 0, 0, 0, 0));
    CHECK(raw_io_result(6, fd[1], 0, 0, 0, 0));
}

typedef enum pipe_sigpipe_action { PIPE_SIGPIPE_DEFAULT, PIPE_SIGPIPE_IGNORE, PIPE_SIGPIPE_CATCH,
                                   PIPE_SIGPIPE_BLOCK } pipe_sigpipe_action;

static uint32_t pipe_sigpipe_exit_status;

static void pipe_sigpipe_intercept(uint32_t status) { pipe_sigpipe_exit_status = status; }

static void pipe_sigpipe_contract(pipe_sigpipe_action disposition)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const uint64_t p = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), data = p + 96;
    CHECK(p != 0);
    CHECK(raw_io_result(687, p, 0, 0, 0, 0));
    uint32_t fd[2];
    CHECK(rl_orbis_read(p, fd, sizeof fd));
    CHECK(rl_orbis_write(data, "p", 1));
    CHECK(raw_io_result(4, fd[0], data, 1, 0, 1));
    CHECK(raw_io_result(3, fd[1], data + 8, 1, 0, 1));
    CHECK_EQ(rl_orbis_ld64(data + 8) & 255, 'p');
    CHECK(raw_io_result(6, fd[1], 0, 0, 0, 0));
    enum { SIGPIPE_GUEST = 13 };
    const uint32_t mask[4] = { 1u << (SIGPIPE_GUEST - 1) };
    if (disposition == PIPE_SIGPIPE_IGNORE) {
        CHECK_EQ(H2("signal", SIGPIPE_GUEST, 1), 0);
    } else if (disposition != PIPE_SIGPIPE_DEFAULT) {
        const uint64_t action[4] = { CODE + 0x300, 0, 0, 0 };
        CHECK(rl_orbis_write(p + 16, action, sizeof action));
        CHECK(raw_io_result(416, SIGPIPE_GUEST, p + 16, 0, 0, 0));
    }
    g_handler_hits = 0;
    if (disposition == PIPE_SIGPIPE_BLOCK) {
        CHECK(rl_orbis_write(p + 48, mask, sizeof mask));
        CHECK(raw_io_result(340, 1, p + 48, 0, 0, 0));
    }
    if (disposition == PIPE_SIGPIPE_DEFAULT) {
        pipe_sigpipe_exit_status = 0;
        rl_set_exit_hook(pipe_sigpipe_intercept);
        (void)raw_io_result(4, fd[0], data, 1, 0, -RL_ORBIS_EPIPE);
        rl_set_exit_hook(NULL);
        CHECK_EQ(pipe_sigpipe_exit_status, 128 + SIGPIPE_GUEST);
        CHECK(g_c->cf);
        CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EPIPE);
        CHECK_EQ(g_handler_hits, 0);
        return;
    }
    if (disposition == PIPE_SIGPIPE_CATCH) {
        const uint64_t iov[1][2] = { { data, 1 } };
        CHECK(rl_orbis_write(p + 48, iov, sizeof iov));
        CHECK(raw_io_result(121, fd[0], p + 48, 1, 0, -RL_ORBIS_EPIPE));
        CHECK_EQ(g_handler_hits, 1);
        CHECK_EQ(g_handler_sig, SIGPIPE_GUEST);
    } else {
        CHECK(raw_io_result(4, fd[0], data, 1, 0, -RL_ORBIS_EPIPE));
        CHECK_EQ(g_handler_hits, 0);
    }
    CHECK(raw_io_result(343, p + 64, 0, 0, 0, 0));
    CHECK_EQ(rl_orbis_ld64(p + 64), disposition == PIPE_SIGPIPE_BLOCK ? mask[0] : 0);
    if (disposition == PIPE_SIGPIPE_BLOCK) {
        CHECK(raw_io_result(340, 2, p + 48, 0, 0, 0));
        CHECK_EQ(g_handler_hits, 1);
        CHECK_EQ(g_handler_sig, SIGPIPE_GUEST);
        CHECK(raw_io_result(343, p + 64, 0, 0, 0, 0));
        CHECK_EQ(rl_orbis_ld64(p + 64), 0);
    } else if (disposition == PIPE_SIGPIPE_IGNORE) {
        CHECK(raw_io_result(4, fd[0], UINT64_MAX, 0, 0, -RL_ORBIS_EPIPE));
        CHECK_EQ(g_handler_hits, 0);
    }
    CHECK(raw_io_result(6, fd[0], 0, 0, 0, 0));
}

TEST(orbis_ps5_pipe_sigpipe_default) { pipe_sigpipe_contract(PIPE_SIGPIPE_DEFAULT); }
TEST(orbis_ps5_pipe_sigpipe_ignore) { pipe_sigpipe_contract(PIPE_SIGPIPE_IGNORE); }
TEST(orbis_ps5_pipe_sigpipe_catch) { pipe_sigpipe_contract(PIPE_SIGPIPE_CATCH); }
TEST(orbis_ps5_pipe_sigpipe_block) { pipe_sigpipe_contract(PIPE_SIGPIPE_BLOCK); }

static uint32_t pipe_control_fd(void)
{
    const uint64_t p = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    uint32_t fd[2];
    if (!p || !raw_io_result(687, p, 0x100004, 0, 0, 0) || !rl_orbis_read(p, fd, sizeof fd))
        return UINT32_MAX;
    return fd[0];
}

TEST(orbis_ps5_raw_pipe2_fcntl)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const uint32_t fd = pipe_control_fd();
    CHECK(fd < 1024);
    CHECK(raw_io_result(92, fd, 1, 0, 0, 1));
    CHECK(raw_io_result(92, fd, 2, 0, 0, 0));
    CHECK(raw_io_result(92, fd, 1, 0, 0, 0));
    CHECK(raw_io_result(92, fd, 2, 1, 0, 0));
    CHECK(raw_io_result(92, fd, 0, 23, 0, 23));
    CHECK(raw_io_result(92, 23, 1, 0, 0, 0));
    CHECK(raw_io_result(92, fd, 1, 0, 0, 1));
    CHECK(raw_io_result(92, 23, 3, 0, 0, 6));
    CHECK(raw_io_result(92, 23, 4, 0, 0, 0));
    CHECK(raw_io_result(92, fd, 3, 0, 0, 2));
    CHECK(raw_io_result(92, fd, 4, 4, 0, 0));
    CHECK(raw_io_result(92, 23, 3, 0, 0, 6));
    CHECK(raw_io_result(6, 23, 0, 0, 0, 0));
}

static const char *pipe_expected_stop;

static void raw_pipe_stop_hook(const char *kind, const char *text)
{
    (void)kind;
    _exit(strstr(text, pipe_expected_stop) ? 23 : 24);
}

static void raw_pipe_named_stop(uint32_t nr, const char *name)
{
    const pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        g_c = boot_profile(NULL, true);
        if (!g_c)
            _exit(25);
        const uint32_t fd = pipe_control_fd();
        if (fd >= 1024)
            _exit(26);
        const uint64_t p = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
        const uint32_t pollfd[2] = { fd, 1 };
        if (!p || !rl_orbis_write(p, pollfd, sizeof pollfd))
            _exit(27);
        pipe_expected_stop = name;
        rl_orbis_set_stop_hook(raw_pipe_stop_hook);
        if (nr == 209)
            (void)raw_io_result(nr, p, 1, 0, 0, 0);
        else
            (void)raw_io_result(nr, fd, nr == 92 ? 5 : p, 0, 0, 0);
        _exit(28);
    }
    int status;
    CHECK_EQ(waitpid(child, &status, 0), child);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 23);
}

TEST(orbis_ps5_pipe_fstat_stops_by_name) { raw_pipe_named_stop(189, "fstat:"); }
TEST(orbis_ps5_pipe_fcntl_stops_by_command) { raw_pipe_named_stop(92, "fcntl: pipe command 5"); }

#endif
static void raw_process_call(uint32_t nr, uint64_t a, uint64_t b, bool carry, uint64_t result)
{
    g_c->r[RL_X64_RAX] = nr;
    g_c->r[RL_X64_RDI] = a;
    g_c->r[RL_X64_RSI] = b;
    g_c->cf = !carry;
    CHECK_EQ(rl_x64_trap(g_c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL), RL_OK);
    CHECK_EQ(g_c->cf, carry);
    CHECK_EQ(g_c->r[RL_X64_RAX], result);
}

static void raw_getpgid_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    raw_process_call(20, 0, 0, false, 1);
    const uint64_t self = g_c->r[RL_X64_RAX];
    raw_process_call(81, 0, 0, false, 1);
    const uint64_t group = g_c->r[RL_X64_RAX];
    raw_process_call(207, 0, 0, false, group);
    raw_process_call(207, UINT64_C(0xfeedbeef00000000) | self, 0, false, group);
    raw_process_call(207, 2, 0, true, RL_ORBIS_ESRCH);
    raw_process_call(207, UINT32_MAX, 0, true, RL_ORBIS_ESRCH);
}

TEST(orbis_ps4_raw_getpgid) { raw_getpgid_contract(false); }
TEST(orbis_ps5_raw_getpgid) { raw_getpgid_contract(true); }

static void raw_process_identity(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    raw_process_call(20, 0, 0, false, 1);
    raw_process_call(39, 0, 0, false, 0);
    raw_process_call(81, 0, 0, false, 1);
    raw_process_call(24, 0, 0, false, 1000);
    raw_process_call(25, 0, 0, false, 1000);
    raw_process_call(43, 0, 0, false, 1000);
    raw_process_call(47, 0, 0, false, 1000);
    raw_process_call(253, 0, 0, false, 0);
}

static void raw_process_umask(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    raw_process_call(60, UINT64_C(0xdeadbeefffffffff), 0, false, 022);
    raw_process_call(60, 0137, 0, false, 07777);
    raw_process_call(60, 0, 0, false, 0137);
}

static void raw_process_limits(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t end = DATA + RL_ORBIS_PAGE;
    const uint64_t sentinel = UINT64_MAX;
    CHECK(rl_orbis_write(end - 24, &sentinel, sizeof sentinel));
    raw_process_call(194, UINT64_C(0xdeadbeef00000008), end - 16, false, 0);
    CHECK_EQ(rl_orbis_ld64(end - 24), sentinel);
    CHECK_EQ(rl_orbis_ld64(end - 16), 1024);
    CHECK_EQ(rl_orbis_ld64(end - 8), 1024);
    raw_process_call(194, 8, end - 15, true, RL_ORBIS_EFAULT);
    raw_process_call(194, 8, CODE, true, RL_ORBIS_EFAULT);
    raw_process_call(194, 15, 0, true, RL_ORBIS_EINVAL);
    raw_process_call(195, 8, end - 15, true, RL_ORBIS_EFAULT);
    raw_process_call(195, 15, 0, true, RL_ORBIS_EFAULT);
    raw_process_call(195, 15, end - 16, true, RL_ORBIS_EINVAL);
    raw_process_call(195, 8, end - 16, false, 0);
    CHECK(rl_orbis_write(end - 8, &sentinel, sizeof sentinel));
    raw_process_call(195, 8, end - 16, true, RL_ORBIS_EPERM);
    raw_process_call(194, 8, end - 16, false, 0);
    CHECK_EQ(rl_orbis_ld64(end - 8), 1024);
}

static void raw_process_usage(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t out = DATA + RL_ORBIS_PAGE - 144;
    uint8_t bytes[145];
    memset(bytes, 0xa5, sizeof bytes);
    CHECK(rl_orbis_write(out - 1, bytes, sizeof bytes));
    raw_process_call(117, UINT32_MAX, out, false, 0);
    CHECK(rl_orbis_read(out - 1, bytes, sizeof bytes));
    CHECK_EQ(bytes[0], 0xa5);
    for (size_t i = 1; i < sizeof bytes; ++i)
        CHECK_EQ(bytes[i], 0);
    raw_process_call(117, UINT32_MAX, out + 1, true, RL_ORBIS_EFAULT);
    raw_process_call(117, UINT32_MAX, 0, true, RL_ORBIS_EFAULT);
    raw_process_call(117, 2, 0, true, RL_ORBIS_EINVAL);
}

static void raw_process_sched(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t sentinel = UINT64_C(0xaabbccddeeff1122);
    CHECK(rl_orbis_write(DATA, &sentinel, sizeof sentinel));
    raw_process_call(331, 0, 0, false, 0);
    raw_process_call(330, UINT64_C(0xdeadbeef00000001), 0, false, 1);
    raw_process_call(330, 0, 0, false, 1);
    raw_process_call(330, 2, 0, true, RL_ORBIS_ESRCH);
    raw_process_call(328, 0, DATA, false, 0);
    CHECK_EQ(rl_orbis_ld64(DATA), UINT64_C(0xaabbccdd000002bc));
    raw_process_call(328, 1, CODE, true, RL_ORBIS_EFAULT);
    raw_process_call(328, 2, 0, true, RL_ORBIS_ESRCH);
    raw_process_call(332, 1, 0, false, 767);
    raw_process_call(333, 3, 0, false, 256);
    raw_process_call(332, 0, 0, true, RL_ORBIS_EINVAL);
    raw_process_call(333, 4, 0, true, RL_ORBIS_EINVAL);
    raw_process_call(334, 2, 0, true, RL_ORBIS_ESRCH);
    const uint32_t priority = 444;
    CHECK(rl_orbis_write(DATA, &priority, sizeof priority));
    CHECK_EQ(H3("pthread_setschedparam", H0("pthread_self"), 3, DATA), 0);
    raw_process_call(330, 0, 0, false, 3);
    raw_process_call(330, 1, 0, false, 3);
    CHECK(rl_orbis_write(DATA, &sentinel, sizeof sentinel));
    raw_process_call(328, 1, DATA, false, 0);
    CHECK_EQ(rl_orbis_ld64(DATA), UINT64_C(0xaabbccdd000001bc));
}

static void raw_process_credentials(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    uint64_t first = DATA + 0x100, second = first + 8, third = second + 8;
    const uint64_t canary = UINT64_C(0xaabbccdd11223344);
    raw_process_call(79, 0, UINT64_MAX, false, 1);
    raw_process_call(79, 1, CODE, true, RL_ORBIS_EFAULT);
    CHECK(rl_orbis_write(first, &canary, sizeof canary));
    raw_process_call(79, 2, first, false, 1);
    CHECK_EQ(rl_orbis_ld64(first), UINT64_C(0xaabbccdd000003e8));
    for (uint32_t nr = 360; nr <= 361; nr++) {
        CHECK(rl_orbis_write(first, &canary, sizeof canary));
        CHECK(rl_orbis_write(second, &canary, sizeof canary));
        CHECK(rl_orbis_write(third, &canary, sizeof canary));
        g_c->r[RL_X64_RDX] = third;
        raw_process_call(nr, CODE, second, true, RL_ORBIS_EFAULT);
        CHECK_EQ(rl_orbis_ld64(first), canary);
        CHECK_EQ(rl_orbis_ld64(second), UINT64_C(0xaabbccdd000003e8));
        CHECK_EQ(rl_orbis_ld64(third), UINT64_C(0xaabbccdd000003e8));
        g_c->r[RL_X64_RDX] = 0;
        raw_process_call(nr, first, 0, false, 0);
        CHECK_EQ(rl_orbis_ld64(first), UINT64_C(0xaabbccdd000003e8));
        raw_process_call(nr, 0, 0, false, 0);
    }
}

#ifndef _WIN32
static int run_virtual_id_reads(void *profile)
{
    g_c = boot_profile(NULL, *(bool *)profile);
    if (!g_c)
        return 92;
    const uint32_t queries[] = { 20, 39, 24, 253 };
    for (size_t i = 0; i < sizeof queries / sizeof *queries; i++) {
        g_c->r[RL_X64_RAX] = queries[i];
        if (rl_x64_trap(g_c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL) != RL_OK || g_c->cf)
            return 93;
    }
    return 0;
}

static void virtual_id_notice(bool ps5)
{
    char out[4096];
    const char *key = "returning unmeasured virtual process IDs or credential status";
    CHECK_EQ(in_child(run_virtual_id_reads, &ps5, out, sizeof out), 0);
    const char *first = strstr(out, key);
    CHECK(first != NULL);
    CHECK(strstr(first + strlen(key), key) == NULL);
    CHECK_EQ(in_child(run_virtual_id_reads, &ps5, out, sizeof out), 0);
    CHECK(strstr(out, key) != NULL);
}

TEST(orbis_ps5_logs_virtual_id_once) { virtual_id_notice(true); }
TEST(orbis_ps4_logs_virtual_id_once) { virtual_id_notice(false); }
#endif

TEST(orbis_ps5_raw_process_credentials) { raw_process_credentials(true); }
TEST(orbis_ps4_raw_process_credentials) { raw_process_credentials(false); }

#ifndef _WIN32
static void credential_program_checks(rl_ctx *c)
{
    const uint64_t p = DATA + 0x100;
    const uint64_t sentinel = UINT64_C(0x49d2ae63b91ce408);
    raw_process_call(25, 0, 0, false, 1000);
    const uint64_t euid = c->r[RL_X64_RAX];
    raw_process_call(43, 0, 0, false, 1000);
    const uint64_t egid = c->r[RL_X64_RAX];
    raw_process_call(79, 0, UINT64_MAX, false, 1);
    raw_process_call(79, 1, CODE, true, RL_ORBIS_EFAULT);
    CHECK(rl_orbis_write(p, &sentinel, sizeof sentinel));
    raw_process_call(79, 1, 0, true, RL_ORBIS_EFAULT);
    raw_process_call(79, 1, UINT64_MAX, true, RL_ORBIS_EFAULT);
    raw_process_call(79, 1, p, false, 1);
    CHECK_EQ(rl_orbis_ld64(p), (sentinel & UINT64_C(0xffffffff00000000)) | egid);
    CHECK(rl_orbis_write(p, &sentinel, sizeof sentinel));
    raw_process_call(79, 2, p, false, 1);
    CHECK_EQ(rl_orbis_ld64(p), (sentinel & UINT64_C(0xffffffff00000000)) | egid);
    for (uint32_t nr = 360; nr <= 361; ++nr) {
        const uint64_t id = nr == 360 ? euid : egid;
        const uint64_t expected = (sentinel & UINT64_C(0xffffffff00000000)) | id;
        for (unsigned i = 0; i < 3; ++i)
            CHECK(rl_orbis_write(p + i * 8, &sentinel, sizeof sentinel));
        c->r[RL_X64_RDX] = p + 16;
        raw_process_call(nr, CODE, p + 8, true, RL_ORBIS_EFAULT);
        CHECK_EQ(rl_orbis_ld64(p), sentinel);
        CHECK_EQ(rl_orbis_ld64(p + 8), expected);
        CHECK_EQ(rl_orbis_ld64(p + 16), expected);
        CHECK(rl_orbis_write(p + 16, &sentinel, sizeof sentinel));
        c->r[RL_X64_RDX] = p + 16;
        raw_process_call(nr, 0, UINT64_MAX, true, RL_ORBIS_EFAULT);
        CHECK_EQ(rl_orbis_ld64(p + 16), expected);
        c->r[RL_X64_RDX] = CODE;
        raw_process_call(nr, p, 0, true, RL_ORBIS_EFAULT);
        CHECK_EQ(rl_orbis_ld64(p), expected);
        CHECK(rl_orbis_write(p, &sentinel, sizeof sentinel));
        c->r[RL_X64_RDX] = 0;
        raw_process_call(nr, p, 0, false, 0);
        CHECK_EQ(rl_orbis_ld64(p), expected);
        raw_process_call(nr, 0, 0, false, 0);
    }
}

static uint64_t credential_program_entry(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    g_c = c;
    credential_program_checks(c);
    c->r[RL_X64_RAX] = 1;
    c->r[RL_X64_RDI] = t_stopped() ? 26 : 27;
    return rl_x64_trap(c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL);
}

static int run_credential_program(void *profile)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_program p = make_program(segs, NULL, 0, NULL, 0);
    const rl_fn_entry entry = { CODE, 0x10, 0, credential_program_entry };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    p.gfx10 = *(const bool *)profile;
    return rl_orbis_run(&p);
}

static void credential_program(bool ps5)
{
    char log[4096];
    const int rc = in_child(run_credential_program, &ps5, log, sizeof log);
    if (rc != 27)
        fputs(log, stderr);
    CHECK_EQ(rc, 27);
}

TEST(orbis_ps4_credential_program) { credential_program(false); }
TEST(orbis_ps5_credential_program) { credential_program(true); }
#endif

#ifndef _WIN32
typedef struct { bool ps5; unsigned mode; } altstack_case;

static void altstack_program_checks(rl_ctx *c, unsigned mode)
{
    const uint64_t p = DATA + 0x100, old = p + 0x60;
    const uint64_t first[3] = { DATA + 0x1800, 0x800, 0 };
    const uint64_t second[3] = { DATA + 0x2800, 0x800, 0 };
    const uint64_t disabled[3] = { 0, 0, 4 };
    CHECK(rl_orbis_write(p, first, sizeof first));
    CHECK(rl_orbis_write(p + 0x20, second, sizeof second));
    CHECK(rl_orbis_write(p + 0x40, disabled, sizeof disabled));
    raw_process_call(53, 0, old, false, 0);
    CHECK_EQ(rl_orbis_ld64(old + 16), 4);
    raw_process_call(53, p, old, false, 0);
    CHECK_EQ(rl_orbis_ld64(old + 16), 4);
    if (mode == 0) {
        raw_process_call(53, p + 0x20, CODE, true, RL_ORBIS_EFAULT);
        raw_process_call(53, 0, old, false, 0);
        CHECK_EQ(rl_orbis_ld64(old), second[0]);
        CHECK_EQ(rl_orbis_ld64(old + 8), second[1]);
        CHECK_EQ(rl_orbis_ld64(old + 16), 0);
        raw_process_call(53, p, p, false, 0);
        CHECK_EQ(rl_orbis_ld64(p), second[0]);
        raw_process_call(53, 0, old, false, 0);
        CHECK_EQ(rl_orbis_ld64(old), first[0]);
        const uint64_t too_small[3] = { second[0], 0x7ff, 0 };
        const uint64_t bad_flags[3] = { second[0], second[1], 5 };
        CHECK(rl_orbis_write(p + 0x20, too_small, sizeof too_small));
        raw_process_call(53, p + 0x20, 0, true, RL_ORBIS_ENOMEM);
        CHECK(rl_orbis_write(p + 0x20, bad_flags, sizeof bad_flags));
        raw_process_call(53, p + 0x20, 0, true, RL_ORBIS_EINVAL);
    } else if (mode == 1) {
        const uint64_t sp = c->r[RL_X64_RSP];
        c->r[RL_X64_RSP] = first[0] + 0x400;
        raw_process_call(53, 0, old, false, 0);
        CHECK_EQ(rl_orbis_ld64(old + 16), 1);
        raw_process_call(53, UINT64_MAX, 0, true, RL_ORBIS_EFAULT);
        raw_process_call(53, p + 0x20, 0, true, RL_ORBIS_EPERM);
        raw_process_call(53, p + 0x40, 0, true, RL_ORBIS_EPERM);
        raw_process_call(53, 0, old, false, 0);
        CHECK_EQ(rl_orbis_ld64(old + 16), 1);
        c->r[RL_X64_RSP] = sp;
        raw_process_call(53, 0, old, false, 0);
        CHECK_EQ(rl_orbis_ld64(old), first[0]);
    } else if (mode == 2) {
        raw_process_call(53, p + 0x40, old, false, 0);
        CHECK_EQ(rl_orbis_ld64(old), first[0]);
        CHECK_EQ(rl_orbis_ld64(old + 16), 0);
        raw_process_call(53, 0, old, false, 0);
        CHECK_EQ(rl_orbis_ld64(old), first[0]);
        CHECK_EQ(rl_orbis_ld64(old + 8), first[1]);
        CHECK_EQ(rl_orbis_ld64(old + 16), 4);
        const uint64_t sp = c->r[RL_X64_RSP];
        c->r[RL_X64_RSP] = first[0] + 0x400;
        raw_process_call(53, p + 0x20, old, false, 0);
        c->r[RL_X64_RSP] = sp;
        CHECK_EQ(rl_orbis_ld64(old + 16), 4);
    } else {
        const uint64_t unusable[3] = { UINT64_MAX - 0xfff, 0x1000, 0 };
        CHECK(rl_orbis_write(p + 0x20, unusable, sizeof unusable));
        raw_process_call(53, p + 0x20, old, false, 0);
        CHECK_EQ(rl_orbis_ld64(old), first[0]);
        raw_process_call(53, 0, old, false, 0);
        CHECK_EQ(rl_orbis_ld64(old), unusable[0]);
        CHECK_EQ(rl_orbis_ld64(old + 8), unusable[1]);
        CHECK_EQ(rl_orbis_ld64(old + 16), 0);
    }
}

static uint64_t altstack_program_entry(rl_ctx *c, uint8_t *mem)
{
    g_c = c;
    const uint64_t sp = c->r[RL_X64_RSP];
    altstack_program_checks(c, (unsigned)rl_ld64(mem, DATA + 0x80));
    c->r[RL_X64_RSP] = sp;
    c->r[RL_X64_RAX] = 1;
    c->r[RL_X64_RDI] = t_stopped() ? 26 : 27;
    return rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL);
}

static int run_altstack_program(void *arg)
{
    const altstack_case *test = arg;
    rl_orbis_segment segs[2];
    fill_segments(segs);
    g_data[0x80] = (uint8_t)test->mode;
    rl_orbis_program p = make_program(segs, NULL, 0, NULL, 0);
    const rl_fn_entry entry = { CODE, 0x10, 0, altstack_program_entry };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    p.gfx10 = test->ps5;
    return rl_orbis_run(&p);
}

static void altstack_program(bool ps5, unsigned mode)
{
    altstack_case test = { ps5, mode };
    char log[4096];
    const int rc = in_child(run_altstack_program, &test, log, sizeof log);
    if (rc != 27)
        fputs(log, stderr);
    CHECK_EQ(rc, 27);
}

TEST(orbis_ps4_altstack_program_copyout) { altstack_program(false, 0); }
TEST(orbis_ps5_altstack_program_copyout) { altstack_program(true, 0); }
TEST(orbis_ps4_altstack_program_copyin) { altstack_program(false, 1); }
TEST(orbis_ps5_altstack_program_copyin) { altstack_program(true, 1); }
TEST(orbis_ps4_altstack_program_disable) { altstack_program(false, 2); }
TEST(orbis_ps5_altstack_program_disable) { altstack_program(true, 2); }
TEST(orbis_ps4_altstack_program_carry) { altstack_program(false, 3); }
TEST(orbis_ps5_altstack_program_carry) { altstack_program(true, 3); }

static uint64_t suspend_frame_handler(rl_ctx *c, uint8_t *mem)
{
    const uint64_t u = c->r[RL_X64_RDX], out = DATA + 0x3c0;
    const uint32_t previous = (UINT32_C(1) << 29) | (UINT32_C(1) << 30);
    const uint32_t live = (UINT32_C(1) << 28) | (UINT32_C(1) << 29);
    const uint32_t chosen[4] = { UINT32_C(1) << 26, 0, 0, 0 };
    if (!u || rl_orbis_ld64(u) != previous || rl_orbis_ld64(u + 72) != RL_ORBIS_EINTR ||
        !(rl_orbis_ld64(u + 192) & 1))
        return rl_guest_fatal(c, "test", "sigsuspend frame must save old mask and EINTR");
    c->r[RL_X64_RDX] = out;
    raw_process_call(340, 0, 0, false, 0);
    if (rl_orbis_ld64(out) != live || !rl_orbis_write(u, chosen, sizeof chosen))
        return rl_guest_fatal(c, "test", "sigsuspend handler mask or return mask was not preserved");
    return pop64(c, mem);
}

static void suspend_frame_checks(rl_ctx *c)
{
    const uint64_t p = DATA + 0x300;
    const uint32_t previous[4] = { (UINT32_C(1) << 29) | (UINT32_C(1) << 30), 0, 0, 0 };
    const uint32_t temporary[4] = { UINT32_C(1) << 28, 0, 0, 0 };
    const uint64_t action[4] = { CODE + 0x300, 0x40, 0, 0 };
    CHECK(rl_orbis_write(p, previous, sizeof previous));
    CHECK(rl_orbis_write(p + 16, temporary, sizeof temporary));
    CHECK(rl_orbis_write(p + 32, action, sizeof action));
    c->r[RL_X64_RDX] = 0;
    raw_process_call(416, 30, p + 32, false, 0);
    raw_process_call(340, 3, p, false, 0);
    CHECK_EQ(H1("raise", 30), 0);
    raw_process_call(343, p + 64, 0, false, 0);
    CHECK_EQ(rl_orbis_ld64(p + 64), UINT32_C(1) << 29);
    raw_process_call(341, p + 16, 0, true, RL_ORBIS_EINTR);
    c->r[RL_X64_RDX] = p + 64;
    raw_process_call(340, 0, 0, false, 0);
    CHECK_EQ(rl_orbis_ld64(p + 64), UINT32_C(1) << 26);
}

static uint64_t suspend_frame_program_entry(rl_ctx *c, uint8_t *mem)
{
    g_c = c;
    suspend_frame_checks(c);
    c->r[RL_X64_RAX] = 1;
    c->r[RL_X64_RDI] = t_stopped() ? 26 : 27;
    return rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL);
}

static int run_suspend_frame_program(void *arg)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_program p = make_program(segs, NULL, 0, NULL, 0);
    const rl_fn_entry fns[] = {
        { CODE, 0x10, 0, suspend_frame_program_entry },
        { CODE + 0x300, 0x10, 0, suspend_frame_handler },
    };
    g_unit.fns = fns;
    g_unit.fn_count = sizeof fns / sizeof *fns;
    p.gfx10 = *(const bool *)arg;
    return rl_orbis_run(&p);
}

static void suspend_frame_program(bool ps5)
{
    char log[4096];
    const int rc = in_child(run_suspend_frame_program, &ps5, log, sizeof log);
    if (rc != 27)
        fputs(log, stderr);
    CHECK_EQ(rc, 27);
}

TEST(orbis_ps4_signal_model_suspend_frame) { suspend_frame_program(false); }
TEST(orbis_ps5_signal_model_suspend_frame) { suspend_frame_program(true); }
#endif

TEST(orbis_ps5_raw_process_identity) { raw_process_identity(true); }
TEST(orbis_ps4_raw_process_identity) { raw_process_identity(false); }
TEST(orbis_ps5_raw_process_umask) { raw_process_umask(true); }
TEST(orbis_ps4_raw_process_umask) { raw_process_umask(false); }
TEST(orbis_ps5_raw_process_limits) { raw_process_limits(true); }
TEST(orbis_ps4_raw_process_limits) { raw_process_limits(false); }
TEST(orbis_ps5_raw_process_usage) { raw_process_usage(true); }
TEST(orbis_ps4_raw_process_usage) { raw_process_usage(false); }
TEST(orbis_ps5_raw_process_sched) { raw_process_sched(true); }
TEST(orbis_ps4_raw_process_sched) { raw_process_sched(false); }

static uint64_t scratch(void)
{
    uint64_t a = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    return a;
}

#ifndef _WIN32
static uint64_t audio_out_init_entry(rl_ctx *c, uint8_t *mem)
{
    const uint64_t saved = c->r[RL_X64_RSP], sp = DATA + 0x400, back = CODE + 4;
    const uint64_t pc = rl_orbis_ld64(SLOTS);
    rl_fn call = rl_orbis_miss(c, pc);
    if (!call)
        return 90;
    const uint32_t results[] = { 0, 0x8026000e, 0, 0x8026000e };
    for (unsigned i = 0; i < sizeof results / sizeof results[0]; i++) {
        if (i == 2)
            rl_orbis_audio_out_reset();
        if (!rl_orbis_write(sp, &back, sizeof back))
            return 91;
        c->pc = pc;
        c->r[RL_X64_RSP] = sp;
        if (call(c, mem) != back || c->r[RL_X64_RSP] != sp + 8 || c->r[RL_X64_RAX] != results[i])
            return 92 + i;
    }
    c->r[RL_X64_RSP] = saved;
    c->r[RL_X64_RDI] = 47;
    CALL_SLOT(SLOT_EXIT, CODE + 2, CODE + 1);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static int audio_out_init_child(void *arg)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    uint64_t nid;
    if (!rl_orbis_nid_parse("JfEPXVxhFqA", &nid))
        return 96;
    const rl_orbis_import imports[] = {
        { SLOTS, nid, "libSceAudioOut", "libSceAudioOut" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
    const rl_fn_entry entry = { CODE, 8, 0, audio_out_init_entry };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    p.gfx10 = *(const bool *)arg;
    return rl_orbis_run(&p);
}

TEST(orbis_legacy_audio_out_init_is_once_per_profile_and_resets)
{
    for (unsigned i = 0; i < 2; i++) {
        bool ps5 = i != 0;
        char out[4096];
        int rc = in_child(audio_out_init_child, &ps5, out, sizeof out);
        if (rc != 47)
            fputs(out, stderr);
        CHECK_EQ(rc, 47);
    }
}

static uint64_t content_delete_entry(rl_ctx *c, uint8_t *mem)
{
    const uint64_t data = scratch(), work = scratch(), saved = c->r[RL_X64_RSP];
    const uint64_t pc = rl_orbis_ld64(SLOTS), sp = data + 128, back = CODE + 4;
    rl_fn call = rl_orbis_miss(c, pc);
    uint64_t params[4] = { 0 }, check[4];
    const uint32_t expected[] = { 0x809d5001u, 0x809d5001u, 0x809d5001u, 0, 0x809d5003u };
    if (!data || !work || !call)
        return 90;
    for (unsigned i = 0; i < sizeof expected / sizeof expected[0]; ++i) {
        if (i == 3) {
            params[0] = 4;
            params[1] = 0x4000;
            params[2] = 0x1c;
            params[3] = work;
        }
        if (!rl_orbis_write(data, params, sizeof params) || !rl_orbis_write(sp, &back, sizeof back))
            return 91;
        c->pc = pc;
        c->r[RL_X64_RSP] = sp;
        c->r[RL_X64_RDI] = i ? data : 0;
        if (call(c, rl_orbis_mem()) != back || c->r[RL_X64_RSP] != sp + 8 ||
            c->r[RL_X64_RAX] != expected[i] || !rl_orbis_read(data, check, sizeof check) ||
            memcmp(check, params, sizeof check))
            return 92 + i;
    }
    c->r[RL_X64_RSP] = saved;
    c->r[RL_X64_RDI] = 47;
    CALL_SLOT(SLOT_EXIT, CODE + 2, CODE + 1);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static int content_delete_child(void *arg)
{
    (void)arg;
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import imports[] = {
        { SLOTS, UINT64_C(0xce8c5bd301028443), "libSceContentDelete", "libSceContentDelete" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program program = make_program(segs, imports, sizeof imports / sizeof imports[0], NULL, 0);
    const rl_fn_entry entry = { CODE, 8, 0, content_delete_entry };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    program.gfx10 = true;
    return rl_orbis_run(&program);
}

TEST(orbis_content_delete_measured_init_sequence)
{
    char out[8192];
    CHECK_EQ(in_child(content_delete_child, NULL, out, sizeof out), 47);
}

static unsigned content_search_mode;

static uint64_t content_search_entry(rl_ctx *c, uint8_t *mem)
{
    rl_log(RL_LOG_WARN, "content-search-test", "entered authored ContentSearch fixture");
    uint8_t record[72], after[72];
    memset(record, 0xc7, 64);
    memset(record + 64, 0x6d, 8);
    if (content_search_mode == 3)
        record[63] = 0xc6;
    if (!rl_orbis_write(MSG, record, sizeof record))
        return rl_guest_fatal(c, "content-search-test", "could not seed record");
    c->r[RL_X64_RDI] = content_search_mode == 4 ? 0 : MSG;
    CALL_SLOT(SLOTS, CODE + 4, CODE);
    if (c->r[RL_X64_RAX] != UINT32_C(0x809d1003) ||
        !rl_orbis_read(MSG, after, sizeof after) || memcmp(after, record, sizeof record))
        return rl_guest_fatal(c, "content-search-test", "wrong refusal or changed record");
    if (content_search_mode == 5)
        CALL_SLOT(SLOT_MISSING, CODE + 4, CODE);
    c->r[RL_X64_RDI] = 46;
    CALL_SLOT(SLOT_EXIT, CODE + 4, CODE);
    return rl_guest_fatal(c, "content-search-test", "_exit returned");
}

static int content_search_child(void *arg)
{
    content_search_mode = *(unsigned *)arg;
    const char *setting = content_search_mode == 1 ? "" : content_search_mode == 2 ? "sceContentSearchInitSuffix" : "other,sceContentSearchInit,another";
    if (setenv("RELIFT_ORBIS_ASSUME", setting, 1))
        return 78;
    const char *lib = "libSceContentSearch";
    const rl_orbis_import imports[] = {
        { SLOTS, UINT64_C(0x74f8f866d45c2169), lib, lib },
        { SLOT_MISSING, UINT64_C(0xd71499a1d07681e0), lib, lib },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof *imports, NULL, 0);
    p.gfx10 = content_search_mode != 6;
    const rl_fn_entry entry = { CODE, 8, 0, content_search_entry };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    return rl_orbis_run(&p);
}

TEST(orbis_ps5_content_search_refuses_only_measured_record)
{
    const char *stops[] = { NULL, "requires RELIFT_ORBIS_ASSUME", "requires RELIFT_ORBIS_ASSUME",
        "unverified ContentSearch record", "unverified ContentSearch record", "sceContentSearchTerm", "0x74f8f866d45c2169" };
    for (unsigned i = 0; i < sizeof stops / sizeof *stops; ++i) {
        char out[8192];
        int rc = in_child(content_search_child, &i, out, sizeof out);
        if (rc != (stops[i] ? 70 : 46))
            fputs(out, stderr);
        CHECK(strstr(out, "entered authored ContentSearch fixture") != NULL);
        CHECK_EQ(rc, stops[i] ? 70 : 46);
        if (stops[i])
            CHECK(strstr(out, stops[i]) != NULL);
    }
}

#endif

TEST(orbis_sce_pthread_create_copies_each_tls_template_to_each_worker)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t a = scratch();
    CHECK(a != 0);
    uint8_t image[] = { 21, 43 };
    CHECK(rl_orbis_write(a, image, sizeof image));
    const rl_orbis_tls_template templates[] = {
        { a, 1, 16, 16 },
        { 0, 0, 0, 0 },
        { a + 1, 1, 32, 64 },
    };
    const rl_orbis_program p = { .tls_templates = templates, .tls_count = 3, .tls_extent = 64, .tls_max_align = 32 };
    CHECK(rl_orbis_configure_tls(&p));
    for (int i = 0; i < 2; i++) {
        CHECK_EQ(H6("scePthreadCreate", a + 8, 0, CODE + 0x980, 0, 0, 0), 0);
        CHECK_EQ(H2("scePthreadJoin", rl_orbis_ld64(a + 8), a + 16), 0);
        CHECK_EQ(rl_orbis_ld64(a + 16), 42);
    }
    uint8_t out[2] = {0};
    CHECK(rl_orbis_read(a, out, sizeof out));
    CHECK(!memcmp(image, out, sizeof out));
    rl_orbis_set_tls_template(0, 0, 0, 0);
    rl_orbis_release(a, RL_ORBIS_PAGE);
}

#ifndef _WIN32
typedef struct agc_builder_refusal {
    const char *api, *reason;
    uint32_t offset, count, room;
    bool readable;
} agc_builder_refusal;

static uint64_t g_agc_before[4];
static const uint32_t g_agc_words_before[] = { 0xbad0, 0xbad1, 0xbad2, 0xbad3, 0xbad4, 0xbad5 };

static void agc_builder_refusal_snapshot(const char *kind, const char *text)
{
    (void)kind;
    (void)text;
    uint64_t record[4];
    uint32_t words[sizeof g_agc_words_before / sizeof g_agc_words_before[0]];
    if (rl_orbis_read(INSTANCE_DCB, record, sizeof record) && rl_orbis_read(INSTANCE_WORDS, words, sizeof words) &&
        !memcmp(record, g_agc_before, sizeof record) && !memcmp(words, g_agc_words_before, sizeof words))
        fprintf(stderr, "AGC builder record and packet buffer unchanged\n");
}

static int agc_builder_refusal_child(void *value)
{
    const agc_builder_refusal *t = value;
    g_c = boot(NULL);
    if (!g_c)
        return 81;
    g_agc_before[0] = g_agc_before[2] = INSTANCE_WORDS;
    g_agc_before[1] = g_agc_before[3] = INSTANCE_WORDS + t->room;
    if (!rl_orbis_write(INSTANCE_DCB, g_agc_before, sizeof g_agc_before) ||
        !rl_orbis_write(INSTANCE_WORDS, g_agc_words_before, sizeof g_agc_words_before))
        return 82;
    rl_orbis_set_stop_hook(agc_builder_refusal_snapshot);
    (void)hle(t->api, INSTANCE_DCB, t->offset, t->readable ? SH_RANGE_VALUES : 1, t->count, 0, 0);
    return 83;
}

TEST(orbis_ps5_agc_data_packet_payload_follows_two_words)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const char *name = "sceAgcGetDataPacketPayloadAddress_0090";
    CHECK_EQ(table_nid(name), UINT64_C(0x57ef94801b50867d));
    const uint32_t packet[] = { 0xc0017600, 0xc, 0xdecafbad };
    CHECK(rl_orbis_write(WORDS, packet, sizeof packet));
    const uint64_t sentinels[] = { 0x1122, 0x3344, 0x5566 };
    CHECK(rl_orbis_write(OUTPUT, sentinels, sizeof sentinels));
    CHECK_EQ(H3(name, OUTPUT + 8, WORDS, 1), 0);
    uint64_t result[3];
    CHECK(rl_orbis_read(OUTPUT, result, sizeof result));
    CHECK_EQ(result[0], sentinels[0]);
    CHECK_EQ(result[1], WORDS + 8);
    CHECK_EQ(result[2], sentinels[2]);
    uint32_t after[3];
    CHECK(rl_orbis_read(WORDS, after, sizeof after));
    CHECK(!memcmp(after, packet, sizeof packet));
}

TEST(orbis_ps5_agc_register_builder_refusal_preserves_cursor_and_buffer)
{
    agc_builder_refusal cases[] = {
        { "sceAgcAcbJump", "unmeasured selector", 3, 0, 24, false },
        { "sceAgcDcbJump", "nonzero trailing operands", 0, 0, 24, false },
        { "sceAgcDcbCondExec", "nonzero trailing operands", 0, 0, 24, false },
        { "sceAgcDcbRewind", "nonzero trailing operands", 0, 0, 24, false },
        { "sceAgcDcbSetBaseIndirectArgs", "nonzero trailing operands", 0, 0, 24, false },
        { "sceAgcDcbDrawIndexIndirect", "nonzero trailing operands", 0, 0, 24, false },
        { "sceAgcGetDataPacketPayloadAddress_0090", "unsupported payload type", INSTANCE_WORDS, 0, 24, true },
        { "sceAgcGetDataPacketPayloadAddress_0090", "invalid packet", 0, 0, 24, false },
        { "sceAgcGetDataPacketPayloadAddress_0090", "invalid output", INSTANCE_DCB, 0, 24, false },
        { "sceAgcCbNop", "unmeasured", 3, 0, 24, false },
        { "sceAgcCbNop", "overflow callback required", 2, 0, 4, false },
        { "sceAgcDcbSetCxRegisterDirect", "unsupported register offset", 0x2000, 0, 24, true },
        { "sceAgcDcbSetUcRegisterDirect", "unsupported register offset", 0x4000, 0, 24, true },
        { "sceAgcCbSetShRegisterRangeDirect", "unsupported register range", 0x400, 1, 24, true },
        { "sceAgcCbSetShRegisterRangeDirect", "unsupported register range", 8, 0, 24, true },
        { "sceAgcCbSetShRegisterRangeDirect", "unsupported register range", 0x3ff, 2, 24, true },
        { "sceAgcCbSetShRegisterRangeDirect", "unreadable register values", 8, 2, 24, false },
        { "sceAgcDcbSetCxRegisterDirect", "overflow callback required", 0x200, 0, 8, true },
        { "sceAgcDcbSetUcRegisterDirect", "overflow callback required", 0x242, 0, 8, true },
        { "sceAgcCbSetShRegisterRangeDirect", "overflow callback required", 8, 2, 12, true },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        char out[4096];
        int rc = in_child(agc_builder_refusal_child, &cases[i], out, sizeof out);
        if (rc != 70 || !strstr(out, cases[i].api) || !strstr(out, cases[i].reason) ||
            !strstr(out, "AGC builder record and packet buffer unchanged"))
            fprintf(stderr, "refusal %u: %s\n", i, out);
        CHECK_EQ(rc, 70);
        CHECK(strstr(out, "orbis-agc:") != NULL && strstr(out, cases[i].api) != NULL && strstr(out, cases[i].reason) != NULL);
        CHECK(strstr(out, "AGC builder record and packet buffer unchanged") != NULL);
    }
}
#endif

static void populated_draw_registers(const char *name, uint32_t header, uint32_t base, uint32_t offset)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t at = INSTANCE_WORDS, table = at + 64;
    const uint64_t builder[] = { at, at + 20, at, at + 20 };
    const uint32_t pairs[] = { offset, 4, offset + 1, 9 };
    const uint32_t packet[] = { header, (uint32_t)table, (uint32_t)(table >> 32), 0x80000000, 2 };
    uint32_t got[5];
    CHECK(rl_orbis_write(INSTANCE_DCB, builder, sizeof builder));
    CHECK(rl_orbis_write(table, pairs, sizeof pairs));
    CHECK_EQ(H3(name, INSTANCE_DCB, table, 2), at);
    CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), at + sizeof packet);
    CHECK(rl_orbis_read(at, got, sizeof got));
    CHECK(!memcmp(got, packet, sizeof packet));
    CHECK(rl_orbis_read(table, got, sizeof pairs));
    CHECK(!memcmp(got, pairs, sizeof pairs));
    const uint32_t updated = 17;
    CHECK(rl_orbis_write(table + 4, &updated, sizeof updated));
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    bool ok = rl_orbis_pm4_run(p, at, 5) && rl_orbis_pm4_reg(p, base + offset) == updated &&
              rl_orbis_pm4_reg(p, base + offset + 1) == 9;
    rl_orbis_pm4_free(p);
    CHECK(ok);
}

TEST(orbis_ps5_agc_populated_shader_pairs)
{
    populated_draw_registers("sceAgcDcbSetShRegistersIndirect", 0xc0036300, 0x2c00, 0xc8);
}

TEST(orbis_ps5_agc_populated_uconfig_pairs)
{
    populated_draw_registers("sceAgcDcbSetUcRegistersIndirect", 0xc0036400, 0xc000, 0x242);
}

TEST(orbis_ps5_agc_populated_context_pairs_round_trip)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t at = INSTANCE_WORDS, table = at + 64;
    const uint64_t builder[] = { at, at + 20, at, at + 20 };
    const uint32_t pairs[] = { 0x191, 0x400, 0x29b, 2 };
    const uint32_t packet[] = { 0xc0039f00, (uint32_t)table, (uint32_t)(table >> 32), 0x80000000, 2 };
    uint32_t got[5];
    CHECK(rl_orbis_write(INSTANCE_DCB, builder, sizeof builder));
    CHECK(rl_orbis_write(table, pairs, sizeof pairs));
    CHECK_EQ(H3("sceAgcDcbSetCxRegistersIndirect", INSTANCE_DCB, table, 2), at);
    CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), at + 20);
    CHECK(rl_orbis_read(at, got, sizeof got));
    CHECK(!memcmp(got, packet, sizeof packet));
    CHECK(rl_orbis_read(table, got, sizeof pairs));
    CHECK(!memcmp(got, pairs, sizeof pairs));
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    bool ok = rl_orbis_pm4_run(p, at, 5) && rl_orbis_pm4_reg(p, 0xa191) == 0x400 && rl_orbis_pm4_reg(p, 0xa29b) == 2;
    rl_orbis_pm4_free(p);
    CHECK(ok);
}

#ifndef _WIN32
typedef struct invalid_register_case {
    const char *name;
    uint32_t limit, mode;
} invalid_register_case;

static int invalid_register_table(void *arg)
{
    const invalid_register_case *c = arg;
    unsigned mode = c->mode;
    g_c = boot(NULL);
    if (!g_c)
        return 92;
    const uint64_t at = INSTANCE_WORDS;
    const uint64_t builder[] = { at, at + 20, at, at + 20 };
    const uint64_t tables[] = { 0, at + 65, DATA + RL_ORBIS_PAGE - 8, at + 64, at, INSTANCE_DCB, at + 64 };
    const uint32_t pairs[] = { 0x191, 0x400, c->limit, 0 };
    if (!rl_orbis_write(INSTANCE_DCB, builder, sizeof builder) || !rl_orbis_write(at + 64, pairs, sizeof pairs))
        return 93;
    return (int)H3(c->name, INSTANCE_DCB, tables[mode], mode == 3 ? 0x4000 : 2);
}

TEST(orbis_ps5_agc_invalid_context_tables_stop)
{
    invalid_register_case cases[] = {
        { "sceAgcDcbSetCxRegistersIndirect", 0x2000, 0 },
        { "sceAgcDcbSetShRegistersIndirect", 0x400, 0 },
        { "sceAgcDcbSetUcRegistersIndirect", 0x4000, 0 },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        for (unsigned mode = 0; mode < 7; ++mode) {
            char out[4096];
            cases[i].mode = mode;
            CHECK_EQ(in_child(invalid_register_table, &cases[i], out, sizeof out), 70);
            CHECK(strstr(out, cases[i].name));
        }
    }
}
#endif

TEST(orbis_ps5_agc_direct_sh_merges_only_adjacent_offsets)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t at = INSTANCE_WORDS, src = at + 256;
    const uint32_t pairs[] = { 0x20c, 1, 0x20d, 2, 0x22a, 3, 0x22a, 4, 0x212, 5,
                               0x213, 6, 0x228, 7, 0x207, 8, 0x208, 9, 0x209, 10 };
    const uint32_t expected[] = {
        0xc0027600, 0x20c, 1, 2, 0xc0017600, 0x22a, 3, 0xc0017600, 0x22a, 4,
        0xc0027600, 0x212, 5, 6, 0xc0017600, 0x228, 7, 0xc0037600, 0x207, 8, 9, 10,
    };
    const uint64_t end = at + sizeof expected, record[] = { at - 8, end, at, end };
    const uint32_t guard = 0xbad0bad0;
    CHECK(rl_orbis_write(INSTANCE_DCB, record, sizeof record));
    CHECK(rl_orbis_write(src, pairs, sizeof pairs));
    CHECK(rl_orbis_write(end, &guard, sizeof guard));
    CHECK_EQ(H6("sceAgcCbSetShRegistersDirect", INSTANCE_DCB, src, 10, 8, 17, 29), at);
    CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), end);
    uint32_t after;
    CHECK(rl_orbis_read(end, &after, sizeof after));
    CHECK_EQ(after, guard);
    uint32_t actual[sizeof expected / sizeof expected[0]];
    CHECK(rl_orbis_read(at, actual, sizeof actual));
    CHECK(!memcmp(actual, expected, sizeof expected));
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    bool ok = rl_orbis_pm4_run(p, at, sizeof expected / 4) && rl_orbis_pm4_reg(p, 0x2e2a) == 4 &&
              rl_orbis_pm4_reg(p, 0x2e09) == 10 && rl_orbis_pm4_reg(p, 0x2e0d) == 2;
    rl_orbis_pm4_free(p);
    CHECK(ok);
}

#ifndef _WIN32
static int bad_direct_sh(void *arg)
{
    unsigned mode = *(unsigned *)arg;
    g_c = boot(NULL);
    if (!g_c)
        return 81;
    const uint64_t src = INSTANCE_WORDS + 256;
    const uint32_t pairs[] = { 0x3ff, 3, mode == 2 ? 0x400 : 0, 4 };
    g_agc_before[0] = g_agc_before[2] = INSTANCE_WORDS;
    g_agc_before[1] = g_agc_before[3] = INSTANCE_WORDS + (mode == 3 ? 20 : 24);
    if (!rl_orbis_write(INSTANCE_DCB, g_agc_before, sizeof g_agc_before) ||
        !rl_orbis_write(INSTANCE_WORDS, g_agc_words_before, sizeof g_agc_words_before) ||
        !rl_orbis_write(src, pairs, sizeof pairs))
        return 82;
    rl_orbis_set_stop_hook(agc_builder_refusal_snapshot);
    (void)H3("sceAgcCbSetShRegistersDirect", INSTANCE_DCB, mode == 1 ? DATA + RL_ORBIS_PAGE - 8 : src,
             mode == 0 ? 0 : mode == 4 ? 65 : 2);
    return 83;
}

TEST(orbis_ps5_agc_direct_sh_refuses_before_publishing)
{
    for (unsigned mode = 0; mode < 5; ++mode) {
        char out[4096];
        CHECK_EQ(in_child(bad_direct_sh, &mode, out, sizeof out), 70);
        CHECK(strstr(out, "sceAgcCbSetShRegistersDirect"));
        CHECK(strstr(out, "AGC builder record and packet buffer unchanged"));
    }
}
#endif

TEST(orbis_ps5_agc_empty_direct_sh_emits_no_packet)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t at = INSTANCE_WORDS, guard = UINT64_C(0xababababcdcdcdcd);
    const uint64_t record[] = { at, at + 32, at, at + 32 };
    CHECK(rl_orbis_write(INSTANCE_DCB, record, sizeof record));
    CHECK(rl_orbis_write(at, &guard, sizeof guard));
    for (unsigned i = 0; i <= 1; ++i) {
        CHECK_EQ(H3("sceAgcCbSetShRegistersDirect", INSTANCE_DCB, i * 0x1000, 0), 0);
        CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), at);
        CHECK_EQ(rl_orbis_ld64(at), guard);
    }
}

TEST(orbis_ps5_agc_index_size_0600_emits_measured_packets)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t at = INSTANCE_WORDS;
    const uint64_t record[] = { at, at + 12, at, at + 12 };
    const uint32_t values[] = { 0x400, 0x441, 0x480 };
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(rl_orbis_write(INSTANCE_DCB, record, sizeof record));
        CHECK_EQ(H6("sceAgcDcbSetIndexSize_0600", INSTANCE_DCB, i == 1, i, 0, 0, 0), at);
        CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), at + 12);
        uint32_t got[3], expected[] = { 0xc0017a00, 0x20000243, values[i] };
        CHECK(rl_orbis_read(at, got, sizeof got));
        CHECK(!memcmp(got, expected, sizeof got));
    }
}

TEST(orbis_ps5_agc_indirect_register_builders_and_address_patches_share_a_packet)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const struct {
        const char *builder, *patch;
        uint32_t header;
    } cases[] = {
        { "sceAgcDcbSetCxRegistersIndirect", "sceAgcSetCxRegIndirectPatchSetAddress", 0xc0039f00u },
        { "sceAgcDcbSetShRegistersIndirect", "sceAgcSetShRegIndirectPatchSetAddress", 0xc0036300u },
        { "sceAgcDcbSetUcRegistersIndirect", "sceAgcSetUcRegIndirectPatchSetAddress", 0xc0036400u },
    };
    const uint64_t first = INSTANCE_WORDS + 4;
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        uint64_t record[] = { INSTANCE_WORDS, first + 20, first, first + 20 };
        CHECK(rl_orbis_write(INSTANCE_DCB, record, sizeof record));
        CHECK_EQ(H6(cases[i].builder, INSTANCE_DCB, 0x1000, 0, 0, 0, 0), first);
        CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), first + 20);
        uint32_t expect[] = { cases[i].header, 0x1000, 0, 0x80000000u, 0 }, words[5];
        CHECK(rl_orbis_read(first, words, sizeof words));
        CHECK(!memcmp(words, expect, sizeof words));
        {
            CHECK(table_nid(cases[i].patch) != 0);
            uint64_t addr = i == 0 ? UINT64_C(0x234560000) : i == 1 ? UINT64_C(0x20000000) : UINT64_C(0x34560000);
            CHECK(rl_orbis_write(INSTANCE_DCB, record, sizeof record));
            CHECK_EQ(H6(cases[i].builder, INSTANCE_DCB, 0, 0, 0, 0, 0), first);
            CHECK_EQ(H2(cases[i].patch, first, addr), 0);
            expect[1] = (uint32_t)addr;
            expect[2] = (uint32_t)(addr >> 32);
            CHECK(rl_orbis_read(first, words, sizeof words));
            CHECK(!memcmp(words, expect, sizeof words));
            CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), first + 20);
        }
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
        CHECK(p != NULL);
        bool ok = rl_orbis_pm4_run(p, first, 5) && p->packets == 1;
        if (!ok)
            fprintf(stderr, "could not consume %s output: %s\n", cases[i].builder, p->error);
        rl_orbis_pm4_free(p);
        CHECK(ok);
    }
}

TEST(orbis_libc_memory_returns_guest_addresses_and_copies_exact_bytes)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t src = scratch(), dst = scratch();
    unsigned char input[600], output[600];
    for (size_t i = 0; i < sizeof input; ++i)
        input[i] = (unsigned char)(i * 7);
    CHECK(rl_orbis_write(src, input, sizeof input));
    CHECK_EQ(H3("memset", dst, 0x187, sizeof output), dst);
    CHECK(rl_orbis_read(dst, output, sizeof output));
    for (size_t i = 0; i < sizeof output; ++i)
        CHECK_EQ(output[i], 0x87);
    CHECK_EQ(H3("memcpy", dst, src, sizeof input), dst);
    CHECK(rl_orbis_read(dst, output, sizeof output));
    CHECK(memcmp(input, output, sizeof input) == 0);
    CHECK_EQ(H3("memcpy", dst, 0, 0), dst);
}

TEST(orbis_libc_string_functions_preserve_standard_c_boundaries)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t a = scratch(), b = a + 16, c = a + 32;
    CHECK(rl_orbis_write(a, "abc", 4));
    const char high[] = { (char)0xfe, 0 };
    CHECK(rl_orbis_write(c, high, sizeof high));
    CHECK(rl_orbis_write(b, "abcdef", 7));
    CHECK_EQ(H1("strlen", a), 3);
    CHECK((int32_t)H2("strcmp", a, c) < 0);
    CHECK_EQ(H3("strncmp", a, b, 3), 0);
    CHECK((int32_t)H3("strncmp", a, b, 4) < 0);
    CHECK_EQ(H2("strstr", b, a), b);
    CHECK_EQ(H2("strstr", b, c), 0);
    CHECK(rl_orbis_write(c, "d", 2));
    CHECK_EQ(H2("strstr", b, c), b + 3);
    CHECK_EQ(H3("strncat", a, c, 1), a);
    char out[8];
    CHECK(rl_orbis_read(a, out, 5));
    CHECK(memcmp(out, "abcd", 5) == 0);
    CHECK_EQ(H3("strncpy", c, a, 7), c);
    CHECK(rl_orbis_read(c, out, 7));
    CHECK(memcmp(out, "abcd\0\0", 7) == 0);
    CHECK_EQ(H3("strncpy", c, b, 3), c);
    CHECK(rl_orbis_read(c, out, 4));
    CHECK(memcmp(out, "abcd", 4) == 0);
}

TEST(orbis_ps5_agc_indirect_add_register_patches_increment_count_and_preserve_the_table)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const struct {
        const char *builder, *set_address, *add;
        uint32_t reg_base;
    } cases[] = {
        { "sceAgcDcbSetCxRegistersIndirect", "sceAgcSetCxRegIndirectPatchSetAddress", "sceAgcSetCxRegIndirectPatchAddRegisters", 0xa000 },
        { "sceAgcDcbSetUcRegistersIndirect", "sceAgcSetUcRegIndirectPatchSetAddress", "sceAgcSetUcRegIndirectPatchAddRegisters", 0xc000 },
        { "sceAgcDcbSetShRegistersIndirect", "sceAgcSetShRegIndirectPatchSetAddress", "sceAgcSetShRegIndirectPatchAddRegisters", 0x2c00 },
    };
    const uint64_t table = INSTANCE_WORDS + 64;
    const uint32_t pair[] = { 0x21, 0x98765432u };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        const uint64_t record[] = { INSTANCE_WORDS, INSTANCE_WORDS + 20, INSTANCE_WORDS, INSTANCE_WORDS + 20 };
        CHECK(rl_orbis_write(INSTANCE_DCB, record, sizeof record));
        CHECK(rl_orbis_write(table, pair, sizeof pair));
        CHECK_EQ(H2(cases[i].builder, INSTANCE_DCB, 0), INSTANCE_WORDS);
        if (!i)
            CHECK_EQ(H2(cases[i].set_address, INSTANCE_WORDS, table), 0);
        uint32_t before[5], after[5], loaded[2];
        CHECK(rl_orbis_read(INSTANCE_WORDS, before, sizeof before));
        CHECK(table_nid(cases[i].add) != 0);
        CHECK_EQ(H2(cases[i].add, INSTANCE_WORDS, 1), 0);
        CHECK(rl_orbis_read(INSTANCE_WORDS, after, sizeof after));
        CHECK(!memcmp(before, after, 4 * sizeof before[0]));
        CHECK_EQ(after[4], before[4] + 1);
        CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), INSTANCE_WORDS + 20);
        CHECK(rl_orbis_read(table, loaded, sizeof loaded));
        CHECK(!memcmp(loaded, pair, sizeof loaded));
        if (i)
            CHECK_EQ(H2(cases[i].set_address, INSTANCE_WORDS, table), 0);
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
        CHECK(p != NULL);
        bool ok = rl_orbis_pm4_run(p, INSTANCE_WORDS, 5) && rl_orbis_pm4_reg(p, cases[i].reg_base + pair[0]) == pair[1];
        rl_orbis_pm4_free(p);
        CHECK(ok);
    }
}

static int run_stack_packet(const char *name, const stack_packet_case *t)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import imports[] = {
        { SLOT_MISSING, table_nid(name), "libSceAgc", "libSceAgc" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, 2, NULL, 0);
    const rl_fn_entry entry = { CODE, 0x10, 0, stack_packet_entry };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    p.entry = CODE;
    p.gfx10 = true;
    g_stack_packet = t;
    const int status = rl_orbis_run(&p);
    g_stack_packet = NULL;
    return status;
}

typedef struct { const char *name; const stack_packet_case *packet; } stack_packet_run;

#ifndef _WIN32
static int stack_packet_child(void *arg)
{
    const stack_packet_run *t = arg;
    return run_stack_packet(t->name, t->packet);
}
#endif

static void check_stack_packet(const char *name, const stack_packet_case *t)
{
#ifdef _WIN32
    CHECK_EQ(run_stack_packet(name, t), 43);
#else
    stack_packet_run run = { name, t };
    char out[2048];
    const int status = in_child(stack_packet_child, &run, out, sizeof out);
    if (status != 43)
        fprintf(stderr, "%s import stack: %s\n", name, out);
    CHECK_EQ(status, 43);
#endif
}

TEST(orbis_ps5_agc_import_stack_acquire)
{
    const stack_packet_case t = { .a = { INSTANCE_DCB, 0x1000 },
        .stack = { UINT64_C(0x1234567800000000), 0x190, 0x200 },
        .packet = { 0xc0065800 }, .words = 8 };
    check_stack_packet("sceAgcDcbAcquireMem", &t);
}

TEST(orbis_ps5_agc_acquire_cache_ranges)
{
    const char *name = "sceAgcDcbAcquireMem";
    const uint32_t controls[] = { 0x203a0, 0x20380, 0x2c280, 0x2c380 };
    stack_packet_case t = { .a = { INSTANCE_DCB }, .stack = { UINT64_C(0xabcdef0000000190), 0xdead },
        .packet = { 0xc0065800, 0, 0, 0, 0, 0, 25, 0 }, .words = 8 };
    for (unsigned i = 0; i < 4; ++i) {
        t.a[1] = i != 3;
        t.packet[1] = i != 3 ? 0x80000000 : 0;
        t.a[3] = t.packet[7] = controls[i];
        check_stack_packet(name, &t);
    }
    t.a[4] = UINT64_C(0x123400000000);
    t.a[5] = 0x200000;
    t.packet[2] = 0x2000;
    t.packet[4] = 0x34000000;
    t.packet[5] = 0x12;
    t.a[3] = t.packet[7] = 0x2d388;
    check_stack_packet(name, &t);
    t.a[1] = 1;
    t.packet[1] = 0x80000000;
    t.a[3] = t.packet[7] = 0x9000;
    check_stack_packet(name, &t);
    t.a[3] = t.packet[7] = 0;
    t.a[2] = 0x02000000;
    t.packet[1] = 0x82000000;
    check_stack_packet(name, &t);
    t.a[2] = 0x04000000;
    t.packet[1] = 0x84000000;
    t.packet[2] = 0xfffffffe;
    t.packet[3] = 0xff;
    t.packet[4] = 1;
    t.packet[5] = 0;
    check_stack_packet(name, &t);
#ifndef _WIN32
    stack_packet_run run = { name, &t };
    const uint64_t bad[] = { 2, 0x06000000, 1, UINT64_MAX - 255, 0, 401 };
    for (unsigned i = 0; i < 6; ++i) {
        uint64_t *slot = i < 5 ? &t.a[i + 1] : t.stack;
        uint64_t saved = *slot;
        *slot = bad[i];
        char out[2048];
        CHECK_EQ(in_child(stack_packet_child, &run, out, sizeof out), 70);
        CHECK(strstr(out, "sceAgcDcbAcquireMem: unmeasured engine") != NULL);
        *slot = saved;
    }
#endif
}

#ifndef _WIN32
TEST(orbis_dma_local_control)
{
    const char *key = "RELIFT_ORBIS_ASSUME";
    CHECK_EQ(unsetenv(key), 0);
    CHECK(!rl_orbis_local_control("one"));
    CHECK_EQ(setenv(key, "", 1), 0);
    CHECK(!rl_orbis_local_control("one"));
    CHECK(!rl_orbis_local_control(""));
    CHECK_EQ(setenv(key, "one,two", 1), 0);
    CHECK(rl_orbis_local_control("one") && rl_orbis_local_control("two"));
    CHECK(!rl_orbis_local_control("on") && !rl_orbis_local_control("wo"));
    CHECK(!rl_orbis_local_control("one,two"));
    CHECK_EQ(setenv(key, "two,one", 1), 0);
    CHECK(rl_orbis_local_control("one") && rl_orbis_local_control("two"));
    CHECK_EQ(setenv(key, ",oneMore,, two,", 1), 0);
    CHECK(!rl_orbis_local_control("one") && !rl_orbis_local_control("two") && !rl_orbis_local_control(""));
    CHECK_EQ(unsetenv(key), 0);
}
#endif

#ifndef _WIN32
TEST(orbis_dma_copy_stack)
{
    const char *name = "sceAgcDcbDmaData";
    enum { src = INSTANCE_WORDS + 64, dst = INSTANCE_WORDS + 160 };
    stack_packet_case t = { .a = { INSTANCE_DCB, 0, 3, 0, dst, 3 }, .stack = { 1, src, 68, 1, 0, 1, 0x123456789 },
        .packet = { 0xc0055000, 0xe0302000, src, 0, dst, 0, 0x40000044 }, .words = 7 };
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", name, 1), 0);
    check_stack_packet(name, &t);
    stack_packet_run run = { name, &t };
    char out[2048];
    for (unsigned i = 1; i <= 11; ++i) {
        uint64_t *slot = i < 6 ? &t.a[i] : &t.stack[i - 6];
        *slot ^= 1;
        CHECK_EQ(in_child(stack_packet_child, &run, out, sizeof out), 70);
        CHECK(strstr(out, "sceAgcDcbDmaData:") != NULL);
        *slot ^= 1;
    }
    t.a[4] = src + 4;
    CHECK_EQ(in_child(stack_packet_child, &run, out, sizeof out), 70);
    CHECK(strstr(out, "unverified DMA_DATA overlap") != NULL);
    t.a[4] = dst;
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAgcDcbDmaDataGetSize", 1), 0);
    CHECK_EQ(in_child(stack_packet_child, &run, out, sizeof out), 70);
    CHECK(strstr(out, "unverified DMA register operands") != NULL);
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

TEST(orbis_dma_direct_alias)
{
    const uint32_t page = RL_ORBIS_PAGE, rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, page, rw), 0);
    CHECK_EQ(rl_orbis_direct_allocate(0, page * 2, page * 2, page, RL_ORBIS_DIRECT_CACHED_SHARED, DATA), 0);
    CHECK_EQ(rl_orbis_direct_map(DATA + 8, page * 2, rw, 0, 0, page), 0);
    CHECK_EQ(rl_orbis_direct_map(DATA + 16, page, rw, 0, page, page), 0);
    uint64_t src = rl_orbis_ld64(DATA + 8) + page, dst = rl_orbis_ld64(DATA + 16);
    CHECK(src != dst);
    uint32_t words[] = { 0xc0055000, 0xe0302000, src, src >> 32, dst, dst >> 32, 0x40000044 };
    uint32_t pattern[34];
    for (unsigned i = 0; i < 34; ++i)
        pattern[i] = 45 + i;
    CHECK(rl_orbis_write(src, pattern, sizeof pattern));
    CHECK_EQ(rl_orbis_ld64(src), rl_orbis_ld64(dst));
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAgcDcbDmaData", 1), 0);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->ordered_memory = true;
    for (unsigned offset = 0; offset <= 68; offset += 4) {
        words[4] = dst + offset;
        words[5] = (dst + offset) >> 32;
        CHECK(rl_orbis_write(DATA, words, sizeof words));
        bool ok = rl_orbis_pm4_run(p, DATA, 7);
        CHECK_EQ(ok, offset == 68);
        if (!ok)
            CHECK(strstr(p->error, "overlap") != NULL);
        uint32_t got[34];
        CHECK(rl_orbis_read(dst, got, sizeof got));
        CHECK_EQ(memcmp(got, pattern, 68), 0);
        CHECK_EQ(memcmp(got + 17, ok ? pattern : pattern + 17, 68), 0);
    }
    rl_orbis_pm4_free(p);
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
    CHECK_EQ(rl_orbis_munmap(src - page, page * 2), 0);
    CHECK_EQ(rl_orbis_munmap(dst, page), 0);
    CHECK_EQ(rl_orbis_direct_release(0, page * 2), 0);
}

TEST(orbis_dma_ordered_transfer)
{
    enum { src = DATA + 256, dst = DATA + 512, out = DATA + 768, end = DATA + RL_ORBIS_PAGE };
    uint32_t words[] = {
        0xc0033700, 0x00100200, src, 0, 0x87654321,
        0xc0055000, 0xe0302000, src, 0, dst, 0, 0x40000044,
        0xc0055000, 0xe0302000, dst, 0, out, 0, 0x40000044,
    };
    uint32_t pattern[17], guard[19], got[19];
    for (unsigned i = 0; i < 17; ++i)
        pattern[i] = i + 100;
    memset(guard, 0x3c, sizeof guard);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(rl_orbis_map_fixed(end + RL_ORBIS_PAGE, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    CHECK(rl_orbis_write(DATA, words, sizeof words));
    CHECK(rl_orbis_write(src, pattern, sizeof pattern));
    CHECK(rl_orbis_write(dst - 4, guard, sizeof guard));
    CHECK(rl_orbis_write(out - 4, guard, sizeof guard));
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAgcDcbDmaData", 1), 0);
    CHECK(!rl_orbis_pm4_run(p, DATA + 20, 7));
    CHECK(strstr(p->error, "ordering") != NULL);
    p->ordered_memory = true;
    CHECK(rl_orbis_pm4_run(p, DATA, sizeof words / 4));
    pattern[0] = 0x87654321;
    for (unsigned i = dst; i <= out; i += out - dst) {
        CHECK(rl_orbis_read(i - 4, got, sizeof got));
        CHECK_EQ(memcmp(got + 1, pattern, sizeof pattern), 0);
        CHECK_EQ(got[0], guard[0]);
        CHECK_EQ(got[18], guard[18]);
    }
    CHECK(rl_orbis_write(dst - 4, guard, sizeof guard));
    CHECK(rl_orbis_write(out - 4, guard, sizeof guard));
    CHECK(rl_orbis_write(end - 64, guard, 64));
    const struct { unsigned index; uint32_t value; const char *reason; } bad[] = {
        { 5, 0xc0055001, "opcode 0x50" }, { 6, 0x60302000, "opcode 0x50" },
        { 11, 68, "opcode 0x50" }, { 11, 0xc0000044, "opcode 0x50" }, { 11, 0x40000040, "opcode 0x50" },
        { 7, dst - 4, "overlap" }, { 7, dst + 4, "overlap" }, { 7, 0, "address" }, { 9, dst + 1, "address" },
        { 8, 0x10000, "address" }, { 10, 0x10000, "address" }, { 7, end - 64, "source" },
        { 9, end - 64, "destination" }, { 9, end + RL_ORBIS_PAGE, "destination" },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        CHECK(rl_orbis_write(DATA, words, sizeof words));
        CHECK(rl_orbis_write(DATA + bad[i].index * 4, &bad[i].value, 4));
        CHECK(!rl_orbis_pm4_run(p, DATA + 20, 14));
        CHECK(strstr(p->error, bad[i].reason) != NULL);
        CHECK(rl_orbis_read(dst - 4, got, sizeof got) && !memcmp(got, guard, sizeof got));
        CHECK(rl_orbis_read(out - 4, got, sizeof got) && !memcmp(got, guard, sizeof got));
        CHECK(rl_orbis_read(end - 64, got, 64) && !memcmp(got, guard, 64));
    }
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
    CHECK(rl_orbis_write(DATA, words, sizeof words));
    CHECK(!rl_orbis_pm4_run(p, DATA + 20, 7));
    CHECK(rl_orbis_read(dst - 4, got, sizeof got) && !memcmp(got, guard, sizeof got));
    rl_orbis_pm4_free(p);
}
#endif

TEST(orbis_ps5_agc_dma_placeholder_has_no_transfer)
{
    stack_packet_case t = { .a = { INSTANCE_DCB }, .stack = { [6] = 0x123456789 },
        .packet = { 0xc0055000 }, .words = 7, .decode_error = "opcode 0x50" };
    check_stack_packet("sceAgcDcbDmaData", &t);
    t.a[1] = 0x1000;
    check_stack_packet("sceAgcDcbDmaData", &t);
    t.a[1] = 0;
    t.stack[1] = UINT64_MAX;
    t.packet[2] = t.packet[3] = UINT32_MAX;
    check_stack_packet("sceAgcDcbDmaData", &t);
#ifndef _WIN32
    t.stack[1] = 0;
    stack_packet_run run = { "sceAgcDcbDmaData", &t };
    for (unsigned i = 0; i < 6; ++i) {
        t.stack[i] = 1;
        char out[2048];
        CHECK_EQ(in_child(stack_packet_child, &run, out, sizeof out), 70);
        CHECK(strstr(out, "sceAgcDcbDmaData: unverified DMA stack operands; nonzero=1") != NULL);
        t.stack[i] = 0;
    }
#endif
}

TEST(orbis_ps5_agc_import_stack_release)
{
    const stack_packet_case t = { .a = { INSTANCE_DCB, 0x2b },
        .stack = { [6] = 0x123456789 },
        .packet = { 0xc0064900, 0x52b }, .words = 8 };
    check_stack_packet("sceAgcCbReleaseMem", &t);
}

TEST(orbis_ps5_agc_import_stack_write_data)
{
    const stack_packet_case t = { .a = { INSTANCE_DCB, 4, 0, 0, INSTANCE_WORDS + 64, 1 },
        .stack = { UINT64_C(0x12340000), UINT64_C(0x56780001), 0x9abc0002 },
        .packet = { 0xc0033700, 0x00100200, 0, 0, 0x12345678 }, .words = 5, .decode_error = "WRITE_DATA writes" };
    check_stack_packet("sceAgcDcbWriteData", &t);
}

TEST(orbis_ps5_agc_acquire_builders_feed_the_packet_processor)
{
    CHECK_EQ(H0("sceAgcDcbAcquireMemGetSize"), 32);
    CHECK_EQ(H0("sceAgcAcbAcquireMemGetSize"), 32);
    stack_packet_case t = { .a = { INSTANCE_DCB, 0 }, .packet = { 0xc0065800 }, .words = 8 };
    check_stack_packet("sceAgcDcbAcquireMem", &t);
    t.a[1] = 0x1000;
    check_stack_packet("sceAgcDcbAcquireMem", &t);
    t.packet[7] = 0x1000;
    check_stack_packet("sceAgcAcbAcquireMem", &t);
}

TEST(orbis_ps5_agc_release_builder_feeds_the_packet_processor)
{
    const stack_packet_case t = { .a = { INSTANCE_DCB, 0x2b, UINT64_C(0x116677aa00000000),
        UINT64_C(0x2299bbcc00000000), UINT64_C(0x33aaddff00000000) },
        .packet = { 0xc0064900, 0x52b }, .words = 8 };
    check_stack_packet("sceAgcCbReleaseMem", &t);
}

TEST(orbis_ps5_agc_event_builders_emit_measured_packets_with_named_stops)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t first = INSTANCE_WORDS + 4, end = first + 8;
    const uint64_t record[] = { INSTANCE_WORDS, end + 4, first, end };
    const struct { const char *api; uint32_t arg, body; } cases[] = {
        { "sceAgcDcbEventWrite", 0x3e, 0x3e },
        { "sceAgcAcbEventWrite", 0x1000, 0 },
    };
    CHECK_EQ(H0("sceAgcAcbEventWriteGetSize"), 8);
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        CHECK(rl_orbis_write(INSTANCE_DCB, record, sizeof record));
        CHECK_EQ(H2(cases[i].api, INSTANCE_DCB, cases[i].arg), first);
        CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), end);
        CHECK_EQ(rl_ld32(rl_orbis_mem(), first), 0xc0004600u);
        CHECK_EQ(rl_ld32(rl_orbis_mem(), first + 4), cases[i].body);
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
        CHECK(p != NULL);
        bool ok = !rl_orbis_pm4_run(p, first, 2) && strstr(p->error, "EVENT_WRITE") != NULL;
        rl_orbis_pm4_free(p);
        CHECK(ok);
    }
}

TEST(orbis_avplayer_uses_guest_allocation_and_closes_only_the_given_handle)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t init = DATA + 0x800, post = DATA + 0xb00, out = DATA + 0xc00;
    uint8_t *const mem = rl_orbis_mem();
    rl_st64(mem, init, 0x230);
    rl_st64(mem, init + 8, 0x1000);
    rl_st64(mem, init + 0x10, AV_ALLOC);
    rl_st64(mem, init + 0x18, AV_FREE);
    rl_st64(mem, init + 0x20, AV_ALLOC);
    rl_st64(mem, init + 0x28, AV_FREE);
    rl_st64(mem, out, UINT64_MAX);
    CHECK_EQ(H2("sceAvPlayerInitEx", init, out), 0);
    const uint64_t first = rl_ld64(mem, out);
    CHECK_EQ(first, DATA + 0x1000);
    CHECK_EQ(rl_ld64(mem, AV_CB_LOG), 1);
    CHECK_EQ(rl_ld64(mem, AV_CB_LOG + 8), 0x1000);
    CHECK_EQ(rl_ld64(mem, AV_CB_LOG + 16), 0x20);
    CHECK_EQ(rl_ld64(mem, AV_CB_LOG + 24), 0x5c0);

    rl_st64(mem, init + 8, 0x5a5a0000);
    for (unsigned offset = 0x80; offset <= 0x200; offset += 0x30)
        rl_st64(mem, init + offset, 0xff);
    rl_st32(mem, init + 0x228, 6);
    CHECK_EQ(H2("sceAvPlayerInitEx", init, out), 0);
    const uint64_t second = rl_ld64(mem, out);
    CHECK_EQ(second, DATA + 0x1800);
    CHECK_EQ(rl_ld64(mem, AV_CB_LOG), 2);
    CHECK_EQ(rl_ld64(mem, AV_CB_LOG + 8), 0x5a5a0000);

    rl_st32(mem, post, 0x800000);
    rl_st32(mem, post + 8, 1);
    rl_st32(mem, post + 0x1c, 4);
    CHECK_EQ(H2("sceAvPlayerPostInit", first, post), 0x806a0001u);
    CHECK_EQ(H1("sceAvPlayerStop", first), 0x806a0002u);
    CHECK_EQ(H1("sceAvPlayerStop", first), 0x806a0002u);
    CHECK_EQ(H2("sceAvPlayerPostInit", second, post + 0x40), 0x806a0001u);
    CHECK_EQ(H1("sceAvPlayerStreamCount", first), 0);
    CHECK_EQ(H1("sceAvPlayerStreamCount", second), 0);
    CHECK_EQ(rl_ld64(mem, AV_CB_LOG), 2);
    CHECK_EQ(rl_ld64(mem, AV_CB_LOG + 32), 0);

    CHECK_EQ(H1("sceAvPlayerClose", first), 0);
    CHECK_EQ(rl_ld64(mem, AV_CB_LOG + 32), 1);
    CHECK_EQ(rl_ld64(mem, AV_CB_LOG + 40), 0x1000);
    CHECK_EQ(rl_ld64(mem, AV_CB_LOG + 48), first);
    CHECK_EQ(H1("sceAvPlayerStreamCount", second), 0);
    CHECK_EQ(H1("sceAvPlayerClose", second), 0);
    CHECK_EQ(rl_ld64(mem, AV_CB_LOG + 32), 2);
    CHECK_EQ(rl_ld64(mem, AV_CB_LOG + 40), 0x5a5a0000);
    CHECK_EQ(rl_ld64(mem, AV_CB_LOG + 48), second);

    const char *names[] = { "sceAvPlayerInitEx", "sceAvPlayerClose", "sceAvPlayerPostInit", "sceAvPlayerStop",
                            "sceAvPlayerStreamCount", "sceAvPlayerIsActive" };
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
        const rl_orbis_hle *entry = rl_orbis_hle_find(table_nid(names[i]));
        CHECK(entry != NULL);
        CHECK_EQ(entry->profiles, RL_ORBIS_HLE_PS5);
        CHECK(entry->library != NULL && strcmp(entry->library, "libSceAvPlayer") == 0);
    }
}

#ifndef _WIN32
static int av_unmeasured(void *arg)
{
    const char *name = arg;
    g_c = boot(NULL);
    if (!g_c)
        return 1;
    return (int)H2(name, DATA + 0x800, DATA + 0xc00);
}

TEST(orbis_avplayer_stops_on_unmeasured_inputs_and_active_abi)
{
    char out[4096];
    CHECK_EQ(in_child(av_unmeasured, "sceAvPlayerInitEx", out, sizeof out), 70);
    CHECK(strstr(out, "sceAvPlayerInitEx: unsupported initialization profile") != NULL);
    CHECK_EQ(in_child(av_unmeasured, "sceAvPlayerIsActive", out, sizeof out), 70);
    CHECK(strstr(out, "sceAvPlayerIsActive: return ABI is not established") != NULL);
}
#endif

#ifndef _WIN32
static int read_agc_tail(void *arg)
{
    unsigned mode = *(unsigned *)arg, i = mode & 1;
    g_c = boot(NULL);
    if (!g_c)
        return 81;
    const char *name = i ? "sceAgcGetRegisterDefaults2Internal" : "sceAgcGetRegisterDefaults2";
    const unsigned versions[] = { 13, 12, 8 };
    const unsigned slots[] = { 82, 77, 76 };
    uint64_t addr = H1(name, versions[mode / 4]), table, entry;
    if (!rl_orbis_read(addr + (i ? 24 : 0), &table, 8) || !rl_orbis_read(table + (i ? 2 : slots[mode / 4]) * 8, &entry, 8))
        return 82;
    uint64_t tail = entry + (i ? 16 : 1024);
    if (mode & 2) {
        uint64_t missing;
        return rl_orbis_read(tail - 4, &missing, 8) ? 83 : 84;
    }
    return *(volatile uint8_t *)(rl_orbis_mem() + tail);
}

TEST(orbis_ps5_agc_defaults_guard_unmeasured_tails)
{
    for (unsigned i = 0; i < 12; ++i) {
        char msg[4096];
        CHECK_EQ(in_child(read_agc_tail, &i, msg, sizeof msg), 70);
#if defined(__linux__)
        CHECK(strstr(msg, (i & 1) ? "sceAgcGetRegisterDefaults2Internal: unmeasured" : "sceAgcGetRegisterDefaults2: unmeasured"));
#endif
    }
}
#endif

TEST(orbis_ps5_agc_defaults_reboot)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_import imports[] = { { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" } };
    rl_orbis_program p = make_program(segs, imports, 1, NULL, 0);
    p.entry = CODE + 0x400;
    p.gfx10 = true;
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 1), 0);
    const char *names[] = { "sceAgcGetRegisterDefaults2", "sceAgcGetRegisterDefaults2Internal" };
    const unsigned versions[] = { 13, 12, 8 };
    uint64_t old[6];
    uint8_t before[6][RL_ORBIS_PAGE], after[RL_ORBIS_PAGE];
    for (unsigned i = 0; i < 6; ++i) {
        old[i] = H1(names[i & 1], versions[i / 2]);
        CHECK(rl_orbis_read(old[i], before[i], sizeof after));
    }
    (void)rl_vkdev_probe();
    CHECK_EQ(rl_orbis_run(&p), 64 + 9);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 1), 0);
    for (unsigned i = 0; i < 6; ++i) {
        CHECK_EQ(rl_vm_query(rl_orbis_vm(), old[i]).tag, 0);
        CHECK_EQ(rl_vm_query(rl_orbis_vm(), old[i] + RL_ORBIS_PAGE).tag, 0);
        rl_orbis_check_defaults_guard(old[i] + RL_ORBIS_PAGE);
    }
    for (unsigned i = 0; i < 6; ++i) {
        CHECK(rl_orbis_read(H1(names[i & 1], versions[i / 2]), after, sizeof after));
        CHECK(!memcmp(before[i], after, sizeof after));
    }
}

TEST(orbis_ps5_agc_defaults_match_measured_tables)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const char *names[] = { "sceAgcGetRegisterDefaults2", "sceAgcGetRegisterDefaults2Internal" };
    const unsigned versions[] = { 13, 12, 8 };
    const uint32_t counts[][4] = {
        { 488, 162, 56, 0 }, { 8, 12, 1, 6 }, { 482, 159, 55, 0 }, { 9, 15, 1, 6 }, { 489, 159, 55, 0 }, { 4, 15, 0, 6 },
    };
    const unsigned records_per_table[] = { 137, 24, 128, 28, 127, 22 };
    const unsigned short_entries[] = { 82, 23, 77, 27, 76, 21 };
    const uint32_t hashes[] = { 0x4c1b9d07, 0x92b4daf5, 0xaf45fe3b, 0xe288a1ce, 0xf3e7870d, 0xdf6b1502 };
    for (unsigned i = 0; i < 6; ++i) {
        CHECK(table_nid(names[i & 1]) != 0);
        uint64_t addr = H1(names[i & 1], versions[i / 2]), tbl[4], records, count;
        CHECK_EQ(addr, H1(names[i & 1], versions[i / 2]));
        CHECK(!rl_orbis_guest_accessible(addr, 64, RL_VM_W));
        CHECK(rl_orbis_read(addr, tbl, sizeof tbl));
        CHECK(rl_orbis_read(addr + 48, &records, 8));
        CHECK(rl_orbis_read(addr + 56, &count, 8));
        CHECK_EQ(count, records_per_table[i]);
        uint32_t sizes[4], hash = 2166136261u;
        CHECK(rl_orbis_read(addr + 32, sizes, sizeof sizes));
        CHECK(!memcmp(sizes, counts[i], sizeof sizes));
        for (unsigned group = 0; group < 4; ++group)
            CHECK((tbl[group] != 0) == (sizes[group] != 0));
        for (unsigned j = 0; j < count; ++j) {
            uint32_t rec[3];
            CHECK(rl_orbis_read(records + j * 12, rec, 12));
            for (unsigned k = 0; k < 3; ++k)
                hash = (hash ^ rec[k]) * 16777619u;
            uint32_t loc = rec[1];
            uint64_t entry;
            CHECK(rl_orbis_read(tbl[loc & 3] + (loc & 0x3fc) * 2, &entry, 8));
            unsigned bytes = (loc >> 18) * ((loc >> 10) & 255) * 8;
            if (j == short_entries[i]) {
                bytes = (i & 1) ? 16 : 1024;
                CHECK_EQ(rl_vm_query(rl_orbis_vm(), entry + bytes).perm, RL_VM_NONE);
            }
            CHECK(rl_orbis_guest_accessible(entry, bytes, RL_VM_R));
            for (unsigned k = 0; k < bytes; k += 4) {
                uint32_t word;
                CHECK(rl_orbis_read(entry + k, &word, 4));
                hash = (hash ^ word) * 16777619u;
            }
        }
        CHECK_EQ(hash, hashes[i]);
    }
}

static void agc_header(uint32_t h[76], unsigned stage)
{
    const uint32_t regs[] = { 0x20c, 8, 0xc8 };
    memset(h, 0, 304);
    h[0] = 0x34333231;
    h[1] = 24;
    h[2] = 216;
    h[8] = 112;
    h[10] = 56;
    h[16] = 304;
    h[17] = 64;
    h[22] = 48 | stage << 16;
    h[23] = 10;
    h[36] = regs[stage];
    h[38] = regs[stage] + 1;
    h[56] = 56;
    h[67] = 11;
    for (unsigned j = 0; j < 4; ++j)
        h[58 + 2 * j] = 72 - 8 * j;
    h[72] = 0x56478539;
}

static void agc_graphics_prim_shader(void)
{
    uint32_t h[96] = { 0 };
    agc_header(h, 2);
    h[10] = 320 - 40;
    h[14] = 304 - 56;
    h[16] = sizeof h;
    h[21] = 1u << 16;
    h[76] = 17;
    h[80] = 0x25b;
    h[81] = 2;
    h[82] = 0x2d5;
    h[83] = 0x02c12010;
    h[88] = 0x29b;
    h[89] = 2;
    h[90] = 0x262;
    h[91] = 1;
    CHECK(rl_orbis_write(WORDS, h, sizeof h));
    CHECK_EQ(H3("sceAgcCreateShader", OUTPUT, WORDS, SHADER), 0);
}

TEST(orbis_ps5_agc_prim_state_uses_relocated_graphics_specials)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    agc_graphics_prim_shader();
    const uint64_t cx = DATA + 0xa00, uc = cx + 280;
    uint32_t guard[8];
    memset(guard, 0xa5, sizeof guard);
    CHECK(rl_orbis_write(cx, guard, sizeof guard));
    CHECK(rl_orbis_write(uc, guard, sizeof guard));
    CHECK_EQ(H6("sceAgcCreatePrimState", cx, uc, 0, WORDS, 4, 0), 0);
    const uint32_t want_cx[] = { 0x2d5, 0x02c12010, 0x29b, 2, 0xa5a5a5a5 };
    const uint32_t want_uc[] = { 0x25b, 2, 0x262, 1, 0x242, 4, 0xa5a5a5a5 };
    CHECK(rl_orbis_read(cx, guard, sizeof guard));
    CHECK(!memcmp(guard, want_cx, sizeof want_cx));
    CHECK(rl_orbis_read(uc, guard, sizeof guard));
    CHECK(!memcmp(guard, want_uc, sizeof want_uc));
}

TEST(orbis_ps5_agc_prim_state_stage_selects_output)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    agc_graphics_prim_shader();
    const uint64_t cx = DATA + 0xa00, uc = cx + 280;
    const uint32_t inputs[] = { 1, 0, 6, 4, 5 };
    const uint32_t types[] = { 0x80000102u, 1, 0x80000100u, 0, 1 };
    for (unsigned gs = 0; gs < 2; ++gs) {
        uint32_t stages = 0x02c12010 | (gs << 5);
        CHECK(rl_orbis_write(WORDS + 332, &stages, 4));
        for (unsigned i = 0; i < sizeof inputs / sizeof inputs[0]; ++i) {
            CHECK(rl_orbis_write(WORDS + 356, &types[i], 4));
            CHECK_EQ(H6("sceAgcCreatePrimState", cx, uc, 0, WORDS, inputs[i], 0), 0);
            const uint32_t context[] = { 0x2d5, stages, 0x29b, gs ? types[i] : (inputs[i] == 1 ? 0u : 2u) };
            const uint32_t primitive[] = { 0x25b, 2, 0x262, 1, 0x242, inputs[i] };
            uint32_t got[6];
            CHECK(rl_orbis_read(cx, got, sizeof context));
            CHECK(!memcmp(got, context, sizeof context));
            CHECK(rl_orbis_read(uc, got, sizeof primitive));
            CHECK(!memcmp(got, primitive, sizeof primitive));
        }
    }
}

static void agc_prim_shader(void)
{
    uint32_t h[76];
    agc_header(h, 2);
    h[28] = 1;
    h[29] = 0x90000;
    h[34] = 0x262;
    CHECK(rl_orbis_write(WORDS, h, sizeof h));
    CHECK_EQ(H3("sceAgcCreateShader", OUTPUT, WORDS, SHADER), 0);
}

TEST(orbis_ps5_agc_create_prim_state_writes_only_measured_register_pairs)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    agc_prim_shader();
    const uint64_t cx = DATA + 0xa00, uc = DATA + 0xc00;
    const uint32_t topologies[] = { 1, 2, 4, 5, 6, 7, 9, 17 };
    const uint32_t output_types[] = { 0, 1, 2, 2, 2, 3, 2, 4 };
    for (unsigned i = 0; i < sizeof topologies / sizeof topologies[0]; ++i) {
        uint32_t got_cx[16], got_uc[16];
        memset(got_cx, 0xa5, sizeof got_cx);
        memset(got_uc, 0xa5, sizeof got_uc);
        CHECK(rl_orbis_write(cx, got_cx, sizeof got_cx));
        CHECK(rl_orbis_write(uc, got_uc, sizeof got_uc));
        CHECK_EQ(H6("sceAgcCreatePrimState", cx, uc, 0, WORDS, topologies[i], UINT64_MAX), 0);
        CHECK(rl_orbis_read(cx, got_cx, sizeof got_cx));
        CHECK(rl_orbis_read(uc, got_uc, sizeof got_uc));
        const uint32_t expected_cx[] = { 0, 0, 0x29b, output_types[i] };
        const uint32_t expected_uc[] = { 0, 0, 0x262, 0, 0x242, topologies[i] };
        CHECK(!memcmp(got_cx, expected_cx, sizeof expected_cx));
        CHECK(!memcmp(got_uc, expected_uc, sizeof expected_uc));
        for (unsigned j = 4; j < sizeof got_cx / sizeof got_cx[0]; ++j)
            CHECK_EQ(got_cx[j], 0xa5a5a5a5);
        for (unsigned j = 6; j < sizeof got_uc / sizeof got_uc[0]; ++j)
            CHECK_EQ(got_uc[j], 0xa5a5a5a5);
    }
    const rl_orbis_hle *entry = rl_orbis_hle_find(table_nid("sceAgcCreatePrimState"));
    CHECK(entry && entry->profiles == RL_ORBIS_HLE_PS5 && !strcmp(entry->library, "libSceAgc"));
}

#ifndef _WIN32
static int agc_prim_state_refusal(void *arg)
{
    unsigned mode = *(const unsigned *)arg;
    g_c = boot(NULL);
    if (!g_c)
        return 91;
    if (mode >= 4) {
        agc_graphics_prim_shader();
        const uint64_t fields[] = { 40, 56, 8, 32, 320 + 32, 320 + 36, 224, 320 + 36 };
        const uint32_t values[] = { WORDS + 340, WORDS + 384, WORDS + 320, WORDS + 304, 0x242, 0x40, WORDS + 380, 0x10000000 };
        if (!rl_orbis_write(WORDS + fields[mode - 4], &values[mode - 4], 4))
            return 93;
    } else {
        agc_prim_shader();
    }
    const uint64_t cx = DATA + 0xa00, uc = DATA + 0xc00;
    if (mode == 2) {
        uint32_t different = 3;
        if (!rl_orbis_write(WORDS + 112, &different, sizeof different))
            return 92;
    }
    return (int)H6("sceAgcCreatePrimState", cx, mode == 3 ? cx + 4 : uc,
                   mode == 1 ? WORDS : 0, WORDS, mode == 0 ? 8 : mode == 1 ? 0 : 4, 0);
}

TEST(orbis_ps5_agc_create_prim_state_refuses_unmeasured_inputs)
{
    const char *const reasons[] = { "hs_null=1 stage=2 topology=8", "hs_null=0 stage=2 topology=0",
                                    "unmeasured shader specials", "invalid or overlapping output spans",
                                    "invalid shader tables", "invalid shader tables", "invalid shader tables",
                                    "invalid shader tables", "unmeasured shader specials", "unmeasured shader specials",
                                    "invalid shader tables", "unmeasured shader specials" };
    for (unsigned mode = 0; mode < sizeof reasons / sizeof reasons[0]; ++mode) {
        char out[4096];
        CHECK_EQ(in_child(agc_prim_state_refusal, &mode, out, sizeof out), 70);
        CHECK(strstr(out, "sceAgcCreatePrimState"));
        CHECK(strstr(out, reasons[mode]));
    }
}
#endif

TEST(orbis_ps5_agc_create_shader_relocates_self_relative_header)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    CHECK_EQ(table_nid("sceAgcCreateShader"), UINT64_C(0x7f7760d824a044a6));
    for (unsigned stage = 0; stage < 3; ++stage) {
        uint32_t h[76], got[76];
        agc_header(h, stage);
        CHECK(rl_orbis_write(WORDS, h, sizeof h));
        CHECK_EQ(H3("sceAgcCreateShader", OUTPUT, WORDS, SHADER), 0);
        uint64_t result;
        CHECK(rl_orbis_read(OUTPUT, &result, 8));
        CHECK_EQ(result, WORDS);
        const unsigned fields[] = { 2, 8, 10, 56, 58, 60, 62, 64 };
        for (unsigned j = 0; j < sizeof fields / sizeof fields[0]; ++j) {
            unsigned i = fields[j];
            uint64_t addr = WORDS + 4 * i + h[i];
            memcpy(h + i, &addr, 8);
        }
        uint64_t code = SHADER;
        memcpy(h + 4, &code, 8);
        h[37] = SHADER >> 8;
        CHECK(rl_orbis_read(WORDS, got, sizeof got));
        CHECK(!memcmp(got, h, sizeof got));
    }
}

#ifndef _WIN32
static uint32_t shader_before[76];

static void agc_shader_snapshot(const char *kind, const char *text)
{
    (void)kind;
    (void)text;
    uint32_t h[76];
    uint64_t slot;
    if (rl_orbis_read(WORDS, h, sizeof h) && !memcmp(h, shader_before, sizeof h) &&
        rl_orbis_read(OUTPUT, &slot, 8) && slot == 0x5a5a)
        fprintf(stderr, "shader header and slot unchanged\n");
}

static int refuse_shader(void *arg)
{
    unsigned which = *(unsigned *)arg;
    g_c = boot(NULL);
    if (!g_c)
        return 81;
    uint64_t slot = 0x5a5a;
    agc_header(shader_before, 0);
    if (which == 0)
        shader_before[0] = 0;
    if (which == 1)
        shader_before[1]++;
    if (which == 2)
        shader_before[64]++;
    if (which == 3)
        shader_before[8] = 120;
    if (which == 4)
        shader_before[38] = 0;
    if (!rl_orbis_write(WORDS, shader_before, sizeof shader_before))
        return 82;
    if (which == 5 && (H3("sceAgcCreateShader", OUTPUT, WORDS, SHADER) ||
                       !rl_orbis_read(WORDS, shader_before, sizeof shader_before)))
        return 83;
    if (!rl_orbis_write(OUTPUT, &slot, 8))
        return 84;
    rl_orbis_set_stop_hook(agc_shader_snapshot);
    (void)H3("sceAgcCreateShader", OUTPUT, WORDS, SHADER + (which == 6));
    return 85;
}

TEST(orbis_ps5_agc_create_shader_preserves_bad_headers)
{
    const char *reasons[] = { "magic", "version", "relative range", "overlapping shader tables",
                              "program register pair", "already relocated", "payload address" };
    for (unsigned i = 0; i < sizeof reasons / sizeof reasons[0]; ++i) {
        char msg[4096];
        CHECK(in_child(refuse_shader, &i, msg, sizeof msg) > 0);
        CHECK(strstr(msg, "sceAgcCreateShader") && strstr(msg, reasons[i]) && strstr(msg, "shader header and slot unchanged"));
    }
}
#endif

#ifndef _WIN32
static int unmeasured_agc_size(void *arg)
{
    return (int)H1((const char *)arg, 3);
}
#endif

#ifndef _WIN32
static int unmeasured_agc_packet_size(void *arg)
{
    return (int)H6((const char *)arg, 0, 0, 0, 0, 0, 1);
}
#endif

TEST(orbis_ps5_agc_first_frame_reservations)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const struct { const char *name; unsigned arg, bytes; } sizes[] = {
        { "sceAgcDcbSetIndexCountGetSize", 3, 8 },
        { "sceAgcDcbSetUcRegisterDirectGetSize", 0, 12 },
        { "sceAgcAcbDispatchIndirectGetSize", 0, 16 },
        { "sceAgcDcbDispatchIndirectGetSize", 0, 12 },
        { "sceAgcDcbDrawIndirectGetSize", 0, 20 },
        { "sceAgcDcbSetCxRegistersIndirectGetSize", 0, 20 },
        { "sceAgcDcbSetShRegistersIndirectGetSize", 0, 20 },
        { "sceAgcDcbSetUcRegistersIndirectGetSize", 0, 20 },
    };
    for (unsigned i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
        const char *name = sizes[i].name;
        CHECK_EQ(H1(name, sizes[i].arg), sizes[i].bytes);
        const rl_orbis_hle *entry = rl_orbis_hle_find(table_nid(name));
        CHECK(entry && entry->profiles == RL_ORBIS_HLE_PS5 && entry->library && !strcmp(entry->library, "libSceAgc"));
#ifndef _WIN32
        char msg[4096];
        CHECK_EQ(in_child(unmeasured_agc_packet_size, (void *)name, msg, sizeof msg), 70);
        CHECK(strstr(msg, name) && strstr(msg, "unmeasured reservation inputs"));
#endif
    }
}

TEST(orbis_ps5_agc_measured_control_and_indexed_indirect_packets)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    CHECK_EQ(H0("sceAgcDcbDrawIndexIndirectGetSize"), 20);
    CHECK_EQ(H0("sceAgcDcbDmaDataGetSize"), 28);
    const uint64_t first = INSTANCE_WORDS + 4;
    for (unsigned pass = 0; pass < 2; ++pass) {
        unsigned marker = pass ? 4096 : 0;
        const struct { const char *api; unsigned arg, count; uint32_t words[5]; } cases[] = {
            { "sceAgcAcbJump", marker, 4, { 0xc0023f00, 0, 0, 0x0f900000 } },
            { "sceAgcDcbJump", marker, 4, { 0xc0023f00, 0, 0, 0x0f200000 } },
            { "sceAgcDcbCondExec", marker, 5, { 0xc0032200, marker, 0, 0, 0 } },
            { "sceAgcDcbRewind", marker, 2, { 0xc0005900, 0 } },
            { "sceAgcDcbSetBaseIndirectArgs", pass, 4, { pass ? 0xc0021102 : 0xc0021100, 1, 0, 0 } },
            { "sceAgcDcbDrawIndexIndirect", marker, 5, { 0xc0032500, marker, 0x280, 0x280, 0 } },
        };
        for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            size_t bytes = 4 * cases[i].count;
            uint64_t row[] = { INSTANCE_WORDS, first + bytes, first, first + bytes };
            uint32_t got[7];
            memset(got, 0xa5, sizeof got);
            CHECK(rl_orbis_write(INSTANCE_WORDS, got, sizeof got));
            CHECK(rl_orbis_write(INSTANCE_DCB, row, sizeof row));
            CHECK_EQ(H6(cases[i].api, INSTANCE_DCB, cases[i].arg, 0, 0, 0, 0), first);
            CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), first + bytes);
            CHECK(rl_orbis_read(INSTANCE_WORDS, got, sizeof got));
            CHECK(!memcmp(got + 1, cases[i].words, bytes));
            CHECK_EQ(got[0], 0xa5a5a5a5);
            CHECK_EQ(got[1 + cases[i].count], 0xa5a5a5a5);
        }
    }
}

TEST(orbis_ps5_agc_measured_reservations)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const unsigned words[] = { 0, 1, 2, 4, 8 };
    for (unsigned i = 0; i < sizeof words / sizeof words[0]; ++i)
        CHECK_EQ(H1("sceAgcCbNopGetSize", words[i]), 4 * words[i]);
    CHECK_EQ(H0("sceAgcAcbJumpGetSize"), 16);
    CHECK_EQ(H0("sceAgcDcbJumpGetSize"), 16);
    CHECK_EQ(H0("sceAgcDcbCondExecGetSize"), 20);
    CHECK_EQ(H0("sceAgcDcbRewindGetSize"), 8);
    CHECK_EQ(H0("sceAgcCbQueueEndOfPipeActionGetSize"), 32);
#ifndef _WIN32
    char out[4096];
    CHECK_EQ(in_child(unmeasured_agc_size, "sceAgcCbNopGetSize", out, sizeof out), 70);
    CHECK(strstr(out, "sceAgcCbNopGetSize: unmeasured"));
    CHECK_EQ(in_child(unmeasured_agc_size, "sceAgcDcbJumpGetSize", out, sizeof out), 70);
    CHECK(strstr(out, "sceAgcDcbJumpGetSize: unmeasured"));
#endif
}

TEST(orbis_ps5_agc_nop_reserves_without_touching_payload)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t first = INSTANCE_WORDS + 4, end = first + 12;
    const uint64_t record[] = { INSTANCE_WORDS, end + 4, first, end };
    const uint32_t sentinel[] = { 11, 22, 33, 44, 55 };
    CHECK(rl_orbis_write(INSTANCE_DCB, record, sizeof record));
    CHECK(rl_orbis_write(INSTANCE_WORDS, sentinel, sizeof sentinel));
    CHECK_EQ(H2("sceAgcCbNop", INSTANCE_DCB, 0), 0);
    CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), first);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), first), 22);
    CHECK_EQ(H2("sceAgcCbNop", INSTANCE_DCB, 1), first);
    CHECK_EQ(H2("sceAgcCbNop", INSTANCE_DCB, 2), first + 4);
    CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), end);
    const uint32_t expected[] = { 11, 0xffff1000, 0xc0001000, 44, 55 };
    for (unsigned i = 0; i < 5; ++i)
        CHECK_EQ(rl_ld32(rl_orbis_mem(), INSTANCE_WORDS + i * 4), expected[i]);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    CHECK(rl_orbis_pm4_run(p, first, 3));
    CHECK_EQ(p->packets, 2);
    rl_orbis_pm4_free(p);
    p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx7, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    CHECK(!rl_orbis_pm4_run(p, first, 3));
    rl_orbis_pm4_free(p);
}

TEST(orbis_ps5_agc_dcb_write_data_builder_models_observed_controls)
{
    for (uint64_t i = 0; i <= 2; ++i)
        CHECK_EQ(H1("sceAgcDcbWriteDataGetSize", i), 16 + 4 * i);
    const stack_packet_case cases[] = {
        { .a = { INSTANCE_DCB, 4, 0, 0, INSTANCE_WORDS + 64, 1 }, .stack = { 0, 1 },
            .packet = { 0xc0033700, 0x00100200, 0, 0, 0x12345678 }, .words = 5, .decode_error = "WRITE_DATA writes" },
        { .a = { INSTANCE_DCB, 4, 2, UINT64_C(0x234567800), INSTANCE_WORDS + 64, 1 }, .stack = { 0, 1 },
            .packet = { 0xc0033700, 0x04021000, 0x34567800, 2, 0x12345678 }, .words = 5, .decode_error = "unsupported WRITE_DATA control" },
        { .a = { INSTANCE_DCB, 1, 3, UINT64_C(0x345678900), INSTANCE_WORDS + 64, 2 },
            .packet = { 0xc0043700, 0x46000000, 0x45678900, 3, 0x12345678, 0x878542cf },
            .words = 6, .decode_error = "unsupported WRITE_DATA control" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
        check_stack_packet("sceAgcDcbWriteData", &cases[i]);
}

static bool record_agc_dispatch(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet,
                                const rl_orbis_pm4_dispatch *dispatch)
{
    (void)p;
    (void)packet;
    *(rl_orbis_pm4_dispatch *)user = *dispatch;
    return true;
}

TEST(orbis_ps5_agc_cb_dispatch_reaches_the_pm4_callback)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t first = INSTANCE_WORDS + 4, end = first + 20;
    const uint64_t record[] = { INSTANCE_WORDS, end, first, end };
    const uint32_t shapes[][3] = { { 0x11, 0, 0 }, { 0, 0x22, 0 }, { 0, 0, 0x33 } };
    for (unsigned i = 0; i < sizeof shapes / sizeof shapes[0]; ++i) {
        CHECK(rl_orbis_write(INSTANCE_DCB, record, sizeof record));
        CHECK_EQ(H6("sceAgcCbDispatch", INSTANCE_DCB, shapes[i][0], shapes[i][1], shapes[i][2],
                    UINT64_C(0x9988776600000000), UINT64_C(0x47cbeca128b54f33)), first);
        CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), end);
        CHECK(rl_orbis_write(INSTANCE_DCB, record, sizeof record));
        CHECK_EQ(H6("sceAgcCbDispatch", INSTANCE_DCB, shapes[i][0], shapes[i][1], shapes[i][2],
                    UINT64_C(0x9988776655443322), UINT64_C(0x47cbeca128b54f33)), first);
        CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), end);
        rl_orbis_pm4_dispatch seen = { 0 };
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10,
            (rl_orbis_pm4_callbacks){ .user = &seen, .dispatch = record_agc_dispatch });
        CHECK(p != NULL);
        bool ok = rl_orbis_pm4_run(p, first, (end - first) / 4);
        rl_orbis_pm4_free(p);
        CHECK(ok);
        CHECK_EQ(seen.addr, first);
        CHECK_EQ(seen.opcode, RL_PM4_DISPATCH_DIRECT);
        CHECK_EQ(seen.x, shapes[i][0]);
        CHECK_EQ(seen.y, shapes[i][1]);
        CHECK_EQ(seen.z, shapes[i][2]);
        CHECK_EQ(seen.initiator, 0x41);
        CHECK_EQ(seen.header, 0xc0031500u);
    }
}

static bool record_agc_draw(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet,
                            const rl_orbis_pm4_draw *draw)
{
    (void)p;
    (void)packet;
    *(rl_orbis_pm4_draw *)user = *draw;
    return true;
}


#ifndef _WIN32
static void raw_readiness_call(uint32_t nr, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f,
                               uint64_t value, bool failed)
{
    g_c->r[RL_X64_RAX] = nr;
    g_c->r[RL_X64_RDI] = a;
    g_c->r[RL_X64_RSI] = b;
    g_c->r[RL_X64_RDX] = c;
    g_c->r[RL_X64_R10] = d;
    g_c->r[RL_X64_R8] = e;
    g_c->r[RL_X64_R9] = f;
    g_c->cf = !failed;
    CHECK_EQ(rl_x64_trap(g_c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL), RL_OK);
    CHECK_EQ(g_c->cf, failed);
    CHECK_EQ(g_c->r[RL_X64_RAX], value);
}

static void raw_sysctl_pagesize(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t name = scratch(), size = name + 8, out = name + 16;
    const uint32_t mib[] = { 6, 7 };
    CHECK(rl_orbis_write(name, mib, sizeof mib));
    rl_st64(rl_orbis_mem(), size, 0);
    raw_readiness_call(202, name, 2, 0, size, 0, 0, 0, false);
    CHECK_EQ(rl_orbis_ld64(size), 4);
    rl_st64(rl_orbis_mem(), out, UINT64_MAX);
    raw_readiness_call(202, name, 2, out, size, 0, 0, 0, false);
    CHECK_EQ(rl_orbis_ld64(out), UINT64_C(0xffffffff00004000));
    rl_st64(rl_orbis_mem(), size, 2);
    rl_st64(rl_orbis_mem(), out, UINT64_MAX);
    raw_readiness_call(202, name, 2, out, size, 0, 0, RL_ORBIS_ENOMEM, true);
    CHECK_EQ(rl_orbis_ld64(size), 2);
    CHECK_EQ(rl_orbis_ld64(out), UINT64_C(0xffffffffffff4000));
    raw_readiness_call(202, name, 1, out, size, 0, 0, RL_ORBIS_EINVAL, true);
    raw_readiness_call(202, name, 2, CODE, size, 0, 0, RL_ORBIS_EFAULT, true);
    raw_readiness_call(202, name, 2, out, size, name, 4, RL_ORBIS_EPERM, true);
}

TEST(orbis_ps4_raw_sysctl_page_size) { raw_sysctl_pagesize(false); }
TEST(orbis_ps5_raw_sysctl_page_size) { raw_sysctl_pagesize(true); }

typedef struct umtx_waker {
    uint64_t addr;
    atomic_bool done;
    bool failed;
} umtx_waker;

static void *raw_wake_word(void *arg)
{
    umtx_waker *w = arg;
    rl_ctx c = { 0 };
    for (unsigned i = 0; i < 1000 && !atomic_load(&w->done); ++i) {
        c.r[RL_X64_RAX] = 454;
        c.r[RL_X64_RDI] = w->addr;
        c.r[RL_X64_RSI] = 16;
        c.r[RL_X64_RDX] = 1;
        if (rl_x64_trap(&c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL) != RL_OK || c.cf || c.r[RL_X64_RAX]) {
            w->failed = true;
            break;
        }
        rl_sleep_ns(1000000);
    }
    return NULL;
}

static void raw_umtx_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t word = scratch(), ts = word + 8;
    rl_st64(rl_orbis_mem(), word, UINT64_C(0x100000007));
    rl_st64(rl_orbis_mem(), ts, 0);
    rl_st64(rl_orbis_mem(), ts + 8, 0);
    raw_readiness_call(454, word, 2, 7, 0, ts, 0, 0, false);
    raw_readiness_call(454, word, 11, 7, 0, ts, 0, RL_ORBIS_ETIMEDOUT, true);
    raw_readiness_call(454, word, 15, 7, 0, ts, 0, RL_ORBIS_ETIMEDOUT, true);
    raw_readiness_call(454, word, 3, 1, 0, 0, 0, 0, false);
    rl_st64(rl_orbis_mem(), ts + 8, 1000000000);
    raw_readiness_call(454, word, 2, 7, 0, ts, 0, RL_ORBIS_EINVAL, true);
    rl_st64(rl_orbis_mem(), ts + 8, 0);
    rl_st64(rl_orbis_mem(), ts, 2);
    umtx_waker w = { .addr = word };
    pthread_t peer;
    CHECK_EQ(pthread_create(&peer, NULL, raw_wake_word, &w), 0);
    g_c->r[RL_X64_RAX] = 454;
    g_c->r[RL_X64_RSI] = 15;
    int status = rl_x64_trap(g_c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL);
    atomic_store(&w.done, true);
    CHECK_EQ(pthread_join(peer, NULL), 0);
    CHECK(!w.failed);
    CHECK_EQ(status, RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 0);
    CHECK_EQ(rl_orbis_ld64(word), UINT64_C(0x100000007));
}

TEST(orbis_ps4_raw_umtx_word) { raw_umtx_contract(false); }
TEST(orbis_ps5_raw_umtx_word) { raw_umtx_contract(true); }

static void raw_timed_wait_pending_signal(bool ps5, uint32_t nr)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t s = scratch(), timeout = s + 64;
    const uint64_t act[4] = { CODE + 0x300, 2, 0, 0 };
    const int64_t delay[2] = { 0, 20000000 };
    CHECK(rl_orbis_write(s, act, sizeof act));
    CHECK_EQ(H3("sigaction", 30, s, 0), 0);
    CHECK(rl_orbis_write(timeout, delay, sizeof delay));
    g_handler_hits = 0;
    CHECK_EQ(rl_orbis_signal_post(rl_orbis_self(), 30, true), 0);
    raw_readiness_call(nr, 0, 0, nr == 690 ? timeout : 0, 0,
                       nr == 522 ? timeout : 0, 0, RL_ORBIS_EINTR, true);
    CHECK_EQ(g_handler_hits, 1);
    CHECK_EQ(g_handler_sig, 30);
    CHECK_EQ(rl_orbis_ld64(timeout), 0);
    CHECK_EQ(rl_orbis_ld64(timeout + 8), delay[1]);
}

TEST(orbis_ps4_raw_wait_pselect_pending) { raw_timed_wait_pending_signal(false, 522); }
TEST(orbis_ps5_raw_wait_pselect_pending) { raw_timed_wait_pending_signal(true, 522); }
TEST(orbis_ps5_raw_wait_ppoll_pending) { raw_timed_wait_pending_signal(true, 690); }

static void raw_readiness_guest_signal(bool ps5, bool select_call)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    int p[2];
    CHECK_EQ(pipe(p), 0);
    const int fd = rl_orbis_fd_install(p[0], false, NULL, NULL);
    CHECK(fd >= 3 && fd < 64);
    const uint64_t s = scratch(), wait = s + 64, time = s + 96, worker = s + 128;
    const uint64_t act[4] = { CODE + 0x300, 2, 0, 0 };
    const uint64_t timeout[] = { 0, 250000 };
    const uint64_t input[] = {
        select_call ? UINT64_C(1) << fd : UINT64_C(0xbeef000100000000) | (uint32_t)fd,
        UINT64_C(0x8765432112345678),
    };
    CHECK(rl_orbis_write(s, act, sizeof act));
    CHECK_EQ(H3("sigaction", 30, s, 0), 0);
    CHECK(rl_orbis_write(wait, input, sizeof input));
    CHECK(rl_orbis_write(time, timeout, sizeof timeout));
    g_handler_hits = 0;
    atomic_store(&g_signal_wait_entering, false);
    CHECK_EQ(H6("scePthreadCreate", worker, 0, CODE + 0x3f8, 30, 0, 0), 0);
    g_c->r[RL_X64_RAX] = select_call ? 93 : 209;
    g_c->r[RL_X64_RDI] = select_call ? (uint64_t)(fd + 1) : wait;
    g_c->r[RL_X64_RSI] = select_call ? wait : 1;
    g_c->r[RL_X64_RDX] = select_call ? 0 : 250;
    g_c->r[RL_X64_R10] = 0;
    g_c->r[RL_X64_R8] = select_call ? time : 0;
    g_c->r[RL_X64_R9] = 0;
    g_c->cf = 0;
    atomic_store(&g_signal_wait_entering, true);
    const int rc = rl_x64_trap(g_c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL);
    const uint64_t carry = g_c->cf, result = g_c->r[RL_X64_RAX];
    CHECK_EQ(H2("scePthreadJoin", rl_orbis_ld64(worker), worker + 8), 0);
    CHECK_EQ(rl_orbis_fd_close(fd), 0);
    CHECK_EQ(close(p[1]), 0);
    CHECK_EQ(rc, RL_OK);
    CHECK_EQ(carry, 1);
    CHECK_EQ(result, RL_ORBIS_EINTR);
    CHECK_EQ(rl_orbis_ld64(worker + 8), 0);
    CHECK_EQ(g_handler_hits, 1);
    CHECK_EQ(g_handler_sig, 30);
    CHECK_EQ(rl_orbis_ld64(wait), input[0]);
    CHECK_EQ(rl_orbis_ld64(wait + 8), input[1]);
    CHECK_EQ(rl_orbis_ld64(time), timeout[0]);
    CHECK_EQ(rl_orbis_ld64(time + 8), timeout[1]);
}

TEST(orbis_ps5_raw_poll_guest_signal) { raw_readiness_guest_signal(true, false); }
TEST(orbis_ps4_raw_poll_guest_signal) { raw_readiness_guest_signal(false, false); }
TEST(orbis_ps5_raw_select_guest_signal) { raw_readiness_guest_signal(true, true); }
TEST(orbis_ps4_raw_select_guest_signal) { raw_readiness_guest_signal(false, true); }

static uint32_t readiness_ld32(uint64_t addr)
{
    uint32_t value = 0;
    if (!rl_orbis_read(addr, &value, sizeof value))
        t_fail(__FILE__, __LINE__, "readiness word is readable", 0, 0, 0);
    return value;
}

static void raw_poll_contract(bool ps5, unsigned nr)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    int p[2];
    CHECK_EQ(pipe(p), 0);
    const int r = rl_orbis_fd_install(p[0], false, NULL, NULL);
    CHECK(r >= 3);
    const uint64_t time = DATA + 64;
    const bool ppoll = nr == 690;
    const uint64_t timeout = ppoll ? time : 0;
    uint64_t ts[3] = {0, 0, UINT64_C(0x1122334455667788)};
    uint32_t events[5] = {(uint32_t)r, 0xabcd0041, UINT32_MAX, 0xabcd0001, 0x11223344};
    CHECK(rl_orbis_write(time, ts, sizeof ts));
    CHECK(rl_orbis_write(DATA, events, sizeof events));
    raw_readiness_call(nr, DATA, 2, timeout, 0, 0, 0, 0, false);
    CHECK_EQ(readiness_ld32(DATA + 4), 0x41);
    CHECK_EQ(readiness_ld32(DATA + 12), 1);
    CHECK_EQ(readiness_ld32(DATA + 16), events[4]);
    CHECK_EQ(write(p[1], "x", 1), 1);
    events[0] = 1024;
    events[2] = (uint32_t)r;
    events[3] = 0xabcd0041;
    CHECK(rl_orbis_write(DATA, events, sizeof events));
    raw_readiness_call(nr, DATA, 2, ppoll ? 0 : UINT64_MAX, 0, 0, 0, 2, false);
    CHECK_EQ(readiness_ld32(DATA), 1024);
    CHECK_EQ(readiness_ld32(DATA + 4), 0x200041);
    CHECK_EQ(readiness_ld32(DATA + 8), r);
    CHECK_EQ(readiness_ld32(DATA + 12), 0x410041);
    CHECK_EQ(readiness_ld32(DATA + 16), events[4]);
    if (nr == 209)
        CHECK_EQ(H3("poll", DATA + 8, UINT64_C(0xa5a5a5a500000001), 0), 1);
    raw_readiness_call(nr, CODE, 1, timeout, 0, 0, 0, RL_ORBIS_EFAULT, true);
    raw_readiness_call(nr, 0, 1, timeout, 0, 0, 0, RL_ORBIS_EFAULT, true);
    raw_readiness_call(nr, 0, 1025, timeout, 0, 0, 0, RL_ORBIS_EINVAL, true);
    if (ppoll) {
        raw_readiness_call(nr, 0, 0, UINT64_MAX, 0, 0, 0, RL_ORBIS_EFAULT, true);
        raw_readiness_call(nr, 0, 0, timeout, UINT64_MAX, 0, 0, RL_ORBIS_EFAULT, true);
        raw_readiness_call(nr, 0, 0, timeout, time, 0, 0, RL_ORBIS_ENOSYS, true);
        ts[1] = 1000000000;
        CHECK(rl_orbis_write(time, ts, sizeof ts));
        raw_readiness_call(nr, 0, 0, timeout, 0, 0, 0, RL_ORBIS_EINVAL, true);
    } else {
        raw_readiness_call(nr, 0, 0, UINT64_MAX - 1, 0, 0, 0, RL_ORBIS_EINVAL, true);
    }
    ts[1] = 20000000;
    CHECK(rl_orbis_write(time, ts, sizeof ts));
    const uint64_t start = rl_clock_ns();
    raw_readiness_call(nr, UINT64_MAX, 0, ppoll ? time : 20, 0, 0, 0, 0, false);
    CHECK(rl_clock_ns() - start >= 15000000);
    CHECK_EQ(rl_orbis_ld64(time + 8), ts[1]);
    CHECK_EQ(rl_orbis_ld64(time + 16), ts[2]);
    CHECK_EQ(close(p[1]), 0);
    raw_readiness_call(nr, DATA + 8, 1, timeout, 0, 0, 0, 1, false);
    CHECK_EQ(readiness_ld32(DATA + 12) & 0x00100000, 0x00100000);
    CHECK_EQ(rl_orbis_fd_close(r), 0);
}

static void raw_select_contract(bool ps5, unsigned nr)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    int p[2];
    CHECK_EQ(pipe(p), 0);
    const int r = rl_orbis_fd_install(p[0], false, NULL, NULL);
    const int w = rl_orbis_fd_install(p[1], false, NULL, NULL);
    CHECK(r >= 3 && r < 64 && w >= 3 && w < 64);
    const uint64_t wr = DATA + 32, ex = DATA + 64, time = DATA + 96;
    const uint64_t rbit = UINT64_C(1) << r, wbit = UINT64_C(1) << w;
    uint64_t bits[] = {rbit | (UINT64_C(1) << 63), UINT64_C(0x1122334455667788)};
    uint64_t ts[] = {0, 0, bits[1]};
    const unsigned nfds = (unsigned)(w + 1);
    CHECK(rl_orbis_write(DATA, bits, sizeof bits));
    CHECK(rl_orbis_write(ex, bits, sizeof bits));
    CHECK(rl_orbis_write(time, ts, sizeof ts));
    bits[0] = wbit;
    CHECK(rl_orbis_write(wr, bits, sizeof bits));
    raw_readiness_call(nr, nfds, DATA, wr, ex, time, 0, 1, false);
    CHECK_EQ(rl_orbis_ld64(DATA), 0);
    CHECK_EQ(rl_orbis_ld64(wr), wbit);
    CHECK_EQ(rl_orbis_ld64(ex), 0);
    CHECK_EQ(rl_orbis_ld64(DATA + 8), bits[1]);
    CHECK_EQ(rl_orbis_ld64(wr + 8), bits[1]);
    CHECK_EQ(rl_orbis_ld64(ex + 8), bits[1]);
    CHECK_EQ(write(p[1], "x", 1), 1);
    CHECK(rl_orbis_write(DATA, &rbit, 8));
    raw_readiness_call(nr, nfds, DATA, wr, 0, 0, 0, 2, false);
    CHECK_EQ(rl_orbis_ld64(DATA), rbit);
    const uint64_t high = UINT64_C(1) << 5;
    CHECK(rl_orbis_write(DATA + 8, &high, 8));
    raw_readiness_call(nr, 65, DATA, 0, 0, time, 0, 1, false);
    CHECK_EQ(rl_orbis_ld64(DATA + 8), high);
    raw_readiness_call(nr, 70, DATA, 0, 0, time, 0, RL_ORBIS_EBADF, true);
    raw_readiness_call(nr, nfds, DATA, wr, 0, UINT64_MAX, 0, RL_ORBIS_EFAULT, true);
    raw_readiness_call(nr, nfds, UINT64_MAX, 0, 0, time, 0, RL_ORBIS_EFAULT, true);
    raw_readiness_call(nr, nfds, CODE, 0, 0, time, 0, RL_ORBIS_EFAULT, true);
    raw_readiness_call(nr, UINT64_MAX, 0, 0, 0, time, 0, RL_ORBIS_EINVAL, true);
    CHECK_EQ(rl_orbis_fd_close(r), 0);
    raw_readiness_call(nr, nfds, DATA, wr, 0, time, 0, RL_ORBIS_EBADF, true);
    CHECK_EQ(rl_orbis_ld64(DATA), rbit);
    CHECK_EQ(rl_orbis_ld64(wr), wbit);
    CHECK_EQ(rl_orbis_fd_close(w), 0);
    if (nr == 522) {
        raw_readiness_call(nr, 0, 0, 0, 0, time, UINT64_MAX, RL_ORBIS_EFAULT, true);
        raw_readiness_call(nr, 0, 0, 0, 0, time, time, RL_ORBIS_ENOSYS, true);
    }
    ts[1] = nr == 522 ? 1000000000 : 1000000;
    CHECK(rl_orbis_write(time, ts, sizeof ts));
    raw_readiness_call(nr, 0, 0, 0, 0, time, 0, RL_ORBIS_EINVAL, true);
    ts[1] /= 50;
    CHECK(rl_orbis_write(time, ts, sizeof ts));
    const uint64_t start = rl_clock_ns();
    raw_readiness_call(nr, 0, UINT64_MAX, 0, 0, time, 0, 0, false);
    CHECK(rl_clock_ns() - start >= 15000000);
    CHECK_EQ(rl_orbis_ld64(time + 8), ts[1]);
    CHECK_EQ(rl_orbis_ld64(time + 16), ts[2]);
}

TEST(orbis_ps5_raw_readiness_poll) { raw_poll_contract(true, 209); }
TEST(orbis_ps4_raw_readiness_poll) { raw_poll_contract(false, 209); }
TEST(orbis_ps4_raw_readiness_openbsd_poll) { raw_poll_contract(false, 252); }
TEST(orbis_ps5_raw_readiness_ppoll) { raw_poll_contract(true, 690); }
TEST(orbis_ps5_raw_readiness_select) { raw_select_contract(true, 93); }
TEST(orbis_ps4_raw_readiness_select) { raw_select_contract(false, 93); }
TEST(orbis_ps5_raw_readiness_pselect) { raw_select_contract(true, 522); }
TEST(orbis_ps4_raw_readiness_pselect) { raw_select_contract(false, 522); }
#endif
TEST(orbis_ps5_agc_indirect_draw_builder_matches_measured_words)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t begin = INSTANCE_WORDS, first = begin + 4, end = first + 20;
    const uint64_t row[] = { begin, end, first, end };
    const uint32_t offsets[] = { 0, 0x1000 };
    for (unsigned i = 0; i < sizeof offsets / sizeof offsets[0]; ++i) {
        uint32_t got[7];
        memset(got, 0xa5, sizeof got);
        CHECK(rl_orbis_write(begin, got, sizeof got));
        CHECK(rl_orbis_write(INSTANCE_DCB, row, sizeof row));
        CHECK_EQ(H6("sceAgcDcbDrawIndirect", INSTANCE_DCB, offsets[i], 0, 0, 0, 0), first);
        CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), end);
        CHECK(rl_orbis_read(begin, got, sizeof got));
        const uint32_t packet[] = { 0xc0032400, offsets[i], 0x280, 0x280, 2 };
        CHECK(!memcmp(got + 1, packet, sizeof packet));
        CHECK_EQ(got[0], 0xa5a5a5a5);
        CHECK_EQ(got[6], 0xa5a5a5a5);
    }
}

TEST(orbis_ps5_agc_indexed_draw_builder_matches_measured_pm4)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t first = INSTANCE_WORDS + 4, end = first + 24;
    const uint64_t record[] = { INSTANCE_WORDS, end, first, end };
    const uint32_t source = 0x12345678;
    const uint32_t expected[] = { 0xc0042700, 3, source, 0, 3, 0 };
    for (unsigned flags = 0; flags < 3; ++flags) {
        uint32_t got[8];
        memset(got, 0xa5, sizeof got);
        CHECK(rl_orbis_write(INSTANCE_WORDS, got, sizeof got));
        CHECK(rl_orbis_write(INSTANCE_DCB, record, sizeof record));
        CHECK_EQ(H6("sceAgcDcbDrawIndex", INSTANCE_DCB, 3, source, flags, 0, 0), first);
        CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), end);
        CHECK(rl_orbis_read(INSTANCE_WORDS, got, sizeof got));
        CHECK(!memcmp(got + 1, expected, sizeof expected));
        CHECK_EQ(got[0], 0xa5a5a5a5);
        CHECK_EQ(got[7], 0xa5a5a5a5);
        rl_orbis_pm4_draw seen = { 0 };
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10,
            (rl_orbis_pm4_callbacks){ .user = &seen, .draw = record_agc_draw });
        CHECK(p != NULL);
        bool ok = rl_orbis_pm4_run(p, first, sizeof expected / sizeof expected[0]);
        rl_orbis_pm4_free(p);
        CHECK(ok);
        CHECK_EQ(seen.addr, first);
        CHECK_EQ(seen.index_addr, source);
        CHECK_EQ(seen.index_max, 3);
        CHECK_EQ(seen.count, 3);
        CHECK_EQ(seen.initiator, 0);
    }
}

#ifndef _WIN32
static int agc_unmeasured_indexed_draw(void *arg)
{
    unsigned mode = *(const unsigned *)arg;
    g_c = boot(NULL);
    if (!g_c)
        return 91;
    const uint64_t start = INSTANCE_WORDS, end = start + (mode == 4 ? 20 : 24);
    const uint64_t row[] = { start, end, start, end };
    if (!rl_orbis_write(INSTANCE_DCB, row, sizeof row))
        return 92;
    uint64_t source = mode == 0 ? UINT64_C(0x112345678) : mode == 1 ? 0x12345679 : 0x12345678;
    (void)H6("sceAgcDcbDrawIndex", INSTANCE_DCB, mode == 2 ? 6 : 3, source, mode == 3 ? 3 : 0, 0, 0);
    return 0;
}

TEST(orbis_ps5_agc_indexed_draw_builder_refuses_unmeasured_forms)
{
    for (unsigned mode = 0; mode < 5; ++mode) {
        char out[4096];
        CHECK_EQ(in_child(agc_unmeasured_indexed_draw, &mode, out, sizeof out), 70);
        CHECK(strstr(out, "sceAgcDcbDrawIndex:"));
        CHECK(strstr(out, mode == 4 ? "invalid builder cursor" : "unmeasured indexed draw arguments"));
    }
}
#endif

TEST(orbis_ps5_agc_auto_index_builder_reaches_the_pm4_draw_callback)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t first = INSTANCE_WORDS + 4, end = first + 12;
    const uint64_t record[] = { INSTANCE_WORDS, end, first, end };
    CHECK(rl_orbis_write(INSTANCE_DCB, record, sizeof record));
    CHECK_EQ(H3("sceAgcDcbDrawIndexAuto", INSTANCE_DCB, 3, 2), first);
    CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), end);
    rl_orbis_pm4_draw seen = { 0 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10,
        (rl_orbis_pm4_callbacks){ .user = &seen, .draw = record_agc_draw });
    CHECK(p != NULL);
    bool ok = rl_orbis_pm4_run(p, first, (end - first) / 4);
    rl_orbis_pm4_free(p);
    CHECK(ok);
    CHECK_EQ(seen.addr, first);
    CHECK_EQ(seen.opcode, RL_PM4_DRAW_INDEX_AUTO);
    CHECK_EQ(seen.count, 3);
    CHECK_EQ(seen.initiator, 2);
    CHECK_EQ(seen.index_stride, 0);
}

TEST(orbis_ps5_agc_dcb_indirect_dispatch_consumes_base_relative_group_counts)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t address = rl_orbis_kernel_alloc(0x2000);
    CHECK(address != 0);
    const uint64_t first = INSTANCE_WORDS + 16, end = first + 12;
    const uint64_t record[] = { INSTANCE_WORDS, end, first, end };
    const uint32_t base[] = { 0xc0021100u, 1, (uint32_t)address, (uint32_t)(address >> 32) };
    CHECK(rl_orbis_write(INSTANCE_WORDS, base, sizeof base));
    const uint32_t offsets[] = { 0, 0x1000 };
    for (unsigned i = 0; i < sizeof offsets / sizeof offsets[0]; ++i) {
        const uint32_t xyz[] = { 5 + i, 7 + i, 11 + i };
        CHECK(rl_orbis_write(address + offsets[i], xyz, sizeof xyz));
        CHECK(rl_orbis_write(INSTANCE_DCB, record, sizeof record));
        CHECK_EQ(H6("sceAgcDcbDispatchIndirect", INSTANCE_DCB, UINT64_C(0x88bbccdd00000000) | offsets[i],
                    UINT64_C(0xa2a2a2a2a2a2a2a2), UINT64_C(0xa3a3a3a3a3a3a3a3),
                    UINT64_C(0xa4a4a4a4a4a4a4a4), UINT64_C(0xa5a5a5a5a5a5a5a5)), first);
        CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), end);
        rl_orbis_pm4_dispatch seen = { 0 };
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10,
            (rl_orbis_pm4_callbacks){ .user = &seen, .dispatch = record_agc_dispatch });
        CHECK(p != NULL);
        bool ok = rl_orbis_pm4_run(p, INSTANCE_WORDS, (end - INSTANCE_WORDS) / 4);
        rl_orbis_pm4_free(p);
        CHECK(ok);
        CHECK_EQ(seen.addr, first);
        CHECK_EQ(seen.opcode, RL_PM4_DISPATCH_INDIRECT);
        CHECK_EQ(seen.x, xyz[0]);
        CHECK_EQ(seen.y, xyz[1]);
        CHECK_EQ(seen.z, xyz[2]);
        CHECK_EQ(seen.initiator, 0x41);
        CHECK_EQ(seen.header, 0xc0011600u);
    }
}

static bool run_agc_acb_dispatch(uint64_t first, const uint32_t xyz[3])
{
    rl_orbis_pm4_dispatch seen = { 0 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10,
        (rl_orbis_pm4_callbacks){ .user = &seen, .dispatch = record_agc_dispatch });
    if (!p)
        return false;
    bool ok = rl_orbis_pm4_run(p, first, 4);
    rl_orbis_pm4_free(p);
    return ok && seen.addr == first && seen.opcode == RL_PM4_DISPATCH_INDIRECT && seen.header == 0xc0021600u &&
           seen.x == xyz[0] && seen.y == xyz[1] && seen.z == xyz[2] && seen.initiator == 0x41;
}

TEST(orbis_ps5_agc_acb_indirect_dispatch_decoder_reads_a_full_address)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t address = UINT64_C(0x534801000), page = address & ~((uint64_t)RL_ORBIS_PAGE - 1);
    CHECK_EQ(rl_orbis_map_fixed(page, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint32_t xyz[] = { 13, 17, 19 };
    const uint32_t packet[] = { 0xc0021600u, (uint32_t)address, (uint32_t)(address >> 32), 0x41 };
    CHECK(rl_orbis_write(address, xyz, sizeof xyz));
    CHECK(rl_orbis_write(INSTANCE_WORDS, packet, sizeof packet));
    CHECK(run_agc_acb_dispatch(INSTANCE_WORDS, xyz));
}

TEST(orbis_ps5_agc_acb_indirect_dispatch_builder_reads_a_full_address)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t address = UINT64_C(0x534801000), page = address & ~((uint64_t)RL_ORBIS_PAGE - 1);
    CHECK_EQ(rl_orbis_map_fixed(page, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint32_t xyz[] = { 23, 29, 31 };
    CHECK(rl_orbis_write(address, xyz, sizeof xyz));
    const uint64_t first = INSTANCE_WORDS + 4, end = first + 16;
    const uint64_t record[] = { INSTANCE_WORDS, end, first, end };
    CHECK(rl_orbis_write(INSTANCE_DCB, record, sizeof record));
    CHECK_EQ(H6("sceAgcAcbDispatchIndirect", INSTANCE_DCB, address, UINT64_C(0xa2a2a2a2a2a2a2a2),
                UINT64_C(0xa3a3a3a3a3a3a3a3), UINT64_C(0xa4a4a4a4a4a4a4a4), UINT64_C(0xa5a5a5a5a5a5a5a5)), first);
    CHECK_EQ(rl_orbis_ld64(INSTANCE_DCB + 16), end);
    CHECK(run_agc_acb_dispatch(first, xyz));
}

TEST(orbis_offline_network_pools_have_independent_local_lifetimes)
{
    g_c = boot(NULL);
    CHECK(g_c);
    uint64_t name = scratch();
    CHECK(name && rl_orbis_write(name, "offline", 8));
    CHECK_EQ(H3("sceNetPoolCreate", name, 0, 0), UINT32_C(0x80410116));
    CHECK_EQ(H3("sceNetPoolCreate", name, UINT32_MAX, 0), UINT32_C(0x80410116));
    uint64_t first = H3("sceNetPoolCreate", name, 0x40000, 0);
    uint64_t second = H3("sceNetPoolCreate", name, 4096, 0);
    CHECK((int32_t)first > 0 && (int32_t)second > 0 && first != second);
    uint64_t ssl = H1("sceSslInit", 0x40000);
    uint64_t http = H6("sceHttp2Init", first, ssl, 0x40000, 1, 0, 0);
    CHECK((int32_t)http > 0);
    CHECK_EQ(H1("sceHttp2Term", http), 0);
    CHECK_EQ(H1("sceNetPoolDestroy", first), 0);
    CHECK_EQ(H1("sceNetPoolDestroy", first), UINT32_C(0x80410109));
    CHECK_EQ(H1("sceNetPoolDestroy", second), 0);
    uint64_t live[32];
    for (unsigned i = 0; i < 32; ++i) {
        live[i] = H3("sceNetPoolCreate", name, 4096, 0);
        CHECK((int32_t)live[i] > 0);
    }
    CHECK_EQ(H3("sceNetPoolCreate", name, 4096, 0), UINT32_C(0x80410117));
    CHECK_EQ(H1("sceNetPoolDestroy", live[0]), 0);
    uint64_t next = H3("sceNetPoolCreate", name, 4096, 0);
    CHECK((int32_t)next > 0 && next != live[0]);
    rl_orbis_offline_web_reset();
    CHECK_EQ(H1("sceNetPoolDestroy", next), UINT32_C(0x80410109));
    CHECK_EQ(H1("sceNetCtlGetState", name), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), name), 0);
}

#ifndef _WIN32
static int trophy_create_local(void *arg)
{
    return (int)H2("sceNpTrophy2CreateContext", *(uint64_t *)arg, 1);
}

TEST(orbis_trophy_local_ids_require_the_initial_user_and_write_only_one_word)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    uint64_t out = DATA;
    char message[1024];
    CHECK_EQ(in_child(trophy_create_local, &out, message, sizeof message), 70);
    CHECK(strstr(message, "sceNpTrophy2CreateContext"));
    CHECK_EQ(H1("sceUserServiceInitialize", 0), 0);
    rl_st64(rl_orbis_mem(), out, UINT64_MAX);
    CHECK_EQ(H2("sceNpTrophy2CreateContext", out, 1), 0);
    uint32_t ctx = (uint32_t)rl_orbis_ld64(out);
    CHECK(ctx == 1 && rl_orbis_ld64(out) >> 32 == UINT32_MAX);
    CHECK_EQ(H1("sceNpTrophy2CreateHandle", out), 0);
    uint32_t handle = (uint32_t)rl_orbis_ld64(out);
    CHECK(handle == 1 && rl_orbis_ld64(out) >> 32 == UINT32_MAX);
    CHECK_EQ(H1("sceNpTrophy2DestroyHandle", handle), 0);
    CHECK_EQ(H1("sceNpTrophy2DestroyContext", ctx), 0);
    CHECK_EQ(H2("sceNpTrophy2CreateContext", out, 1), 0);
    CHECK_EQ((uint32_t)rl_orbis_ld64(out), 2);
    CHECK_EQ(H1("sceNpTrophy2DestroyContext", 2), 0);
}
#endif

TEST(orbis_json2_derived_allocator_owns_the_vptr)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint64_t guard = UINT64_C(0xcccccccccccccccc);
    CHECK(rl_orbis_write(DATA, &guard, 8));
    CHECK(rl_orbis_write(DATA + 8, &guard, 8));
    CHECK_EQ(H1("_ZN3sce4Json12MemAllocatorC2Ev", DATA), DATA);
    CHECK_EQ(rl_orbis_ld64(DATA), guard);
    const uint64_t derived = DATA + 64;
    CHECK(rl_orbis_write(DATA, &derived, 8));
    (void)H1("_ZN3sce4Json12MemAllocatorD2Ev", DATA);
    CHECK_EQ(rl_orbis_ld64(DATA), derived);
    CHECK_EQ(rl_orbis_ld64(DATA + 8), guard);
}

TEST(orbis_json2_derived_allocator_initializes_one_byte_and_defers_allocation)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(rl_orbis_map_fixed(CODE, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC), 0);
    uint64_t table[] = { CODE, CODE + 16, CODE + 32, CODE + 48, CODE + 64 };
    uint64_t object[] = { DATA + 64, UINT64_C(0xcccccccccccccccc) };
    uint64_t parameter[] = { DATA, 0, 4096 };
    CHECK(rl_orbis_write(DATA + 64, table, sizeof table));
    CHECK(rl_orbis_write(DATA, object, sizeof object));
    CHECK(rl_orbis_write(DATA + 128, parameter, sizeof parameter));
    (void)H1("_ZN3sce4Json11InitializerC1Ev", DATA + 8);
    CHECK_EQ(H2("_ZN3sce4Json11Initializer10initializeEPKNS0_13InitParameterE", DATA + 8, DATA + 128), 0);
    CHECK_EQ(rl_orbis_ld64(DATA + 8), UINT64_C(0xcccccccccccccc01));
    CHECK_EQ(H1("_ZN3sce4Json11Initializer9terminateEv", DATA + 8), 0);
    (void)H1("_ZN3sce4Json11InitializerD1Ev", DATA + 8);
    CHECK_EQ(rl_orbis_ld64(DATA + 8), UINT64_C(0xcccccccccccccc00));
    CHECK_EQ(rl_orbis_ld64(DATA), DATA + 64);
}

TEST(orbis_json2_value_scalars_return_guest_references_and_preserve_padding)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    uint8_t poison[40];
    memset(poison, 0xcc, sizeof poison);
    CHECK(rl_orbis_write(DATA, poison, sizeof poison));
    (void)H1("_ZN3sce4Json5ValueC1Ev", DATA);
    CHECK_EQ(rl_orbis_ld64(DATA), 0);
    CHECK_EQ(rl_orbis_ld64(DATA + 8), 0);
    CHECK_EQ(rl_orbis_ld64(DATA + 24), UINT64_C(0xcccccccc));
    const char *type = "_ZNK3sce4Json5Value7getTypeEv";
    CHECK_EQ(H1(type, DATA), 0);
    (void)H1("_ZN3sce4Json5ValueD1Ev", DATA);
    (void)H2("_ZN3sce4Json5ValueC1El", DATA, UINT64_C(0x8000000000000000));
    CHECK_EQ(H1(type, DATA), 2);
    CHECK_EQ(H1("_ZNK3sce4Json5Value10getIntegerEv", DATA), DATA + 16);
    CHECK_EQ(rl_orbis_ld64(DATA + 16), UINT64_C(0x8000000000000000));
    (void)H2("_ZN3sce4Json5ValueC1Eb", DATA + 64, 1);
    CHECK_EQ(H2("_ZN3sce4Json5ValueaSERKS1_", DATA, DATA + 64), DATA);
    CHECK_EQ(H1(type, DATA), 1);
    CHECK_EQ(H1("_ZNK3sce4Json5Value10getBooleanEv", DATA), DATA + 16);
    CHECK_EQ(rl_orbis_ld64(DATA + 32), UINT64_C(0xcccccccccccccccc));
    rl_ctx regs = {0};
    regs.xmm[0] = UINT64_C(0x4004000000000000);
    rl_ctx *saved = g_c;
    g_c = &regs;
    (void)H1("_ZN3sce4Json5ValueC1Ed", DATA + 128);
    g_c = saved;
    CHECK_EQ(H1(type, DATA + 128), 4);
    CHECK_EQ(H1("_ZNK3sce4Json5Value7getRealEv", DATA + 128), DATA + 144);
    CHECK_EQ(rl_orbis_ld64(DATA + 144), UINT64_C(0x4004000000000000));
}

#ifndef _WIN32
static unsigned json_type_set_mode;

static uint64_t json_type_set_probe(rl_ctx *c, uint8_t *mem)
{
    rl_log(RL_LOG_WARN, "json2-test", "entered authored JSON2 set-type fixture");
    const unsigned first = json_type_set_mode == 3 ? 5 : 0;
    const unsigned last = json_type_set_mode == 3 ? 5 : 4;
    for (unsigned type = first; type <= last; ++type) {
        uint8_t initial[40], expected[40], after[40];
        memset(initial, 0xcc, sizeof initial);
        memset(initial, 0, 16);
        rl_st32(initial, 28, json_type_set_mode == 4 ? 1 : 0);
        if (!rl_orbis_write(MSG, initial, sizeof initial))
            return rl_guest_fatal(c, "json2-test", "could not seed the value object");
        memcpy(expected, initial, sizeof expected);
        if (type == 1)
            expected[16] = 0;
        else if (type != 0)
            memset(expected + 16, 0, 8);
        rl_st32(expected, 28, type);
        c->r[RL_X64_RDI] = MSG;
        c->r[RL_X64_RSI] = type;
        CALL_SLOT(SLOTS, CODE + 4, CODE);
        if (!rl_orbis_read(MSG, after, sizeof after) || memcmp(after, expected, sizeof after))
            return rl_guest_fatal(c, "json2-test", "wrong set-type bytes for %u", type);
    }
    c->r[RL_X64_RDI] = 45;
    CALL_SLOT(SLOT_EXIT, CODE + 4, CODE);
    return rl_guest_fatal(c, "json2-test", "_exit returned");
}

static int json_type_set_child(void *arg)
{
    json_type_set_mode = *(unsigned *)arg;
    const char *token = "_ZN3sce4Json5Value3setENS0_9ValueTypeE";
    char setting[128];
    snprintf(setting, sizeof setting, "other,%s%s,another", token, json_type_set_mode == 2 ? "extra" : "");
    if (setenv("RELIFT_ORBIS_ASSUME", json_type_set_mode == 1 ? "" : setting, 1))
        return 78;
    const char *lib = json_type_set_mode == 6 ? "libSceJson" : "libSceJson2";
    rl_orbis_import imports[] = {
        { SLOTS, UINT64_C(0x20a4229af1bd5aab), lib, lib },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof *imports, NULL, 0);
    p.gfx10 = json_type_set_mode != 5;
    const rl_fn_entry entries[] = { { CODE, 8, 0, json_type_set_probe } };
    g_unit.fns = entries;
    g_unit.fn_count = sizeof entries / sizeof *entries;
    return rl_orbis_run(&p);
}

TEST(orbis_ps5_json2_set_type_requires_exact_assumption)
{
    const char *stops[] = {
        NULL, "requires RELIFT_ORBIS_ASSUME", "requires RELIFT_ORBIS_ASSUME",
        "unsupported guest object or state", "unsupported guest object or state",
        "0x20a4229af1bd5aab", "0x20a4229af1bd5aab",
    };
    for (unsigned i = 0; i < sizeof stops / sizeof *stops; ++i) {
        char out[8192];
        int rc = in_child(json_type_set_child, &i, out, sizeof out);
        if (rc != (stops[i] ? 70 : 45))
            fputs(out, stderr);
        CHECK(strstr(out, "entered authored JSON2 set-type fixture") != NULL);
        CHECK_EQ(rc, stops[i] ? 70 : 45);
        if (stops[i])
            CHECK(strstr(out, stops[i]) != NULL);
    }
}
#endif

TEST(orbis_snprintf_uses_sysv_registers_stack_and_precise_output_bounds)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const char fmt[] = "%#08x:%*.*s:%+lld:%hhd:%hhu:%#o:%c:%%:%p";
    const char expected[] = "0x000abc:abc  :-9223372036854775808:-1:255:011:Z:%:0x1234";
    CHECK(rl_orbis_write(DATA, fmt, sizeof fmt));
    CHECK(rl_orbis_write(DATA + 0x3ffd, "abc", 3));
    uint64_t stack[] = { 0, DATA + 0x3ffd, UINT64_C(0x8000000000000000), 255, 511, 9, 'Z', 0x1234 };
    CHECK(rl_orbis_write(DATA + 256, stack, sizeof stack));
    rl_ctx c = {0};
    c.r[RL_X64_RSP] = DATA + 264;
    const rl_orbis_hle *h = rl_orbis_hle_find(UINT64_C(0x78b743c3a974fdb5));
    CHECK(h && !strcmp(h->name, "snprintf"));
    rl_orbis_call k = { .c = &c, .mem = rl_orbis_mem(), .a = { 0, 0, DATA, 0xabc, (uint32_t)-5, 3 } };
    CHECK_EQ(h->fn(&k), sizeof expected - 1);
    k.a[0] = DATA + 128;
    for (size_t n = 1; n <= sizeof expected; ++n) {
        char out[sizeof expected + 1];
        memset(out, 0x5a, sizeof out);
        CHECK(rl_orbis_write(k.a[0], out, sizeof out));
        k.a[1] = n;
        CHECK_EQ(h->fn(&k), sizeof expected - 1);
        CHECK(rl_orbis_read(k.a[0], out, sizeof out));
        CHECK(!memcmp(out, expected, n - 1));
        CHECK_EQ(out[n - 1], 0);
        CHECK_EQ(out[n], 0x5a);
    }
    const char lengths[] = "%hd %ld %zu %jd %td %08.3u %.0d %#.0o";
    const char want[] = "-1 -2 0 3 -4      012  0";
    uint64_t words[] = { 0, 3, (uint64_t)-4, 12, 0, 0 };
    CHECK(rl_orbis_write(DATA, lengths, sizeof lengths));
    CHECK(rl_orbis_write(DATA + 256, words, sizeof words));
    k.a[3] = 65535;
    k.a[4] = (uint64_t)-2;
    k.a[5] = 0;
    CHECK_EQ(h->fn(&k), sizeof want - 1);
    char actual[sizeof want];
    CHECK(rl_orbis_read(k.a[0], actual, sizeof actual));
    CHECK(!memcmp(actual, want, sizeof want));
    const rl_orbis_hle *p = rl_orbis_hle_find(UINT64_C(0x85cb90803e775313));
    CHECK(p && !strcmp(p->name, "printf"));
    CHECK(rl_orbis_write(DATA, "%*s", 4));
    k.a[0] = DATA;
    k.a[1] = 123;
    k.a[2] = DATA;
    CHECK_EQ(p->fn(&k), 123);
}

#ifndef _WIN32
static unsigned map2_case;

static uint64_t map2_entry(rl_ctx *c, uint8_t *mem)
{
    const uint64_t saved = c->r[RL_X64_RSP], pc = rl_orbis_ld64(SLOTS);
    const uint64_t page = 0x10000, out = DATA + 0x100, base = UINT64_C(0x200010000);
    const uint64_t sp = DATA + (map2_case == 2 ? RL_ORBIS_PAGE - 8 : 0x208);
    const uint64_t frame[] = { CODE + 4, map2_case == 1 ? UINT64_C(1) << 32 : 0, page };
    uint64_t check[3];
    rl_fn call = rl_orbis_miss(c, pc);
    if (!call || !rl_orbis_write(sp, frame, map2_case == 2 ? 8 : sizeof frame) ||
        rl_orbis_direct_allocate(page, 4 * page, 3 * page, page, 12, out + 8) ||
        rl_orbis_ld64(out + 8) != page || !rl_orbis_write(out, &base, 8))
        return rl_guest_fatal(c, "test", "MapDirectMemory2 setup");
    if (map2_case != 6 && rl_orbis_reserve_range(out, 3 * page, true, false, 0))
        return rl_guest_fatal(c, "test", "MapDirectMemory2 reservation");
    c->pc = pc;
    c->r[RL_X64_RSP] = sp;
    c->r[RL_X64_RDI] = out;
    c->r[RL_X64_RSI] = map2_case == 7 ? 2 * page : page;
    c->r[RL_X64_RDX] = map2_case == 3 ? 11 : 12;
    c->r[RL_X64_RCX] = map2_case == 4 ? 0x31 : 0x30;
    c->r[RL_X64_R8] = map2_case == 5 ? 0 : 0x10;
    c->r[RL_X64_R9] = map2_case == 8 ? page + RL_ORBIS_PAGE : 2 * page;
    uint32_t type, prot;
    if (call(c, mem) != frame[0] || map2_case || c->r[RL_X64_RSP] != sp + 8 || c->r[RL_X64_RAX] ||
        !rl_orbis_read(sp, check, sizeof check) || memcmp(check, frame, sizeof frame) || rl_orbis_ld64(out) != base ||
        rl_orbis_ld64(out + 8) != page || !rl_orbis_direct_view_info(base, &type, &prot) || type != 12 || prot != 0x30 ||
        !rl_orbis_direct_view_info(base + page - 1, &type, &prot) || type != 12 || prot != 0x30 ||
        rl_orbis_direct_view_info(base + page, NULL, NULL) || rl_orbis_guest_accessible(base, 1, RL_VM_R) ||
        rl_orbis_guest_accessible(base, 1, RL_VM_W) || rl_orbis_guest_accessible(base, 1, RL_VM_X))
        return rl_guest_fatal(c, "test", "MapDirectMemory2 stack or CPU permissions");
    c->r[RL_X64_RSP] = saved;
    c->r[RL_X64_RDI] = 43;
    CALL_SLOT(SLOT_EXIT, CODE + 2, CODE + 1);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static int map2_child(void *arg)
{
    map2_case = *(unsigned *)arg;
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import imports[] = {
        { SLOTS, UINT64_C(0x0504278a8963f6d4), "libkernel", "libkernel" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program program = make_program(segs, imports, 2, NULL, 0);
    const rl_fn_entry entry = { CODE, 8, 0, map2_entry };
    rl_unit unit = g_unit;
    unit.fns = &entry;
    unit.fn_count = 1;
    const rl_unit *units[] = { &unit };
    program.units = units;
    program.gfx10 = true;
    return rl_orbis_run(&program);
}

#if defined(__linux__)
typedef struct {
    volatile uint8_t *cpu;
    atomic_bool ready, done;
} direct_writer;

static void *direct_write_neighbor(void *arg)
{
    direct_writer *w = arg;
    do {
        *w->cpu = 0x7b;
        atomic_store(&w->ready, true);
    } while (!atomic_load(&w->done));
    return NULL;
}

TEST(orbis_map2_delta_words)
{
    const uint64_t base = UINT64_C(0x200010000), page = 65536;
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    uint64_t out = scratch(), cpu = 0;
    CHECK(out != 0);
    CHECK_EQ(rl_orbis_direct_allocate(page, 2 * page, page, page, 12, out + 8), 0);
    CHECK(rl_orbis_write(out, &base, 8));
    CHECK_EQ(rl_orbis_reserve_range(out, page, true, false, 0), 0);
    CHECK_EQ(rl_orbis_direct_map_gpu(out, page), 0);
    CHECK(rl_orbis_write(out, &cpu, 8));
    CHECK_EQ(rl_orbis_direct_map(out, page, 3, 0, page, page), 0);
    CHECK(rl_orbis_read(out, &cpu, 8));
    uint8_t before[2061] = { 0 }, after[2061] = { 0 }, expected[2061], got[2061];
    memset(expected, 0x51, sizeof expected);
    CHECK(rl_orbis_write(cpu, expected, sizeof expected));
    for (unsigned i = 0; i < 2048; i++)
        if ((i / 8) & (1u << (i % 8)))
            expected[3 + i] = after[3 + i] = (uint8_t)(1 + i % 255);
    expected[2056] = after[2056] = 0x80;
    expected[12] = 0x7b;
    direct_writer w = { .cpu = rl_orbis_mem() + cpu + 12 };
    pthread_t id;
    CHECK_EQ(pthread_create(&id, NULL, direct_write_neighbor, &w), 0);
    while (!atomic_load(&w.ready))
        sched_yield();
    const char *reason = NULL;
    for (unsigned i = 0; i < 64 && !reason; ++i)
        reason = rl_orbis_compute_publish(base + 3, before + 3, after + 3, 2054, false);
    atomic_store(&w.done, true);
    CHECK_EQ(pthread_join(id, NULL), 0);
    CHECK(!reason);
    CHECK(rl_orbis_read(cpu, got, sizeof got));
    CHECK(!memcmp(got, expected, sizeof got));
    CHECK(!rl_orbis_read(base, got, 1));
    CHECK_EQ(rl_orbis_munmap(cpu, page), 0);
    CHECK_EQ(rl_orbis_munmap(base, page), 0);
    CHECK_EQ(rl_orbis_direct_release(page, page), 0);
}
#endif

TEST(orbis_map2_agc_delta)
{
    const uint64_t base = UINT64_C(0x200010000), page = 0x10000;
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    uint64_t out = scratch();
    CHECK(out != 0);
    CHECK_EQ(rl_orbis_direct_allocate(page, 3 * page, 2 * page, page, 12, out + 8), 0);
    CHECK(rl_orbis_write(out, &base, 8));
    CHECK_EQ(rl_orbis_reserve_range(out, 2 * page, true, false, 0), 0);
    for (unsigned i = 0; i < 2; i++) {
        uint64_t addr = base + i * page;
        CHECK(rl_orbis_write(out, &addr, 8));
        CHECK_EQ(rl_orbis_direct_map_gpu(out, (2 - i) * page), 0);
    }
    uint64_t at = base + page - 4;
    const uint8_t before[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    const uint8_t after[8] = { 1, 2, 3, 9, 5, 6, 7, 10 };
    const uint8_t expected[8] = { 13, 2, 3, 9, 37, 6, 7, 10 };
    uint8_t got[8];
    CHECK(rl_orbis_agc_write(at, before, 8));
    CHECK(rl_orbis_agc_read(at, got, 8));
    CHECK(!memcmp(before, got, 8));
    CHECK(!rl_orbis_read(at, got, 8));
    CHECK(!rl_orbis_write(at, after, 8));
    uint64_t cpu = 0;
    CHECK(rl_orbis_write(out, &cpu, 8));
    CHECK_EQ(rl_orbis_direct_map(out, 2 * page, 3, 0, page, page), 0);
    CHECK(rl_orbis_read(out, &cpu, 8));
    CHECK(rl_orbis_write(cpu + 2 * page - 4, expected, 1));
    CHECK(rl_orbis_write(cpu, expected + 4, 1));
    const char *reason = rl_orbis_compute_publish(at, before, after, 8, false);
    if (reason)
        fprintf(stderr, "GPU tile delta: %s\n", reason);
    CHECK(!reason);
    CHECK(rl_orbis_read(cpu + 2 * page - 4, got, 4));
    CHECK(rl_orbis_read(cpu, got + 4, 4));
    CHECK(!memcmp(got, expected, 8));
    CHECK_EQ(rl_orbis_munmap(base + page, page), 0);
    CHECK(!rl_orbis_agc_write(at, before, 8));
    CHECK(rl_orbis_compute_publish(at, after, before, 8, false));
    CHECK(rl_orbis_read(cpu + 2 * page - 4, got, 4));
    CHECK(!memcmp(got, expected, 4));
    CHECK_EQ(rl_orbis_munmap(base, page), 0);
    CHECK_EQ(rl_orbis_munmap(cpu, 2 * page), 0);
    CHECK_EQ(rl_orbis_direct_release(page, 2 * page), 0);
}

TEST(orbis_map2_scattered_offsets_and_remap)
{
    const uint64_t base = UINT64_C(0x200010000), page = 0x10000;
#if defined(__linux__)
    const unsigned count = 60000;
#else
    const unsigned count = 128;
#endif
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    uint64_t out = scratch();
    CHECK(out != 0);
    CHECK_EQ(rl_orbis_direct_allocate(page, (count + 1) * page, count * page, page, 12, out + 8), 0);
    CHECK(rl_orbis_write(out, &base, 8));
    CHECK_EQ(rl_orbis_reserve_range(out, count * page, true, false, 0), 0);
    for (unsigned i = 0; i < count; ++i) {
        uint64_t addr = base + i * page;
        CHECK(rl_orbis_write(out, &addr, 8));
        CHECK_EQ(rl_orbis_direct_map_gpu(out, (count - i) * page), 0);
    }
    for (unsigned i = 0; i < count; ++i) {
        uint32_t type, prot;
        CHECK(rl_orbis_direct_view_info(base + i * page + page - 1, &type, &prot));
        CHECK_EQ(type, 12);
        CHECK_EQ(prot, 0x30);
    }
    uint64_t value = 0;
    CHECK(!rl_orbis_read(base, &value, sizeof value));
    CHECK(!rl_orbis_write(base, &value, sizeof value));
    CHECK(rl_orbis_flex_protect(base, page, 3) != 0);
    CHECK(rl_orbis_protect(base, page, 3) != 0);
    CHECK(!rl_orbis_guest_accessible(base, 1, RL_VM_R));
    CHECK_EQ(rl_orbis_direct_release(page, count * page), RL_ORBIS_EBUSY);
    uint64_t mid = base + (count / 2) * page;
    CHECK(rl_orbis_write(out, &mid, 8));
    for (unsigned i = 0; i < 256; ++i) {
        CHECK_EQ(rl_orbis_munmap(mid, page), 0);
        CHECK(!rl_orbis_direct_view_info(mid, NULL, NULL));
        CHECK_EQ(rl_orbis_reserve_range(out, page, true, false, 0), 0);
        CHECK_EQ(rl_orbis_direct_map_gpu(out, page), 0);
    }
    for (unsigned i = count; i; --i)
        CHECK_EQ(rl_orbis_munmap(base + (i - 1) * page, page), 0);
    CHECK_EQ(rl_orbis_direct_release(page, count * page), 0);
}

TEST(orbis_map2_gpu_only_stack_argument)
{
    for (unsigned i = 0; i <= 8; ++i) {
        char log[4096];
        int status = in_child(map2_child, &i, log, sizeof log);
        if (status != (i ? 70 : 43))
            fprintf(stderr, "%s", log);
        CHECK_EQ(status, i ? 70 : 43);
        if (i)
            CHECK(strstr(log, "sceKernelMapDirectMemory2: PS5 mapping contract is not verified"));
    }
}

static unsigned format_case;

static uint64_t format_entry(rl_ctx *c, uint8_t *mem)
{
    const char *formats[] = { "%d,%u,%d,%lld", "%d,%u,%d,%lld", "SENSITIVE%n", "SENSITIVE%ls", "SENSITIVE%Lf", "SENSITIVE%Q" };
    const char *s = format_case == 6 ? "%+010a,%d,%d,%d,%lld" : formats[format_case];
    uint64_t saved = c->r[RL_X64_RSP], pc = rl_orbis_ld64(SLOTS), sp = DATA + (format_case == 1 ? 0x3ff8 : 0x208);
    uint64_t frame[] = { CODE + 4, UINT64_C(0x100000001), 77 };
    uint64_t check[3];
    char out[32];
    rl_fn call = rl_orbis_miss(c, pc);
    if (!call || !rl_orbis_write(sp, frame, format_case == 1 ? 8 : sizeof frame) ||
        !rl_orbis_write(DATA + 128, s, strlen(s) + 1))
        return 94;
    c->pc = pc;
    c->r[RL_X64_RSP] = sp;
    c->r[RL_X64_RDI] = DATA + 256;
    c->r[RL_X64_RSI] = sizeof out;
    c->r[RL_X64_RDX] = DATA + 128;
    c->r[RL_X64_RCX] = 1;
    c->r[RL_X64_R8] = 2;
    c->r[RL_X64_R9] = 3;
    const char *expected = "1,2,3,4294967297";
    if (format_case == 6) {
        c->r[RL_X64_RAX] = 1;
        c->xmm[0] = UINT64_C(0x3ff0000000000000);
        expected = "+0x0001p+0,1,2,3,4294967297";
    }
    if (call(c, mem) != frame[0] || c->r[RL_X64_RSP] != sp + 8 || c->r[RL_X64_RAX] != strlen(expected) ||
        !rl_orbis_read(sp, check, sizeof check) || memcmp(check, frame, sizeof frame) ||
        !rl_orbis_read(DATA + 256, out, sizeof out) || memcmp(out, expected, strlen(expected) + 1))
        return 95;
    c->r[RL_X64_RSP] = saved;
    c->r[RL_X64_RDI] = 43;
    CALL_SLOT(SLOT_EXIT, CODE + 2, CODE + 1);
    return rl_guest_fatal(c, "test", "_exit returned");
}

static int format_child(void *arg)
{
    format_case = *(unsigned *)arg;
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const rl_orbis_import imports[] = {
        { SLOTS, UINT64_C(0x78b743c3a974fdb5), "libSceLibcInternal", "libSceLibcInternal" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program program = make_program(segs, imports, 2, NULL, 0);
    const rl_fn_entry entry = { CODE, 8, 0, format_entry };
    rl_unit unit = g_unit;
    unit.fns = &entry;
    unit.fn_count = 1;
    const rl_unit *units[] = { &unit };
    program.units = units;
    program.gfx10 = true;
    return rl_orbis_run(&program);
}

TEST(orbis_snprintf_stack_arguments_follow_the_popped_return_address)
{
    unsigned mixed = 6;
    char output[4096];
    CHECK_EQ(in_child(format_child, &mixed, output, sizeof output), 43);
    const char *reason[] = { "", "stack", "conversion n", "conversion s", "conversion f", "conversion Q" };
    for (unsigned i = 0; i < sizeof reason / sizeof *reason; ++i) {
        char log[4096];
        CHECK_EQ(in_child(format_child, &i, log, sizeof log), i ? 70 : 43);
        CHECK(!strstr(log, "SENSITIVE"));
        if (i)
            CHECK(strstr(log, reason[i]));
    }
}
#endif

typedef struct mspace_worker {
    uint64_t arena, size;
    uint32_t seed;
} mspace_worker;

static void *mspace_exercise(void *opaque)
{
    mspace_worker *w = opaque;
    struct { uint64_t address; size_t length; uint8_t mark; } slots[23] = {0};
    uint8_t bytes[511];
    for (unsigned step = 0; step < 1500; ++step) {
        w->seed = w->seed * UINT32_C(1664525) + UINT32_C(1013904223);
        unsigned i = w->seed % 23;
        size_t n = (w->seed >> 8) % sizeof bytes + 1;
        uint64_t old = slots[i].address;
        if (old) {
            if (!rl_orbis_read(old, bytes, slots[i].length))
                return w;
            for (size_t j = 0; j < slots[i].length; ++j)
                if (bytes[j] != slots[i].mark)
                    return w;
            if (w->seed & 1) {
                (void)H2("sceLibcMspaceFree", w->arena, old);
                slots[i].address = 0;
                continue;
            }
        }
        uint64_t p = old ? H3("sceLibcMspaceRealloc", w->arena, old, n) : H2("sceLibcMspaceMalloc", w->arena, n);
        if (!p)
            continue;
        if ((p & 31) || p < w->arena || p > w->arena + w->size - n)
            return w;
        for (unsigned j = 0; j < 23; ++j)
            if (j != i && slots[j].address && p < slots[j].address + slots[j].length && slots[j].address < p + n)
                return w;
        if (old) {
            size_t keep = n < slots[i].length ? n : slots[i].length;
            if (!rl_orbis_read(p, bytes, keep))
                return w;
            for (size_t j = 0; j < keep; ++j)
                if (bytes[j] != slots[i].mark)
                    return w;
        }
        slots[i].address = p;
        slots[i].length = n;
        slots[i].mark = (uint8_t)(w->seed >> 24);
        memset(bytes, slots[i].mark, n);
        if (!rl_orbis_write(p, bytes, n))
            return w;
    }
    for (unsigned i = 0; i < 23; ++i)
        (void)H2("sceLibcMspaceFree", w->arena, slots[i].address);
    return NULL;
}

TEST(orbis_user_service_name_rejects_missing_output_or_zero_capacity)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(H1("sceUserServiceInitialize", 0), 0);
    rl_st64(rl_orbis_mem(), DATA, UINT64_C(0xdeadbeefcafef00d));
    CHECK_EQ(H3("sceUserServiceGetUserName", 1, DATA, 0), 0x8096000au);
    CHECK_EQ(rl_orbis_ld64(DATA), UINT64_C(0xdeadbeefcafef00d));
    CHECK_EQ(H3("sceUserServiceGetUserName", 1, 0, 0), 0x80960005u);
    CHECK_EQ(H3("sceUserServiceGetUserName", 1, 0, 17), 0x80960005u);
}

TEST(orbis_user_service_name_checks_only_the_bytes_written)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(H1("sceUserServiceInitialize", 0), 0);
    uint8_t bytes[66];
    memset(bytes, 0xa5, sizeof bytes);
    CHECK(rl_orbis_write(DATA, bytes, sizeof bytes));
    CHECK_EQ(H3("sceUserServiceGetUserName", 1, DATA + 1, 64), 0);
    CHECK(rl_orbis_read(DATA, bytes, sizeof bytes));
    CHECK_EQ(bytes[0], 0xa5);
    CHECK_EQ(memcmp(bytes + 1, "User1", sizeof "User1"), 0);
    for (size_t i = 1 + sizeof "User1"; i < sizeof bytes; ++i)
        CHECK_EQ(bytes[i], 0xa5);
    uint64_t end = DATA + 0x4000;
    CHECK_EQ(H3("sceUserServiceGetUserName", 1, end - 17, 64), 0);
    CHECK_EQ(H3("sceUserServiceGetUserName", 1, end - sizeof "User1", 64), 0);
    CHECK(rl_orbis_read(end - sizeof "User1", bytes, sizeof "User1"));
    CHECK_EQ(memcmp(bytes, "User1", sizeof "User1"), 0);
}

#ifndef _WIN32
static int profile_name_refusal(void *arg)
{
    bool short_buffer = *(bool *)arg;
    if (rl_orbis_init(NULL) || rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE) ||
        H1("sceUserServiceInitialize", 0))
        return 91;
    return (int)H3("sceUserServiceGetUserName", 1, short_buffer ? DATA : DATA + 0x4000 - 5, short_buffer ? 16 : 64);
}

TEST(orbis_user_service_name_stops_on_short_capacity_or_unwritable_terminator)
{
    char log[4096];
    bool short_buffer = true;
    CHECK_EQ(in_child(profile_name_refusal, &short_buffer, log, sizeof log), 70);
    CHECK(strstr(log, "sceUserServiceGetUserName: unsupported name buffer length 16"));
    short_buffer = false;
    CHECK_EQ(in_child(profile_name_refusal, &short_buffer, log, sizeof log), 70);
    CHECK(strstr(log, "sceUserServiceGetUserName: unwritable profile output"));
}
#endif

TEST(orbis_mspace_stays_in_the_caller_range_and_coalesces_across_threads)
{
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    const uint64_t size = 0x80000, base = DATA + 0x4000, second = base + size;
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000 + size * 2, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK(rl_orbis_write(DATA, "authored", 9));
    CHECK_EQ(H6("sceLibcMspaceCreate", DATA, base, size, 0, 0, 0), base);
    CHECK_EQ(H6("sceLibcMspaceCreate", DATA, second, size, 0, 0, 0), second);
    uint64_t p = H2("sceLibcMspaceMalloc", base, 0);
    CHECK(p && !(p & 31) && p >= base && p < second);
    (void)H2("sceLibcMspaceFree", base, p);
    (void)H2("sceLibcMspaceFree", base, 0);
    p = H3("sceLibcMspaceRealloc", base, 0, 32);
    CHECK(p && p < second);
    rl_st64(rl_orbis_mem(), p, UINT64_C(0xcafef00d));
    CHECK_EQ(H3("sceLibcMspaceRealloc", base, p, UINT64_MAX), 0);
    CHECK_EQ(rl_orbis_ld64(p), UINT64_C(0xcafef00d));
    (void)H2("sceLibcMspaceFree", base, p);
    mspace_worker workers[] = { { base, size, 7 }, { base, size, 89 } };
    pthread_t threads[2];
    for (unsigned i = 0; i < 2; ++i)
        CHECK_EQ(pthread_create(&threads[i], NULL, mspace_exercise, &workers[i]), 0);
    for (unsigned i = 0; i < 2; ++i) {
        void *result;
        CHECK_EQ(pthread_join(threads[i], &result), 0);
        CHECK(result == NULL);
    }
    CHECK_EQ(H2("sceLibcMspaceMalloc", base, size - 64), base + 64);
    CHECK_EQ(H2("sceLibcMspaceMalloc", base, 1), 0);
    CHECK_EQ(H2("sceLibcMspaceMalloc", second, size - 64), second + 64);
    (void)H2("sceLibcMspaceFree", base, base + 64);
    (void)H2("sceLibcMspaceFree", second, second + 64);
    CHECK_EQ(H1("sceLibcMspaceDestroy", base), 0);
    CHECK_EQ(H1("sceLibcMspaceDestroy", second), 0);
}

#ifndef _WIN32
static int mspace_refusal(void *opaque)
{
    unsigned mode = *(unsigned *)opaque;
    if (rl_orbis_init(NULL) || rl_orbis_map_fixed(DATA, 0x8000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE))
        return 90;
    uint64_t pool = H6("sceLibcMspaceCreate", 0, DATA, 0x4000, 0, 0, 0);
    if (pool != DATA)
        return 91;
    uint64_t p = H2("sceLibcMspaceMalloc", pool, 16);
    if (!p)
        return 92;
    if (!mode) {
        (void)H2("sceLibcMspaceFree", pool, p);
        (void)H2("sceLibcMspaceFree", pool, p);
    } else if (mode == 1) {
        (void)H2("sceLibcMspaceFree", pool, p + 1);
    } else if (mode == 2) {
        (void)H3("sceLibcMspaceRealloc", pool, p, 0);
    } else if (mode == 3) {
        (void)H6("sceLibcMspaceCreate", 0, DATA + 512, 0x4000, 0, 0, 0);
    } else {
        (void)H6("sceLibcMspaceCreate", 0, DATA + 0x4000, 0x4000, 1, 0, 0);
    }
    return 93;
}

TEST(orbis_mspace_rejects_invalid_operations_without_guest_addresses_in_reasons)
{
    const char *reasons[] = { "foreign or freed pointer", "foreign or freed pointer", "zero-size realloc",
                              "overlapping pool", "unsupported flags" };
    for (unsigned i = 0; i < sizeof reasons / sizeof *reasons; ++i) {
        char log[4096];
        CHECK_EQ(in_child(mspace_refusal, &i, log, sizeof log), 70);
        CHECK(strstr(log, reasons[i]));
    }
}
#endif

TEST(orbis_snprintf_vector_and_word_cursors_share_one_overflow_area)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const char fmt[] = "%+08.2f,%d,%#.0F,%d,%.0e,%d,%.0E,%d,%.2g,%.2G,%a,%A,%.0f,%d";
    const char want[] = "+0001.25,1,2.,2,3e+00,3,4E+00,4,5,6,0x1.cp+2,0X1P+3,10,5";
    CHECK(rl_orbis_write(DATA, fmt, sizeof fmt));
    uint64_t stack[] = { 4, UINT64_C(0x4023000000000000), 5 };
    CHECK(rl_orbis_write(DATA + 256, stack, sizeof stack));
    rl_ctx c = {0};
    c.r[RL_X64_RSP] = DATA + 256;
    c.r[RL_X64_RAX] = UINT64_C(0x12340008);
    const double values[] = { 1.25, 2.5, 3, 4, 5, 6, 7, 8 };
    for (size_t i = 0; i < 8; ++i) {
        uint64_t bits;
        memcpy(&bits, &values[i], sizeof bits);
        c.xmm[i] = bits;
    }
    const rl_orbis_hle *h = rl_orbis_hle_find(UINT64_C(0x78b743c3a974fdb5));
    CHECK(h != NULL);
    rl_orbis_call k = { .c = &c, .mem = rl_orbis_mem(), .a = { DATA + 128, sizeof want, DATA, 1, 2, 3 } };
    CHECK_EQ(h->fn(&k), sizeof want - 1);
    char out[sizeof want];
    CHECK(rl_orbis_read(DATA + 128, out, sizeof out));
    CHECK(!memcmp(out, want, sizeof want));
}

TEST(orbis_webapi2_owns_offline_contexts_without_a_network)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(H1("sceUserServiceInitialize", 0), 0);
    uint64_t ssl = H1("sceSslInit", 0x40000);
    uint64_t http = H6("sceHttp2Init", 0, ssl, 0x40000, 1, 0, 0);
    uint64_t lib = H2("sceNpWebApi2Initialize", http, 0x40000);
    CHECK_EQ(lib, 1);
    CHECK_EQ(H2("sceNpWebApi2Initialize", http, 0x40000), 2);
    CHECK_EQ(H1("sceNpWebApi2PushEventCreateHandle", 0), UINT32_C(0x80553404));
    uint64_t user = H2("sceNpWebApi2CreateUserContext", lib, 1);
    CHECK((int32_t)user > 0);
    uint64_t push = H1("sceNpWebApi2PushEventCreateHandle", lib);
    CHECK((int32_t)push > 0);
    CHECK(rl_orbis_write(DATA, "test", 5));
    uint64_t filter = H6("sceNpWebApi2PushEventCreateFilter", lib, push, DATA, 0, 0, 0);
    CHECK((int32_t)filter > 0);
    CHECK_EQ(rl_orbis_map_fixed(CODE, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC), 0);
    uint64_t cb = H6("sceNpWebApi2PushEventRegisterCallback", user, filter, CODE, 0, 0, 0);
    CHECK((int32_t)cb > 0);
    CHECK_EQ(H2("sceNpWebApi2PushEventUnregisterCallback", user, cb), 0);
    CHECK_EQ(H2("sceNpWebApi2PushEventDeleteFilter", lib, filter), 0);
    CHECK_EQ(H2("sceNpWebApi2PushEventDeleteHandle", lib, push), 0);
    CHECK_EQ(H6("sceNpWebApi2CreateRequest", user, DATA, DATA, DATA, 0, DATA + 64), 0);
    uint64_t request = rl_orbis_ld64(DATA + 64);
    CHECK(request && !(request >> 63));
    CHECK_EQ(H1("sceNpWebApi2AbortRequest", request), 0);
    CHECK_EQ(H1("sceNpWebApi2DeleteRequest", request), 0);
    CHECK_EQ(H1("sceNpWebApi2DeleteUserContext", user), 0);
    CHECK_EQ(H1("sceNpWebApi2Terminate", lib), 0);
    CHECK_EQ(H1("sceNpWebApi2Terminate", lib), UINT32_C(0x80553404));
    CHECK_EQ(H1("sceNpWebApi2Terminate", 2), 0);
    CHECK_EQ(H1("sceHttp2Term", http), 0);
}

TEST(orbis_np_check_delivers_initial_signed_out_state_once_and_only_while_registered)
{
    g_c = boot(NULL);
    CHECK(g_c);
    CHECK_EQ(rl_orbis_protect(CODE, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC), 0);
    g_c->r[RL_X64_RSP] = DATA + 0x3f00;
    CHECK_EQ(H2("sceNpRegisterStateCallbackA", 0, 0), UINT32_C(0x80550003));
    CHECK_EQ(H2("sceNpRegisterStateCallbackA", AV_ALLOC, 77), 1);
    CHECK_EQ(H2("sceNpRegisterStateCallbackA", AV_ALLOC, 88), UINT32_C(0x80550008));
    CHECK_EQ(H2("sceNpRegisterStateCallbackA", AV_FREE, 99), 2);
    CHECK_EQ(H1("sceNpUnregisterStateCallbackA", 2), 0);
    CHECK_EQ(H1("sceNpUnregisterStateCallbackA", 2), UINT32_C(0x80550009));
    CHECK_EQ(rl_orbis_ld64(AV_CB_LOG), 0);
    CHECK_EQ(H0("sceNpCheckCallback"), 0);
    CHECK_EQ(H0("sceNpCheckCallback"), 0);
    CHECK_EQ(rl_orbis_ld64(AV_CB_LOG), 1);
    CHECK_EQ(rl_orbis_ld64(AV_CB_LOG + 8), 1);
    CHECK_EQ(rl_orbis_ld64(AV_CB_LOG + 16), 1);
    CHECK_EQ(rl_orbis_ld64(AV_CB_LOG + 24), 77);
    CHECK_EQ(rl_orbis_ld64(AV_CB_LOG + 32), 0);
    CHECK_EQ(H1("sceNpUnregisterStateCallbackA", 1), 0);
    for (unsigned i = 1; i <= 8; ++i)
        CHECK_EQ(H2("sceNpRegisterStateCallbackA", CODE + i * 16, 0), i);
    CHECK_EQ(H2("sceNpRegisterStateCallbackA", AV_FREE, 0), UINT32_C(0x8055001d));
    for (unsigned i = 1; i <= 8; ++i)
        CHECK_EQ(H1("sceNpUnregisterStateCallbackA", i), 0);
    CHECK_EQ(H2("sceNpRegisterNpReachabilityStateCallback", AV_ALLOC, 99), 0);
    CHECK_EQ(H2("sceNpRegisterNpReachabilityStateCallback", AV_FREE, 0), UINT32_C(0x80550008));
    CHECK_EQ(H2("sceNpRegisterPremiumEventCallback", AV_FREE, 0), 0);
    CHECK_EQ(H0("sceNpCheckCallback"), 0);
    CHECK_EQ(rl_orbis_ld64(AV_CB_LOG), 2);
    CHECK_EQ(rl_orbis_ld64(AV_CB_LOG + 16), 0);
    CHECK_EQ(rl_orbis_ld64(AV_CB_LOG + 24), 99);
    CHECK_EQ(rl_orbis_ld64(AV_CB_LOG + 32), 0);
    CHECK_EQ(H0("sceNpUnregisterNpReachabilityStateCallback"), 0);
    CHECK_EQ(H0("sceNpUnregisterPremiumEventCallback"), 0);
}

TEST(orbis_offline_uri_escape_counts_the_terminator_and_preserves_guards)
{
    g_c = boot(NULL);
    CHECK(g_c);
    const char input[] = "a Z-._9/%\xc3\xa9";
    const char expected[] = "a%20Z-._9%2F%25%C3%A9";
    const uint64_t src = scratch(), dst = src + 64, size = src + 128;
    unsigned char out[sizeof expected + 2];
    memset(out, 0xa5, sizeof out);
    CHECK(src && rl_orbis_write(src, input, sizeof input));
    CHECK(rl_orbis_write(dst - 1, out, sizeof out));
    rl_st64(rl_orbis_mem(), size, UINT64_MAX);
    CHECK_EQ(H6("sceHttpUriEscape", dst, size, sizeof expected, 0, 0, 0), UINT32_C(0x804311fe));
    CHECK_EQ(rl_orbis_ld64(size), UINT64_MAX);
    CHECK_EQ(H6("sceHttpUriEscape", 0, size, 0, src, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(size), sizeof expected);
    CHECK_EQ(H6("sceHttpUriEscape", dst, 0, sizeof expected, src, 0, 0), 0);
    CHECK(rl_orbis_read(dst - 1, out, sizeof out));
    CHECK_EQ(out[0], 0xa5);
    CHECK_EQ(out[sizeof out - 1], 0xa5);
    CHECK(!memcmp(out + 1, expected, sizeof expected));
    CHECK_EQ(H6("sceHttpUriEscape", dst, size, 1, src + sizeof input - 1, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(size), 1);
    CHECK_EQ(rl_orbis_ld64(dst) & 255, 0);
}

#ifndef _WIN32
static int uri_refusal(void *arg)
{
    unsigned mode = *(unsigned *)arg;
    if (rl_orbis_init(NULL) || rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE) ||
        !rl_orbis_write(DATA, mode == 2 ? "~" : " ", 2))
        return 91;
    return (int)H6("sceHttpUriEscape", mode == 1 ? 0 : mode == 3 ? DATA : DATA + 16,
                   mode == 1 ? 0 : DATA + 32, mode == 0 ? 3 : 4, DATA, 0, 0);
}

TEST(orbis_offline_uri_escape_stops_on_unverified_shapes)
{
    for (unsigned mode = 0; mode < 4; mode++) {
        char log[4096];
        CHECK_EQ(in_child(uri_refusal, &mode, log, sizeof log), 70);
        CHECK(strstr(log, "sceHttpUriEscape"));
    }
}
#endif

TEST(orbis_offline_ssl_term_releases_the_local_pool_once)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    CHECK_EQ(H1("sceSslTerm", 2), UINT32_C(0x8095f006));
    uint64_t ssl = H1("sceSslInit", 0x40000);
    CHECK_EQ(ssl, 2);
    CHECK_EQ(H1("sceSslTerm", ssl + 1), UINT32_C(0x8095f006));
    uint64_t http = H6("sceHttp2Init", 0, ssl, 0x40000, 1, 0, 0);
    CHECK((int32_t)http > 0);
    CHECK_EQ(H1("sceHttp2Term", http), 0);
    CHECK_EQ(H1("sceSslTerm", UINT64_C(0xfeed00000000) | ssl), 0);
    CHECK_EQ(H1("sceSslTerm", ssl), UINT32_C(0x8095f006));
    CHECK_EQ(H1("sceSslInit", 0x40000), 2);
    CHECK_EQ(H1("sceSslTerm", 2), 0);
}

TEST(orbis_offline_http2_contexts_have_distinct_local_lifetimes)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t ssl = H1("sceSslInit", 0x40000);
    CHECK((int32_t)ssl > 0);
    uint64_t a = H6("sceHttp2Init", 0, ssl, 0x40000, 1, 0, 0);
    CHECK((int32_t)a > 0);
    uint64_t b = H6("sceHttp2Init", 0, ssl, 0x40000, 1, 0, 0);
    CHECK((int32_t)b > 0);
    CHECK(a != b);
    CHECK_EQ(H1("sceHttp2Term", a), 0);
    CHECK_EQ(H1("sceHttp2Term", a), UINT64_C(0x817b1100));
    uint64_t c = H6("sceHttp2Init", 0, ssl, 0x40000, 1, 0, 0);
    CHECK((int32_t)c > 0);
    CHECK(c != a && c != b);
    CHECK_EQ(H1("sceHttp2Term", b), 0);
    CHECK_EQ(H1("sceHttp2Term", c), 0);
}

TEST(orbis_sysmodule_tracks_the_offline_http2_registration)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x001b), UINT64_C(0x805a1001));
    CHECK_EQ(H1("sceSysmoduleLoadModule", 0x001b), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x001b), 0);
    CHECK_EQ(H1("sceSysmoduleUnloadModule", 0x001b), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x001b), UINT64_C(0x805a1001));
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0), UINT64_C(0x805a1000));
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x7fff), UINT64_C(0x805a1000));
}

TEST(orbis_sysmodule_accepts_native_load_only_id_without_guessing_a_name)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    CHECK_EQ(H2("sceSysmoduleLoadModule", 0x010f, 1), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x010f), 0);
}

TEST(orbis_sysmodule_ps5_census_reports_playgo_unloaded_before_registration)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0083), UINT64_C(0x805a1001));
    CHECK_EQ(H1("sceSysmoduleLoadModule", 0x0083), 0);
    CHECK_EQ(H1("sceSysmoduleLoadModule", 0x0083), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0083), 0);
    CHECK_EQ(H1("sceSysmoduleUnloadModule", 0x0083), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0083), 0);
    CHECK_EQ(H1("sceSysmoduleUnloadModule", 0x0083), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0083), UINT64_C(0x805a1001));
    CHECK_EQ(H1("sceSysmoduleUnloadModule", 0x0083), UINT64_C(0x805a1001));
}

/** @brief PS5 13.60 psysmod3.log:4 IDs without an earlier table row. */
TEST(orbis_sysmodule_unnamed_census_initially_unloaded)
{
    const uint32_t ids[] = {
        0x00ae, 0x010e, 0x0111, 0x0114, 0x0117, 0x011b, 0x011c,
        0x011d, 0x011f, 0x0120, 0x0121, 0x0122, 0x0123, 0x0124,
        0x0126, 0x0127, 0x0128, 0x0129, 0x012a, 0x012b, 0x012c,
        0x012d, 0x012e, 0x0130, 0x0132, 0x0133, 0x0134, 0x0135,
        0x0136, 0x0138, 0x0139, 0x013a, 0x013b, 0x013c, 0x013d,
    };
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    for (size_t i = 0; i < sizeof ids / sizeof ids[0]; ++i)
        CHECK_EQ(H1("sceSysmoduleIsLoaded", ids[i]), UINT64_C(0x805a1001));
}

TEST(orbis_sysmodule_ps5_census_separates_status_and_load_evidence)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0085), UINT64_C(0x805a1001));
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x00f1), UINT64_C(0x805a1001));
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0106), UINT64_C(0x805a1001));
    CHECK_EQ(H1("sceSysmoduleLoadModule", 0x0106), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0106), 0);
    CHECK_EQ(H1("sceSysmoduleUnloadModule", 0x0106), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0106), UINT64_C(0x805a1001));
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0007), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0088), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0096), 0);
}

TEST(orbis_sysmodule_reference_counts_the_measured_png_sequence)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x008c), UINT64_C(0x805a1001));
    CHECK_EQ(H1("sceSysmoduleLoadModule", 0x008c), 0);
    CHECK_EQ(H1("sceSysmoduleLoadModule", 0x008c), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x008c), 0);
    CHECK_EQ(H1("sceSysmoduleUnloadModule", 0x008c), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x008c), 0);
    CHECK_EQ(H1("sceSysmoduleUnloadModule", 0x008c), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x008c), UINT64_C(0x805a1001));
    CHECK_EQ(H1("sceSysmoduleUnloadModule", 0x008c), UINT64_C(0x805a1001));
}

TEST(orbis_sysmodule_reference_counts_are_independent_of_preloads)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    CHECK_EQ(H1("sceSysmoduleLoadModule", 0x0096), 0);
    CHECK_EQ(H1("sceSysmoduleLoadModule", 0x001b), 0);
    CHECK_EQ(H1("sceSysmoduleLoadModule", 0x0096), 0);
    CHECK_EQ(H1("sceSysmoduleUnloadModule", 0x001b), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x001b), UINT64_C(0x805a1001));
    CHECK_EQ(H1("sceSysmoduleUnloadModule", 0x0096), 0);
    CHECK_EQ(H1("sceSysmoduleUnloadModule", 0x0096), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0096), 0);
    CHECK_EQ(H1("sceSysmoduleUnloadModule", 0x001b), UINT64_C(0x805a1001));
}

#ifndef _WIN32
static void *sysmodule_count_worker(void *arg)
{
    const char *api = arg;
    for (unsigned i = 0; i < 128; i++)
        if (H1(api, 0x008c) != 0)
            return arg;
    return NULL;
}

TEST(orbis_sysmodule_reference_counts_concurrent_loads_and_unloads)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    char load[] = "sceSysmoduleLoadModule", unload[] = "sceSysmoduleUnloadModule";
    char *apis[] = { load, unload };
    for (size_t phase = 0; phase < sizeof apis / sizeof apis[0]; phase++) {
        pthread_t threads[8];
        size_t n = 0;
        while (n < sizeof threads / sizeof threads[0] && pthread_create(&threads[n], NULL, sysmodule_count_worker, apis[phase]) == 0)
            n++;
        bool ok = true;
        for (size_t i = 0; i < n; i++) {
            void *result = NULL;
            if (pthread_join(threads[i], &result) || result)
                ok = false;
        }
        CHECK_EQ(n, sizeof threads / sizeof threads[0]);
        CHECK(ok);
        CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x008c), phase ? UINT64_C(0x805a1001) : 0);
    }
    CHECK_EQ(H1("sceSysmoduleUnloadModule", 0x008c), UINT64_C(0x805a1001));
}
#endif

TEST(orbis_sysmodule_tracks_listed_ids_independently)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0096), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0007), 0);
    CHECK_EQ(H1("sceSysmoduleLoadModule", 0x0096), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0096), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x001c), UINT64_C(0x805a1001));
    CHECK_EQ(H1("sceSysmoduleLoadModule", UINT32_C(0x8000001c)), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", UINT32_C(0x8000001c)), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x001c), UINT64_C(0x805a1001));
    CHECK_EQ(H1("sceSysmoduleUnloadModule", 0x0096), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0096), 0);
    CHECK_EQ(H1("sceSysmoduleLoadModule", 0x001c), 0);
    CHECK_EQ(H1("sceSysmoduleUnloadModule", 0x001c), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x001c), UINT64_C(0x805a1001));
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x001b), UINT64_C(0x805a1001));
    CHECK_EQ(H1("sceSysmoduleLoadModule", 0x0080), UINT64_C(0x805a1000));
    CHECK_EQ(H1("sceSysmoduleUnloadModule", 0x0080), UINT64_C(0x805a1000));
    rl_orbis_sysmodule_reset();
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0096), 0);
    CHECK_EQ(H1("sceSysmoduleLoadModule", UINT32_C(0x8000001c)), 0);
    CHECK_EQ(H1("sceSysmoduleLoadModule", 0x0106), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0106), 0);
    CHECK_EQ(H1("sceSysmoduleUnloadModule", 0x0106), 0);
    CHECK_EQ(H1("sceSysmoduleIsLoaded", 0x0106), UINT64_C(0x805a1001));
}

TEST(orbis_sysmodule_registration_does_not_enter_lifted_code)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t slot = DATA + 0x908, entry = CODE + 0x380;
    CHECK(rl_orbis_write(slot, &entry, sizeof entry));
    CHECK_EQ(H1("sceSysmoduleLoadModule", 0x0096), 0);
    CHECK_EQ(rl_orbis_ld64(slot), entry);
    CHECK_EQ(rl_orbis_call_guest(g_c, rl_orbis_ld64(slot), 23, 0, 0), 123);
}

#ifndef _WIN32
typedef struct sysmodule_case {
    const char *api, *stop;
    uint32_t id;
    bool load_first;
} sysmodule_case;

static int sysmodule_stop_child(void *arg)
{
    const sysmodule_case *test = arg;
    g_c = boot(NULL);
    if (!g_c)
        return 80;
    if (test->load_first && H1("sceSysmoduleLoadModule", test->id) != 0)
        return 81;
    if (strcmp(test->api, "sceImeDialogInit") == 0)
        (void)H1(test->api, 1);
    else
        (void)H2(test->api, test->id, UINT64_C(0xfa403ee2));
    return 82;
}

static int sysmodule_compatibility_child(void *arg)
{
    const uint32_t id = *(const uint32_t *)arg;
    g_c = boot(NULL);
    if (!g_c || H1("sceSysmoduleIsLoaded", id) != UINT64_C(0x805a1001) ||
        H1("sceSysmoduleIsLoaded", id) != UINT64_C(0x805a1001) ||
        H1("sceSysmoduleLoadModule", id) != 0 || H1("sceSysmoduleIsLoaded", id) != 0)
        return 81;
    if (H1("sceSysmoduleLoadModule", id) != 0 || H1("sceSysmoduleUnloadModule", id) != 0 ||
        H1("sceSysmoduleUnloadModule", id) != 0 ||
        H1("sceSysmoduleIsLoaded", id) != UINT64_C(0x805a1001) || H1("sceSysmoduleLoadModule", id) != 0)
        return 82;
    return 43;
}

TEST(orbis_sysmodule_public_boot_loads)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint32_t ids[] = { 0x0105, 0x0095, 0x0084 };
    for (size_t i = 0; i < sizeof ids / sizeof ids[0]; ++i) {
        CHECK_EQ(H1("sceSysmoduleIsLoaded", ids[i]), UINT64_C(0x805a1001));
        CHECK_EQ(H1("sceSysmoduleLoadModule", ids[i]), 0);
        CHECK_EQ(H1("sceSysmoduleIsLoaded", ids[i]), 0);
    }
}

TEST(orbis_sysmodule_warns_once_on_unmeasured_first_load)
{
    uint32_t ids[] = { 0x0083, 0x010b, 0x0110, 0x0125, 0x0137 };
    for (size_t i = 0; i < sizeof ids / sizeof ids[0]; i++) {
        char out[8192], message[128];
        CHECK_EQ(in_child(sysmodule_compatibility_child, &ids[i], out, sizeof out), 43);
        const char *name = ids[i] == 0x0083 ? "libScePlayGo" : "unknown";
        snprintf(message, sizeof message, "accepting unmeasured first load for %s (0x%04" PRIx32 ")", name, ids[i]);
        const char *warning = strstr(out, message);
        CHECK(warning && !strstr(warning + 1, message));
        snprintf(message, sizeof message, "assuming initially unloaded for %s (0x%04" PRIx32 ")", name, ids[i]);
        warning = strstr(out, message);
        CHECK(warning && !strstr(warning + 1, message));
    }
}

TEST(orbis_sysmodule_keeps_unverified_transitions_and_imports_named)
{
    const sysmodule_case cases[] = {
        { "sceSysmoduleUnloadModule", "module transition is not verified", 0x0096, false },
        { "sceSysmoduleIsLoaded", "module status is not verified", 0x0082, false },
        { "sceSysmoduleLoadModule", "module transition is not verified", 0xabcd0096, false },
        { "sceSysmoduleLoadModule", "module transition is not verified", 0x0111, false },
        { "sceSysmoduleLoadModule", "bundled module start is not verified", 0x0115, false },
        { "sceImeDialogInit", "Orbis has no text-entry window integration", 0x0096, true },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        sysmodule_case test = cases[i];
        char out[8192], message[128];
        snprintf(message, sizeof message, "%s: %s", test.api, test.stop);
        CHECK_EQ(in_child(sysmodule_stop_child, &test, out, sizeof out), 70);
        CHECK(strstr(out, message) != NULL);
    }
}

TEST(orbis_sysmodule_ps5_census_keeps_status_only_load_as_a_named_stop)
{
    sysmodule_case test = { "sceSysmoduleLoadModule", "module transition is not verified", 0x0085, false };
    char out[8192];
    CHECK_EQ(in_child(sysmodule_stop_child, &test, out, sizeof out), 70);
    CHECK(strstr(out, "sceSysmoduleLoadModule: module transition is not verified") != NULL);
}
#endif

TEST(orbis_sce_pthread_attrs_and_synchronization_share_guest_state)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t a = scratch(), m = a + 8, cv = a + 16, tattr = a + 24, thread = a + 32, result = a + 40, prio = a + 48;
    uint64_t name = a + 64;
    CHECK(rl_orbis_write(name, "worker", sizeof "worker"));
    const int32_t priority = 701;
    CHECK(rl_orbis_write(prio, &priority, sizeof priority));
    CHECK_EQ(H1("scePthreadMutexattrInit", a), 0);
    CHECK_EQ(H2("scePthreadMutexattrSettype", a, 2), 0);
    CHECK_EQ(H3("scePthreadMutexInit", m, a, name), 0);
    CHECK_EQ(H1("scePthreadMutexattrDestroy", a), 0);
    CHECK_EQ(H1("scePthreadMutexLock", m), 0);
    CHECK_EQ(H1("pthread_mutex_lock", m), 0);
    CHECK_EQ(H1("scePthreadMutexUnlock", m), 0);
    CHECK_EQ((uint32_t)H1("scePthreadMutexDestroy", m), 0x80020010u);
    CHECK_EQ(H1("scePthreadMutexUnlock", m), 0);
    CHECK_EQ(H3("scePthreadCondInit", cv, 0, name), 0);
    CHECK_EQ(H1("scePthreadCondSignal", cv), 0);
    CHECK_EQ(H1("scePthreadCondBroadcast", cv), 0);
    CHECK_EQ((uint32_t)H2("scePthreadCondWait", cv, m), 0x80020001u);
    CHECK_EQ(H1("scePthreadMutexLock", m), 0);
    CHECK_EQ((uint32_t)H3("scePthreadCondTimedwait", cv, m, 0), 0x8002003cu);
    CHECK_EQ(H1("scePthreadMutexUnlock", m), 0);
    CHECK_EQ(H1("scePthreadCondDestroy", cv), 0);
    CHECK_EQ(H1("scePthreadMutexDestroy", m), 0);
    CHECK_EQ(H1("scePthreadAttrInit", tattr), 0);
    CHECK_EQ(H2("scePthreadAttrSetstacksize", tattr, 0x20000), 0);
    CHECK_EQ(H2("scePthreadAttrSetschedparam", tattr, prio), 0);
    CHECK_EQ(H2("scePthreadAttrGetschedparam", tattr, result), 0);
    uint32_t actual_priority = 0;
    CHECK(rl_orbis_read(result, &actual_priority, sizeof actual_priority));
    CHECK_EQ(actual_priority, (uint32_t)priority);
    const char long_name[] = "01234567890123456789012345678901";
    CHECK(rl_orbis_write(name + 32, long_name, sizeof long_name));
    CHECK_EQ((uint32_t)H6("scePthreadCreate", thread, tattr, CODE + 0x380, 23, name + 32, 0), 0x8002003fu);
    CHECK_EQ(rl_orbis_ld64(thread), 0);
    CHECK_EQ(H6("scePthreadCreate", thread, tattr, CODE + 0x380, 23, name, 0), 0);
    uint64_t handle = rl_orbis_ld64(thread);
    CHECK_EQ(H2("scePthreadGetname", handle, name + 32), 0);
    char actual_name[32];
    CHECK(rl_orbis_read_cstr(name + 32, actual_name, sizeof actual_name));
    CHECK(!strcmp(actual_name, "worker"));
    CHECK_EQ(H1("scePthreadAttrDestroy", tattr), 0);
    CHECK_EQ(H2("scePthreadJoin", handle, result), 0);
    CHECK_EQ(rl_orbis_ld64(result), 123);
    CHECK_EQ((uint32_t)H1("scePthreadDetach", handle), 0x80020003u);
    CHECK_EQ(H0("scePthreadSelf"), H0("pthread_self"));
}

static rl_audio_out g_pcm_output;
static int16_t g_pcm[4096];
static uint32_t g_pcm_frames;
static unsigned g_pcm_pauses, g_pcm_closes;
static uint32_t g_pcm_backlog;
static pthread_mutex_t g_pcm_poll_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_pcm_poll = PTHREAD_COND_INITIALIZER;
static bool g_pcm_observed;

static rl_audio_out *pcm_open(uint32_t rate, uint32_t channels)
{
    return rate == 48000 && channels == 2 ? &g_pcm_output : NULL;
}

static void pcm_close(rl_audio_out *out)
{
    (void)out;
    g_pcm_closes++;
}

static void pcm_write(rl_audio_out *out, const int16_t *pcm, uint32_t frames)
{
    (void)out;
    if (frames <= 2048 && g_pcm_frames <= 2048 - frames) {
        memcpy(g_pcm + 2 * g_pcm_frames, pcm, frames * 2 * sizeof *pcm);
        g_pcm_frames += frames;
    }
}

static uint32_t pcm_queued(rl_audio_out *out)
{
    (void)out;
    pthread_mutex_lock(&g_pcm_poll_lock);
    g_pcm_observed = true;
    pthread_cond_signal(&g_pcm_poll);
    pthread_mutex_unlock(&g_pcm_poll_lock);
    return g_pcm_backlog;
}

static void pcm_pause(rl_audio_out *out, bool paused)
{
    (void)out;
    if (!paused)
        g_pcm_pauses++;
}

static const rl_audio_backend g_pcm_backend = {
    .name = "orbis-pcm-test", .open = pcm_open, .close = pcm_close, .write = pcm_write,
    .queued = pcm_queued, .pause = pcm_pause,
};

#ifndef _WIN32
enum { TONE_INIT = SLOTS + 32, TONE_OPEN = SLOTS + 40, TONE_SINGLE = SLOTS + 48,
       TONE_BATCH = SLOTS + 56, TONE_CLOSE = SLOTS + 64, TONE_DESC = DATA + 0x800, TONE_PCM = DATA + 0x1000 };
static unsigned tone_mode;

static uint64_t ps4_tone_entry(rl_ctx *c, uint8_t *mem)
{
    g_pcm_output.b = &g_pcm_backend;
    g_pcm_frames = g_pcm_pauses = g_pcm_closes = g_pcm_backlog = 0;
    rl_audio_set_backend(&g_pcm_backend);
    CALL_SLOT(TONE_INIT, CODE + 1, CODE);
    if (c->r[RL_X64_RAX])
        return 80;
    c->r[RL_X64_RDI] = 255;
    c->r[RL_X64_RSI] = 0;
    c->r[RL_X64_RDX] = 0;
    c->r[RL_X64_RCX] = 512;
    c->r[RL_X64_R8] = 48000;
    c->r[RL_X64_R9] = 1;
    CALL_SLOT(TONE_OPEN, CODE + 2, CODE + 1);
    uint32_t port = (uint32_t)c->r[RL_X64_RAX];
    if ((int32_t)port <= 0)
        return 81;
    int16_t tone[1024];
    for (int i = 0; i < 512; ++i) {
        int phase = i % 64;
        int sample = ((phase < 32 ? phase : 64 - phase) - 16) * 512;
        tone[2 * i] = (int16_t)sample;
        tone[2 * i + 1] = (int16_t)(-sample / 2);
    }
    if (!rl_orbis_write(TONE_PCM, tone, sizeof tone))
        return 82;
    c->r[RL_X64_RDI] = port;
    c->r[RL_X64_RSI] = TONE_PCM;
    CALL_SLOT(TONE_SINGLE, CODE + 3, CODE + 2);
    if (c->r[RL_X64_RAX] != 512 || g_pcm_frames != 512 || memcmp(g_pcm, tone, sizeof tone))
        return 83;
    if (tone_mode == 1) {
        const uint32_t handles[] = {port, UINT32_MAX};
        for (unsigned i = 0; i < 2; ++i) {
            rl_st64(mem, TONE_DESC, handles[i]);
            rl_st64(mem, TONE_DESC + 8, TONE_PCM);
            c->r[RL_X64_RDI] = TONE_DESC;
            c->r[RL_X64_RSI] = 0;
            CALL_SLOT(TONE_BATCH, CODE + 4, CODE + 3);
            if (c->r[RL_X64_RAX] != 0x80260005u || g_pcm_frames != 512 ||
                rl_ld64(mem, TONE_DESC) != handles[i] || rl_ld64(mem, TONE_DESC + 8) != TONE_PCM)
                return 86;
        }
    }
    rl_st32(mem, TONE_DESC, tone_mode == 4 ? 0 : port);
    rl_st32(mem, TONE_DESC + 4, 0xdeadbeef);
    rl_st64(mem, TONE_DESC + 8, tone_mode == 3 ? 0 : TONE_PCM);
    c->r[RL_X64_RDI] = TONE_DESC;
    c->r[RL_X64_RSI] = tone_mode == 2 ? 2 : 1;
    CALL_SLOT(TONE_BATCH, CODE + 4, CODE + 3);
    bool drain = tone_mode == 3;
    if (c->r[RL_X64_RAX] != 512 || g_pcm_frames != (drain ? 512u : 1024u) || g_pcm_pauses != 1 ||
        (!drain && memcmp(g_pcm + 1024, tone, sizeof tone)) || rl_ld32(mem, TONE_DESC) != port ||
        rl_ld32(mem, TONE_DESC + 4) != 0xdeadbeef || rl_ld64(mem, TONE_DESC + 8) != (drain ? 0 : TONE_PCM))
        return 84;
    c->r[RL_X64_RDI] = port;
    CALL_SLOT(TONE_CLOSE, CODE + 5, CODE + 4);
    if (c->r[RL_X64_RAX] || g_pcm_closes != 1)
        return 85;
    rl_audio_set_backend(NULL);
    c->r[RL_X64_RDI] = 43;
    CALL_SLOT(SLOT_EXIT, CODE + 6, CODE + 5);
    return rl_guest_fatal(c, "test-audio", "_exit returned");
}

static int ps4_tone_child(void *arg)
{
    tone_mode = *(unsigned *)arg;
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const char *nids[] = { "JfEPXVxhFqA", "ekNvsT22rsY", "QOQtbeDqsT4", "w3PdaSTSwGE", "s1--uE9mBFw" };
    rl_orbis_import imports[6];
    for (unsigned i = 0; i < 5; ++i) {
        uint64_t nid;
        if (!rl_orbis_nid_parse(nids[i], &nid))
            return 86;
        imports[i] = (rl_orbis_import){ TONE_INIT + 8 * i, nid, "libSceAudioOut", "libSceAudioOut" };
    }
    imports[5] = (rl_orbis_import){ SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" };
    rl_orbis_program program = make_program(segs, imports, 6, NULL, 0);
    const rl_fn_entry entry = { CODE, 8, 0, ps4_tone_entry };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    return rl_orbis_run(&program);
}

TEST(orbis_ps4_audioout_tone_through_scalar_and_single_descriptor_imports)
{
    const char *stops[] = { NULL, NULL, "unsupported descriptor count",
                            NULL, "invalid or closing port" };
    for (unsigned i = 0; i < sizeof stops / sizeof stops[0]; ++i) {
        char out[8192];
        int rc = in_child(ps4_tone_child, &i, out, sizeof out);
        if (rc != (stops[i] ? 70 : 43))
            fputs(out, stderr);
        CHECK_EQ(rc, stops[i] ? 70 : 43);
        if (stops[i]) {
            CHECK(strstr(out, "sceAudioOutOutputs:") != NULL);
            CHECK(strstr(out, stops[i]) != NULL);
        }
    }
}

enum { CLOCK_LAST = SLOTS + 72, CLOCK_NOW = SLOTS + 80, CLOCK_STAMP = DATA + 0x900 };
static unsigned clock_case;

static uint64_t ps4_audio_clock_entry(rl_ctx *c, uint8_t *mem)
{
    g_pcm_output.b = &g_pcm_backend;
    g_pcm_frames = g_pcm_pauses = g_pcm_closes = g_pcm_backlog = 0;
    rl_audio_set_backend(&g_pcm_backend);
    CALL_SLOT(TONE_INIT, CODE + 1, CODE);
    if (c->r[RL_X64_RAX])
        return 80;
    for (unsigned pass = 0; pass < 2; ++pass) {
        c->r[RL_X64_RDI] = 255;
        c->r[RL_X64_RSI] = 0;
        c->r[RL_X64_RDX] = 0;
        c->r[RL_X64_RCX] = 512;
        c->r[RL_X64_R8] = 48000;
        c->r[RL_X64_R9] = 1;
        CALL_SLOT(TONE_OPEN, CODE + 2, CODE + 1);
        uint32_t port = (uint32_t)c->r[RL_X64_RAX];
        if ((int32_t)port <= 0)
            return 81;
        rl_st64(mem, CLOCK_STAMP - 8, 0xaaaabbbb);
        rl_st64(mem, CLOCK_STAMP + 8, 0xccccdddd);
        uint64_t lo = 0, hi = 0, stamp = 0;
        for (unsigned step = 0; clock_case < 4 && step < 5; ++step) {
            if (step >= 1 && step <= 3) {
                CALL_SLOT(CLOCK_NOW, CODE + 3, CODE + 2);
                lo = c->r[RL_X64_RAX];
                if (step == 3) {
                    rl_sleep_ns(UINT64_C(20000000));
                    lo += 15000;
                }
                if (step < 3) {
                    c->r[RL_X64_RDI] = port;
                    c->r[RL_X64_RSI] = TONE_PCM;
                    CALL_SLOT(TONE_SINGLE, CODE + 4, CODE + 3);
                } else {
                    rl_st64(mem, TONE_DESC, port);
                    rl_st64(mem, TONE_DESC + 8, TONE_PCM);
                    c->r[RL_X64_RDI] = TONE_DESC;
                    c->r[RL_X64_RSI] = 1;
                    CALL_SLOT(TONE_BATCH, CODE + 4, CODE + 3);
                }
                if (c->r[RL_X64_RAX] != 512)
                    return 82;
                CALL_SLOT(CLOCK_NOW, CODE + 5, CODE + 4);
                hi = c->r[RL_X64_RAX];
                if (step == 1)
                    lo = hi = 0;
            }
            rl_st64(mem, CLOCK_STAMP, UINT64_MAX);
            c->r[RL_X64_RDI] = clock_case == 1 ? 0 : port;
            c->r[RL_X64_RSI] = clock_case == 2 ? 0 : clock_case == 3 ? CODE : CLOCK_STAMP;
            CALL_SLOT(CLOCK_LAST, CODE + 6, CODE + 5);
            uint64_t current = rl_ld64(mem, CLOCK_STAMP);
            if (c->r[RL_X64_RAX] || current < lo || current > hi || (step == 4 && current != stamp) ||
                rl_ld64(mem, CLOCK_STAMP - 8) != 0xaaaabbbb || rl_ld64(mem, CLOCK_STAMP + 8) != 0xccccdddd)
                return 83;
            stamp = current;
        }
        c->r[RL_X64_RDI] = port;
        CALL_SLOT(TONE_CLOSE, CODE + 7, CODE + 6);
        if (c->r[RL_X64_RAX])
            return 84;
        if (clock_case >= 4) {
            rl_st64(mem, CLOCK_STAMP, UINT64_C(0x5151515151515151));
            c->r[RL_X64_RDI] = clock_case == 4 ? port : UINT32_MAX;
            c->r[RL_X64_RSI] = CLOCK_STAMP;
            CALL_SLOT(CLOCK_LAST, CODE + 6, CODE + 5);
            if (c->r[RL_X64_RAX] != (clock_case == 4 ? 0x80260001u : 0x80260003u) ||
                rl_ld64(mem, CLOCK_STAMP) != UINT64_C(0x5151515151515151) ||
                rl_ld64(mem, CLOCK_STAMP - 8) != 0xaaaabbbb || rl_ld64(mem, CLOCK_STAMP + 8) != 0xccccdddd)
                return 85;
            break;
        }
    }
    rl_audio_set_backend(NULL);
    c->r[RL_X64_RDI] = 43;
    CALL_SLOT(SLOT_EXIT, CODE + 8, CODE + 7);
    return rl_guest_fatal(c, "test-audio", "_exit returned");
}

static int ps4_audio_clock_child(void *arg)
{
    clock_case = *(unsigned *)arg;
    rl_orbis_segment segs[2];
    fill_segments(segs);
    uint64_t nid;
    if (!rl_orbis_nid_parse("Ptlts326pds", &nid))
        return 85;
    const char *lib = "libSceAudioOut";
    rl_orbis_import imports[] = {
        { TONE_INIT, table_nid("sceAudioOutInit"), lib, lib },
        { TONE_OPEN, table_nid("sceAudioOutOpen"), lib, lib },
        { TONE_SINGLE, table_nid("sceAudioOutOutput"), lib, lib },
        { TONE_BATCH, table_nid("sceAudioOutOutputs"), lib, lib },
        { TONE_CLOSE, table_nid("sceAudioOutClose"), lib, lib },
        { CLOCK_LAST, nid, lib, lib },
        { CLOCK_NOW, table_nid("sceKernelGetProcessTime"), "libkernel", "libkernel" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program program = make_program(segs, imports, 8, NULL, 0);
    const rl_fn_entry entry = { CODE, 9, 0, ps4_audio_clock_entry };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    return rl_orbis_run(&program);
}

TEST(orbis_ps4_audioout_closed_and_minus_one_leave_the_timestamp_untouched)
{
    for (unsigned i = 4; i <= 5; ++i) {
        char out[8192];
        int rc = in_child(ps4_audio_clock_child, &i, out, sizeof out);
        if (rc != 43)
            fputs(out, stderr);
        CHECK_EQ(rc, 43);
    }
}

TEST(orbis_ps4_audioout_last_time_tracks_scalar_and_batch_then_resets)
{
    for (unsigned i = 0; i < 4; ++i) {
        char out[8192];
        int rc = in_child(ps4_audio_clock_child, &i, out, sizeof out);
        if (rc != (i ? 70 : 43))
            fputs(out, stderr);
        CHECK_EQ(rc, i ? 70 : 43);
        if (i)
            CHECK(strstr(out, "sceAudioOutGetLastOutputTime:") != NULL);
    }
}

static bool g_audio_close_probe;
static bool g_audio_batch_probe;
static uint32_t g_audio_pending_polls;

static uint32_t ps5_close_queued(rl_audio_out *out)
{
    (void)out;
    if (!g_audio_pending_polls)
        return 0;
    g_audio_pending_polls--;
    return 512;
}

static const rl_audio_backend g_ps5_close_backend = {
    .name = "orbis-ps5-close-test", .open = pcm_open, .close = pcm_close, .write = pcm_write,
    .queued = ps5_close_queued, .pause = pcm_pause,
};

static uint64_t ps5_audio_probe_fn(rl_ctx *c, uint8_t *mem)
{
    if (!g_audio_close_probe) {
        const uint32_t grains[] = {256, 512, 1024, 2048};
        for (size_t i = 0; i < sizeof grains / sizeof grains[0]; i++)
            if (H6("sceAudioOutOpen", 255, 0, 0, grains[i], 44100, 0) != UINT32_C(0x80260008))
                return rl_guest_fatal(c, "test-audio", "wrong measured sample rate rejection");
    } else {
        g_pcm_output.b = &g_ps5_close_backend;
        g_pcm_frames = g_pcm_closes = 0;
        rl_audio_set_backend(&g_ps5_close_backend);
        uint64_t port = H6("sceAudioOutOpen", 255, 0, 0, 512, 48000, 1);
        const int16_t pcm[1024] = {512, -1024, 2048, -4096};
        if ((int32_t)port <= 0 || !rl_orbis_write(DATA + 0x1000, pcm, sizeof pcm))
            return rl_guest_fatal(c, "test-audio", "could not prepare stereo PCM");
        uint64_t rc;
        if (g_audio_batch_probe) {
            uint64_t nid = table_nid("sceAudioOutOutputs");
            const rl_orbis_hle *h = rl_orbis_hle_find(nid);
            if (!h || h->profiles != RL_ORBIS_HLE_BOTH || !h->library || strcmp(h->library, "libSceAudioOut"))
                return rl_guest_fatal(c, "test-audio", "missing PS5 AudioOutOutputs batch export");
            const uint64_t batch[] = {port | UINT64_C(0xdeadbeef00000000), DATA + 0x1000};
            if (!rl_orbis_write(DATA + 0x1800, batch, sizeof batch))
                return rl_guest_fatal(c, "test-audio", "could not prepare PCM descriptor");
            rc = H2("sceAudioOutOutputs", DATA + 0x1800, 1);
        } else {
            rc = H2("sceAudioOutOutput", port, DATA + 0x1000);
        }
        if (rc != 512 || g_pcm_frames != 512 || memcmp(g_pcm, pcm, sizeof pcm))
            return rl_guest_fatal(c, "test-audio", "PCM did not reach the stereo sink");
        g_audio_pending_polls = 3;
        if (H1("sceAudioOutClose", port) != 0 || g_audio_pending_polls || g_pcm_closes != 1 ||
            H1("sceAudioOutClose", port) != UINT32_C(0x80260003))
            return rl_guest_fatal(c, "test-audio", "queued close did not pace and release the port");
        rl_audio_set_backend(NULL);
    }
    c->r[RL_X64_RDI] = 43;
    CALL_SLOT(SLOT_EXIT, CODE + 0xfd0, CODE + 0xfc0);
    return rl_guest_fatal(c, "test-audio", "_exit returned");
}

TEST(orbis_ps5_audioout_measured_rate_rejection_and_queued_close)
{
    rl_orbis_segment segments[2];
    fill_segments(segments);
    rl_orbis_import imp = { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" };
    rl_orbis_program p = make_program(segments, &imp, 1, NULL, 0);
    p.gfx10 = true;
    p.entry = CODE + 0xfc0;
    run_args a = { &p, NULL };
    char log[2048];
    int results[2];
    for (unsigned close_case = 0; close_case < 2; close_case++) {
        g_audio_close_probe = close_case != 0;
        results[close_case] = in_child(run_it, &a, log, sizeof log);
        if (results[close_case] != 43)
            fputs(log, stderr);
    }
    CHECK_EQ(results[0], 43);
    CHECK_EQ(results[1], 43);
}

TEST(orbis_ps5_audioout_single_descriptor_batch_submits_pcm)
{
    rl_orbis_segment segments[2];
    fill_segments(segments);
    rl_orbis_import imp = { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" };
    rl_orbis_program p = make_program(segments, &imp, 1, NULL, 0);
    p.gfx10 = true;
    p.entry = CODE + 0xfc0;
    run_args a = { &p, NULL };
    char log[2048];
    g_audio_close_probe = g_audio_batch_probe = true;
    int rc = in_child(run_it, &a, log, sizeof log);
    g_audio_close_probe = g_audio_batch_probe = false;
    if (rc != 43)
        fputs(log, stderr);
    CHECK_EQ(rc, 43);
}
#endif

static bool audio2_fixture(uint64_t *data)
{
    g_c = boot(NULL);
    if (!g_c || H0("sceAudioOut2Initialize"))
        return false;
    uint64_t p = rl_orbis_kernel_alloc(0x4000), work = rl_orbis_kernel_alloc(0x45698);
    const uint32_t params[16] = {4, 72, 0, 2, 256, 1};
    const uint8_t zero[0x400] = {0};
    *data = p + 128;
    return p && work && rl_orbis_write(p, params, sizeof params) && rl_orbis_write(*data, zero, sizeof zero) &&
           !H6("sceAudioOut2ContextCreate", p, work, 0x45698, p + 64, 0, 0) && !rl_orbis_ld64(p + 64);
}

TEST(orbis_ps5_audio2_refuses_measured_push)
{
    const rl_orbis_hle *h = rl_orbis_hle_find(UINT64_C(0x68823d8799e58bd5));
    CHECK(h && h->profiles == RL_ORBIS_HLE_PS5 && h->library && !strcmp(h->library, "libSceAudioOut2"));
    uint64_t p;
    CHECK(audio2_fixture(&p));
    for (unsigned i = 0; i < 2; ++i) {
        CHECK_EQ(H3("sceAudioOut2ContextPush", 0, p, 0), UINT32_C(0x80268001));
        CHECK_EQ(H3("sceAudioOut2ContextPush", 0, p, 1), UINT32_C(0x80268001));
    }
}

TEST(orbis_ps5_audio2_refuses_measured_speaker_arrays)
{
    const rl_orbis_hle *h = rl_orbis_hle_find(UINT64_C(0xfa4f758684eea00f));
    CHECK(h && h->profiles == RL_ORBIS_HLE_PS5 && h->library && !strcmp(h->library, "libSceAudioOut2"));
    uint64_t p;
    CHECK(audio2_fixture(&p));
    uint8_t guards[24], after[24];
    memset(guards, 0xcc, sizeof guards);
    CHECK(rl_orbis_write(p + 128, guards, sizeof guards));
    for (unsigned i = 0; i < 33; ++i) {
        CHECK_EQ(H3("sceAudioOut2SpeakerArrayCreate", p + 136, p, p + 64), UINT32_C(0x80268001));
        CHECK(rl_orbis_read(p + 128, after, sizeof after));
        CHECK(!memcmp(guards, after, sizeof guards));
    }
    CHECK_EQ(H3("sceAudioOut2SpeakerArrayCreate", 0, p, p + 64), UINT32_C(0x80268001));
}

#ifndef _WIN32
static int audio2_unknown_request(void *arg)
{
    unsigned which = *(unsigned *)arg;
    uint64_t p;
    if (!audio2_fixture(&p))
        return 89;
    if (which == 0 || which == 4 || which == 5)
        rl_st8(rl_orbis_mem(), p + (which == 0 ? 1023 : which == 4 ? 63 : 127), 1);
    if (which == 3 || which == 8)
        rl_orbis_audio_out_reset();
    if (which < 4)
        H3("sceAudioOut2ContextPush", which == 1, p, which == 2 ? 2 : 1);
    else
        H3("sceAudioOut2SpeakerArrayCreate", which == 6 ? UINT64_MAX : p + 128, p, which == 7 ? p : p + 64);
    return 90;
}

TEST(orbis_ps5_audio2_refuses_measured_shapes_only)
{
    for (unsigned i = 0; i < 9; ++i) {
        char out[4096];
        CHECK_EQ(in_child(audio2_unknown_request, &i, out, sizeof out), 70);
        CHECK(strstr(out, i < 4 ? "sceAudioOut2ContextPush" : "sceAudioOut2SpeakerArrayCreate"));
    }
}
#endif

TEST(orbis_ps5_audio2_context_measured_layout_and_handle)
{
    g_c = boot(NULL);
    CHECK(g_c);
    uint64_t p = scratch(), work = rl_orbis_kernel_alloc(0x80000);
    CHECK(p && work);
    CHECK_EQ(H0("sceAudioOut2Initialize"), 0);
    uint32_t words[18];
    memset(words, 0xcc, sizeof words);
    CHECK(rl_orbis_write(p, words, sizeof words));
    CHECK_EQ(H1("sceAudioOut2ContextResetParam", p + 4), 0);
    const uint32_t defaults[16] = {8, 0, 0, 1, 256};
    CHECK(rl_orbis_read(p, words, sizeof words));
    CHECK_EQ(words[0], 0xccccccccu);
    CHECK(!memcmp(words + 1, defaults, sizeof defaults));
    CHECK_EQ(words[17], 0xccccccccu);
    const uint32_t requested[6] = {4, 72, 0, 2, 256, 1};
    CHECK(rl_orbis_write(p + 4, requested, sizeof requested));
    CHECK_EQ(H2("sceAudioOut2ContextQueryMemory", p + 4, p + 80), 0);
    CHECK_EQ(rl_orbis_ld64(p + 80), 0x45698);
    CHECK(rl_orbis_write(p + 88, words, 8));
    CHECK_EQ(H6("sceAudioOut2ContextCreate", p + 4, work, 0x45698, p + 88, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(p + 88), 0);
    const uint32_t alternate[16] = {20, 512, 0, 1, 512, 1};
    CHECK(rl_orbis_write(p + 4, alternate, sizeof alternate));
    CHECK_EQ(H2("sceAudioOut2ContextQueryMemory", p + 4, p + 80), 0);
    CHECK_EQ(rl_orbis_ld64(p + 80), 0x78e9c);
}

TEST(orbis_ps5_pad_remote_writes_one_byte_only_for_a_live_handle)
{
    g_c = boot(NULL);
    CHECK(g_c);
    uint64_t p = scratch();
    CHECK(p);
    const uint8_t guard[3] = {0x88, 0xff, 0x99};
    CHECK(rl_orbis_write(p, guard, sizeof guard));
    CHECK_EQ(H0("scePadInit"), 0);
    CHECK_EQ(H2("scePadIsRemoteController", 1, p), UINT32_C(0x80920003));
    CHECK_EQ(rl_ld8(rl_orbis_mem(), p), 0x88);
    uint64_t handle = H6("scePadOpen", 1, 0, 0, 0, 0, 0);
    CHECK(handle && handle < INT32_MAX);
    CHECK_EQ(H2("scePadIsRemoteController", handle + 1, 0), UINT32_C(0x80920003));
    CHECK_EQ(H2("scePadIsRemoteController", handle, 0), UINT32_C(0x80920001));
    CHECK_EQ(H2("scePadIsRemoteController", handle | (UINT64_C(1) << 32), p + 1), 0);
    CHECK_EQ(rl_ld8(rl_orbis_mem(), p), 0x88);
    CHECK_EQ(rl_ld8(rl_orbis_mem(), p + 1), 0);
    CHECK_EQ(rl_ld8(rl_orbis_mem(), p + 2), 0x99);
    CHECK_EQ(H1("scePadClose", handle), 0);
    CHECK_EQ(H2("scePadIsRemoteController", handle, p), UINT32_C(0x80920003));
    CHECK_EQ(rl_ld8(rl_orbis_mem(), p), 0x88);
}

#ifndef _WIN32
static int pad_remote_unwritable(void *arg)
{
    (void)arg;
    g_c = boot(NULL);
    if (!g_c || H0("scePadInit"))
        return 86;
    uint64_t h = H6("scePadOpen", 1, 0, 0, 0, 0, 0);
    H2("scePadIsRemoteController", h, UINT64_MAX);
    return 87;
}

TEST(orbis_ps5_pad_remote_stops_for_an_inaccessible_nonnull_output)
{
    char out[4096];
    CHECK_EQ(in_child(pad_remote_unwritable, NULL, out, sizeof out), 70);
    CHECK(strstr(out, "scePadIsRemoteController") != NULL);
}

static int speaker_size_unknown(void *arg)
{
    (void)arg;
    g_c = boot(NULL);
    if (!g_c || H0("sceAudioOut2Initialize"))
        return 89;
    H3("sceAudioOut2GetSpeakerArrayMemorySize", 2, 256, 1);
    return 90;
}
#endif

TEST(orbis_ps5_speaker_array_sizes_match_only_six_probed_tuples)
{
#ifndef _WIN32
    char out[4096];
    CHECK_EQ(in_child(speaker_size_unknown, NULL, out, sizeof out), 70);
    CHECK(strstr(out, "sceAudioOut2GetSpeakerArrayMemorySize"));
#endif
    g_c = boot(NULL);
    CHECK(g_c);
    CHECK_EQ(H0("sceAudioOut2Initialize"), 0);
    const uint32_t rows[][4] = {
        {8, 0, 1, 0xae00}, {2, 0, 1, 0xad40}, {6, 0, 1, 0xada0},
        {8, 1, 1, 0xb380}, {8, 0, 0, 0x2e0}, {8, 0, 2, 0xae00},
    };
    for (size_t i = 0; i < sizeof rows / sizeof rows[0]; ++i)
        for (unsigned repeat = 0; repeat < 2; ++repeat)
            CHECK_EQ(H3("sceAudioOut2GetSpeakerArrayMemorySize", rows[i][0], rows[i][1], rows[i][2]), rows[i][3]);
}

TEST(orbis_audioout_writes_stereo_pcm_and_paces_each_port)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    g_pcm_output.b = &g_pcm_backend;
    g_pcm_frames = g_pcm_pauses = g_pcm_closes = 0;
    rl_audio_set_backend(&g_pcm_backend);
    uint64_t port = H6("sceAudioOutOpen", 255, 0, 0, 1024, 48000, 1);
    CHECK((int32_t)port > 0);
    uint64_t addr = scratch();
    int16_t wave[2048];
    for (int i = 0; i < 1024; i++) {
        wave[2 * i] = (int16_t)(10 * i);
        wave[2 * i + 1] = (int16_t)(-11 * i);
    }
    CHECK(rl_orbis_write(addr, wave, sizeof wave));
    uint64_t start = rl_clock_ns();
    CHECK_EQ(H2("sceAudioOutOutput", port, addr), 1024);
    int32_t volume[2] = { 16384, 0 };
    CHECK(rl_orbis_write(addr + sizeof wave, volume, sizeof volume));
    CHECK_EQ(H3("sceAudioOutSetVolume", port, 1, addr + sizeof wave), 0);
    CHECK_EQ(H2("sceAudioOutOutput", port, addr), 1024);
    CHECK(rl_clock_ns() - start >= UINT64_C(21000000));
    CHECK_EQ(g_pcm_frames, 2048);
    CHECK_EQ(g_pcm_pauses, 1);
    CHECK(!memcmp(g_pcm, wave, sizeof wave));
    for (uint32_t i = 0; i < 1024; i++) {
        CHECK_EQ(g_pcm[2048 + 2 * i], wave[2 * i] / 2);
        CHECK_EQ(g_pcm[2048 + 2 * i + 1], wave[2 * i + 1]);
    }
    CHECK_EQ((uint32_t)H2("sceAudioOutOutput", port, 1), UINT32_C(0x80260004));
    CHECK_EQ(g_pcm_frames, 2048);
    CHECK_EQ(H1("sceAudioOutClose", port), 0);
    CHECK_EQ(g_pcm_closes, 1);
    CHECK_EQ((uint32_t)H2("sceAudioOutOutput", port, addr), UINT32_C(0x80260003));
    rl_audio_set_backend(NULL);
}

static unsigned char g_pad_stream;
static int16_t g_pad_samples[128];
static uint32_t g_pad_frames;
static bool g_pad_available;

static rl_pad_out *speaker_open(uint32_t rate, const char *device, uint32_t *channels)
{
    (void)device;
    *channels = 2;
    return rate == 48000 && g_pad_available ? (rl_pad_out *)&g_pad_stream : NULL;
}

static void speaker_write(rl_pad_out *out, const int16_t *pcm, uint32_t frames)
{
    if (out != (rl_pad_out *)&g_pad_stream || frames > 64)
        return;
    memcpy(g_pad_samples, pcm, 2 * frames * sizeof *pcm);
    g_pad_frames = frames;
}

static const rl_pad_audio_backend g_speaker_backend = {
    .name = "synthetic controller speaker", .open = speaker_open, .write = speaker_write,
};

TEST(orbis_audioout_pad_speaker_routes_mono_without_tv_fallback)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    g_pcm_output.b = &g_pcm_backend;
    rl_audio_set_backend(&g_pcm_backend);
    uint64_t buf = scratch();
    int16_t pcm[64] = { 2048, -4096, INT16_MIN, INT16_MAX };
    CHECK(rl_orbis_write(buf, pcm, sizeof pcm));
    for (unsigned available = 0; available < 2; available++) {
        g_pad_available = available != 0;
        g_pad_frames = g_pcm_frames = 0;
        rl_pad_audio_reset();
        rl_pad_audio_set_backend(&g_speaker_backend);
        uint64_t port = H6("sceAudioOutOpen", 1, 4, 0, 64, 48000, 0);
        CHECK((int32_t)port > 0);
        uint64_t start = rl_clock_ns();
        CHECK_EQ(H2("sceAudioOutOutput", port, buf), 64);
        CHECK_EQ(H2("sceAudioOutOutput", port, buf), 64);
        CHECK_EQ(H2("sceAudioOutOutput", port, 0), 64);
        CHECK(rl_clock_ns() - start >= UINT64_C(2000000));
        CHECK_EQ(g_pcm_frames, 0);
        CHECK_EQ(g_pad_frames, g_pad_available ? 64 : 0);
        if (g_pad_available)
            for (size_t i = 0; i < sizeof pcm / sizeof pcm[0]; i++) {
                CHECK_EQ(g_pad_samples[i * 2], pcm[i]);
                CHECK_EQ(g_pad_samples[i * 2 + 1], pcm[i]);
            }
        CHECK_EQ(H1("sceAudioOutClose", port), 0);
    }
    rl_pad_audio_reset();
    rl_audio_set_backend(NULL);
}

typedef struct pcm_waiter {
    uint64_t port, address, result;
    bool entered;
    atomic_bool returned;
} pcm_waiter;

static void *pcm_wait_main(void *arg)
{
    pcm_waiter *w = arg;
    pthread_mutex_lock(&g_pcm_poll_lock);
    w->entered = true;
    pthread_cond_signal(&g_pcm_poll);
    pthread_mutex_unlock(&g_pcm_poll_lock);
    w->result = H2("sceAudioOutOutput", w->port, w->address);
    atomic_store(&w->returned, true);
    return NULL;
}

TEST(orbis_audioout_close_and_gain_do_not_wait_for_the_playback_deadline)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    g_pcm_output.b = &g_pcm_backend;
    g_pcm_frames = 0;
    rl_audio_set_backend(&g_pcm_backend);
    uint64_t port = H6("sceAudioOutOpen", 255, 0, 0, 4096, 48000, 1);
    CHECK((int32_t)port > 0);
    uint64_t addr = scratch(), gain = scratch();
    int32_t mute = 0;
    CHECK(rl_orbis_write(gain, &mute, sizeof mute));
    CHECK_EQ(H2("sceAudioOutOutput", port, addr), 4096);
    pcm_waiter w = { .port = port, .address = addr };
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, NULL, pcm_wait_main, &w), 0);
    pthread_mutex_lock(&g_pcm_poll_lock);
    while (!w.entered)
        pthread_cond_wait(&g_pcm_poll, &g_pcm_poll_lock);
    pthread_mutex_unlock(&g_pcm_poll_lock);
    rl_sleep_ns(UINT64_C(8000000));
    uint64_t volume = H3("sceAudioOutSetVolume", port, 1, gain);
    bool returned_on_gain = atomic_load(&w.returned);
    uint64_t closed = H1("sceAudioOutClose", port);
    bool returned_on_close = atomic_load(&w.returned);
    uint64_t reopened = H6("sceAudioOutOpen", 255, 0, 0, 4096, 48000, 1);
    CHECK_EQ(pthread_join(thread, NULL), 0);
    CHECK_EQ(volume, 0);
    CHECK(!returned_on_gain);
    CHECK_EQ(closed, 0);
    CHECK(!returned_on_close);
    CHECK_EQ(reopened, port);
    CHECK_EQ((uint32_t)w.result, UINT32_C(0x80260003));
    CHECK_EQ(H1("sceAudioOutClose", reopened), 0);
    rl_audio_set_backend(NULL);
}

static uint64_t stalled_port(void)
{
    g_pcm_output.b = &g_pcm_backend;
    g_pcm_frames = 0;
    g_pcm_backlog = 1024;
    rl_audio_set_backend(&g_pcm_backend);
    return H6("sceAudioOutOpen", 255, 0, 0, 1024, 48000, 1);
}

static void pcm_wait_until_polled(void)
{
    pthread_mutex_lock(&g_pcm_poll_lock);
    while (!g_pcm_observed)
        pthread_cond_wait(&g_pcm_poll, &g_pcm_poll_lock);
    pthread_mutex_unlock(&g_pcm_poll_lock);
}

TEST(orbis_ps4_audioout_null_scalar_and_batch_stamp_after_priming)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    rl_audio_set_backend(rl_audio_null_backend());
    uint64_t port = H6("sceAudioOutOpen", 255, 0, 0, 512, 48000, 1);
    CHECK((int32_t)port > 0);
    uint64_t area = scratch();
    const uint64_t descriptor[] = {port, 0};
    CHECK(rl_orbis_write(area, descriptor, sizeof descriptor));
    for (unsigned i = 0; i < 4; ++i) {
        if (i & 1)
            CHECK_EQ(H2("sceAudioOutOutput", port, area + 64), 512);
        rl_sleep_ns(1000000);
        uint64_t before = H0("sceKernelGetProcessTime");
        uint64_t rc = i < 2 ? H2("sceAudioOutOutput", port, 0) : H2("sceAudioOutOutputs", area, 1);
        CHECK_EQ(rc, 512);
        uint64_t after = H0("sceKernelGetProcessTime");
        CHECK_EQ(H2("sceAudioOutGetLastOutputTime", port, area + 32), 0);
        uint64_t stamp = rl_orbis_ld64(area + 32);
        CHECK(i ? stamp >= before && stamp <= after : stamp == 0);
    }
    CHECK_EQ(H1("sceAudioOutClose", port), 0);
    rl_audio_set_backend(NULL);
}

TEST(orbis_audioout_null_buffer_drains_only_previously_queued_frames)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    rl_audio_set_backend(rl_audio_null_backend());
    uint64_t port = H6("sceAudioOutOpen", 255, 0, 0, 4096, 48000, 1);
    CHECK((int32_t)port > 0);
    CHECK_EQ(H2("sceAudioOutOutput", port, 0), 4096);
    uint64_t addr = scratch();
    uint64_t before = rl_clock_ns();
    CHECK_EQ(H2("sceAudioOutOutput", port, addr), 4096);
    CHECK_EQ(H2("sceAudioOutOutput", port, 0), 4096);
    CHECK(rl_clock_ns() - before >= UINT64_C(84000000));
    CHECK_EQ(H2("sceAudioOutOutput", port, 0), 4096);
    CHECK_EQ(H1("sceAudioOutClose", port), 0);
    rl_audio_set_backend(NULL);
}

TEST(orbis_audioout_stalled_queue_times_out_after_the_menu_resumes)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t port = stalled_port();
    CHECK((int32_t)port > 0);
    CHECK_EQ(H2("sceAudioOutOutput", port, scratch()), 1024);
    g_pcm_observed = false;
    rl_menu_open(RL_MENU_PAUSE, false);
    uint64_t frozen = rl_menu_game_clock_ns();
    pcm_waiter w = { .port = port };
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, NULL, pcm_wait_main, &w), 0);
    pcm_wait_until_polled();
    rl_sleep_ns(UINT64_C(350000000));
    bool returned = atomic_load(&w.returned);
    CHECK_EQ(rl_menu_game_clock_ns(), frozen);
    rl_menu_close();
    CHECK_EQ(pthread_join(thread, NULL), 0);
    CHECK(!returned);
    CHECK_EQ(w.result, 1024);
    CHECK_EQ(g_pcm_frames, 1024);
    CHECK_EQ(H1("sceAudioOutClose", port), 0);
    rl_audio_set_backend(NULL);
}

TEST(orbis_audioout_close_wakes_a_draining_thread_and_leaves_gain_accessible)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t port = stalled_port();
    CHECK((int32_t)port > 0);
    CHECK_EQ(H2("sceAudioOutOutput", port, scratch()), 1024);
    g_pcm_observed = false;
    rl_menu_open(RL_MENU_PAUSE, false);
    pcm_waiter w = { .port = port };
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, NULL, pcm_wait_main, &w), 0);
    pcm_wait_until_polled();
    uint64_t gain = scratch();
    int32_t mute = 0;
    CHECK(rl_orbis_write(gain, &mute, sizeof mute));
    CHECK_EQ(H3("sceAudioOutSetVolume", port, 1, gain), 0);
    CHECK(!atomic_load(&w.returned));
    CHECK_EQ(H1("sceAudioOutClose", port), 0);
    uint64_t reopened = H6("sceAudioOutOpen", 255, 0, 0, 1024, 48000, 1);
    CHECK_EQ(reopened, port);
    CHECK_EQ(pthread_join(thread, NULL), 0);
    CHECK_EQ((uint32_t)w.result, UINT32_C(0x80260003));
    rl_menu_close();
    CHECK_EQ(H1("sceAudioOutClose", reopened), 0);
    rl_audio_set_backend(NULL);
}

TEST(orbis_posix_pthread_schedparam_reads_and_updates_guest_state)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t self = H0("pthread_self"), policy = scratch(), param = policy + 8;
    CHECK(self && policy);
    CHECK_EQ(H3("pthread_getschedparam", self, policy, param), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), policy), 1);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), param), 700);
    CHECK_EQ(H2("scePthreadSetaffinity", self, 2), 0);
    const uint32_t priorities[] = { 256, 767, 499 };
    for (uint32_t p = 1; p <= 3; p++) {
        uint32_t priority = priorities[p - 1];
        CHECK(rl_orbis_write(param, &priority, sizeof priority));
        CHECK_EQ(H3("pthread_setschedparam", self, UINT64_C(0xfeedface00000000) | p, param), 0);
        const uint64_t sentinel = UINT64_C(0xa5a5a5a5ffffffff);
        CHECK(rl_orbis_write(policy, &sentinel, sizeof sentinel));
        CHECK(rl_orbis_write(param, &sentinel, sizeof sentinel));
        CHECK_EQ(H3("pthread_getschedparam", self, policy, param), 0);
        CHECK_EQ(rl_orbis_ld64(policy), UINT64_C(0xa5a5a5a500000000) | p);
        CHECK_EQ(rl_orbis_ld64(param), UINT64_C(0xa5a5a5a500000000) | priority);
        CHECK_EQ(H2("scePthreadGetprio", self, param), 0);
        CHECK_EQ(rl_ld32(rl_orbis_mem(), param), priority);
    }
    CHECK_EQ(H2("scePthreadGetaffinity", self, param), 0);
    CHECK_EQ(rl_orbis_ld64(param), 2);
}

TEST(orbis_posix_pthread_schedparam_rejects_bad_arguments_without_changes)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t self = H0("pthread_self"), policy = scratch(), param = policy + 8;
    CHECK(self && policy);
    uint64_t errno_addr = H0("__error");
    CHECK(errno_addr);
    const uint32_t sentinel = 0xabcdef12, priority = 500;
    CHECK(rl_orbis_write(errno_addr, &sentinel, sizeof sentinel));
    CHECK(rl_orbis_write(policy, &sentinel, sizeof sentinel));
    CHECK(rl_orbis_write(param, &priority, sizeof priority));
    CHECK_EQ(H3("pthread_getschedparam", UINT64_MAX, policy, param), 3);
    CHECK_EQ(H3("pthread_setschedparam", UINT64_MAX, 3, param), 3);
    CHECK_EQ(H3("pthread_getschedparam", self, 0, param), 22);
    CHECK_EQ(H3("pthread_getschedparam", self, policy, 0), 22);
    CHECK_EQ(H3("pthread_setschedparam", self, 3, 0), 22);
    CHECK_EQ(H3("pthread_getschedparam", self, UINT64_MAX, param), 14);
    CHECK_EQ(H3("pthread_getschedparam", self, policy, CODE), 14);
    CHECK_EQ(H3("pthread_setschedparam", self, 3, UINT64_MAX), 14);
    CHECK_EQ(H3("pthread_setschedparam", self, 0, param), 22);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), policy), sentinel);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), param), priority);
    const int32_t invalid_priorities[] = { -1, 255, 768 };
    for (size_t i = 0; i < sizeof invalid_priorities / sizeof invalid_priorities[0]; i++) {
        CHECK(rl_orbis_write(param, &invalid_priorities[i], sizeof invalid_priorities[i]));
        CHECK_EQ(H3("pthread_setschedparam", self, 3, param), 22);
    }
    CHECK_EQ(H3("pthread_getschedparam", self, policy, param), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), policy), 1);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), param), 700);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), errno_addr), sentinel);
}

TEST(orbis_sce_pthread_attributes_report_configured_stack_size)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t attr = scratch(), out = attr + 16;
    CHECK_EQ(H1("scePthreadAttrInit", attr), 0);
    CHECK_EQ(H2("scePthreadAttrSetstacksize", attr, 0x18000), 0);
    CHECK_EQ(H2("scePthreadAttrGetstacksize", attr, out), 0);
    CHECK_EQ(rl_orbis_ld64(out), 0x18000);
    CHECK_EQ(H2("scePthreadAttrGetstacksize", attr, UINT64_MAX), 0x8002000eu);
    CHECK_EQ(H1("scePthreadAttrDestroy", attr), 0);
    CHECK_EQ(H2("scePthreadAttrGetstacksize", attr, out), 0x80020016u);
}

TEST(orbis_sce_pthread_attributes_start_detached_threads)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t attr = scratch(), thread = attr + 8, out = attr + 16, snapshot = attr + 24;
    CHECK_EQ(H1("scePthreadAttrInit", attr), 0);
    CHECK_EQ(H1("scePthreadAttrInit", snapshot), 0);
    CHECK_EQ(H2("scePthreadAttrSetdetachstate", attr, 1), 0);
    CHECK_EQ(H2("scePthreadAttrSetdetachstate", attr, 2), 0x80020016u);
    CHECK_EQ(H2("scePthreadAttrGetdetachstate", attr, out), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), out), 1);
    CHECK_EQ(H6("scePthreadCreate", thread, attr, CODE + 0x380, 42, 0, 0), 0);
    uint64_t detached = rl_orbis_ld64(thread);
    CHECK_EQ(H2("scePthreadAttrGet", detached, snapshot), 0);
    CHECK_EQ(H2("scePthreadAttrGetdetachstate", snapshot, out), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), out), 1);
    CHECK_EQ(H2("scePthreadJoin", detached, out), 0x80020016u);
    CHECK_EQ(H2("scePthreadAttrSetdetachstate", attr, 0), 0);
    CHECK_EQ(H6("scePthreadCreate", thread, attr, CODE + 0x380, 42, 0, 0), 0);
    CHECK_EQ(H2("scePthreadJoin", rl_orbis_ld64(thread), out), 0);
    CHECK_EQ(rl_orbis_ld64(out), 142);
    CHECK_EQ(H1("scePthreadAttrDestroy", snapshot), 0);
    CHECK_EQ(H1("scePthreadAttrDestroy", attr), 0);
}

TEST(orbis_sce_pthread_attributes_share_handle_identity)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t self = H0("scePthreadSelf"), out = scratch();
    CHECK_EQ(H6("scePthreadCreate", out, 0, CODE + 0x380, 42, 0, 0), 0);
    uint64_t worker = rl_orbis_ld64(out);
    CHECK_EQ(H2("scePthreadEqual", self, self) != 0, true);
    CHECK_EQ(H2("scePthreadEqual", self, worker), 0);
    CHECK_EQ(H2("pthread_equal", worker, worker), H2("scePthreadEqual", worker, worker));
    CHECK_EQ(H2("scePthreadJoin", worker, out + 8), 0);
}

TEST(orbis_sce_pthread_attr_get_snapshots_live_thread)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t attr = scratch(), out = attr + 16;
    uint64_t self = H0("scePthreadSelf");
    CHECK_EQ(H1("scePthreadAttrInit", attr), 0);
    CHECK_EQ(H2("scePthreadSetprio", self, 611), 0);
    CHECK_EQ(H2("scePthreadSetaffinity", self, 2), 0);
    CHECK_EQ(H2("scePthreadAttrGet", self, attr), 0);
    CHECK_EQ(H2("scePthreadAttrGetstackaddr", attr, out), 0);
    uint64_t base = rl_orbis_ld64(out), top = g_c->r[RL_X64_RSP];
    CHECK(base && base < top && base % RL_ORBIS_PAGE == 0);
    CHECK(rl_orbis_mapped(base, top - base));
    CHECK(!rl_orbis_mapped(base - RL_ORBIS_PAGE, RL_ORBIS_PAGE) ||
          rl_vm_query(rl_orbis_vm(), base - RL_ORBIS_PAGE).perm == RL_VM_NONE);
    CHECK_EQ(H2("scePthreadAttrGetdetachstate", attr, out), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), out), 0);
    CHECK_EQ(H2("scePthreadAttrGetaffinity", attr, out), 0);
    CHECK_EQ(rl_orbis_ld64(out), 2);
    CHECK_EQ(H2("scePthreadSetprio", self, 700), 0);
    CHECK_EQ(H2("scePthreadAttrGetschedparam", attr, out), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), out), 611);
    CHECK_EQ((uint32_t)H2("scePthreadAttrGet", UINT64_MAX, attr), 0x80020003u);
    CHECK_EQ(H1("scePthreadAttrDestroy", attr), 0);
    CHECK_EQ((uint32_t)H2("scePthreadAttrGet", self, attr), 0x80020016u);
}

TEST(orbis_sce_pthread_explicit_and_inherited_policy_reaches_the_worker)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t a = scratch(), thread = a + 8, result = a + 16, worker = a + 24, scalar = a + 40;
    uint64_t self = H0("scePthreadSelf");
    CHECK_EQ(H2("scePthreadSetprio", self, 612), 0);
    CHECK_EQ(H2("scePthreadSetaffinity", self, 9), 0);
    CHECK_EQ((uint32_t)H2("scePthreadSetprio", self, 255), 0x80020016u);
    CHECK_EQ((uint32_t)H2("scePthreadSetaffinity", self, 0), 0x80020016u);
    CHECK_EQ(H1("scePthreadAttrInit", a), 0);
    CHECK_EQ(H2("scePthreadAttrSetinheritsched", a, 0), 0);
    CHECK_EQ(H2("scePthreadAttrSetschedpolicy", a, 3), 0);
    CHECK_EQ((uint32_t)H2("scePthreadAttrSetschedpolicy", a, 99), 0x80020016u);
    CHECK_EQ(H2("scePthreadAttrGetschedpolicy", a, scalar), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), scalar), 3);
    CHECK_EQ(H2("scePthreadAttrGetinheritsched", a, scalar), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), scalar), 0);
    uint32_t explicit_prio = 487;
    CHECK(rl_orbis_write(scalar, &explicit_prio, sizeof explicit_prio));
    CHECK_EQ(H2("scePthreadAttrSetschedparam", a, scalar), 0);
    CHECK_EQ(H2("scePthreadAttrSetaffinity", a, 5), 0);
    CHECK_EQ(H2("scePthreadAttrGetaffinity", a, scalar), 0);
    CHECK_EQ(rl_orbis_ld64(scalar), 5);
    CHECK_EQ(H6("scePthreadCreate", thread, a, CODE + 0x3c0, worker, 0, 0), 0);
    CHECK_EQ(H2("scePthreadJoin", rl_orbis_ld64(thread), result), 0);
    CHECK_EQ(rl_orbis_ld64(result), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), worker), explicit_prio);
    CHECK_EQ(rl_orbis_ld64(worker + 8), 5);
    CHECK_EQ(H2("scePthreadAttrSetinheritsched", a, 4), 0);
    CHECK_EQ(H6("scePthreadCreate", thread, a, CODE + 0x3c0, worker, 0, 0), 0);
    CHECK_EQ(H2("scePthreadJoin", rl_orbis_ld64(thread), result), 0);
    CHECK_EQ(rl_orbis_ld64(result), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), worker), 612);
    CHECK_EQ(rl_orbis_ld64(worker + 8), 5);
    CHECK_EQ(H6("scePthreadCreate", thread, 0, CODE + 0x3c0, worker, 0, 0), 0);
    CHECK_EQ(H2("scePthreadJoin", rl_orbis_ld64(thread), result), 0);
    CHECK_EQ(rl_orbis_ld64(result), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), worker), 612);
    CHECK_EQ(rl_orbis_ld64(worker + 8), 9);
    CHECK_EQ(H1("scePthreadAttrDestroy", a), 0);
}

static uint64_t g_test_time = UINT64_C(70123456789);
static uint64_t test_orbis_time(void) { return g_test_time; }

static int raw_clock_trap(uint64_t nr, uint64_t a, uint64_t b)
{
    g_c->r[RL_X64_RAX] = nr;
    g_c->r[RL_X64_RDI] = a;
    g_c->r[RL_X64_RSI] = b;
    g_c->cf = 1;
    return rl_x64_trap(g_c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL);
}

static void raw_clock_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t out = DATA + 8, guard = UINT64_C(0xb1c2d3e4f5071829);
    const uint64_t initial[4] = { guard, guard, guard, guard };
    CHECK(rl_orbis_write(DATA, initial, sizeof initial));
    CHECK_EQ(raw_clock_trap(232, UINT64_C(1) << 32 | 13, out), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 0);
    CHECK(rl_orbis_ld64(out) > 0 && rl_orbis_ld64(out) != guard);
    CHECK_EQ(rl_orbis_ld64(out + 8), 0);
    CHECK_EQ(rl_orbis_ld64(DATA), guard);
    CHECK_EQ(rl_orbis_ld64(out + 16), guard);
    CHECK_EQ(raw_clock_trap(232, 0, 0), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EFAULT);
    CHECK_EQ(raw_clock_trap(232, 0, CODE), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EFAULT);
    CHECK_EQ(raw_clock_trap(232, 0, DATA + 0x4000 - 8), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EFAULT);
}

static void raw_clock_getres_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t out = DATA + 8, guard = UINT64_C(0xb1c2d3e4f5071829);
    const uint64_t initial[4] = { guard, guard, guard, guard };
    CHECK(rl_orbis_write(DATA, initial, sizeof initial));
    CHECK_EQ(raw_clock_trap(234, 13, out), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 0);
    CHECK_EQ(rl_orbis_ld64(out), 1);
    CHECK_EQ(rl_orbis_ld64(out + 8), 0);
    CHECK_EQ(rl_orbis_ld64(DATA), guard);
    CHECK_EQ(rl_orbis_ld64(out + 16), guard);
    CHECK_EQ(raw_clock_trap(234, 13, 0), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 0);
    CHECK_EQ(raw_clock_trap(234, 13, CODE), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EFAULT);
    CHECK_EQ(raw_clock_trap(234, 15, out), RL_OK);
    CHECK_EQ(g_c->cf, ps5);
    CHECK_EQ(g_c->r[RL_X64_RAX], ps5 ? RL_ORBIS_EINVAL : 0);
    if (ps5) {
        CHECK_EQ(rl_orbis_ld64(out), 1);
        CHECK_EQ(rl_orbis_ld64(out + 8), 0);
        CHECK_EQ(raw_clock_trap(234, 21, out), RL_OK);
        CHECK_EQ(g_c->cf, 0);
        CHECK_EQ(rl_orbis_ld64(out), 0);
        CHECK_EQ(rl_orbis_ld64(out + 8), 1000);
    }
}

static void raw_nanosleep_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t req = DATA + 8, rem = DATA + 32, guard = UINT64_C(0xb1c2d3e4f5071829);
    const uint64_t initial[] = { guard, 0, 0, guard, guard, guard, guard };
    CHECK(rl_orbis_write(DATA, initial, sizeof initial));
    CHECK_EQ(raw_clock_trap(240, req, rem), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 0);
    uint64_t after[sizeof initial / sizeof initial[0]];
    CHECK(rl_orbis_read(DATA, after, sizeof after));
    CHECK(!memcmp(initial, after, sizeof after));
    CHECK_EQ(raw_clock_trap(240, req, 0), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(raw_clock_trap(240, 0, rem), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EFAULT);
    CHECK_EQ(raw_clock_trap(240, UINT64_MAX, rem), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EFAULT);
    CHECK_EQ(raw_clock_trap(240, req, CODE), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EFAULT);
    const int64_t invalid = 1000000000;
    CHECK(rl_orbis_write(req + 8, &invalid, sizeof invalid));
    CHECK_EQ(raw_clock_trap(240, req, rem), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EINVAL);
    CHECK_EQ(rl_orbis_ld64(rem), guard);
    CHECK_EQ(rl_orbis_ld64(rem + 8), guard);
    const uint64_t edge = DATA + 0x4000 - 16;
    const int64_t delay[] = { 0, 2000000 };
    CHECK(rl_orbis_write(edge, delay, sizeof delay));
    const uint64_t start = rl_clock_ns();
    CHECK_EQ(raw_clock_trap(240, edge, rem), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 0);
    CHECK(rl_clock_ns() - start >= (uint64_t)delay[1]);
    CHECK_EQ(rl_orbis_ld64(rem), guard);
    CHECK_EQ(rl_orbis_ld64(rem + 8), guard);
    CHECK_EQ(raw_clock_trap(240, edge + 8, rem), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EFAULT);
}

TEST(orbis_ps5_raw_clock_gettime) { raw_clock_contract(true); }
TEST(orbis_ps4_raw_clock_gettime) { raw_clock_contract(false); }
TEST(orbis_ps5_raw_clock_getres) { raw_clock_getres_contract(true); }
TEST(orbis_ps4_raw_clock_getres) { raw_clock_getres_contract(false); }
TEST(orbis_ps5_raw_clock_nanosleep) { raw_nanosleep_contract(true); }
TEST(orbis_ps4_raw_clock_nanosleep) { raw_nanosleep_contract(false); }

static void raw_nanosleep_guest_signal(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t s = scratch(), req = s + 64, rem = s + 96, worker = s + 128;
    const uint64_t guard = UINT64_C(0x5a4b3c2d1e0f0718);
    const uint64_t act[4] = { CODE + 0x300, 2, 0, 0 };
    const uint64_t delay[2] = { 0, 250000000 };
    const uint64_t guarded[4] = { guard, guard, guard, guard };
    CHECK(rl_orbis_write(s, act, sizeof act));
    CHECK_EQ(H3("sigaction", 30, s, 0), 0);
    CHECK(rl_orbis_write(req, delay, sizeof delay));
    CHECK(rl_orbis_write(rem - 8, guarded, sizeof guarded));
    g_handler_hits = 0;
    atomic_store(&g_signal_wait_entering, false);
    CHECK_EQ(H6("scePthreadCreate", worker, 0, CODE + 0x3f8, 30, 0, 0), 0);
    atomic_store(&g_signal_wait_entering, true);
    const int rc = raw_clock_trap(240, req, rem);
    const uint64_t carry = g_c->cf, result = g_c->r[RL_X64_RAX];
    CHECK_EQ(H2("scePthreadJoin", rl_orbis_ld64(worker), worker + 8), 0);
    CHECK_EQ(rc, RL_OK);
    CHECK_EQ(carry, 1);
    CHECK_EQ(result, RL_ORBIS_EINTR);
    CHECK_EQ(rl_orbis_ld64(worker + 8), 0);
    CHECK_EQ(g_handler_hits, 1);
    CHECK_EQ(g_handler_sig, 30);
    CHECK_EQ(rl_orbis_ld64(rem - 8), guard);
    CHECK_EQ(rl_orbis_ld64(rem + 16), guard);
    CHECK_EQ(rl_orbis_ld64(rem), 0);
    CHECK(rl_orbis_ld64(rem + 8) > 0 && rl_orbis_ld64(rem + 8) < delay[1] - 1000000);
}

TEST(orbis_ps5_raw_nanosleep_guest_signal) { raw_nanosleep_guest_signal(true); }
TEST(orbis_ps4_raw_nanosleep_guest_signal) { raw_nanosleep_guest_signal(false); }

static void raw_wait_long_nanosleep(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t s = scratch(), req = s + 64, rem = s + 96;
    const uint64_t act[4] = { CODE + 0x300, 2, 0, 0 };
    const int64_t delay[2] = { INT64_MAX, 500000000 };
    const uint64_t sentinel = UINT64_C(0x3141592653589793);
    CHECK(rl_orbis_write(s, act, sizeof act));
    CHECK_EQ(H3("sigaction", 30, s, 0), 0);
    CHECK(rl_orbis_write(req, delay, sizeof delay));
    CHECK(rl_orbis_write(rem + 16, &sentinel, sizeof sentinel));
    g_handler_hits = 0;
    CHECK_EQ(rl_orbis_signal_post(rl_orbis_self(), 30, true), 0);
    CHECK_EQ(raw_clock_trap(240, req, rem), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EINTR);
    CHECK_EQ(g_handler_hits, 1);
    CHECK_EQ(rl_orbis_ld64(rem), INT64_MAX);
    CHECK(rl_orbis_ld64(rem + 8) > 0 && rl_orbis_ld64(rem + 8) <= (uint64_t)delay[1]);
    CHECK_EQ(rl_orbis_ld64(rem + 16), sentinel);
}

TEST(orbis_ps4_raw_wait_long_nanosleep) { raw_wait_long_nanosleep(false); }
TEST(orbis_ps5_raw_wait_long_nanosleep) { raw_wait_long_nanosleep(true); }

TEST(orbis_sce_elapsed_clocks_share_the_paused_guest_clock)
{
    rl_set_guest_clock(test_orbis_time);
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t out = scratch();
    uint64_t tsc = H0("sceKernelReadTsc");
    uint64_t counter = H0("sceKernelGetProcessTimeCounter");
    uint64_t first_us = H0("sceKernelGetProcessTime");
    uint64_t first = H2("sceKernelClockGettime", 4, out);
    uint64_t before = rl_orbis_ld64(out) * UINT64_C(1000000000) + rl_orbis_ld64(out + 8);
    uint64_t slept = H1("sceKernelUsleep", 2000);
    uint64_t still_tsc = H0("sceKernelReadTsc");
    uint64_t still_counter = H0("sceKernelGetProcessTimeCounter");
    uint64_t still_us = H0("sceKernelGetProcessTime");
    uint64_t second = H2("sceKernelClockGettime", 4, out);
    uint64_t after = rl_orbis_ld64(out) * UINT64_C(1000000000) + rl_orbis_ld64(out + 8);
    g_test_time += UINT64_C(3000000);
    uint64_t resumed_tsc = H0("sceKernelReadTsc");
    uint64_t resumed_counter = H0("sceKernelGetProcessTimeCounter");
    uint64_t resumed_us = H0("sceKernelGetProcessTime");
    g_test_time -= UINT64_C(3000000);
    rl_set_guest_clock(NULL);
    CHECK_EQ(slept, 0);
    CHECK_EQ(first, 0);
    CHECK_EQ(second, 0);
    CHECK_EQ(still_tsc, tsc);
    CHECK_EQ(still_counter, counter);
    CHECK_EQ(first_us, 0);
    CHECK_EQ(still_us, first_us);
    CHECK_EQ(resumed_us, 3000);
    CHECK_EQ(after, before);
    CHECK_EQ(tsc, before);
    CHECK_EQ(counter, 0);
    CHECK_EQ(resumed_tsc - tsc, UINT64_C(3000000));
    CHECK_EQ(resumed_counter - counter, UINT64_C(3000000));
}

TEST(orbis_sce_clocks_report_portable_guest_units)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t tm = scratch();
    int64_t words[2];
    rl_set_guest_clock(test_orbis_time);
    CHECK_EQ(H2("sceKernelClockGettime", 4, tm), 0);
    rl_set_guest_clock(NULL);
    CHECK(rl_orbis_read(tm, words, sizeof words));
    CHECK_EQ(words[0], 70);
    CHECK_EQ(words[1], 123456789);
    CHECK_EQ((uint32_t)H2("sceKernelClockGettime", 4, 0), 0x8002000eu);
    int64_t lo = (int64_t)time(NULL);
    CHECK_EQ(H1("sceKernelGettimeofday", tm), 0);
    int64_t hi = (int64_t)time(NULL);
    CHECK(rl_orbis_read(tm, words, sizeof words));
    CHECK(words[0] >= lo && words[0] <= hi);
    CHECK(words[1] >= 0 && words[1] < 1000000);
    uint64_t hz = H0("sceKernelGetProcessTimeCounterFrequency");
    CHECK_EQ(hz, UINT64_C(1000000000));
    CHECK_EQ(H0("sceKernelGetTscFrequency"), hz);
    uint64_t cpu = H0("sceKernelGetProcessTime");
    CHECK(cpu != UINT64_C(0xdeadbeef));
    uint64_t tsc = H0("sceKernelReadTsc");
    uint64_t counter = H0("sceKernelGetProcessTimeCounter");
    CHECK(counter <= tsc);
    CHECK_EQ(H1("sceKernelUsleep", 2000), 0);
    CHECK(H0("sceKernelGetProcessTime") >= cpu);
    CHECK(H0("sceKernelReadTsc") - tsc >= 1000000);
    CHECK(H0("sceKernelGetProcessTimeCounter") - counter >= 1000000);
    const int64_t req[2] = { 0, 1000000000 };
    CHECK(rl_orbis_write(tm, req, sizeof req));
    CHECK_EQ((uint32_t)H2("sceKernelNanosleep", tm, 0), 0x80020016u);
    const int64_t zero[2] = { 0, 0 };
    CHECK(rl_orbis_write(tm, zero, sizeof zero));
    CHECK_EQ(H2("sceKernelNanosleep", tm, tm + 16), 0);
    CHECK_EQ(rl_orbis_ld64(tm + 16), 0);
    CHECK_EQ(rl_orbis_ld64(tm + 24), 0);
}

TEST(orbis_posix_clock_exports_use_guest_units_and_thread_errno)
{
    rl_orbis_set_bits(36);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t tm = scratch(), errno_addr = H0("__error");
    CHECK(errno_addr != 0);
    rl_set_guest_clock(test_orbis_time);
    rl_orbis_time_reset();
    CHECK_EQ(H2("clock_gettime", 15, tm), 0);
    CHECK_EQ(rl_orbis_ld64(tm), 0);
    CHECK_EQ(rl_orbis_ld64(tm + 8), 0);
    CHECK_EQ(H2("sceKernelClockGetres", 15, tm), (uint32_t)0x80020016u);
    CHECK_EQ((uint32_t)H2("clock_getres", 15, tm), UINT32_MAX);
    CHECK_EQ(H2("clock_gettime", 13, tm), 0);
    int64_t second[2];
    CHECK(rl_orbis_read(tm, second, sizeof second));
    CHECK(second[0] > 0);
    CHECK_EQ(second[1], 0);
    CHECK_EQ(H2("sceKernelClockGettime", 13, tm), 0);
    CHECK_EQ(rl_orbis_ld64(tm + 8), 0);
    const uint32_t clocks[] = { 0, 1, 2, 4, 5, 7, 8, 9, 10, 11, 12, 13, 14, 21 };
    for (size_t i = 0; i < sizeof clocks / sizeof clocks[0]; i++) {
        uint32_t id = clocks[i];
        CHECK_EQ(H2("sceKernelClockGettime", id, tm), 0);
        CHECK(rl_orbis_ld64(tm + 8) < 1000000000);
        CHECK_EQ(H2("clock_getres", id, tm), 0);
        CHECK_EQ(H2("sceKernelClockGetres", id, tm + 16), 0);
        CHECK_EQ(rl_orbis_ld64(tm), rl_orbis_ld64(tm + 16));
        CHECK_EQ(rl_orbis_ld64(tm + 8), rl_orbis_ld64(tm + 24));
        CHECK(rl_orbis_ld64(tm) || rl_orbis_ld64(tm + 8));
        CHECK_EQ(H2("clock_getres", id, 0), 0);
    }
    CHECK_EQ(H2("clock_getres", 21, tm), 0);
    CHECK_EQ(rl_orbis_ld64(tm), 0);
    CHECK_EQ(rl_orbis_ld64(tm + 8), 1000);
    CHECK_EQ(H2("clock_getres", 13, tm), 0);
    CHECK_EQ(rl_orbis_ld64(tm), 1);
    CHECK_EQ(rl_orbis_ld64(tm + 8), 0);
    CHECK_EQ(H2("clock_gettime", 12, tm), 0);
    CHECK_EQ(rl_orbis_ld64(tm), 70);
    CHECK_EQ(rl_orbis_ld64(tm + 8), 123456789);
    uint64_t rc = H2("clock_gettime", 4, tm);
    rl_set_guest_clock(NULL);
    CHECK_EQ(rc, 0);
    CHECK_EQ(rl_orbis_ld64(tm), 70);
    CHECK_EQ(rl_orbis_ld64(tm + 8), 123456789);
    CHECK_EQ((uint32_t)H2("clock_gettime", 4, 0), UINT32_MAX);
    int32_t guest_errno;
    CHECK(rl_orbis_read(errno_addr, &guest_errno, sizeof guest_errno));
    CHECK_EQ(guest_errno, 14);
    int64_t lo = (int64_t)time(NULL);
    CHECK_EQ(H2("gettimeofday", tm, 0), 0);
    int64_t hi = (int64_t)time(NULL), secs = (int64_t)rl_orbis_ld64(tm);
    CHECK(secs >= lo && secs <= hi);
    CHECK(rl_orbis_ld64(tm + 8) < 1000000);
    CHECK_EQ(H2("gettimeofday", 0, 0), 0);
    CHECK_EQ((uint32_t)H2("gettimeofday", UINT64_MAX, 0), UINT32_MAX);
    CHECK(rl_orbis_read(errno_addr, &guest_errno, sizeof guest_errno));
    CHECK_EQ(guest_errno, 14);
}

TEST(orbis_memory_allocates_page_aligned_zeroed_blocks_and_frees_them)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t a = rl_orbis_alloc(1, RL_ORBIS_PAGE, rl_orbis_mmap_lo(), rl_orbis_mmap_hi(), RL_ORBIS_TAG_MMAP, 3);
    CHECK(a >= rl_orbis_mmap_lo());
    CHECK_EQ(a % RL_ORBIS_PAGE, 0);
    uint64_t b = rl_orbis_alloc(RL_ORBIS_PAGE + 1, RL_ORBIS_PAGE, rl_orbis_mmap_lo(), rl_orbis_mmap_hi(), RL_ORBIS_TAG_MMAP, 3);
    CHECK_EQ(b, a + RL_ORBIS_PAGE);
    uint64_t c = rl_orbis_alloc(RL_ORBIS_PAGE, RL_ORBIS_PAGE, rl_orbis_mmap_lo(), rl_orbis_mmap_hi(), RL_ORBIS_TAG_MMAP, 3);
    CHECK_EQ(c, b + 2 * RL_ORBIS_PAGE);
    uint64_t v = 0x1122334455667788ull, r = 1;
    CHECK(rl_orbis_write(b, &v, 8));
    CHECK(rl_orbis_read(b, &r, 8));
    CHECK_EQ(r, v);
    rl_orbis_release(b, 2 * RL_ORBIS_PAGE);
    CHECK(!rl_orbis_mapped(b, 8));
    uint64_t d = rl_orbis_alloc(RL_ORBIS_PAGE, RL_ORBIS_PAGE, rl_orbis_mmap_lo(), rl_orbis_mmap_hi(), RL_ORBIS_TAG_MMAP, 3);
    CHECK_EQ(d, b);
    CHECK(rl_orbis_read(d, &r, 8));
    CHECK_EQ(r, 0);
}

TEST(orbis_sce_munmap_unmaps_and_returns_sce_error_without_setting_errno)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t addr = H6("mmap", 0, 100, 3, RL_ORBIS_MAP_PRIVATE | RL_ORBIS_MAP_ANON, (uint64_t)-1, 0);
    CHECK(addr != (uint64_t)-1);
    CHECK(rl_orbis_mapped(addr, 100));
    CHECK_EQ(H2("munmap", addr, 0), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EINVAL);
    (void)H3("open", 0, 0, 0);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EFAULT);
    CHECK_EQ((uint32_t)H2("sceKernelMunmap", addr + 1, 100), 0x80020016u);
    CHECK_EQ(H2("sceKernelMunmap", addr, 100), 0);
    CHECK(!rl_orbis_mapped(addr, 100));
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EFAULT);
}

TEST(orbis_ps5_reserves_exact_large_virtual_range_without_access)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t page = RL_ORBIS_PAGE, align = 4 * page;
    const uint64_t base = rl_orbis_mmap_lo() + (UINT64_C(32) << 20);
    const uint64_t len = UINT64_C(0x50000000);
    const uint64_t io = scratch();
    CHECK(io != 0);
    CHECK(rl_orbis_write(io, &base, sizeof base));
    CHECK_EQ(hle("sceKernelReserveVirtualRange", io, len, 0x400090, align, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(io), base);
    rl_vm_block reserved = rl_vm_query(rl_orbis_vm(), base + len - 1);
    CHECK_EQ(reserved.addr, base);
    CHECK_EQ(reserved.size, len);
    CHECK(reserved.tag != 0);
    CHECK_EQ(reserved.perm, RL_VM_NONE);
    CHECK(!rl_orbis_guest_accessible(base, 1, RL_VM_R));
    CHECK(!rl_orbis_guest_accessible(base + len - 1, 1, RL_VM_W));
    uint64_t value = 0x1234;
    CHECK(!rl_orbis_read(base, &value, sizeof value));
    CHECK(!rl_orbis_write(base, &value, sizeof value));
    CHECK_EQ(value, 0x1234);
    CHECK_EQ(hle("sceKernelReserveVirtualRange", io, page, 0x10, 0, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(io), base);
    CHECK_EQ(rl_vm_query(rl_orbis_vm(), base).size, page);
    CHECK_EQ(rl_vm_query(rl_orbis_vm(), base + page).size, len - page);
    CHECK_EQ(hle("sceKernelMapFlexibleMemory", io, page, 3, 0x10, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(base), 0);
    CHECK(rl_orbis_write(base, &value, sizeof value));
    CHECK_EQ(H2("sceKernelMunmap", base, page), 0);
    CHECK_EQ(rl_vm_query(rl_orbis_vm(), base).tag, 0);
    CHECK_EQ(rl_vm_query(rl_orbis_vm(), base + page).perm, RL_VM_NONE);
    CHECK_EQ((uint32_t)hle("sceKernelReserveVirtualRange", io, 1, 0x400090, align, 0, 0), 0x80020016u);
    CHECK_EQ((uint32_t)hle("sceKernelReserveVirtualRange", io, page, 0x400090, 3 * page, 0, 0), 0x80020016u);
    CHECK_EQ(rl_orbis_ld64(io), base);
}

TEST(orbis_ps5_fixed_direct_view_replaces_only_middle_of_reservation)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t granule = 4 * RL_ORBIS_PAGE;
    const uint64_t base = rl_orbis_mmap_lo() + (UINT64_C(32) << 20);
    const uint64_t middle = base + granule;
    const uint64_t io = scratch(), off = io + 8;
    CHECK(io != 0);
    CHECK(rl_orbis_write(io, &base, sizeof base));
    CHECK_EQ(H6("sceKernelReserveVirtualRange", io, 3 * granule, 0x400090, granule, 0, 0), 0);
    CHECK_EQ(H6("sceKernelAllocateDirectMemory", granule, 2 * granule, granule, granule, 12, off), 0);
    CHECK(rl_orbis_write(io, &middle, sizeof middle));
    CHECK_EQ(H6("sceKernelMapDirectMemory", io, granule, 3, 0x10, rl_orbis_ld64(off), granule), 0);
    CHECK_EQ(rl_orbis_ld64(io), middle);
    CHECK(rl_orbis_write(middle, &base, sizeof base));
    CHECK_EQ(rl_orbis_ld64(middle), base);
    CHECK_EQ(H2("sceKernelMunmap", middle, granule), 0);
    CHECK_EQ(rl_vm_query(rl_orbis_vm(), middle).tag, 0);
    CHECK(rl_vm_query(rl_orbis_vm(), base).tag != 0);
    CHECK_EQ(rl_vm_query(rl_orbis_vm(), base).size, granule);
    CHECK(rl_vm_query(rl_orbis_vm(), middle + granule).tag != 0);
    CHECK(!rl_orbis_mapped(base, 1));
    CHECK(!rl_orbis_mapped(middle + granule, 1));
    CHECK_EQ(H2("sceKernelReleaseDirectMemory", rl_orbis_ld64(off), granule), 0);
}

TEST(orbis_ps5_direct_alloc_zero_alignment_uses_guest_page)
{
    const uint64_t page = RL_ORBIS_PAGE, len = 4 * page;
    CHECK_EQ(rl_orbis_set_memory_parameters(UINT64_C(448) << 20, false), 0);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    uint64_t io = scratch();
    CHECK(io != 0);
    CHECK_EQ(H6("sceKernelAllocateDirectMemory", 0, page, page, page, 12, io), 0);
    CHECK_EQ(rl_orbis_ld64(io), 0);
    CHECK_EQ(H6("sceKernelAllocateMainDirectMemory", len, 0, 12, io, 0, 0), 0);
    uint64_t first = rl_orbis_ld64(io);
    CHECK_EQ(first, page);
    CHECK_EQ(H6("sceKernelAllocateDirectMemory", first + len - 1, first + 2 * len, len, 0, 12, io), 0);
    uint64_t second = rl_orbis_ld64(io);
    CHECK_EQ(second, first + len);
    const uint64_t bad_alignments[] = { page / 2, 3 * page };
    const uint64_t sentinel = UINT64_C(0x1122334455667788);
    for (size_t i = 0; i < sizeof bad_alignments / sizeof bad_alignments[0]; ++i) {
        uint64_t align = bad_alignments[i];
        CHECK(rl_orbis_write(io, &sentinel, sizeof sentinel));
        CHECK_EQ((uint32_t)H6("sceKernelAllocateMainDirectMemory", len, align, 12, io, 0, 0), 0x80020016u);
        CHECK_EQ(rl_orbis_ld64(io), sentinel);
        CHECK_EQ((uint32_t)H6("sceKernelAllocateDirectMemory", 0, 16 * page, len, align, 12, io), 0x80020016u);
        CHECK_EQ(rl_orbis_ld64(io), sentinel);
    }
    CHECK_EQ(H2("sceKernelReleaseDirectMemory", second, len), 0);
    CHECK_EQ(H2("sceKernelReleaseDirectMemory", first, len), 0);
    CHECK_EQ(H2("sceKernelReleaseDirectMemory", 0, page), 0);
}

TEST(orbis_ps5_direct_pool_survives_nofile_limit_and_reuses_zeroed_pages)
{
    const uint64_t size = 0x10000, count = 11648;
    const uint64_t samples[] = { 0, count / 2, count - 1 };
#ifndef _WIN32
    struct rlimit saved, limit;
    CHECK_EQ(getrlimit(RLIMIT_NOFILE, &saved), 0);
    limit = saved;
    if (limit.rlim_cur > 256)
        limit.rlim_cur = 256;
    CHECK_EQ(setrlimit(RLIMIT_NOFILE, &limit), 0);
#endif
    CHECK_EQ(rl_orbis_set_memory_parameters(UINT64_C(448) << 20, false), 0);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    uint64_t io = scratch();
    CHECK(io != 0);
    clock_t start = clock();
    uint64_t allocated = 0;
    uint32_t status = 0;
    for (; allocated < count; ++allocated) {
        status = (uint32_t)H6("sceKernelAllocateMainDirectMemory", size, 0, 12, io, 0, 0);
        if (status)
            break;
        CHECK_EQ(rl_orbis_ld64(io), allocated * size);
    }
    printf("direct allocations: %" PRIu64 ", status=0x%08" PRIx32 ", cpu=%.3f ms\n",
           allocated, status, (double)(clock() - start) * 1000 / CLOCKS_PER_SEC);
    CHECK_EQ(status, 0);
    CHECK_EQ(allocated, count);
    const uint64_t zero = 0, marker = UINT64_C(0xc0ffee1234abcdef);
    for (size_t i = 0; i < sizeof samples / sizeof samples[0]; ++i) {
        uint64_t offset = samples[i] * size;
        CHECK(rl_orbis_write(io, &zero, sizeof zero));
        CHECK(rl_orbis_write(io + 8, &zero, sizeof zero));
        CHECK_EQ(H6("sceKernelMapDirectMemory", io, size, 3, 0, offset, 0), 0);
        CHECK_EQ(H6("sceKernelMapDirectMemory", io + 8, size, 3, 0, offset, 0), 0);
        uint64_t a = rl_orbis_ld64(io), b = rl_orbis_ld64(io + 8);
        CHECK(a != b);
        CHECK_EQ(rl_orbis_ld64(a), 0);
        CHECK(rl_orbis_write(a, &marker, sizeof marker));
        CHECK_EQ(rl_orbis_ld64(b), marker);
        CHECK_EQ(H2("sceKernelMunmap", a, size), 0);
        CHECK_EQ(rl_orbis_ld64(b), marker);
        CHECK_EQ(H2("sceKernelMunmap", b, size), 0);
        CHECK_EQ(H2("sceKernelReleaseDirectMemory", offset, size), 0);
        CHECK_EQ(H6("sceKernelAllocateDirectMemory", offset, offset + size, size, 0, 12, io), 0);
        CHECK_EQ(rl_orbis_ld64(io), offset);
        CHECK(rl_orbis_write(io, &zero, sizeof zero));
        CHECK_EQ(H6("sceKernelMapDirectMemory", io, size, 3, 0, offset, 0), 0);
        a = rl_orbis_ld64(io);
        CHECK_EQ(rl_orbis_ld64(a), 0);
        CHECK_EQ(H2("sceKernelMunmap", a, size), 0);
    }
    for (uint64_t i = count; i > 0; --i)
        CHECK_EQ(H2("sceKernelReleaseDirectMemory", (i - 1) * size, size), 0);
#ifndef _WIN32
    CHECK_EQ(setrlimit(RLIMIT_NOFILE, &saved), 0);
#endif
}

TEST(orbis_ps5_reserves_high_fixed_range_with_40_address_bits)
{
    rl_orbis_set_bits(40);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 1600), 0);
    const uint64_t ceiling = UINT64_C(1) << 40, align = UINT64_C(1) << 16;
    const uint64_t base = ceiling - (UINT64_C(20) << 30), len = UINT64_C(20) << 20;
    CHECK_EQ(rl_orbis_bits(), 40);
    CHECK_EQ(rl_orbis_mmap_hi(), ceiling / 8 * 7);
    CHECK_EQ(rl_orbis_stub_base(), ceiling - 2 * RL_ORBIS_PAGE);
    CHECK(base > rl_orbis_mmap_hi());
    uint64_t io = scratch();
    CHECK(io != 0);
    CHECK(rl_orbis_write(io, &base, sizeof base));
    CHECK_EQ(H6("sceKernelReserveVirtualRange", io, len, 0x400090, align, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(io), base);
    const rl_vm_block b = rl_vm_query(rl_orbis_vm(), base + len - 1);
    CHECK_EQ(b.addr, base);
    CHECK_EQ(b.size, len);
    CHECK_EQ(b.perm, RL_VM_NONE);
    CHECK(b.tag != 0);
    CHECK_EQ(H6("sceKernelAllocateDirectMemory", 0, 2 * len, len, align, 12, io + 8), 0);
    uint64_t offset = rl_orbis_ld64(io + 8);
    CHECK_EQ(H6("sceKernelMapDirectMemory", io, len, 0xf3, 0x400010, offset, align), 0);
    CHECK_EQ(rl_orbis_ld64(io), base);
    CHECK_EQ(H3("sceKernelMprotect", base, len, 0xf1), 0);
    CHECK_EQ(H6("sceKernelQueryMemoryProtection", base, io + 16, io + 24, io + 32, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(io + 16), base);
    CHECK_EQ(rl_orbis_ld64(io + 24), base + len);
    uint32_t prot = 0;
    CHECK(rl_orbis_read(io + 32, &prot, sizeof prot));
    CHECK_EQ(prot, 0xf1);
    CHECK_EQ(H2("sceKernelMunmap", base, len), 0);
    CHECK_EQ(H2("sceKernelReleaseDirectMemory", offset, len), 0);
    CHECK_EQ(H6("sceKernelMapFlexibleMemory", io, 2 * align, 3, 0x10, 0, 0), 0);
    CHECK_EQ(H6("sceKernelVirtualQuery", base, 0, io + 128, 72, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(io + 128), base);
    CHECK_EQ(rl_orbis_ld64(io + 136), base + 2 * align);
    CHECK_EQ(H2("sceKernelMunmap", base, 2 * align), 0);
}

#if !defined(_WIN32)
static int reserve_outside_ps5_space(void *arg)
{
    uint64_t io = scratch();
    if (!io || !rl_orbis_write(io, arg, sizeof io))
        return 2;
    return H6("sceKernelReserveVirtualRange", io, 2 * RL_ORBIS_PAGE, 0x400090, RL_ORBIS_PAGE, 0, 0) ? 3 : 0;
}

TEST(orbis_ps5_fixed_range_stops_at_stubs_and_outside_the_guest_space)
{
    rl_orbis_set_bits(36);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 1), 0);
    CHECK_EQ(rl_orbis_bits(), 36);
    uint64_t bad[] = { rl_orbis_stub_base() - RL_ORBIS_PAGE, UINT64_C(1) << 40, UINT64_C(1) << 36 };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char out[4096];
        CHECK_EQ(in_child(reserve_outside_ps5_space, &bad[i], out, sizeof out), 70);
        CHECK(strstr(out, "sceKernelReserveVirtualRange: address outside supported guest mapping range") != NULL);
        CHECK(strstr(out, "argument ") == NULL);
    }
}
#endif

TEST(orbis_ps4_retains_the_original_placement_and_stub_boundary)
{
    rl_orbis_set_bits(36);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_bits(), 36);
    CHECK_EQ(rl_orbis_mmap_hi(), (UINT64_C(1) << 36) / 8 * 7);
    CHECK_EQ(rl_orbis_stub_base(), rl_orbis_mmap_hi());
    uint64_t io = scratch(), addr = rl_orbis_mmap_hi();
    CHECK(io != 0);
    CHECK(rl_orbis_write(io, &addr, sizeof addr));
    CHECK_EQ(H6("sceKernelReserveVirtualRange", io, RL_ORBIS_PAGE, 0x400090, RL_ORBIS_PAGE, 0, 0), 0x80020016u);
}

static void check_flexible_cpu_write(bool ps5)
{
    CHECK_EQ(ps5 ? rl_orbis_init_ps5_space(NULL, false, 0) : rl_orbis_init(NULL), 0);
    uint64_t io = scratch();
    CHECK(io != 0);
    const uint64_t zero = 0, size = 0x10000;
    CHECK(rl_orbis_write(io + 256, "authored", 9));
    const char *maps[] = { "sceKernelMapNamedFlexibleMemory", "sceKernelMapFlexibleMemory" };
    for (size_t i = 0; i < 2; ++i) {
        CHECK(rl_orbis_write(io, &zero, sizeof zero));
        CHECK_EQ(H6(maps[i], io, size, 2, 0, i ? 0 : io + 256, 0), 0);
        uint64_t base = rl_orbis_ld64(io);
        CHECK(base != 0);
        CHECK(rl_orbis_guest_accessible(base, size, RL_VM_RW));
        CHECK_EQ(rl_vm_query(rl_orbis_vm(), base).perm, RL_VM_RW);
        rl_st64(rl_orbis_mem(), base, UINT64_C(0x1badb002));
        CHECK_EQ(rl_ld64(rl_orbis_mem(), base), UINT64_C(0x1badb002));
        CHECK_EQ(H6("sceKernelQueryMemoryProtection", base, io + 8, io + 16, io + 24, 0, 0), 0);
        CHECK_EQ(rl_orbis_ld64(io + 8), base);
        CHECK_EQ(rl_orbis_ld64(io + 16), base + size);
        CHECK_EQ((uint32_t)rl_orbis_ld64(io + 24), 3);
        CHECK_EQ(H6("sceKernelVirtualQuery", base, 0, io + 64, 72, 0, 0), 0);
        CHECK_EQ((uint32_t)rl_orbis_ld64(io + 88), 3);
        CHECK_EQ(H3("sceKernelMprotect", base, size, 1), 0);
        CHECK_EQ(rl_vm_query(rl_orbis_vm(), base).perm, RL_VM_R);
        CHECK_EQ(H3("sceKernelMprotect", base, size, 2), 0);
        CHECK_EQ(rl_vm_query(rl_orbis_vm(), base).perm, RL_VM_RW);
        CHECK_EQ(H6("sceKernelQueryMemoryProtection", base, io + 8, io + 16, io + 24, 0, 0), 0);
        CHECK_EQ((uint32_t)rl_orbis_ld64(io + 24), 3);
        CHECK_EQ(rl_ld64(rl_orbis_mem(), base), UINT64_C(0x1badb002));
        CHECK_EQ(H2("sceKernelMunmap", base, size), 0);
    }
}

TEST(orbis_ps5_flexible_cpu_write_includes_cpu_read_in_both_queries)
{
    check_flexible_cpu_write(true);
}

TEST(orbis_ps4_flexible_cpu_write_includes_cpu_read_in_both_queries)
{
    check_flexible_cpu_write(false);
}

TEST(orbis_ps5_mprotect_reports_measured_cpu_and_gpu_bits)
{
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    const uint64_t size = 0x10000, zero = 0, marker = 0x12345678;
    uint64_t io = scratch();
    CHECK(io != 0);
    CHECK(rl_orbis_write(io, &zero, sizeof zero));
    CHECK_EQ(H6("sceKernelMapFlexibleMemory", io, size, 3, 0, 0, 0), 0);
    uint64_t flex = rl_orbis_ld64(io);
    CHECK_EQ(H6("sceKernelAllocateDirectMemory", 0, size, size, size, 12, io + 8), 0);
    uint64_t offset = rl_orbis_ld64(io + 8);
    CHECK(rl_orbis_write(io, &zero, sizeof zero));
    CHECK_EQ(H6("sceKernelMapDirectMemory", io, size, 3, 0, offset, 0), 0);
    uint64_t direct = rl_orbis_ld64(io);
    const uint64_t views[] = { flex, direct };
    const struct { uint32_t input, output; } cases[] = {
        { 0x12, 0x13 }, { 0x20, 0x20 }, { 0x22, 0x23 }, { 0x30, 0x30 },
    };
    for (size_t i = 0; i < sizeof views / sizeof views[0]; ++i) {
        uint64_t base = views[i];
        for (size_t j = 0; j < sizeof cases / sizeof cases[0]; ++j) {
            CHECK_EQ(H3("sceKernelMprotect", base, size, cases[j].input), 0);
            CHECK_EQ(H6("sceKernelQueryMemoryProtection", base, io, io + 8, io + 16, 0, 0), 0);
            CHECK_EQ(rl_orbis_ld64(io), base);
            CHECK_EQ(rl_orbis_ld64(io + 8), base + size);
            CHECK_EQ(rl_orbis_ld64(io + 16), cases[j].output);
            bool cpu_write = (cases[j].input & 2) != 0;
            CHECK_EQ(rl_orbis_guest_accessible(base, sizeof marker, RL_VM_RW), cpu_write);
            if (cpu_write) {
                CHECK(rl_orbis_write(base, &marker, sizeof marker));
                CHECK_EQ(rl_orbis_ld64(base), marker);
            } else {
                CHECK(!rl_orbis_guest_accessible(base, sizeof marker, RL_VM_R));
            }
            if (base == direct) {
                uint32_t prot = 0;
                CHECK(rl_orbis_direct_view_info(base, NULL, &prot));
                CHECK_EQ(prot, cases[j].output);
            }
        }
        CHECK_EQ(H2("sceKernelMunmap", base, size), 0);
    }
    CHECK_EQ(H2("sceKernelReleaseDirectMemory", offset, size), 0);
}

TEST(orbis_ps5_mprotect_rounds_a_direct_subrange_without_touching_adjacent_pages)
{
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    const uint64_t page = RL_ORBIS_PAGE, size = 0x40000, zero = 0;
    uint64_t io = scratch();
    CHECK(io != 0);
    CHECK_EQ(H6("sceKernelAllocateDirectMemory", 0, size, size, size, 12, io), 0);
    uint64_t offset = rl_orbis_ld64(io);
    CHECK(rl_orbis_write(io, &zero, sizeof zero));
    CHECK_EQ(H6("sceKernelMapDirectMemory", io, size, 3, 0, offset, 0), 0);
    uint64_t base = rl_orbis_ld64(io);
    CHECK_EQ(H3("sceKernelMprotect", base + page + 0x10, 0x2afd0, 1), 0);
    CHECK_EQ(H3("sceKernelMprotect", base + page + 0x10, 0x2afd0, 0x12), 0);
    const uint64_t probes[] = { base, base + page, base + 0x2ffff, base + 0x30000 };
    const uint32_t expected[] = { 3, 0x13, 0x13, 3 };
    for (size_t i = 0; i < sizeof probes / sizeof probes[0]; ++i) {
        uint32_t prot = 0;
        CHECK(rl_orbis_direct_view_info(probes[i], NULL, &prot));
        CHECK_EQ(prot, expected[i]);
    }
    CHECK_EQ(H6("sceKernelQueryMemoryProtection", base + 2 * page, io, io + 8, io + 16, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(io), base + page);
    CHECK_EQ(rl_orbis_ld64(io + 8), base + 0x30000);
    CHECK_EQ(rl_orbis_ld64(io + 16), 0x13);
    CHECK_EQ(H2("sceKernelMunmap", base, size), 0);
    CHECK_EQ(H2("sceKernelReleaseDirectMemory", offset, size), 0);
}

#ifndef _WIN32
static int compute_view_image_access(void *arg)
{
    uint64_t base;
    size_t bytes;
    uint32_t word = 0;
    alarm(5);
    if (rl_orbis_compute_view_lock(DATA, &base, &bytes))
        return 1;
    bool ok;
    if (*(bool *)arg) {
        ok = !rl_orbis_compute_view_write_locked(DATA, &word, sizeof word) &&
             rl_orbis_compute_view_write_locked(DATA + 0x30000, &word, sizeof word);
    } else {
        ok = rl_orbis_compute_view_read_locked(DATA, &word, sizeof word) && word == 0x55667788;
    }
    rl_orbis_compute_view_unlock();
    alarm(0);
    return ok ? 0 : 2;
}
#endif

TEST(orbis_ps5_mprotect_adds_only_gpu_metadata_to_a_writable_image)
{
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    const uint64_t page = RL_ORBIS_PAGE, size = 0x40000, end = DATA + 0x2c000;
    const uint64_t marker = UINT64_C(0x1122334455667788);
    CHECK_EQ(rl_orbis_map_fixed(DATA, size, 3), 0);
    const rl_orbis_segment segment = { .addr = DATA, .size = size, .prot = 3 };
    rl_orbis_set_image_headers(&segment, 1);
    uint64_t io = scratch();
    CHECK(io != 0);
    const uint64_t probes[] = { DATA, end - page, end, DATA + size - page };
    for (size_t i = 0; i < sizeof probes / sizeof probes[0]; ++i)
        CHECK(rl_orbis_write(probes[i], &marker, sizeof marker));
    CHECK_EQ(H3("sceKernelMprotect", DATA, 0x2afd0, 0x12), 0);
    CHECK_EQ(H3("sceKernelMprotect", DATA + page, page, 0x12), 0);
    CHECK(rl_orbis_image_gpu_access(DATA, size, RL_ORBIS_PROT_GPU_READ));
    CHECK(!rl_orbis_image_gpu_access(DATA, size, RL_ORBIS_PROT_GPU_WRITE));
    CHECK(rl_orbis_image_gpu_access(end, page, RL_ORBIS_PROT_GPU_WRITE));
#ifndef _WIN32
    char out[512];
    bool writing = false;
    int read_status = in_child(compute_view_image_access, &writing, out, sizeof out);
    writing = true;
    int write_status = in_child(compute_view_image_access, &writing, out, sizeof out);
    CHECK_EQ(read_status, 0);
    CHECK_EQ(write_status, 0);
#endif
    for (size_t i = 0; i < sizeof probes / sizeof probes[0]; ++i) {
        uint64_t addr = probes[i];
        CHECK_EQ(rl_orbis_ld64(addr), marker);
        CHECK_EQ(rl_vm_query(rl_orbis_vm(), addr).perm, RL_VM_RW);
        CHECK_EQ(rl_vm_query(rl_orbis_vm(), addr).tag, RL_ORBIS_TAG_IMAGE);
        CHECK(rl_orbis_guest_private(addr, sizeof marker));
        CHECK_EQ(H6("sceKernelQueryMemoryProtection", addr, io, io + 8, io + 16, 0, 0), 0);
        CHECK_EQ(rl_orbis_ld64(io), addr < end ? DATA : end);
        CHECK_EQ(rl_orbis_ld64(io + 8), addr < end ? end : DATA + size);
        CHECK_EQ(rl_orbis_ld64(io + 16), addr < end ? 0x13 : 3);
    }
    CHECK_EQ(H3("sceKernelMprotect", DATA + page, page, 0x22), 0);
    CHECK(!rl_orbis_image_gpu_access(DATA + page, page, RL_ORBIS_PROT_GPU_READ));
    CHECK(rl_orbis_image_gpu_access(DATA, page, RL_ORBIS_PROT_GPU_READ));
    CHECK(!rl_orbis_image_gpu_access(DATA + page, 2 * page, RL_ORBIS_PROT_GPU_WRITE));
    CHECK_EQ(H6("sceKernelQueryMemoryProtection", DATA + page, io, io + 8, io + 16, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(io), DATA + page);
    CHECK_EQ(rl_orbis_ld64(io + 8), DATA + 2 * page);
    CHECK_EQ(rl_orbis_ld64(io + 16), 0x23);
}

#ifndef _WIN32
static int image_guest_store(void *where)
{
    uint64_t addr = *(const uint64_t *)where;
    *(volatile uint64_t *)(rl_orbis_mem() + addr) = 0xaabb;
    return 0;
}
#endif

TEST(orbis_ps5_mprotect_reduces_and_restores_writable_image_access)
{
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    const uint64_t page = RL_ORBIS_PAGE, size = 5 * RL_ORBIS_PAGE;
    const uint64_t marker = UINT64_C(0x1122334455667788);
    CHECK_EQ(rl_orbis_map_fixed(DATA, size, 3), 0);
    const rl_orbis_segment segment = { .addr = DATA, .size = size, .prot = 3 };
    rl_orbis_set_image_headers(&segment, 1);
    uint64_t io = scratch();
    CHECK(io != 0);
    for (uint64_t i = 0; i < 5; ++i)
        CHECK(rl_orbis_write(DATA + i * page, &marker, sizeof marker));
    CHECK_EQ(H3("sceKernelMprotect", DATA, 2 * page - 8, 0x12), 0);
    CHECK_EQ(H3("sceKernelMprotect", DATA + 2 * page, 2 * page - 8, 0x11), 0);
    const uint32_t expected[] = { 0x13, 0x13, 0x11, 0x11, 3 };
    for (uint64_t i = 0; i < 5; ++i) {
        uint64_t addr = DATA + i * page;
        CHECK_EQ(H6("sceKernelQueryMemoryProtection", addr, io, io + 8, io + 16, 0, 0), 0);
        CHECK_EQ(rl_orbis_ld64(io + 16), expected[i]);
        CHECK_EQ(rl_orbis_ld64(addr), marker);
        CHECK_EQ(rl_vm_query(rl_orbis_vm(), addr).tag, RL_ORBIS_TAG_IMAGE);
        CHECK(rl_orbis_guest_private(addr, sizeof marker));
        CHECK_EQ(rl_orbis_guest_accessible(addr, sizeof marker, RL_VM_W), i < 2 || i == 4);
        CHECK(rl_orbis_guest_accessible(addr, sizeof marker, RL_VM_R));
        CHECK_EQ(rl_vm_query(rl_orbis_vm(), addr).perm, i < 2 || i == 4 ? RL_VM_RW : RL_VM_R);
    }
#ifndef _WIN32
    char out[4096];
    uint64_t addr = DATA + 2 * page;
    int status = in_child(image_guest_store, &addr, out, sizeof out);
    CHECK(status == 70 || status == 1000 + SIGSEGV || status == 1000 + SIGBUS);
    addr = DATA + page;
    CHECK_EQ(in_child(image_guest_store, &addr, out, sizeof out), 0);
#endif
    CHECK_EQ(H3("sceKernelMprotect", DATA + 2 * page, page, 0x12), 0);
    CHECK(rl_orbis_guest_accessible(DATA + 2 * page, sizeof marker, RL_VM_W));
    CHECK(!rl_orbis_guest_accessible(DATA + 3 * page, sizeof marker, RL_VM_W));
    CHECK_EQ(H6("sceKernelQueryMemoryProtection", DATA + 2 * page, io, io + 8, io + 16, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(io + 16), 0x13);
    CHECK_EQ(H3("sceKernelMprotect", DATA + 2 * page, page, 0x22), 0);
    CHECK_EQ(H6("sceKernelQueryMemoryProtection", DATA + 2 * page, io, io + 8, io + 16, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(io + 16), 0x23);
    CHECK(!rl_orbis_image_gpu_access(DATA + 2 * page, page, RL_ORBIS_PROT_GPU_READ));
    CHECK(rl_orbis_image_gpu_access(DATA + 3 * page, page, RL_ORBIS_PROT_GPU_READ));
    CHECK_EQ(H3("sceKernelMprotect", DATA + 2 * page, page, 1), 0);
    CHECK_EQ(H6("sceKernelQueryMemoryProtection", DATA + 2 * page, io, io + 8, io + 16, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(io + 16), 1);
}

#ifndef _WIN32
static int ps5_mprotect_image_child(void *unused)
{
    unsigned mode = *(const unsigned *)unused;
    const uint32_t initial[] = { 5, 1, 3, 3, 3, 3, 3, 3, 3 };
    const uint32_t requested[] = { 0x12, 0x12, 0x10, 0x16, 0x92, 0x212, 0x11, 0x12, 0x20 };
    const rl_orbis_segment segments[] = {
        { .addr = DATA, .size = RL_ORBIS_PAGE, .prot = initial[mode] },
        { .addr = DATA + RL_ORBIS_PAGE, .size = RL_ORBIS_PAGE, .prot = 1 },
    };
    if (rl_orbis_init_ps5_space(NULL, false, 0) || rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, initial[mode]))
        return 94;
    if (mode == 6 && rl_orbis_map_fixed(DATA + RL_ORBIS_PAGE, RL_ORBIS_PAGE, 1))
        return 94;
    rl_orbis_set_image_headers(segments, mode == 6 ? 2 : 1);
    H3("sceKernelMprotect", DATA, mode == 6 || mode == 7 ? 2 * RL_ORBIS_PAGE : RL_ORBIS_PAGE, requested[mode]);
    return 95;
}

TEST(orbis_ps5_mprotect_names_the_unverified_image_range_without_address)
{
    const char *const reasons[] = {
        "image header access is not read or read/write", "CPU access exceeds image header", "request must retain CPU read",
        "unsupported protection", "unsupported protection", "unsupported protection", "mixed image header access",
        "unmapped gap", "request must retain CPU read",
    };
    for (unsigned i = 0; i < sizeof reasons / sizeof reasons[0]; ++i) {
        char out[4096];
        CHECK_EQ(in_child(ps5_mprotect_image_child, &i, out, sizeof out), 70);
        CHECK(strstr(out, "sceKernelMprotect") != NULL);
        CHECK(strstr(out, "memory kind: image") != NULL);
        CHECK(strstr(out, reasons[i]) != NULL);
        CHECK(strstr(out, "404000") == NULL);
    }
}

static int ps5_mprotect_unverified_range_child(void *which)
{
    unsigned mode = *(const unsigned *)which;
    if (rl_orbis_init_ps5_space(NULL, false, 0))
        return 94;
    const uint64_t page = RL_ORBIS_PAGE;
    uint64_t io = scratch(), base = rl_orbis_mmap_lo();
    if (!rl_orbis_write(io, &base, sizeof base) ||
        H6("sceKernelMapFlexibleMemory", io, page, 3, 0x10, 0, 0))
        return 94;
    if (mode == 1 && rl_orbis_map_fixed(base + page, page, 3))
        return 94;
    const uint32_t prot[] = { 0x12, 0x12, 0x80, 0x200 };
    H3("sceKernelMprotect", base, mode < 2 ? 2 * page : page, prot[mode]);
    return 95;
}

TEST(orbis_ps5_mprotect_names_gaps_mixed_ranges_and_unmodeled_device_bits)
{
    const char *const expected[] = { "unmapped gap", "mixed mappings", "unsupported protection", "unsupported protection" };
    for (unsigned i = 0; i < sizeof expected / sizeof expected[0]; ++i) {
        char out[4096];
        CHECK_EQ(in_child(ps5_mprotect_unverified_range_child, &i, out, sizeof out), 70);
        CHECK(strstr(out, "sceKernelMprotect") != NULL);
        CHECK(strstr(out, "memory kind: flexible") != NULL);
        CHECK(strstr(out, expected[i]) != NULL);
    }
}
#endif

TEST(orbis_sce_flexible_map_protect_and_query)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t page = RL_ORBIS_PAGE;
    uint64_t io = scratch(), zero = 0;
    CHECK(io != 0);
    CHECK(rl_orbis_write(io, &zero, sizeof zero));
    CHECK_EQ(hle("sceKernelMapFlexibleMemory", io, 3 * page, 3, 0, 0, 0), 0);
    uint64_t base = rl_orbis_ld64(io);
    CHECK(base >= rl_orbis_mmap_lo());
    CHECK_EQ(base % page, 0);
    CHECK_EQ(rl_orbis_ld64(base + page), 0);
    uint64_t marker = 0x12345678;
    CHECK(rl_orbis_write(base + page, &marker, sizeof marker));
    CHECK_EQ(H3("sceKernelMprotect", base + page, page, 1), 0);
    CHECK_EQ(rl_orbis_ld64(base + page), marker);
    CHECK_EQ(rl_vm_query(rl_orbis_vm(), base + page).perm, RL_VM_R);
    CHECK_EQ(rl_vm_query(rl_orbis_vm(), base).perm, RL_VM_RW);

    uint64_t info = io + 32;
    CHECK_EQ(hle("sceKernelVirtualQuery", base + page + 7, 0, info, 72, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(info), base + page);
    CHECK_EQ(rl_orbis_ld64(info + 8), base + 2 * page);
    CHECK_EQ(rl_orbis_ld64(info + 24), 1);
    uint8_t attr = 0;
    CHECK(rl_orbis_read(info + 32, &attr, sizeof attr));
    CHECK_EQ(attr, 1);
    CHECK_EQ(hle("sceKernelQueryMemoryProtection", base + 5, io + 8, io + 16, io + 24, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(io + 8), base);
    CHECK_EQ(rl_orbis_ld64(io + 16), base + page);
    CHECK_EQ(rl_orbis_ld64(io + 24), 3);
    CHECK_EQ(H2("sceKernelMunmap", base + page, page), 0);
    CHECK_EQ((uint32_t)hle("sceKernelVirtualQuery", base + page, 0, info, 72, 0, 0), 0x8002000du);
    CHECK_EQ(rl_orbis_ld64(info), base + page);
    CHECK(rl_orbis_mapped(base, page));
    CHECK(rl_orbis_mapped(base + 2 * page, page));
    CHECK_EQ(H2("sceKernelMunmap", base, 3 * page), 0);
    CHECK(!rl_orbis_mapped(base, 1));
    CHECK_EQ((uint32_t)hle("sceKernelMapFlexibleMemory", io, page, 3, 0x8000, 0, 0), 0x80020016u);
    CHECK_EQ(rl_orbis_ld64(io), base);
}

TEST(orbis_sce_named_flexible_memory_keeps_names_on_surviving_ranges)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t io = scratch(), query = io + 32, name = io + 128;
    const uint64_t page = RL_ORBIS_PAGE;
    const char first[] = "fixture-heap";
    const char second[] = "fixture-work";
    CHECK(rl_orbis_write(name, first, sizeof first));
    CHECK_EQ(H6("sceKernelMapNamedFlexibleMemory", io, 3 * page, 3, 0x8000, name, 0), 0x80020016u);
    CHECK_EQ(H6("sceKernelMapNamedFlexibleMemory", io, 3 * page, 3, 0, name, 0), 0);
    uint64_t base = rl_orbis_ld64(io), middle = base + page;
    CHECK(rl_orbis_write(name, second, sizeof second));
    CHECK_EQ(H3("sceKernelMprotect", middle, page, 1), 0);
    CHECK_EQ(H6("sceKernelVirtualQuery", middle, 0, query, 72, 0, 0), 0);
    char got[32];
    CHECK(rl_orbis_read(query + 33, got, sizeof got));
    CHECK(!memcmp(got, first, sizeof first));
    CHECK(rl_orbis_write(io, &middle, sizeof middle));
    CHECK_EQ(H6("sceKernelMapNamedFlexibleMemory", io, page, 3, 0x10, name, 0), 0);
    CHECK_EQ(H6("sceKernelVirtualQuery", middle, 0, query, 72, 0, 0), 0);
    CHECK(rl_orbis_read(query + 33, got, sizeof got));
    CHECK(!memcmp(got, second, sizeof second));
    CHECK_EQ(H6("sceKernelVirtualQuery", base + 2 * page, 0, query, 72, 0, 0), 0);
    CHECK(rl_orbis_read(query + 33, got, sizeof got));
    CHECK(!memcmp(got, first, sizeof first));
    CHECK_EQ(H2("sceKernelMunmap", base, 3 * page), 0);
    CHECK_EQ(H6("sceKernelMapFlexibleMemory", io, page, 3, 0x10, 0, 0), 0);
    CHECK_EQ(H6("sceKernelVirtualQuery", middle, 0, query, 72, 0, 0), 0);
    CHECK(rl_orbis_read(query + 33, got, sizeof got));
    CHECK(!memcmp(got, "anon:", 5));
    CHECK_EQ(H2("sceKernelMunmap", middle, page), 0);
}

TEST(orbis_ps5_memory_pool_matches_package_budget_and_allocation_bounds)
{
    const uint64_t mib = UINT64_C(1) << 20, page = RL_ORBIS_PAGE;
    static const struct { unsigned flexible, direct; bool extended; } cases[] = {
        { 448, 12288, false }, { 1024, 11712, false }, { 256, 12480, false },
        { 1024, 12928, true }, { 512, 13440, true },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
        CHECK_EQ(rl_orbis_memory_budget(cases[i].flexible * mib, cases[i].extended), cases[i].direct * mib);
    const uint64_t limit = cases[4].direct * mib;
    CHECK_EQ(rl_orbis_set_memory_parameters(14000 * mib, false), RL_ORBIS_EINVAL);
    CHECK_EQ(rl_orbis_set_memory_parameters(cases[4].flexible * mib, cases[4].extended), 0);
    CHECK_EQ(rl_orbis_set_memory_parameters(448 * mib, false), RL_ORBIS_EBUSY);
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    CHECK_EQ(rl_orbis_set_memory_parameters(448 * mib, false), RL_ORBIS_EBUSY);
    CHECK_EQ(H0("sceKernelGetDirectMemorySize"), limit);
    uint64_t io = scratch();
    CHECK(io != 0);
    CHECK_EQ(H6("sceKernelAllocateDirectMemory", limit - page, limit, page, page, 12, io), 0);
    CHECK_EQ(rl_orbis_ld64(io), limit - page);
    CHECK_EQ((uint32_t)H6("sceKernelAllocateDirectMemory", limit, limit + page, page, page, 12, io), 0x8002000cu);
    CHECK_EQ(rl_orbis_ld64(io), limit - page);
    CHECK_EQ(H2("sceKernelReleaseDirectMemory", limit - page, page), 0);
    CHECK_EQ(hle("sceKernelAllocateMainDirectMemory", page, page, 12, io, 0, 0), 0);
    CHECK_EQ(H2("sceKernelReleaseDirectMemory", rl_orbis_ld64(io), page), 0);
    CHECK_EQ((uint32_t)H6("sceKernelMapFlexibleMemory", io, 512 * mib + page, 3, 0, 0, 0), 0x8002000cu);
}

#ifndef _WIN32
static int direct_type11_fixture(void *arg)
{
    (void)arg;
    if (rl_orbis_set_memory_parameters(UINT64_C(448) << 20, false))
        return 90;
    g_c = boot(NULL);
    if (!g_c)
        return 91;
    uint64_t io = scratch();
    const uint64_t page = RL_ORBIS_PAGE;
    if (H6("sceKernelAllocateDirectMemory", 0, 8 * page, page, page, 11, io) ||
        H6("sceKernelAllocateMainDirectMemory", page, page, 11, io + 8, 0, 0))
        return 92;
    uint64_t offset = rl_orbis_ld64(io), second = rl_orbis_ld64(io + 8);
    if (offset == second || H6("sceKernelMapDirectMemory", io + 16, page, 3, 0, offset, page))
        return 93;
    uint64_t view = rl_orbis_ld64(io + 16);
    const uint64_t marker = 0xa385;
    uint32_t type, protection;
    if (!rl_orbis_direct_view_info(view, &type, &protection) || type != RL_ORBIS_DIRECT_CACHED || protection != 3 ||
        !rl_orbis_write(view, &marker, sizeof marker) || rl_orbis_ld64(view) != marker)
        return 94;
    if (H2("sceKernelMunmap", view, page) || H2("sceKernelReleaseDirectMemory", offset, page) ||
        H2("sceKernelReleaseDirectMemory", second, page))
        return 95;
    return 0;
}

TEST(orbis_ps5_direct_type11_backs_cpu_views_for_both_allocators)
{
    char out[4096];
    CHECK_EQ(in_child(direct_type11_fixture, NULL, out, sizeof out), 0);
}

#endif

TEST(orbis_ps5_maps_fixed_direct_view_over_full_reservation_with_device_protection)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t io = scratch(), granule = 4 * RL_ORBIS_PAGE;
    const uint64_t base = rl_orbis_mmap_lo() + (UINT64_C(48) << 20);
    const uint32_t prot = 0xf3;
    CHECK(io != 0);
    CHECK(rl_orbis_write(io, &base, sizeof base));
    CHECK_EQ(H6("sceKernelReserveVirtualRange", io, granule, 0x400090, granule, 0, 0), 0);
    CHECK_EQ(H6("sceKernelAllocateDirectMemory", 0, 2 * granule, granule, granule, 12, io + 8), 0);
    CHECK_EQ(H6("sceKernelMapDirectMemory", io, granule, prot, 0x400010, rl_orbis_ld64(io + 8), granule), 0);
    CHECK_EQ(rl_orbis_ld64(io), base);
    CHECK_EQ(rl_vm_query(rl_orbis_vm(), base).perm, RL_VM_RW);
#if defined(__linux__)
    unsigned char residency[64];
    const uint64_t host_page = rl_orbis_vm()->host_page;
    CHECK(granule / host_page <= sizeof residency);
    CHECK_EQ(mincore(rl_vm_host(rl_orbis_vm(), base), granule, residency), 0);
    for (size_t i = 0; i < granule / host_page; ++i)
        CHECK_EQ(residency[i] & 1, 0);
#endif
    uint32_t type = 0, stored = 0;
    CHECK(rl_orbis_direct_view_info(base, &type, &stored));
    CHECK_EQ(type, RL_ORBIS_DIRECT_CACHED_SHARED);
    CHECK_EQ(stored, prot);
    CHECK_EQ(H6("sceKernelQueryMemoryProtection", base, io + 16, io + 24, io + 32, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(io + 16), base);
    CHECK_EQ(rl_orbis_ld64(io + 24), base + granule);
    CHECK(rl_orbis_read(io + 32, &stored, sizeof stored));
    CHECK_EQ(stored, prot);
    CHECK_EQ(H3("sceKernelMprotect", base, granule, 0xf1), 0);
    CHECK_EQ(rl_vm_query(rl_orbis_vm(), base).perm, RL_VM_R);
    CHECK(rl_orbis_direct_view_info(base, NULL, &stored));
    CHECK_EQ(stored, 0xf1);
    CHECK_EQ(H2("sceKernelMunmap", base, granule), 0);
    CHECK_EQ(H2("sceKernelReleaseDirectMemory", rl_orbis_ld64(io + 8), granule), 0);
    CHECK_EQ(H6("sceKernelMapFlexibleMemory", io, granule, prot, 0x10, 0, 0), 0);
    CHECK_EQ(H6("sceKernelQueryMemoryProtection", base, io + 16, io + 24, io + 32, 0, 0), 0);
    CHECK(rl_orbis_read(io + 32, &stored, sizeof stored));
    CHECK_EQ(stored, prot);
    CHECK_EQ(H3("sceKernelMprotect", base, granule, 0xf1), 0);
    CHECK_EQ(H6("sceKernelVirtualQuery", base, 0, io + 128, 72, 0, 0), 0);
    CHECK(rl_orbis_read(io + 152, &stored, sizeof stored));
    CHECK_EQ(stored, 0xf1);
    CHECK_EQ(H2("sceKernelMunmap", base, granule), 0);
    CHECK_EQ(H6("sceKernelAllocateDirectMemory", 0, 2 * granule, granule, granule, 12, io + 8), 0);
    CHECK_EQ(H6("sceKernelMapDirectMemory", io, granule, 0xa2, 0x10, rl_orbis_ld64(io + 8), granule), 0);
    CHECK_EQ(H6("sceKernelQueryMemoryProtection", base, io + 16, io + 24, io + 32, 0, 0), 0);
    CHECK(rl_orbis_read(io + 32, &stored, sizeof stored));
    CHECK_EQ(stored, 0xe3);
    CHECK_EQ(H2("sceKernelMunmap", base, granule), 0);
    CHECK_EQ(H2("sceKernelReleaseDirectMemory", rl_orbis_ld64(io + 8), granule), 0);
}

TEST(orbis_ps5_virtual_query_reports_direct_views)
{
    rl_orbis_set_bits(40);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 1600), 0);
    const uint64_t len = 0x10000, start = 0x200a20000, offset = 0x2a20000;
    uint64_t io = scratch(), query = io + 0x80;
    CHECK(io != 0);
    CHECK_EQ(rl_orbis_direct_allocate(offset, offset + 2 * len, 2 * len, RL_ORBIS_PAGE, 0, io), 0);
    CHECK_EQ(rl_orbis_ld64(io), offset);
    CHECK(rl_orbis_write(io, &start, sizeof start));
    CHECK_EQ(H6("sceKernelMapDirectMemory", io, len, 3, 0x10, offset, RL_ORBIS_PAGE), 0);
    uint8_t got[72], expected[72] = {
        0x00, 0x00, 0xa2, 0x00, 0x02, 0, 0, 0, 0x00, 0x00, 0xa3, 0x00, 0x02, 0, 0, 0,
        0x00, 0x00, 0xa2, 0x02, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0,
        0x12, 'a', 'n', 'o', 'n',
    };
    memset(got, 0xaa, sizeof got);
    CHECK(rl_orbis_write(query, got, sizeof got));
    CHECK_EQ(H6("sceKernelVirtualQuery", start, 0, query, sizeof got, 0, 0), 0);
    CHECK(rl_orbis_read(query, got, sizeof got));
    CHECK(!memcmp(got, expected, sizeof got));
    const uint64_t next = start + len;
    CHECK(rl_orbis_write(io, &next, sizeof next));
    CHECK_EQ(H6("sceKernelMapDirectMemory", io, len, 3, 0x10, offset + len, RL_ORBIS_PAGE), 0);
    CHECK_EQ(H6("sceKernelVirtualQuery", start + RL_ORBIS_PAGE, 0, query, sizeof got, 0, 0), 0);
    CHECK(rl_orbis_read(query, got, sizeof got));
    CHECK(!memcmp(got, expected, sizeof got));
    CHECK_EQ(H6("sceKernelVirtualQuery", next, 0, query, sizeof got, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(query), next);
    CHECK_EQ(rl_orbis_ld64(query + 8), next + len);
    CHECK_EQ(rl_orbis_ld64(query + 16), offset + len);
    CHECK_EQ(H2("sceKernelMunmap", next, len), 0);
    CHECK_EQ(H6("sceKernelAllocateDirectMemory", offset + 2 * len, offset + 3 * len, len, RL_ORBIS_PAGE, 12, io + 8), 0);
    const uint64_t shared_offset = rl_orbis_ld64(io + 8);
    CHECK_EQ(H6("sceKernelMapDirectMemory", io, len, 0x33, 0x10, shared_offset, RL_ORBIS_PAGE), 0);
    CHECK_EQ(H3("sceKernelMprotect", next, len, 0x31), 0);
    CHECK_EQ(H6("sceKernelVirtualQuery", next, 0, query, sizeof got, 0, 0), 0);
    CHECK(rl_orbis_read(query, got, sizeof got));
    CHECK_EQ(got[24], 0x31);
    CHECK_EQ(got[28], 12);
    CHECK_EQ(H6("sceKernelVirtualQuery", start, 0, next, sizeof got, 0, 0), 0x8002000eu);
    CHECK_EQ(rl_orbis_ld64(next), 0);
    CHECK_EQ(H6("sceKernelVirtualQuery", next + len, 0, query, sizeof got, 0, 0), 0x8002000du);
    CHECK_EQ(rl_orbis_ld64(query), next);
    CHECK_EQ(H2("sceKernelMunmap", start, len), 0);
    CHECK_EQ(H2("sceKernelMunmap", next, len), 0);
    CHECK_EQ(H2("sceKernelReleaseDirectMemory", shared_offset, len), 0);
    CHECK_EQ(H2("sceKernelReleaseDirectMemory", offset, 2 * len), 0);
}

TEST(orbis_ps5_virtual_query_reports_executable_image)
{
    rl_orbis_set_bits(40);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 1600), 0);
    const uint64_t span = 2 * RL_ORBIS_PAGE;
    const rl_orbis_segment hdr[] = { { .addr = CODE, .size = span, .prot = RL_ORBIS_PROT_EXEC } };
    CHECK_EQ(rl_orbis_map_fixed(CODE, span, RL_ORBIS_PROT_EXEC), 0);
    rl_orbis_set_image_headers(hdr, 1);
    uint64_t io = scratch();
    CHECK(io != 0);
    CHECK_EQ(H6("sceKernelVirtualQuery", CODE + 16, 0, io, 72, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(io), CODE);
    CHECK_EQ(rl_orbis_ld64(io + 8), CODE + span);
    uint8_t got[72];
    CHECK(rl_orbis_read(io, got, sizeof got));
    const uint8_t tail[56] = { [8] = 4, [16] = 0x11, 'e', 'x', 'e', 'c', 'u', 't', 'a', 'b', 'l', 'e' };
    CHECK(!memcmp(got + 16, tail, sizeof tail));
    rl_orbis_set_image_headers(NULL, 0);
}

TEST(orbis_ps5_virtual_query_reports_current_main_stack)
{
    rl_orbis_set_bits(40);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 1600), 0);
    rl_orbis_thread *t = rl_orbis_main_thread(0);
    CHECK(t != NULL);
    const uint64_t io = t->stack + t->stack_len - 128;
    CHECK_EQ(H6("sceKernelVirtualQuery", io, 0, io, 72, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(io), t->stack);
    CHECK_EQ(rl_orbis_ld64(io + 8), t->stack + t->stack_len);
    uint8_t got[72];
    CHECK(rl_orbis_read(io, got, sizeof got));
    const uint8_t tail[56] = { [8] = 3, [16] = 0x15, 'm', 'a', 'i', 'n', ' ', 's', 't', 'a', 'c', 'k' };
    CHECK(!memcmp(got + 16, tail, sizeof tail));
}

static const char mtypeprotect_name[] = "sceKernelMtypeprotect";

TEST(orbis_ps5_mtypeprotect_updates_only_the_selected_physical_pages)
{
    rl_orbis_set_bits(40);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 1600), 0);
    const uint64_t page = RL_ORBIS_PAGE, base = UINT64_C(0x200a20000), alias = base + 4 * page;
    const uint64_t offset = 0x2a20000, io = scratch(), query = io + 128;
    CHECK(io != 0);
    CHECK_EQ(rl_orbis_direct_allocate(offset, offset + 3 * page, 3 * page, page, 0, io), 0);
    CHECK(rl_orbis_write(io, &base, sizeof base));
    CHECK_EQ(H6("sceKernelMapDirectMemory", io, 3 * page, 3, 0x10, offset, page), 0);
    CHECK(rl_orbis_write(io, &alias, sizeof alias));
    CHECK_EQ(H6("sceKernelMapDirectMemory", io, 3 * page, 3, 0x10, offset, page), 0);
    const uint64_t marker = UINT64_C(0x123456789abcdef0);
    CHECK(rl_orbis_write(base + page, &marker, sizeof marker));
    CHECK_EQ(H6(mtypeprotect_name, base + page, page, 3, 1, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(base + page), marker);
    CHECK_EQ(rl_orbis_ld64(alias + page), marker);
    CHECK(!rl_orbis_guest_accessible(base + page, sizeof marker, RL_VM_W));
    CHECK(rl_orbis_guest_accessible(alias + page, sizeof marker, RL_VM_W));
    for (uint64_t i = 0; i < 3; i++) {
        uint64_t at = base + i * page;
        CHECK_EQ(H6("sceKernelVirtualQuery", at + 8, 0, query, 72, 0, 0), 0);
        CHECK_EQ(rl_orbis_ld64(query), at);
        CHECK_EQ(rl_orbis_ld64(query + 8), at + page);
        CHECK_EQ(rl_orbis_ld64(query + 16), offset + i * page);
        CHECK_EQ(rl_ld32(rl_orbis_mem(), query + 24), i == 1 ? 1 : 3);
        CHECK_EQ(rl_ld32(rl_orbis_mem(), query + 28), i == 1 ? 3 : 0);
    }
    CHECK_EQ(H6("sceKernelVirtualQuery", alias + page, 0, query, 72, 0, 0), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), query + 24), 3);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), query + 28), 3);
    CHECK_EQ(H6("sceKernelQueryMemoryProtection", base + page, io + 8, io + 16, io + 24, 0, 0), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), io + 24), 1);
    CHECK_EQ(H2("sceKernelMunmap", base, 3 * page), 0);
    CHECK_EQ(H2("sceKernelMunmap", alias, 3 * page), 0);
    CHECK_EQ(H2("sceKernelReleaseDirectMemory", offset, 3 * page), 0);
}

TEST(orbis_ps5_mtypeprotect_skips_holes_and_rejects_mixed_backing)
{
    rl_orbis_set_bits(40);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 1600), 0);
    const uint64_t page = RL_ORBIS_PAGE, base = UINT64_C(0x200a20000), last = base + 2 * page;
    const uint64_t hole = base + page, offset = 0x2a20000, io = scratch(), query = io + 128;
    CHECK(io != 0);
    CHECK_EQ(rl_orbis_direct_allocate(offset, offset + 3 * page, 3 * page, page, 0, io), 0);
    CHECK(rl_orbis_write(io, &base, sizeof base));
    CHECK_EQ(H6("sceKernelMapDirectMemory", io, page, 3, 0x10, offset, page), 0);
    CHECK(rl_orbis_write(io, &last, sizeof last));
    CHECK_EQ(H6("sceKernelMapDirectMemory", io, page, 3, 0x10, offset + 2 * page, page), 0);
    CHECK(rl_orbis_write(io, &hole, sizeof hole));
    CHECK_EQ(H6("sceKernelMapFlexibleMemory", io, page, 3, 0x10, 0, 0), 0);
    CHECK_EQ(H6(mtypeprotect_name, base, 3 * page, 3, 1, 0, 0), 0x8002002du);
    CHECK_EQ(H6("sceKernelVirtualQuery", base, 0, query, 72, 0, 0), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), query + 24), 3);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), query + 28), 0);
    CHECK_EQ(H2("sceKernelMunmap", hole, page), 0);
    CHECK_EQ(H6(mtypeprotect_name, hole, 2 * page, 3, 1, 0, 0), 0);
    CHECK_EQ(H6("sceKernelVirtualQuery", hole, 0, query, 72, 0, 0), 0x8002000du);
    CHECK_EQ(H6("sceKernelVirtualQuery", base, 0, query, 72, 0, 0), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), query + 24), 3);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), query + 28), 0);
    CHECK_EQ(H6("sceKernelVirtualQuery", last, 0, query, 72, 0, 0), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), query + 24), 1);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), query + 28), 3);
    CHECK_EQ(H2("sceKernelMunmap", base, page), 0);
    CHECK_EQ(H2("sceKernelMunmap", last, page), 0);
    CHECK_EQ(H2("sceKernelReleaseDirectMemory", offset, 3 * page), 0);
}

TEST(orbis_sce_direct_views_share_backing_across_unmap)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t io = scratch(), first = io + 8, second = io + 16;
    const uint64_t page = RL_ORBIS_PAGE, align = 4 * page;
    const uint64_t lo = 3 * align, hi = 5 * align;
    CHECK_EQ(H6("sceKernelAllocateDirectMemory", lo, hi, 2 * page, align, 12, io), 0);
    uint64_t offset = rl_orbis_ld64(io);
    CHECK(offset >= lo && offset + 2 * page <= hi && offset % align == 0);
    CHECK_EQ(H6("sceKernelMapDirectMemory", first, 2 * page, 3, 0, offset, align), 0);
    CHECK_EQ(H6("sceKernelMapDirectMemory", second, 2 * page, 3, 0, offset, align), 0);
    uint64_t a = rl_orbis_ld64(first), b = rl_orbis_ld64(second);
    CHECK(a && b && a != b);
    CHECK_EQ(rl_orbis_ld64(b + page), 0);
    const uint64_t marker = UINT64_C(0x0123456789abcdef);
    CHECK(rl_orbis_write(a + page, &marker, sizeof marker));
    CHECK_EQ(rl_orbis_ld64(b + page), marker);
    CHECK_EQ(H2("sceKernelMunmap", a, 2 * page), 0);
    CHECK_EQ(H2("sceKernelMunmap", b, 2 * page), 0);
    CHECK_EQ(H6("sceKernelMapDirectMemory", first, 2 * page, 3, 0, offset, align), 0);
    a = rl_orbis_ld64(first);
    CHECK_EQ(rl_orbis_ld64(a + page), marker);
    CHECK_EQ(H2("sceKernelMunmap", a, 2 * page), 0);
    CHECK_EQ(H2("sceKernelReleaseDirectMemory", offset, 2 * page), 0);
}

TEST(orbis_sce_direct_subviews_alias_only_their_shared_pages)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t io = scratch(), a_out = io + 8, b_out = io + 16, both_out = io + 24;
    uint64_t page = RL_ORBIS_PAGE;
    CHECK_EQ(H6("sceKernelAllocateDirectMemory", 0, 8 * page, 4 * page, page, 12, io), 0);
    uint64_t offset = rl_orbis_ld64(io);
    CHECK_EQ(H6("sceKernelMapDirectMemory", a_out, page, 3 | RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE, 0, offset + page, page), 0);
    CHECK_EQ(H6("sceKernelMapDirectMemory", b_out, page, 3, 0, offset + 2 * page, page), 0);
    CHECK_EQ(H6("sceKernelMapDirectMemory", both_out, 2 * page, 3 | RL_ORBIS_PROT_GPU_READ, 0, offset + page, page), 0);
    uint64_t a = rl_orbis_ld64(a_out), b = rl_orbis_ld64(b_out), both = rl_orbis_ld64(both_out);
    CHECK(a && b && both && a != b && a != both && b != both);
    CHECK_EQ(b, a + page);
    const rl_vm_block a_block = rl_vm_query(rl_orbis_vm(), a);
    const rl_vm_block b_block = rl_vm_query(rl_orbis_vm(), b);
    CHECK(a_block.tag != b_block.tag);
    CHECK_EQ(a_block.size, page);
    CHECK_EQ(b_block.size, page);
    uint64_t mark_a = 42, mark_b = 81;
    CHECK(rl_orbis_write(a, &mark_a, sizeof mark_a));
    CHECK(rl_orbis_write(both + page, &mark_b, sizeof mark_b));
    CHECK_EQ(rl_orbis_ld64(both), mark_a);
    CHECK_EQ(rl_orbis_ld64(b), mark_b);
    uint64_t span = 0;
    size_t bytes = 0;
    const char *why = rl_orbis_compute_view_lock(a, &span, &bytes);
    if (!why)
        rl_orbis_compute_view_unlock();
    CHECK(why && strstr(why, "distinct guest-VA aliases"));
    CHECK_EQ(H2("sceKernelMunmap", both, 2 * page), 0);
    why = rl_orbis_compute_view_lock(a + 4, &span, &bytes);
    if (!why)
        rl_orbis_compute_view_unlock();
    CHECK(!why);
    CHECK_EQ(span, a);
    CHECK_EQ(bytes, page);
    CHECK_EQ(H2("munmap", a, page), 0);
    CHECK_EQ(H2("sceKernelMunmap", b, page), 0);
    CHECK_EQ(H2("sceKernelReleaseDirectMemory", offset, 4 * page), 0);
}

#ifndef _WIN32
static int unsupported_direct_call(void *arg)
{
    int which = *(const int *)arg;
    g_c = boot(NULL);
    if (!g_c)
        return 0;
    uint64_t io = scratch(), map = io + 8, page = RL_ORBIS_PAGE;
    if (which == 0)
        H6("sceKernelAllocateDirectMemory", 0, 8 * page, 2 * page, page, 1, io);
    if (which == 4)
        H0("sceKernelGetDirectMemorySize");
    if (which == 5)
        H3("sceKernelAllocateMainDirectMemory", page, page, 12);
    if (H6("sceKernelAllocateDirectMemory", 0, 8 * page, 2 * page, page, 12, io))
        return 0;
    uint64_t offset = rl_orbis_ld64(io);
    if (which == 1)
        H2("sceKernelReleaseDirectMemory", offset, page);
    if (H6("sceKernelMapDirectMemory", map, 2 * page, 3, 0, offset, page))
        return 0;
    if (which == 2)
        H2("sceKernelReleaseDirectMemory", offset, 2 * page);
    if (which == 3)
        H6("sceKernelMapDirectMemory", map, 2 * page, 3, 0x10, offset, page);
    uint64_t addr = rl_orbis_ld64(map);
    if (which == 6)
        H3("sceKernelMprotect", addr, page, 1);
    if (which == 7)
        H6("sceKernelVirtualQuery", addr, 0, io + 64, 72, 0, 0);
    if (which == 8)
        H6("sceKernelQueryMemoryProtection", DATA, io + 64, io + 72, io + 80, 0, 0);
    if (which == 9)
        H6("sceKernelMapFlexibleMemory", map, 2 * page, 3, 0x10, 0, 0);
    if (which == 10)
        H2("munmap", addr, page);
    if (which == 11)
        H2("sceKernelMunmap", addr, page);
    return 0;
}

static int direct_below_host_page(void *arg)
{
    const unsigned which = *(const unsigned *)arg;
    uint64_t page = RL_ORBIS_PAGE;
    rl_cfg()->host_page = (uint32_t)(2 * page);
    g_c = boot(NULL);
    if (!g_c)
        return 0;
    uint64_t io = scratch(), map = io + 8;
    if (H6("sceKernelAllocateDirectMemory", 0, 8 * page, 4 * page, 2 * page, 12, io))
        return 0;
    uint64_t off = rl_orbis_ld64(io);
    if (which == 2) {
        if (H6("sceKernelMapDirectMemory", map, 2 * page, 3, 0, off, page))
            return 0;
        uint64_t base = rl_orbis_ld64(map), fixed = base + page;
        if (H2("sceKernelMunmap", base, 2 * page) || !rl_orbis_write(map, &fixed, sizeof fixed))
            return 0;
        H6("sceKernelMapDirectMemory", map, 2 * page, 3, 0x10, off, page);
    } else {
        H6("sceKernelMapDirectMemory", map, which ? 2 * page : page, 3, 0, off + (which ? page : 0), page);
    }
    return 0;
}

TEST(orbis_sce_direct_subview_names_the_host_page_limit)
{
    for (unsigned i = 0; i < 3; i++) {
        char out[4096];
        int status = in_child(direct_below_host_page, &i, out, sizeof out);
        CHECK(status > 0 && status < 1000);
        CHECK(strstr(out, "sceKernelMapDirectMemory: view exceeds host page granularity") != NULL);
    }
}

TEST(orbis_sce_direct_rejects_unverified_pool_operations)
{
    const char *const names[] = { "sceKernelAllocateDirectMemory", "sceKernelReleaseDirectMemory",
        "sceKernelReleaseDirectMemory", "sceKernelMapDirectMemory", "sceKernelGetDirectMemorySize",
        "sceKernelAllocateMainDirectMemory", "sceKernelMprotect", "sceKernelVirtualQuery",
        "sceKernelQueryMemoryProtection", "sceKernelMapFlexibleMemory", "munmap", "sceKernelMunmap" };
    for (int i = 0; i < (int)(sizeof names / sizeof names[0]); i++) {
        char out[4096];
        int status = in_child(unsupported_direct_call, &i, out, sizeof out);
        CHECK(status > 0 && status < 1000);
        CHECK(strstr(out, "orbis-memory") != NULL);
        CHECK(strstr(out, names[i]) != NULL);
    }
}
#endif

TEST(orbis_sce_flexible_fixed_overwrite_preserves_neighbors)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t page = RL_ORBIS_PAGE;
    uint64_t io = scratch(), marker = 0xc001;
    CHECK(io != 0);
    CHECK_EQ(hle("sceKernelMapFlexibleMemory", io, 3 * page, 3, 0x80, 0, 0), 0);
    uint64_t base = rl_orbis_ld64(io), middle = base + page;
    for (uint64_t at = base; at < base + 3 * page; at += page)
        CHECK(rl_orbis_write(at, &marker, sizeof marker));
    CHECK(rl_orbis_write(io, &middle, sizeof middle));
    CHECK_EQ((uint32_t)hle("sceKernelMapFlexibleMemory", io, page, 3, 0x90, 0, 0), 0x8002000cu);
    CHECK_EQ(rl_orbis_ld64(middle), marker);
    CHECK_EQ(rl_orbis_ld64(io), middle);
    CHECK_EQ(hle("sceKernelMapFlexibleMemory", io, page, 3, 0x10, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(io), middle);
    CHECK_EQ(rl_orbis_ld64(middle), 0);
    CHECK_EQ(rl_orbis_ld64(base), marker);
    CHECK_EQ(rl_orbis_ld64(base + 2 * page), marker);
    CHECK_EQ(hle("sceKernelVirtualQuery", middle, 0, io + 32, 72, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(io + 32), middle);
    CHECK_EQ(rl_orbis_ld64(io + 40), middle + page);
    CHECK_EQ(H2("sceKernelMunmap", base, 3 * page), 0);
    CHECK_EQ(hle("sceKernelMapFlexibleMemory", io, page, 3, 0x90, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(io), middle);
    CHECK_EQ((uint32_t)hle("sceKernelMapFlexibleMemory", middle + page - 4, page, 3, 0, 0, 0), 0x8002000eu);
    CHECK_EQ(H2("sceKernelMunmap", middle, page), 0);
}

#ifndef _WIN32
static int reserved_range_query(void *arg)
{
    const char *name = arg;
    g_c = boot(NULL);
    if (!g_c)
        return 91;
    uint64_t io = scratch();
    if (!io || H6("sceKernelReserveVirtualRange", io, RL_ORBIS_PAGE, 0, 0, 0, 0))
        return 92;
    uint64_t addr = rl_orbis_ld64(io);
    if (!strcmp(name, "sceKernelVirtualQuery"))
        H6(name, addr, 0, io + 32, 72, 0, 0);
    else
        H6(name, addr, io + 8, io + 16, io + 24, 0, 0);
    return 93;
}

TEST(orbis_ps5_reserved_range_queries_record_the_named_stop)
{
    char vquery[] = "sceKernelVirtualQuery", protection[] = "sceKernelQueryMemoryProtection";
    char *const names[] = { vquery, protection };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i) {
        char out[4096];
        CHECK_EQ(in_child(reserved_range_query, names[i], out, sizeof out), 70);
        CHECK(strstr(out, names[i]) != NULL);
        CHECK(strstr(out, "reserved range") != NULL);
    }
}

static int unsupported_memory_call(void *arg)
{
    const char *name = arg;
    g_c = boot(NULL);
    if (!g_c)
        return 0;
    uint64_t io = scratch();
    if (!strcmp(name, "sceKernelMapFlexibleMemory"))
        hle(name, io, RL_ORBIS_PAGE, 3, 0x400000, 0, 0);
    else if (!strcmp(name, "sceKernelMapNamedFlexibleMemory")) {
        const char long_name[] = "01234567890123456789012345678901";
        if (rl_orbis_write(io + 128, long_name, sizeof long_name))
            hle(name, io, RL_ORBIS_PAGE, 3, 0, io + 128, 0);
    } else if (!strcmp(name, "sceKernelMprotect"))
        H3(name, DATA, RL_ORBIS_PAGE, 3);
    else
        hle(name, DATA, 2, io, 72, 0, 0);
    return 0;
}

TEST(orbis_sce_flexible_rejects_unsupported_flags_backing_and_query_modes)
{
    char flags[] = "sceKernelMapFlexibleMemory";
    char backing[] = "sceKernelMprotect";
    char mode[] = "sceKernelVirtualQuery";
    char long_name[] = "sceKernelMapNamedFlexibleMemory";
    char *const names[] = { flags, backing, mode, long_name };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        char out[4096];
        int st = in_child(unsupported_memory_call, names[i], out, sizeof out);
        CHECK(st > 0 && st < 1000);
        CHECK(strstr(out, "orbis-memory") != NULL);
        CHECK(strstr(out, names[i]) != NULL);
    }
}
#endif

TEST(orbis_mmap_munmap_and_madvise_follow_the_freebsd_calls)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t addr = H6("mmap", 0, 100, 3, RL_ORBIS_MAP_PRIVATE | RL_ORBIS_MAP_ANON, (uint64_t)-1, 0);
    CHECK(addr != (uint64_t)-1);
    CHECK_EQ(addr % RL_ORBIS_PAGE, 0);
    CHECK(rl_orbis_mapped(addr, RL_ORBIS_PAGE));
    CHECK(!rl_orbis_mapped(addr, RL_ORBIS_PAGE + 1));
    uint64_t z = 5;
    CHECK(rl_orbis_read(addr + 96, &z, 8));
    CHECK_EQ(z, 0);
    CHECK_EQ(H3("madvise", addr, 100, 4), 0);
    CHECK_EQ(H3("madvise", addr, 100, 99), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EINVAL);
    CHECK_EQ(H3("madvise", addr + 4 * RL_ORBIS_PAGE, 100, 4), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_ENOMEM);
    uint64_t fixed = H6("mmap", addr + 4 * RL_ORBIS_PAGE, 3 * RL_ORBIS_PAGE, 3, RL_ORBIS_MAP_PRIVATE | RL_ORBIS_MAP_ANON | RL_ORBIS_MAP_FIXED, (uint64_t)-1, 0);
    CHECK_EQ(fixed, addr + 4 * RL_ORBIS_PAGE);
    CHECK_EQ(H2("munmap", addr, 100), 0);
    CHECK(!rl_orbis_mapped(addr, 1));
    CHECK_EQ(H2("munmap", addr + 1, 100), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EINVAL);
    CHECK_EQ(H6("mmap", 0, 0, 3, RL_ORBIS_MAP_PRIVATE | RL_ORBIS_MAP_ANON, (uint64_t)-1, 0), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EINVAL);
    CHECK_EQ(H6("mmap", CODE, RL_ORBIS_PAGE, 3, RL_ORBIS_MAP_PRIVATE | RL_ORBIS_MAP_ANON | RL_ORBIS_MAP_FIXED, (uint64_t)-1, 0), (uint64_t)-1);
    CHECK_EQ(H2("munmap", CODE, RL_ORBIS_PAGE), (uint64_t)-1);
}

static int raw_vm_call(uint32_t nr, const uint64_t args[6])
{
    g_c->r[RL_X64_RAX] = nr;
    g_c->r[RL_X64_RDI] = args[0];
    g_c->r[RL_X64_RSI] = args[1];
    g_c->r[RL_X64_RDX] = args[2];
    g_c->r[RL_X64_R10] = args[3];
    g_c->r[RL_X64_R8] = args[4];
    g_c->r[RL_X64_R9] = args[5];
    g_c->cf = 1;
    return rl_x64_trap(g_c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL);
}

TEST(orbis_ps5_pipe_portable_poll)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const uint64_t p = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), records = p + 64, data = p + 128;
    CHECK(p != 0);
    CHECK(raw_io_result(687, p, 4, 0, 0, 0));
    uint32_t fd[2];
    CHECK(rl_orbis_read(p, fd, sizeof fd));
    const uint32_t pollfd[2] = { fd[0], 0xabcd0001 };
    CHECK(rl_orbis_write(records, pollfd, sizeof pollfd));
    CHECK(raw_io_result(209, records, 1, 0, 0, 0));
    CHECK_EQ(rl_orbis_ld64(records) >> 48, 0);
    CHECK(rl_orbis_write(data, "w", 1));
    CHECK(raw_io_result(4, fd[1], data, 1, 0, 1));
    const int64_t zero[2] = {0};
    CHECK(rl_orbis_write(p + 16, zero, sizeof zero));
    CHECK(raw_io_result(690, records, 1, p + 16, 0, 1));
    CHECK_EQ(rl_orbis_ld64(records) >> 48, 1);
    CHECK(raw_io_result(6, fd[1], 0, 0, 0, 0));
    CHECK(raw_io_result(209, records, 1, 0, 0, 1));
    CHECK_EQ(rl_orbis_ld64(records) >> 48, 0x11);
    CHECK(raw_io_result(6, fd[0], 0, 0, 0, 0));
}

TEST(orbis_ps5_pipe_portable_select)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const uint64_t p = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), rset = p + 32, wset = p + 48, tm = p + 64;
    CHECK(p != 0);
    CHECK(raw_io_result(687, p, 4, 0, 0, 0));
    uint32_t fd[2];
    CHECK(rl_orbis_read(p, fd, sizeof fd));
    CHECK(fd[0] < 64);
    const uint64_t bit = UINT64_C(1) << fd[0], zero[2] = {0};
    CHECK(rl_orbis_write(rset, &bit, sizeof bit));
    CHECK(rl_orbis_write(wset, &bit, sizeof bit));
    CHECK(rl_orbis_write(tm, zero, sizeof zero));
    const uint64_t args[6] = { fd[0] + 1, rset, wset, 0, tm, 0 };
    CHECK_EQ(raw_vm_call(93, args), RL_OK);
    CHECK(!g_c->cf);
    CHECK_EQ(g_c->r[RL_X64_RAX], 1);
    CHECK_EQ(rl_orbis_ld64(rset), 0);
    CHECK_EQ(rl_orbis_ld64(wset), bit);
    CHECK(raw_io_result(6, fd[1], 0, 0, 0, 0));
    CHECK(rl_orbis_write(rset, &bit, sizeof bit));
    CHECK_EQ(raw_vm_call(522, args), RL_OK);
    CHECK(!g_c->cf);
    CHECK_EQ(g_c->r[RL_X64_RAX], 2);
    CHECK_EQ(rl_orbis_ld64(rset), bit);
    CHECK_EQ(rl_orbis_ld64(wset), bit);
    CHECK(raw_io_result(6, fd[0], 0, 0, 0, 0));
}

typedef struct portable_pipe_wait {
    rl_orbis_call producer;
    bool watching;
    int64_t count;
} portable_pipe_wait;

static void *portable_pipe_produce(void *arg)
{
    portable_pipe_wait *p = arg;
    const uint64_t start = rl_clock_ns();
    while (!rl_orbis_pipe_readiness_waiters() && rl_clock_ns() - start < UINT64_C(500000000))
        rl_host_yield();
    p->watching = rl_orbis_pipe_readiness_waiters() == 1;
    if (p->watching)
        p->count = rl_orbis_sys_transfer(&p->producer, true, false, false);
    return NULL;
}

TEST(orbis_ps5_pipe_portable_wait)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const uint64_t p = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), records = p + 64, data = p + 128;
    CHECK(p != 0);
    CHECK(raw_io_result(687, p, 4, 0, 0, 0));
    uint32_t fd[2];
    CHECK(rl_orbis_read(p, fd, sizeof fd));
    const uint32_t pollfd[2] = { fd[0], 0xaaaa0001 };
    CHECK(rl_orbis_write(records, pollfd, sizeof pollfd));
    CHECK(rl_orbis_write(data, "r", 1));
    portable_pipe_wait gate = { .producer.a = { fd[1], data, 1 }, .count = -1 };
    pthread_t peer;
    CHECK_EQ(pthread_create(&peer, NULL, portable_pipe_produce, &gate), 0);
    const bool ready = raw_io_result(209, records, 1, 2000, 0, 1);
    CHECK_EQ(pthread_join(peer, NULL), 0);
    CHECK(ready);
    CHECK(gate.watching);
    CHECK_EQ(gate.count, 1);
    CHECK_EQ(rl_orbis_ld64(records) >> 48, 1);
    CHECK(raw_io_result(3, fd[0], data + 8, 1, 0, 1));
    CHECK_EQ(rl_orbis_ld64(data + 8) & 255, 'r');
    const uint64_t start = rl_clock_ns();
    CHECK(raw_io_result(209, records, 1, 75, 0, 0));
    CHECK(rl_clock_ns() - start >= UINT64_C(65000000));
    CHECK_EQ(rl_orbis_ld64(records) >> 48, 0);
    CHECK(raw_io_result(6, fd[0], 0, 0, 0, 0));
    CHECK(raw_io_result(6, fd[1], 0, 0, 0, 0));
}

#ifndef _WIN32
TEST(orbis_ps5_pipe_poll_read_write_hup)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const uint64_t p = scratch(), fds_out = p + 32, data = p + 64;
    CHECK(raw_io_result(687, fds_out, 4, 0, 0, 0));
    uint32_t fd[2];
    CHECK(rl_orbis_read(fds_out, fd, sizeof fd));
    uint32_t pollfd[2] = { fd[0], 5 };
    CHECK(rl_orbis_write(p, pollfd, sizeof pollfd));
    CHECK(raw_io_result(209, p, 1, 0, 0, 1));
    CHECK_EQ(rl_orbis_ld64(p) >> 48, 4);
    CHECK(rl_orbis_write(data, "x", 1));
    CHECK(raw_io_result(4, fd[1], data, 1, 0, 1));
    CHECK(raw_io_result(209, p, 1, 0, 0, 1));
    CHECK_EQ(rl_orbis_ld64(p) >> 48, 5);
    CHECK(raw_io_result(6, fd[1], 0, 0, 0, 0));
    CHECK(raw_io_result(209, p, 1, 0, 0, 1));
    CHECK_EQ(rl_orbis_ld64(p) >> 48, 0x11);
    CHECK(raw_io_result(3, fd[0], data, 1, 0, 1));
    CHECK(raw_io_result(209, p, 1, 0, 0, 1));
    CHECK_EQ(rl_orbis_ld64(p) >> 48, 0x11);
    pollfd[1] = 0x2001;
    CHECK(rl_orbis_write(p, pollfd, sizeof pollfd));
    CHECK(raw_io_result(209, p, 1, 0, 0, 0));
    CHECK_EQ(rl_orbis_ld64(p) >> 48, 0);
    CHECK(raw_io_result(6, fd[0], 0, 0, 0, 0));
}

TEST(orbis_ps5_pipe_select_read_write_exception)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const uint64_t p = scratch(), fds_out = p + 32, timeout = p + 64, data = p + 96;
    CHECK(raw_io_result(687, fds_out, 4, 0, 0, 0));
    uint32_t fd[2];
    CHECK(rl_orbis_read(fds_out, fd, sizeof fd));
    CHECK(fd[0] < 64);
    const uint64_t bit = UINT64_C(1) << fd[0], sets[3] = { bit, bit, bit }, zero[2] = { 0, 0 };
    const uint64_t args[6] = { fd[0] + 1, p, p + 8, p + 16, timeout };
    CHECK(rl_orbis_write(timeout, zero, sizeof zero));
    CHECK(rl_orbis_write(p, sets, sizeof sets));
    CHECK_EQ(raw_vm_call(93, args), RL_OK);
    CHECK(!g_c->cf);
    CHECK_EQ(g_c->r[RL_X64_RAX], 1);
    CHECK_EQ(rl_orbis_ld64(p), 0);
    CHECK_EQ(rl_orbis_ld64(p + 8), bit);
    CHECK_EQ(rl_orbis_ld64(p + 16), 0);
    CHECK(rl_orbis_write(data, "x", 1));
    CHECK(raw_io_result(4, fd[1], data, 1, 0, 1));
    CHECK(raw_io_result(6, fd[1], 0, 0, 0, 0));
    CHECK(rl_orbis_write(p, sets, sizeof sets));
    CHECK_EQ(raw_vm_call(93, args), RL_OK);
    CHECK(!g_c->cf);
    CHECK_EQ(g_c->r[RL_X64_RAX], 2);
    CHECK_EQ(rl_orbis_ld64(p), bit);
    CHECK_EQ(rl_orbis_ld64(p + 8), bit);
    CHECK_EQ(rl_orbis_ld64(p + 16), 0);
    CHECK(raw_io_result(6, fd[0], 0, 0, 0, 0));
}
static void *pipe_readiness_producer(void *arg)
{
    rl_orbis_call *call = arg;
    rl_sleep_ns(30000000);
    return (void *)(uintptr_t)(rl_orbis_sys_transfer(call, true, false, false) == 1);
}

TEST(orbis_ps5_pipe_readiness_mixes_host_and_guest)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const uint64_t p = scratch(), fds_out = p + 32, timeout = p + 64, data = p + 96;
    CHECK(raw_io_result(687, fds_out, 4, 0, 0, 0));
    uint32_t fd[2];
    CHECK(rl_orbis_read(fds_out, fd, sizeof fd));
    int h[2];
    CHECK_EQ(pipe(h), 0);
    const int host = rl_orbis_fd_install(h[0], false, NULL, NULL);
    CHECK(host >= 3 && host < 64 && fd[0] < 64);
    const uint32_t pollfds[4] = { (uint32_t)host, 1, fd[0], 1 };
    CHECK(rl_orbis_write(p, pollfds, sizeof pollfds));
    CHECK(rl_orbis_write(data, "a", 1));
    rl_orbis_call producer = { .a = { fd[1], data, 1 } };
    pthread_t worker;
    CHECK_EQ(pthread_create(&worker, NULL, pipe_readiness_producer, &producer), 0);
    const uint64_t start = rl_clock_ns();
    const bool ready = raw_io_result(209, p, 2, 2000, 0, 1);
    const uint64_t elapsed = rl_clock_ns() - start;
    void *worked;
    CHECK_EQ(pthread_join(worker, &worked), 0);
    CHECK_EQ((uintptr_t)worked, 1);
    CHECK(ready);
    CHECK(elapsed < UINT64_C(1500000000));
    CHECK_EQ(rl_orbis_ld64(p) >> 48, 0);
    CHECK_EQ(rl_orbis_ld64(p + 8) >> 48, 1);
    CHECK_EQ(write(h[1], "b", 1), 1);
    CHECK(raw_io_result(209, p, 2, 0, 0, 2));
    CHECK_EQ(rl_orbis_ld64(p) >> 48, 1);
    CHECK_EQ(rl_orbis_ld64(p + 8) >> 48, 1);
    const uint64_t mask = (UINT64_C(1) << host) | (UINT64_C(1) << fd[0]), zero[2] = { 0, 0 };
    const uint64_t args[6] = { (uint64_t)host + 1, p, 0, 0, timeout };
    CHECK(rl_orbis_write(p, &mask, sizeof mask));
    CHECK(rl_orbis_write(timeout, zero, sizeof zero));
    CHECK_EQ(raw_vm_call(93, args), RL_OK);
    CHECK(!g_c->cf);
    CHECK_EQ(g_c->r[RL_X64_RAX], 2);
    CHECK_EQ(rl_orbis_ld64(p), mask);
    CHECK_EQ(close(h[1]), 0);
    CHECK_EQ(rl_orbis_fd_close(host), 0);
    CHECK_EQ(rl_orbis_fd_close((int)fd[0]), 0);
    CHECK_EQ(rl_orbis_fd_close((int)fd[1]), 0);
}
typedef struct pipe_poll_drain {
    void *end;
    rl_orbis_call input, output;
    atomic_bool drain;
    bool watching, saw_data, saw_drain;
    int64_t read_count, write_count;
} pipe_poll_drain;

static void pipe_poll_force_drain(void *arg)
{
    pipe_poll_drain *gate = arg;
    if (atomic_load(&gate->drain))
        return;
    gate->saw_data = (rl_orbis_pipe_ready(gate->end) & RL_ORBIS_PIPE_READ) != 0;
    atomic_store(&gate->drain, true);
    const uint64_t start = rl_clock_ns();
    while ((rl_orbis_pipe_ready(gate->end) & RL_ORBIS_PIPE_READ) && rl_clock_ns() - start < UINT64_C(2000000000))
        rl_host_yield();
    gate->saw_drain = !(rl_orbis_pipe_ready(gate->end) & RL_ORBIS_PIPE_READ);
}

static void *pipe_poll_drain_reader(void *arg)
{
    pipe_poll_drain *gate = arg;
    const uint64_t start = rl_clock_ns();
    while (!atomic_load(&gate->drain) && rl_clock_ns() - start < UINT64_C(2000000000))
        rl_host_yield();
    if (atomic_load(&gate->drain))
        gate->read_count = rl_orbis_sys_transfer(&gate->input, false, false, false);
    return NULL;
}

static void *pipe_poll_drain_writer(void *arg)
{
    pipe_poll_drain *gate = arg;
    const uint64_t start = rl_clock_ns();
    while (!rl_orbis_pipe_readiness_waiters() && rl_clock_ns() - start < UINT64_C(2000000000))
        rl_host_yield();
    gate->watching = rl_orbis_pipe_readiness_waiters() == 1;
    if (gate->watching) {
        rl_orbis_pipe_watch observer = { .notify = pipe_poll_force_drain, .userdata = gate, .endpoint = gate->end };
        rl_orbis_pipe_watch_set(&observer, true);
        gate->write_count = rl_orbis_sys_transfer(&gate->output, true, false, false);
        rl_orbis_pipe_watch_set(&observer, false);
    }
    return NULL;
}

TEST(orbis_ps5_pipe_poll_timeout_after_peer_drains)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    const uint64_t p = scratch(), payload = p + 32, out = p + 64;
    CHECK(raw_io_result(687, p, 4, 0, 0, 0));
    uint32_t fd[2];
    CHECK(rl_orbis_read(p, fd, sizeof fd));
    const uint32_t pollfd[2] = { fd[0], 0xbeef0001 };
    CHECK(rl_orbis_write(p, pollfd, sizeof pollfd));
    CHECK(rl_orbis_write(payload, "q", 1));
    pipe_poll_drain gate = { .end = rl_orbis_pipe_pin((int)fd[0]),
        .input.a = { fd[0], out, 1 }, .output.a = { fd[1], payload, 1 },
        .read_count = -1, .write_count = -1 };
    atomic_init(&gate.drain, false);
    CHECK(gate.end != NULL);
    pthread_t reader, writer;
    CHECK_EQ(pthread_create(&reader, NULL, pipe_poll_drain_reader, &gate), 0);
    CHECK_EQ(pthread_create(&writer, NULL, pipe_poll_drain_writer, &gate), 0);
    const uint64_t start = rl_clock_ns();
    const bool timed_out = raw_io_result(209, p, 1, 500, 0, 0);
    const uint64_t elapsed = rl_clock_ns() - start;
    CHECK_EQ(pthread_join(writer, NULL), 0);
    CHECK_EQ(pthread_join(reader, NULL), 0);
    rl_orbis_pipe_put(gate.end);
    CHECK(gate.watching && gate.saw_data && gate.saw_drain);
    CHECK_EQ(gate.write_count, 1);
    CHECK_EQ(gate.read_count, 1);
    CHECK_EQ(rl_orbis_ld64(out) & 255, 'q');
    CHECK(timed_out);
    CHECK(elapsed >= UINT64_C(475000000));
    CHECK_EQ(rl_orbis_ld64(p) >> 48, 0);
    CHECK_EQ(rl_orbis_pipe_readiness_waiters(), 0);
    CHECK(raw_io_result(6, fd[0], 0, 0, 0, 0));
    CHECK(raw_io_result(6, fd[1], 0, 0, 0, 0));
}
#endif

static void raw_vm_mapping_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = H6("mmap", 0, 3 * RL_ORBIS_PAGE, 3,
                          RL_ORBIS_MAP_PRIVATE | RL_ORBIS_MAP_ANON, UINT64_MAX, 0);
    CHECK(p != UINT64_MAX);
    const uint64_t mid = p + RL_ORBIS_PAGE;
    const uint64_t invalid_protect[6] = { mid, UINT64_MAX, RL_ORBIS_PROT_READ };
    CHECK_EQ(raw_vm_call(74, invalid_protect), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EINVAL);
    const uint64_t read_only[6] = { mid, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ };
    CHECK_EQ(raw_vm_call(74, read_only), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 0);
    CHECK(rl_orbis_guest_accessible(mid, 1, RL_VM_R));
    CHECK(!rl_orbis_guest_accessible(mid, 1, RL_VM_W));
    CHECK(rl_orbis_guest_accessible(p, 1, RL_VM_W));
    CHECK(rl_orbis_guest_accessible(mid + RL_ORBIS_PAGE, 1, RL_VM_W));
    raw_process_call(73, mid, 1, false, 0);
    raw_process_call(73, mid, 1, false, 0);
    raw_process_call(73, mid, 0, true, RL_ORBIS_EINVAL);
    CHECK(!rl_orbis_mapped(mid, 1));
    CHECK(rl_orbis_mapped(mid + RL_ORBIS_PAGE, 1));
    const uint64_t fixed[6] = { mid, 1, 3,
        RL_ORBIS_MAP_PRIVATE | RL_ORBIS_MAP_ANON | RL_ORBIS_MAP_FIXED, UINT64_MAX, 0 };
    CHECK_EQ(raw_vm_call(477, fixed), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], mid);
    CHECK(rl_orbis_guest_accessible(mid, 1, RL_VM_W));
    CHECK_EQ(rl_orbis_ld64(mid), 0);
}

TEST(orbis_ps4_raw_vm_mapping_contract) { raw_vm_mapping_contract(false); }
TEST(orbis_ps5_raw_vm_mapping_contract) { raw_vm_mapping_contract(true); }

static void raw_vm_msync_private(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = H6("mmap", 0, 2 * RL_ORBIS_PAGE, 3,
                         RL_ORBIS_MAP_PRIVATE | RL_ORBIS_MAP_ANON, UINT64_MAX, 0);
    CHECK(p != UINT64_MAX);
    CHECK(rl_orbis_write(p, "z", 1));
    const uint64_t sync[6] = { p, 0, 0 };
    CHECK_EQ(raw_vm_call(65, sync), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 0);
    const uint64_t async[6] = { p + 1, 1, 1 };
    CHECK_EQ(raw_vm_call(65, async), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 0);
    char byte = 0;
    CHECK(rl_orbis_read(p, &byte, 1));
    CHECK_EQ(byte, 'z');
    const uint64_t invalid_flags[6] = { p, 1, 3 };
    CHECK_EQ(raw_vm_call(65, invalid_flags), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EINVAL);
    raw_process_call(73, p + RL_ORBIS_PAGE, 1, false, 0);
    const uint64_t gap[6] = { p, 2 * RL_ORBIS_PAGE, 0 };
    CHECK_EQ(raw_vm_call(65, gap), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], ps5 ? RL_ORBIS_ENOMEM : RL_ORBIS_EINVAL);
}

TEST(orbis_ps4_raw_vm_msync_private) { raw_vm_msync_private(false); }
TEST(orbis_ps5_raw_vm_msync_private) { raw_vm_msync_private(true); }

static void raw_vm_mmap_excl(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t flags = RL_ORBIS_MAP_PRIVATE | RL_ORBIS_MAP_ANON;
    const uint64_t p = H6("mmap", 0, 2 * RL_ORBIS_PAGE, 3, flags, UINT64_MAX, 0);
    CHECK(p != UINT64_MAX);
    CHECK(rl_orbis_write(p, "z", 1));
    raw_process_call(73, p + RL_ORBIS_PAGE, 1, false, 0);
    const uint64_t place[6] = { p + RL_ORBIS_PAGE, 1, 3, flags | RL_ORBIS_MAP_FIXED | 0x4000, UINT64_MAX, 0 };
    if (!ps5) {
        CHECK(raw_vm_call(477, place) != RL_OK);
        CHECK(!rl_orbis_mapped(p + RL_ORBIS_PAGE, 1));
        return;
    }
    CHECK_EQ(raw_vm_call(477, place), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], p + RL_ORBIS_PAGE);
    CHECK_EQ(rl_orbis_ld64(p + RL_ORBIS_PAGE), 0);
    const uint64_t overlap[6] = { p, 1, 3, flags | RL_ORBIS_MAP_FIXED | 0x4000, UINT64_MAX, 0 };
    CHECK_EQ(raw_vm_call(477, overlap), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_ENOMEM);
    char byte = 0;
    CHECK(rl_orbis_read(p, &byte, 1));
    CHECK_EQ(byte, 'z');
    const uint64_t no_fixed[6] = { 0, 1, 3, flags | 0x4000, UINT64_MAX, 0 };
    CHECK_EQ(raw_vm_call(477, no_fixed), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EINVAL);
}

TEST(orbis_ps4_raw_vm_mmap_excl) { raw_vm_mmap_excl(false); }
TEST(orbis_ps5_raw_vm_mmap_excl) { raw_vm_mmap_excl(true); }

static void raw_vm_file_read_protect(bool ps5)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-vm-file-protectXXXXXX"));
    char path[PATH_MAX + 32];
    snprintf(path, sizeof path, "%s/two-pages", dir.path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fputc('a', f), 'a');
    CHECK_EQ(fseek(f, RL_ORBIS_PAGE, SEEK_SET), 0);
    CHECK_EQ(fputc('b', f), 'b');
    CHECK_EQ(fclose(f), 0);
    g_c = boot_profile(dir.path, ps5);
    CHECK(g_c != NULL);
    const uint64_t s = scratch();
    CHECK(rl_orbis_write(s, "/app0/two-pages", sizeof "/app0/two-pages"));
    CHECK(raw_io_result(5, s, 0, 0, 0, 3));
    const uint64_t map[6] = { 0, 2 * RL_ORBIS_PAGE, RL_ORBIS_PROT_READ, RL_ORBIS_MAP_PRIVATE, 3, 0 };
    CHECK_EQ(raw_vm_call(477, map), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    const uint64_t base = g_c->r[RL_X64_RAX], second = base + RL_ORBIS_PAGE;
    CHECK(raw_io_result(6, 3, 0, 0, 0, 0));
    uint8_t byte;
    CHECK(rl_orbis_read(second, &byte, 1));
    CHECK_EQ(byte, 'b');
    const uint64_t deny[6] = { second, 1, 0 };
    CHECK_EQ(raw_vm_call(74, deny), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK(!rl_orbis_guest_accessible(second, 1, RL_VM_R));
    CHECK(rl_orbis_guest_accessible(base, 1, RL_VM_R));
    const uint64_t recover[6] = { second, 1, RL_ORBIS_PROT_READ };
    CHECK_EQ(raw_vm_call(74, recover), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK(rl_orbis_guest_accessible(second, 1, RL_VM_R));
    CHECK(!rl_orbis_guest_accessible(second, 1, RL_VM_W));
    CHECK(rl_orbis_read(second, &byte, 1));
    CHECK_EQ(byte, 'b');
    raw_process_call(73, base, 2 * RL_ORBIS_PAGE, false, 0);
    CHECK(!rl_orbis_mapped(base, 1));
    CHECK(!rl_orbis_mapped(second, 1));
}

TEST(orbis_ps4_raw_vm_file_read_protect) { raw_vm_file_read_protect(false); }
TEST(orbis_ps5_raw_vm_file_read_protect) { raw_vm_file_read_protect(true); }

static void raw_vm_unmap_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = H6("mmap", 0, 2 * RL_ORBIS_PAGE, 3,
                          RL_ORBIS_MAP_PRIVATE | RL_ORBIS_MAP_ANON, UINT64_MAX, 0);
    CHECK(p != UINT64_MAX);
    raw_process_call(73, p, 0, true, RL_ORBIS_EINVAL);
    raw_process_call(73, p, UINT64_MAX, true, RL_ORBIS_EINVAL);
    raw_process_call(73, p, 1, false, 0);
    CHECK(!rl_orbis_mapped(p, 1));
    CHECK(rl_orbis_mapped(p + RL_ORBIS_PAGE, 1));
    raw_process_call(73, p, RL_ORBIS_PAGE, false, 0);
}

TEST(orbis_ps4_raw_vm_unmap_contract) { raw_vm_unmap_contract(false); }
TEST(orbis_ps5_raw_vm_unmap_contract) { raw_vm_unmap_contract(true); }

TEST(orbis_ps5_raw_vm_indirect_mmap_reads_file_offset)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-vm-offsetXXXXXX"));
    char path[PATH_MAX + 32];
    snprintf(path, sizeof path, "%s/two-pages", dir.path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fputc('a', f), 'a');
    CHECK_EQ(fseek(f, RL_ORBIS_PAGE, SEEK_SET), 0);
    CHECK_EQ(fputc('b', f), 'b');
    CHECK_EQ(fclose(f), 0);
    g_c = boot_profile(dir.path, true);
    CHECK(g_c != NULL);
    const uint64_t s = scratch(), sp = g_c->r[RL_X64_RSP];
    CHECK(rl_orbis_write(s, "/app0/two-pages", sizeof "/app0/two-pages"));
    const uint64_t fd = H3("open", s, 0, 0);
    CHECK(fd >= 3 && fd < 1024);
    const uint64_t args[6] = { 477, 0, 1, RL_ORBIS_PROT_READ, RL_ORBIS_MAP_PRIVATE, fd };
    const uint64_t frame[2] = { 0, RL_ORBIS_PAGE };
    CHECK(rl_orbis_write(s + 64, frame, sizeof frame));
    g_c->r[RL_X64_RSP] = UINT64_MAX;
    CHECK_EQ(raw_vm_call(198, args), RL_OK);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EFAULT);
    g_c->r[RL_X64_RSP] = s + 64;
    CHECK_EQ(raw_vm_call(198, args), RL_OK);
    g_c->r[RL_X64_RSP] = sp;
    CHECK_EQ(g_c->cf, 0);
    const uint64_t mapped = g_c->r[RL_X64_RAX];
    uint8_t byte = 0;
    CHECK(rl_orbis_read(mapped, &byte, 1));
    CHECK_EQ(byte, 'b');
    CHECK_EQ(H1("close", fd), 0);
}

static void raw_confined_path_contract(bool ps5, bool do_stat)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-raw-pathXXXXXX"));
    char host[PATH_MAX + 32];
    snprintf(host, sizeof host, "%s/payload", dir.path);
    FILE *f = fopen(host, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fwrite("abc", 1, 3, f), 3);
    CHECK_EQ(fclose(f), 0);
    g_c = boot_profile(dir.path, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch(), out = p + 129;
    CHECK(rl_orbis_write(p, "/app0/payload", sizeof "/app0/payload"));
    rl_orbis_set_errno(RL_ORBIS_EEXIST);
    if (do_stat) {
        const uint8_t guard = 0x5a;
        CHECK(rl_orbis_write(out - 1, &guard, 1));
        CHECK(rl_orbis_write(out + 120, &guard, 1));
        CHECK(raw_io_result(188, p, out, 0, 0, 0));
        CHECK_EQ(rl_orbis_ld64(out + 72), 3);
        uint8_t byte;
        CHECK(rl_orbis_read(out - 1, &byte, 1));
        CHECK_EQ(byte, guard);
        CHECK(rl_orbis_read(out + 120, &byte, 1));
        CHECK_EQ(byte, guard);
        CHECK(raw_io_result(188, p, CODE, 0, 0, -RL_ORBIS_EFAULT));
        CHECK(raw_io_result(188, 0, out, 0, 0, -RL_ORBIS_EFAULT));
    } else {
        g_c->r[RL_X64_RAX] = 5;
        g_c->r[RL_X64_RDI] = p;
        g_c->r[RL_X64_RSI] = UINT64_C(0xfeedbeef00000000);
        g_c->r[RL_X64_RDX] = 0;
        g_c->cf = 1;
        CHECK_EQ(rl_x64_trap(g_c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL), RL_OK);
        CHECK_EQ(g_c->cf, 0);
        const uint64_t fd = g_c->r[RL_X64_RAX];
        CHECK(fd >= 3 && fd < 1024);
        CHECK(raw_io_result(3, fd, out, 3, 0, 3));
        char got[3];
        CHECK(rl_orbis_read(out, got, sizeof got));
        CHECK(!memcmp(got, "abc", sizeof got));
        CHECK(raw_io_result(6, fd, 0, 0, 0, 0));
        CHECK(raw_io_result(5, 0, 0, 0, 0, -RL_ORBIS_EFAULT));
    }
    CHECK(rl_orbis_write(p, "/app0/missing", sizeof "/app0/missing"));
    CHECK(raw_io_result(do_stat ? 188 : 5, p, do_stat ? out : 0, 0, 0, -RL_ORBIS_ENOENT));
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EEXIST);
}

TEST(orbis_ps4_raw_confined_path_open) { raw_confined_path_contract(false, false); }
TEST(orbis_ps5_raw_confined_path_open) { raw_confined_path_contract(true, false); }
TEST(orbis_ps4_raw_confined_path_stat) { raw_confined_path_contract(false, true); }
TEST(orbis_ps5_raw_confined_path_stat) { raw_confined_path_contract(true, true); }

#ifndef _WIN32
static void raw_open_status_flags(bool ps5)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-statusXXXXXX"));
    char host[PATH_MAX + 32];
    snprintf(host, sizeof host, "%s/data", dir.path);
    FILE *f = fopen(host, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fclose(f), 0);
    g_c = boot_profile(dir.path, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch();
    const char *paths[] = { "/app0/data", "/app0" };
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(rl_orbis_write(p, paths[i], strlen(paths[i]) + 1));
        for (unsigned flags = 0; flags <= 4; flags += 4) {
            CHECK(raw_io_result(5, p, flags | 0x100000, 0, 0, 3));
            CHECK(raw_io_result(92, 3, 3, 0, 0, flags));
            CHECK(raw_io_result(92, 3, 1, 0, 0, 1));
            CHECK(raw_io_result(6, 3, 0, 0, 0, 0));
        }
    }
}

TEST(orbis_ps4_raw_open_status_flags) { raw_open_status_flags(false); }
TEST(orbis_ps5_raw_open_status_flags) { raw_open_status_flags(true); }
#endif

static void raw_open_path_refusals(bool ps5)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-refusalsXXXXXX"));
#ifndef _WIN32
    char host[PATH_MAX + 32];
    snprintf(host, sizeof host, "%s/link", dir.path);
    CHECK_EQ(symlink("/not-mounted", host), 0);
#endif
    g_c = boot_profile(dir.path, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch(), out = p + 128;
    CHECK(rl_orbis_write(p, "/app0", sizeof "/app0"));
    CHECK(raw_io_result(5, p, 0x40000000, 0, 0, -RL_ORBIS_EINVAL));
    const struct { const char *path; int error; } cases[] = {
        { "/not-mounted", RL_ORBIS_ENOENT },
        { "/app0-lookalike", RL_ORBIS_ENOENT },
        { "app0", RL_ORBIS_ENOENT },
        { "/app0/../app0", RL_ORBIS_EACCES },
#ifndef _WIN32
        { "/app0/link", 62 },
#endif
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        CHECK(rl_orbis_write(p, cases[i].path, strlen(cases[i].path) + 1));
        CHECK(raw_io_result(5, p, 0, 0, 0, -cases[i].error));
        CHECK(raw_io_result(188, p, out, 0, 0, -cases[i].error));
    }
    const uint64_t hidden = H6("mmap", 0, RL_ORBIS_PAGE, 3, RL_ORBIS_MAP_PRIVATE | RL_ORBIS_MAP_ANON, (uint64_t)-1, 0);
    CHECK(hidden != (uint64_t)-1);
    CHECK(rl_orbis_write(hidden, "/app0", sizeof "/app0"));
    CHECK_EQ(rl_orbis_protect(hidden, RL_ORBIS_PAGE, 0), 0);
    CHECK(raw_io_result(5, hidden, 0, 0, 0, -RL_ORBIS_EFAULT));
    CHECK(raw_io_result(188, hidden, out, 0, 0, -RL_ORBIS_EFAULT));
}

TEST(orbis_ps4_raw_open_path_refusals) { raw_open_path_refusals(false); }
TEST(orbis_ps5_raw_open_path_refusals) { raw_open_path_refusals(true); }

#ifndef _WIN32
static void raw_path_symlink_contract(bool ps5, bool do_stat)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-symlinkXXXXXX"));
    char host[PATH_MAX + 32];
    snprintf(host, sizeof host, "%s/sub", dir.path);
    CHECK_EQ(mkdir(host, 0700), 0);
    snprintf(host, sizeof host, "%s/sub/data", dir.path);
    FILE *f = fopen(host, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fwrite("link-data", 1, 9, f), 9);
    CHECK_EQ(fclose(f), 0);
    snprintf(host, sizeof host, "%s/link", dir.path);
    CHECK_EQ(symlink("sub/data", host), 0);
    snprintf(host, sizeof host, "%s/alias", dir.path);
    CHECK_EQ(symlink("sub", host), 0);
    snprintf(host, sizeof host, "%s/absolute", dir.path);
    CHECK_EQ(symlink("/app0/sub/data", host), 0);
    snprintf(host, sizeof host, "%s/sub/sibling", dir.path);
    CHECK_EQ(symlink("../link", host), 0);
    snprintf(host, sizeof host, "%s/loop", dir.path);
    CHECK_EQ(symlink("loop", host), 0);
    for (unsigned i = 1; i <= 33; ++i) {
        char target[16];
        if (i == 1)
            memcpy(target, "sub/data", sizeof "sub/data");
        else
            snprintf(target, sizeof target, "chain%u", i - 1);
        snprintf(host, sizeof host, "%s/chain%u", dir.path, i);
        CHECK_EQ(symlink(target, host), 0);
    }
    g_c = boot_profile(dir.path, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch(), out = p + 128;
    const char *paths[] = { "/app0/link", "/app0/alias/data", "/app0/absolute" };
    for (unsigned i = 0; i < sizeof paths / sizeof paths[0]; ++i) {
        CHECK(rl_orbis_write(p, paths[i], strlen(paths[i]) + 1));
        if (do_stat) {
            CHECK(raw_io_result(188, p, out, 0, 0, 0));
            CHECK_EQ(rl_orbis_ld64(out + 72), 9);
        } else {
            CHECK(raw_io_result(5, p, 0, 0, 0, 3));
            CHECK(raw_io_result(3, 3, out, 9, 0, 9));
            char got[9];
            CHECK(rl_orbis_read(out, got, sizeof got));
            CHECK(!memcmp(got, "link-data", sizeof got));
            CHECK(raw_io_result(6, 3, 0, 0, 0, 0));
        }
    }
    const unsigned nr = do_stat ? 188 : 5;
    CHECK(rl_orbis_write(p, "/app0/chain32", sizeof "/app0/chain32"));
    CHECK(raw_io_result(nr, p, do_stat ? out : 0, 0, 0, do_stat ? 0 : 3));
    if (!do_stat)
        CHECK(raw_io_result(6, 3, 0, 0, 0, 0));
    CHECK(rl_orbis_write(p, "/app0/chain33", sizeof "/app0/chain33"));
    CHECK(raw_io_result(nr, p, do_stat ? out : 0, 0, 0, -62));
    CHECK(rl_orbis_write(p, "/app0/sub/sibling", sizeof "/app0/sub/sibling"));
    CHECK(raw_io_result(nr, p, do_stat ? out : 0, 0, 0, -RL_ORBIS_EACCES));
    CHECK(rl_orbis_write(p, "/app0/loop", sizeof "/app0/loop"));
    CHECK(raw_io_result(nr, p, do_stat ? out : 0, 0, 0, -62));
    CHECK(rl_orbis_write(p, "/app0/link", sizeof "/app0/link"));
    CHECK(raw_io_result(5, p, 0x100, 0, 0, -62));
}

TEST(orbis_ps4_raw_path_symlink_open) { raw_path_symlink_contract(false, false); }
TEST(orbis_ps5_raw_path_symlink_open) { raw_path_symlink_contract(true, false); }
TEST(orbis_ps4_raw_path_symlink_stat) { raw_path_symlink_contract(false, true); }
TEST(orbis_ps5_raw_path_symlink_stat) { raw_path_symlink_contract(true, true); }
#endif

#if defined(__linux__) && defined(SYS_statx)
static void raw_file_birthtime(bool ps5)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-btimeXXXXXX"));
    char host[PATH_MAX + 32];
    snprintf(host, sizeof host, "%s/data", dir.path);
    FILE *f = fopen(host, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fclose(f), 0);
    struct statx st = { 0 };
    const bool known = syscall(SYS_statx, AT_FDCWD, host, 0, STATX_BTIME, &st) == 0 && (st.stx_mask & STATX_BTIME);
    g_c = boot_profile(dir.path, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch(), out = p + 128;
    CHECK(rl_orbis_write(p, "/app0/data", sizeof "/app0/data"));
    CHECK(raw_io_result(5, p, 0, 0, 0, 3));
    for (unsigned nr = 188; nr <= 189; ++nr) {
        CHECK(raw_io_result(nr, nr == 188 ? p : 3, out, 0, 0, 0));
        CHECK_EQ(rl_orbis_ld64(out + 104), known ? (uint64_t)st.stx_btime.tv_sec : 0);
        CHECK_EQ(rl_orbis_ld64(out + 112), known ? st.stx_btime.tv_nsec : 0);
    }
    CHECK(raw_io_result(6, 3, 0, 0, 0, 0));
}

TEST(orbis_ps4_raw_file_birthtime) { raw_file_birthtime(false); }
TEST(orbis_ps5_raw_file_birthtime) { raw_file_birthtime(true); }
#endif

#ifdef __linux__
static _Thread_local int g_open_swap;
int __real_openat(int dir, const char *name, int flags, ...);
int __wrap_openat(int dir, const char *name, int flags, ...);

int __wrap_openat(int dir, const char *name, int flags, ...)
{
    mode_t mode = 0;
    if ((flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE) {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, mode_t);
        va_end(args);
    }
    if (g_open_swap == 1 && !strcmp(name, "before-open"))
        g_open_swap = renameat(dir, "replacement", dir, name) ? -1 : 2;
    if (g_open_swap == 3 && !strcmp(name, "checked-leaf"))
        g_open_swap = renameat(dir, name, dir, "saved-leaf") ? -1 : 2;
    if (g_open_swap == 4 && !strcmp(name, "checked-leaf"))
        g_open_swap = renameat(dir, "saved-leaf", dir, name) ? -1 : 2;
    return __real_openat(dir, name, flags, mode);
}

static void raw_open_checks_identity(bool ps5)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-identityXXXXXX"));
    const char *names[] = { "before-open", "replacement" };
    for (unsigned i = 0; i < 2; ++i) {
        char host[PATH_MAX + 32];
        snprintf(host, sizeof host, "%s/%s", dir.path, names[i]);
        FILE *f = fopen(host, "wb");
        CHECK(f != NULL);
        CHECK_EQ(fputc('a' + i, f), 'a' + i);
        CHECK_EQ(fclose(f), 0);
    }
    g_c = boot_profile(dir.path, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch();
    CHECK(rl_orbis_write(p, "/app0/before-open", sizeof "/app0/before-open"));
    g_open_swap = 1;
    const bool rejected = raw_io_result(5, p, 0, 0, 0, -RL_ORBIS_EAGAIN);
    const int swap = g_open_swap;
    g_open_swap = 0;
    CHECK_EQ(swap, 2);
    CHECK(rejected);
    CHECK(raw_io_result(5, p, 0, 0, 0, 3));
    CHECK(raw_io_result(3, 3, p + 64, 1, 0, 1));
    char found;
    CHECK(rl_orbis_read(p + 64, &found, 1));
    CHECK_EQ(found, 'b');
    CHECK(raw_io_result(6, 3, 0, 0, 0, 0));
}

TEST(orbis_ps4_raw_open_checks_identity) { raw_open_checks_identity(false); }
TEST(orbis_ps5_raw_open_checks_identity) { raw_open_checks_identity(true); }

static void raw_open_create_race(bool checked_exists, bool exclusive)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-create-raceXXXXXX"));
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir.path), RL_SETTING_OK);
    rl_orbis_download_mount_configure("TEST00001", 1);
    const uint64_t p = scratch();
    const char *seed = checked_exists ? "/download0/checked-leaf" : "/download0/saved-leaf";
    CHECK(rl_orbis_write(p, seed, strlen(seed) + 1));
    CHECK(rl_orbis_write(p + 64, "held", 4));
    CHECK(raw_io_result(5, p, 0xa02, 0600, 0, 3));
    CHECK(raw_io_result(4, 3, p + 64, 4, 0, 4));
    CHECK(raw_io_result(6, 3, 0, 0, 0, 0));
    CHECK(rl_orbis_write(p, "/download0/checked-leaf", sizeof "/download0/checked-leaf"));
    g_open_swap = checked_exists ? 3 : 4;
    const int expected = checked_exists ? RL_ORBIS_ENOENT : exclusive ? RL_ORBIS_EEXIST : RL_ORBIS_EAGAIN;
    const bool result = raw_io_result(5, p, exclusive ? 0xe02 : 0x602, 0600, 0, -expected);
    const int swap = g_open_swap;
    g_open_swap = 0;
    CHECK_EQ(swap, 2);
    if (checked_exists) {
        CHECK(raw_io_result(188, p, p + 128, 0, 0, -RL_ORBIS_ENOENT));
        CHECK(rl_orbis_write(p, "/download0/saved-leaf", sizeof "/download0/saved-leaf"));
    }
    CHECK(raw_io_result(188, p, p + 128, 0, 0, 0));
    CHECK_EQ(rl_orbis_ld64(p + 128 + 72), 4);
    CHECK(result);
    rl_orbis_download_mount_configure(NULL, 0);
}

TEST(orbis_ps5_raw_open_create_race_removed) { raw_open_create_race(true, false); }
TEST(orbis_ps5_raw_open_create_race_appeared) { raw_open_create_race(false, false); }
TEST(orbis_ps5_raw_open_create_race_exclusive) { raw_open_create_race(false, true); }
#endif

#ifdef _WIN32
TEST(orbis_ps5_raw_win_open_ordinary_dispositions)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-win-openXXXXXX"));
    char save[PATH_MAX];
    CHECK(_fullpath(save, dir.path, sizeof save) != NULL);
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", save), RL_SETTING_OK);
    rl_orbis_download_mount_configure("TEST00001", 1);
    const uint64_t p = scratch(), data = p + 64, st = p + 128;
    CHECK(rl_orbis_write(p, "/download0/ordinary", sizeof "/download0/ordinary"));
    CHECK(rl_orbis_write(data, "kept", 4));
    const bool missing = raw_io_result(5, p, 2, 0600, 0, -RL_ORBIS_ENOENT);
    CHECK_EQ(g_c->cf, 1);
    CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_ENOENT);
    CHECK(missing);
    CHECK(raw_io_result(5, p, 0x202, 0600, 0, 3));
    CHECK(raw_io_result(4, 3, data, 4, 0, 4));
    CHECK(raw_io_result(6, 3, 0, 0, 0, 0));
    CHECK(raw_io_result(5, p, 0xe02, 0600, 0, -RL_ORBIS_EEXIST));
    CHECK(raw_io_result(188, p, st, 0, 0, 0));
    CHECK_EQ(rl_orbis_ld64(st + 72), 4);
    CHECK(raw_io_result(5, p, 0x202, 0600, 0, 3));
    CHECK(raw_io_result(3, 3, data, 4, 0, 4));
    char bytes[4];
    CHECK(rl_orbis_read(data, bytes, sizeof bytes));
    CHECK(!memcmp(bytes, "kept", sizeof bytes));
    CHECK(raw_io_result(6, 3, 0, 0, 0, 0));
    CHECK(raw_io_result(5, p, 0x402, 0, 0, 3));
    CHECK(raw_io_result(3, 3, data, 4, 0, 0));
    CHECK(raw_io_result(6, 3, 0, 0, 0, 0));
    CHECK(raw_io_result(188, p, st, 0, 0, 0));
    CHECK_EQ(rl_orbis_ld64(st + 72), 0);
    rl_orbis_download_mount_configure(NULL, 0);
}
#endif

#if defined(_WIN32) || (defined(SEEK_DATA) && defined(SEEK_HOLE))
static void raw_seek_sparse_origins(bool ps5)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-seekXXXXXX"));
    char host[PATH_MAX + 32];
    snprintf(host, sizeof host, "%s/data", dir.path);
    FILE *file = fopen(host, "wb");
    CHECK(file != NULL);
    CHECK_EQ(fwrite("xyz", 1, 3, file), 3);
    CHECK_EQ(fclose(file), 0);
    g_c = boot_profile(dir.path, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch(), out = p + 64;
#ifdef _WIN32
    const int fd = positioned_fixture_open(host, O_RDONLY);
    CHECK(fd >= 0);
    CHECK_EQ(rl_orbis_fd_install(fd, false, NULL, NULL), 3);
#else
    CHECK(rl_orbis_write(p, "/app0/data", sizeof "/app0/data"));
    CHECK(raw_io_result(5, p, 0, 0, 0, 3));
#endif
    const bool data_seek = raw_io_result(478, 3, 1, 3, 0, 1);
    if (!data_seek)
        fprintf(stderr, "478 SEEK_DATA carry=%u rax=%" PRIu64 "\n", (unsigned)g_c->cf, g_c->r[RL_X64_RAX]);
    CHECK(data_seek);
    CHECK(raw_io_result(3, 3, out, 2, 0, 2));
    char bytes[2];
    CHECK(rl_orbis_read(out, bytes, sizeof bytes));
    CHECK(!memcmp(bytes, "yz", sizeof bytes));
    CHECK(raw_io_result(478, 3, 1, 4, 0, 3));
    CHECK(raw_io_result(478, 3, 3, 3, 0, -6));
    CHECK(raw_io_result(478, 3, 4, 4, 0, -6));
    CHECK(raw_io_result(478, 3, 0, 1, 0, 3));
    CHECK(raw_io_result(3, 3, out, 2, 0, 0));
    CHECK(raw_io_result(4, 3, out, 2, 0, -RL_ORBIS_EBADF));
    CHECK(raw_io_result(6, 3, 0, 0, 0, 0));
    CHECK(raw_io_result(478, 3, 1, 3, 0, -RL_ORBIS_EBADF));
    CHECK(raw_io_result(6, 3, 0, 0, 0, -RL_ORBIS_EBADF));
}

TEST(orbis_ps4_raw_seek_sparse_origins) { raw_seek_sparse_origins(false); }
TEST(orbis_ps5_raw_seek_sparse_origins) { raw_seek_sparse_origins(true); }
#endif

TEST(orbis_mmap_of_a_file_copies_its_bytes)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbisXXXXXX"));
    char path[PATH_MAX + 32];
    snprintf(path, sizeof path, "%s/data.bin", dir.path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    fputs("file bytes", f);
    fclose(f);
    g_c = boot(dir.path);
    CHECK(g_c != NULL);
    uint64_t s = scratch();
    CHECK(rl_orbis_write(s, "/app0/data.bin", 15));
    uint64_t fd = H3("open", s, 0, 0);
    CHECK(fd >= 3 && fd < 1024);
    uint64_t addr = H6("mmap", 0, 10, 1, RL_ORBIS_MAP_PRIVATE, fd, 0);
    CHECK(addr != (uint64_t)-1);
    char got[11] = { 0 };
    CHECK(rl_orbis_read(addr, got, 10));
    CHECK(!strcmp(got, "file bytes"));
    CHECK_EQ(H6("mmap", 0, 10, 3, RL_ORBIS_MAP_SHARED, fd, 0), (uint64_t)-1);
    CHECK_EQ(H1("close", fd), 0);
}

static const char apr_resolve_name[] = "sceKernelAprResolveFilepathsWithPrefixToIdsAndFileSizes";

#ifndef _WIN32
static int apr_invalid_array(void *arg)
{
    uint64_t p = *(const uint64_t *)arg;
    H6(apr_resolve_name, p, UINT64_MAX, 1, p + 48, p + 64, p + 88);
    return 0;
}
#endif

TEST(orbis_ps5_apr_resolver_is_confined_and_transactional)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-aprXXXXXX"));
    char host[PATH_MAX + 32];
    const char *const names[] = { "a", "bb" };
    for (size_t i = 0; i < 2; i++) {
        snprintf(host, sizeof host, "%s/%s", dir.path, names[i]);
        FILE *f = fopen(host, "wb");
        CHECK(f != NULL);
        CHECK_EQ(fwrite(names[i], 1, i + 1, f), i + 1);
        CHECK_EQ(fclose(f), 0);
    }
#ifndef _WIN32
    snprintf(host, sizeof host, "%s/escape", dir.path);
    CHECK_EQ(symlink("../outside", host), 0);
#endif
    g_c = boot(dir.path);
    CHECK(g_c != NULL);
    const uint64_t p = scratch(), paths = p + 32, ids = p + 48, sizes = p + 64, last = p + 88;
    CHECK(rl_orbis_write(p, "/app0/", sizeof "/app0/"));
    CHECK(rl_orbis_write(p + 96, "a", sizeof "a"));
    CHECK(rl_orbis_write(p + 128, "bb", sizeof "bb"));
    const uint64_t entries[] = { p + 96, p + 128 };
    const uint32_t sentinel = UINT32_MAX;
    CHECK(rl_orbis_write(paths, entries, sizeof entries));
    CHECK(rl_orbis_write(last, &sentinel, sizeof sentinel));
    CHECK_EQ(H6(apr_resolve_name, p, paths, 1, ids, sizes, last), 0);
    uint32_t first = rl_ld32(rl_orbis_mem(), ids);
    CHECK(first != 0);
    CHECK_EQ(rl_orbis_ld64(sizes), 1);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), last), UINT32_MAX);
    CHECK_EQ(H6(apr_resolve_name, p, paths, 2, ids, sizes, last), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), ids), first);
    CHECK(rl_ld32(rl_orbis_mem(), ids + 4) != 0 && rl_ld32(rl_orbis_mem(), ids + 4) != first);
    CHECK_EQ(rl_orbis_ld64(sizes + 8), 2);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), last), UINT32_MAX);

    const char *const failures[] = { "missing", "../outside",
#ifndef _WIN32
        "escape",
#endif
    };
    uint8_t guard[32], after[32];
    memset(guard, 0xa5, sizeof guard);
    for (size_t i = 0; i < sizeof failures / sizeof failures[0]; i++) {
        CHECK(rl_orbis_write(p + 128, failures[i], strlen(failures[i]) + 1));
        CHECK(rl_orbis_write(ids, guard, sizeof guard));
        CHECK_EQ(H6(apr_resolve_name, p, paths, 2, ids, sizes, last), UINT64_MAX);
        CHECK_EQ(rl_ld32(rl_orbis_mem(), last), 1);
        CHECK(rl_orbis_read(ids, after, sizeof after));
        CHECK(!memcmp(after, guard, sizeof after));
        if (!i)
            CHECK_EQ(rl_ld32(rl_orbis_mem(), H0("__error")), RL_ORBIS_ENOENT);
    }
#ifndef _WIN32
    char out[4096];
    CHECK_EQ(in_child(apr_invalid_array, (void *)&p, out, sizeof out), 70);
    CHECK(strstr(out, "APR resolver arrays are not accessible") != NULL);
#endif
}

#include "apr_chain.inc"

TEST(orbis_files_read_only_under_app0_with_freebsd_stat_and_flags)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbisXXXXXX"));
    char path[PATH_MAX + 32];
    snprintf(path, sizeof path, "%s/a.txt", dir.path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    fputs("0123456789", f);
    fclose(f);
    g_c = boot(dir.path);
    CHECK(g_c != NULL);
    uint64_t s = scratch(), st = s + 0x1000;
    CHECK(rl_orbis_write(s, "/app0/a.txt", 12));
    uint64_t fd = H3("open", s, 0, 0);
    CHECK(fd >= 3);
    CHECK_EQ(H2("fstat", fd, st), 0);
    uint8_t b[120];
    CHECK(rl_orbis_read(st, b, sizeof b));
    uint16_t mode;
    int64_t size;
    memcpy(&mode, b + 8, 2);
    memcpy(&size, b + 72, 8);
    CHECK_EQ(mode & 0170000, 0100000);
    CHECK_EQ(size, 10);
    CHECK_EQ(H3("lseek", fd, 4, 0), 4);
    CHECK_EQ(H3("lseek", fd, (uint64_t)-2, 2), 8);
    CHECK_EQ(H3("lseek", fd, 0, 7), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EINVAL);
    CHECK_EQ(H3("_ioctl", fd, 0x40087468, s), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_ENOTTY);
    CHECK_EQ(H1("close", fd), 0);
    CHECK_EQ(H1("close", fd), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EBADF);
    CHECK_EQ(H2("fstat", fd, st), (uint64_t)-1);
    CHECK_EQ(H3("open", s, 1, 0), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EROFS);
    CHECK(rl_orbis_write(s, "/app0/missing", 14));
    CHECK_EQ(H3("open", s, 0, 0), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_ENOENT);
    CHECK(rl_orbis_write(s, "/app0/../x", 11));
    CHECK_EQ(H3("open", s, 0, 0), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EACCES);
    CHECK(rl_orbis_write(s, "/etc/passwd", 12));
    CHECK_EQ(H3("open", s, 0, 0), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_ENOENT);
}

#ifndef _WIN32
static int run_download_mkdir(void *root)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const char path[] = "/download0/launched";
    memcpy(g_data + 0x100, path, sizeof path);
    const rl_orbis_import imports[] = {
        { SLOT_MISSING, table_nid("sceKernelMkdir"), "libkernel", "libkernel" },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_program p = make_program(segs, imports, 2, NULL, 0);
    p.entry = CODE + 0x810;
    p.gfx10 = true;
    rl_settings_declare_runtime();
    if (rl_settings_set("save.dir", root) != RL_SETTING_OK)
        return 94;
    rl_orbis_download_mount_configure("TEST00002", 17);
    return rl_orbis_run(&p);
}

TEST(orbis_mkdir_download_mount_survives_guest_launch)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-download-launch-XXXXXX"));
    char out[4096], path[PATH_MAX];
    int status = in_child(run_download_mkdir, dir.path, out, sizeof out);
    if (status != 27)
        fprintf(stderr, "%s", out);
    CHECK_EQ(status, 27);
    CHECK(snprintf(path, sizeof path, "%s/ps5-TEST00002/download0/launched", dir.path) < (int)sizeof path);
    struct stat st;
    CHECK_EQ(stat(path, &st), 0);
    CHECK(S_ISDIR(st.st_mode));
}

TEST(orbis_download_mount_accepts_a_linked_host_save_base)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-download-linked-XXXXXX"));
    char alias[PATH_MAX], save[PATH_MAX], path[PATH_MAX], out[4096];
    CHECK(snprintf(alias, sizeof alias, "%s/alias", dir.path) < (int)sizeof alias);
    CHECK_EQ(symlink(".", alias), 0);
    CHECK(snprintf(save, sizeof save, "%s/new-save", alias) < (int)sizeof save);
    int status = in_child(run_download_mkdir, save, out, sizeof out);
    if (status != 27)
        fprintf(stderr, "%s", out);
    CHECK_EQ(status, 27);
    CHECK(snprintf(path, sizeof path, "%s/new-save/ps5-TEST00002/download0/launched", dir.path) < (int)sizeof path);
    struct stat st;
    CHECK_EQ(stat(path, &st), 0);
    CHECK(S_ISDIR(st.st_mode));
}

typedef struct download_mkdir_paths {
    const char *app, *save;
} download_mkdir_paths;

static int mkdir_with_program_root(void *arg)
{
    const download_mkdir_paths *paths = arg;
    rl_settings_declare_runtime();
    if (rl_settings_set("save.dir", paths->save) != RL_SETTING_OK)
        return 91;
    g_c = boot_profile(paths->app, true);
    if (!g_c || !rl_orbis_write(DATA, "/download0/child", sizeof "/download0/child"))
        return 92;
    rl_orbis_download_mount_configure("TEST00001", 1);
    return H2("sceKernelMkdir", DATA, 0777) == 0 ? 27 : 93;
}

TEST(orbis_download_mount_rejects_a_host_alias_into_the_program)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-download-program-XXXXXX"));
    char app[PATH_MAX], alias[PATH_MAX], save[PATH_MAX], path[PATH_MAX], out[4096];
    CHECK(snprintf(app, sizeof app, "%s/app", dir.path) < (int)sizeof app);
    CHECK(snprintf(alias, sizeof alias, "%s/alias", dir.path) < (int)sizeof alias);
    CHECK(snprintf(save, sizeof save, "%s/sub/new-save", alias) < (int)sizeof save);
    CHECK(snprintf(path, sizeof path, "%s/sub", app) < (int)sizeof path);
    CHECK_EQ(mkdir(app, 0700), 0);
    CHECK_EQ(mkdir(path, 0700), 0);
    CHECK_EQ(symlink("app", alias), 0);
    download_mkdir_paths paths = { app, save };
    CHECK_EQ(in_child(mkdir_with_program_root, &paths, out, sizeof out), 70);
    CHECK(strstr(out, "could not open confined save mount") != NULL);
    CHECK(snprintf(path, sizeof path, "%s/sub/new-save", app) < (int)sizeof path);
    CHECK_EQ(access(path, F_OK), -1);
    CHECK_EQ(errno, ENOENT);
}

TEST(orbis_download_mount_rejects_the_resolved_program_root)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-download-app-alias-XXXXXX"));
    char app_alias[PATH_MAX], path[PATH_MAX], out[4096];
    CHECK(snprintf(app_alias, sizeof app_alias, "%s/alias", dir.path) < (int)sizeof app_alias);
    CHECK_EQ(symlink(".", app_alias), 0);
    download_mkdir_paths paths = { app_alias, dir.path };
    CHECK_EQ(in_child(mkdir_with_program_root, &paths, out, sizeof out), 70);
    CHECK(strstr(out, "could not open confined save mount") != NULL);
    CHECK(snprintf(path, sizeof path, "%s/ps5-TEST00001", dir.path) < (int)sizeof path);
    CHECK_EQ(access(path, F_OK), -1);
    CHECK_EQ(errno, ENOENT);
}

TEST(orbis_download_mount_does_not_follow_a_managed_title_link)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-download-title-link-XXXXXX"));
    char alias[PATH_MAX], title[PATH_MAX], path[PATH_MAX], out[4096];
    CHECK(snprintf(alias, sizeof alias, "%s/alias", dir.path) < (int)sizeof alias);
    CHECK(snprintf(title, sizeof title, "%s/ps5-TEST00002", dir.path) < (int)sizeof title);
    CHECK_EQ(symlink(".", alias), 0);
    CHECK_EQ(symlink(".", title), 0);
    CHECK_EQ(in_child(run_download_mkdir, alias, out, sizeof out), 70);
    CHECK(strstr(out, "could not open confined save mount") != NULL);
    CHECK(snprintf(path, sizeof path, "%s/download0", dir.path) < (int)sizeof path);
    CHECK_EQ(access(path, F_OK), -1);
    CHECK_EQ(errno, ENOENT);
}

#if defined(__linux__)
static int run_download_mkdir_with_user_data(void *data)
{
    if (setenv("XDG_DATA_HOME", data, 1))
        return 94;
    return run_download_mkdir("");
}

TEST(orbis_download_mount_accepts_a_linked_user_data_folder)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-download-user-data-XXXXXX"));
    char alias[PATH_MAX], path[PATH_MAX], out[4096];
    CHECK(snprintf(alias, sizeof alias, "%s/alias", dir.path) < (int)sizeof alias);
    CHECK_EQ(symlink(".", alias), 0);
    int status = in_child(run_download_mkdir_with_user_data, alias, out, sizeof out);
    if (status != 27)
        fprintf(stderr, "%s", out);
    CHECK_EQ(status, 27);
    CHECK(snprintf(path, sizeof path, "%s/relift/save/ps5-TEST00002/download0/launched", dir.path) < (int)sizeof path);
    struct stat st;
    CHECK_EQ(stat(path, &st), 0);
    CHECK(S_ISDIR(st.st_mode));
}
#endif

TEST(orbis_mkdir_download_mount_creates_only_a_confined_child)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-download-mkdir-XXXXXX"));
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir.path), RL_SETTING_OK);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);

    char id[] = "TEST00001";
    rl_orbis_download_mount_configure(id, 1);
    id[4] = '9';
    const char root[] = "/download0";
    const char fresh[] = "/download0/child";
    const char missing[] = "/download0/missing/child";
    const char parent[] = "/download0/../escape";
    const char linked[] = "/download0/link/escape";
    const char file[] = "/download0/file/child";
    CHECK(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE) == 0);
    CHECK(rl_orbis_write(DATA, fresh, sizeof fresh));
    CHECK_EQ(H2("sceKernelMkdir", DATA, 0777), 0);
    rl_orbis_download_mount_configure("TEST00001", 1);
    CHECK_EQ(H2("sceKernelMkdir", DATA, 0777), 0x80020011u);
    char path[PATH_MAX];
    CHECK(snprintf(path, sizeof path, "%s/ps5-TEST00001/download0/child", dir.path) < (int)sizeof path);
    struct stat st;
    CHECK_EQ(stat(path, &st), 0);
    CHECK(S_ISDIR(st.st_mode));
    CHECK(snprintf(path, sizeof path, "%s/ps5-TEST00001/download0/link", dir.path) < (int)sizeof path);
    CHECK_EQ(symlink(dir.path, path), 0);
    CHECK(snprintf(path, sizeof path, "%s/ps5-TEST00001/download0/file", dir.path) < (int)sizeof path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fclose(f), 0);
    CHECK(rl_orbis_write(DATA, root, sizeof root));
    CHECK_EQ(H2("sceKernelMkdir", DATA, 0777), 0x80020011u);
    CHECK(rl_orbis_write(DATA, missing, sizeof missing));
    CHECK_EQ(H2("sceKernelMkdir", DATA, 0777), 0x80020002u);
    CHECK(rl_orbis_write(DATA, file, sizeof file));
    CHECK_EQ(H2("sceKernelMkdir", DATA, 0777), 0x80020014u);
    CHECK(rl_orbis_write(DATA, parent, sizeof parent));
    CHECK_EQ(H2("sceKernelMkdir", DATA, 0777), 0x8002000du);
    CHECK(rl_orbis_write(DATA, linked, sizeof linked));
    CHECK_EQ(H2("sceKernelMkdir", DATA, 0777), 0x8002000du);
    CHECK(snprintf(path, sizeof path, "%s/escape", dir.path) < (int)sizeof path);
    CHECK(stat(path, &st) != 0);
    rl_orbis_download_mount_configure(NULL, 0);
}

static int temp_mutation(void *arg)
{
    uint64_t *paths = arg;
    return paths[1] ? (int)H2("sceKernelRename", paths[0], paths[1]) : (int)H1("sceKernelUnlink", paths[0]);
}

static const char download_space_api[] = "sceAppContentDownloadDataGetAvailableSpaceKb";

static int download_space_child(void *arg)
{
    uint64_t *args = arg;
    return (int)H2(download_space_api, args[0], args[1]);
}

static void download_space_refusal(uint64_t point, uint64_t out, const char *why)
{
    uint64_t args[] = { point, out };
    char message[2048];
    CHECK_EQ(in_child(download_space_child, args, message, sizeof message), 70);
    CHECK(strstr(message, download_space_api) && strstr(message, why));
}

TEST(orbis_download_space_counts_regular_files_without_changing_the_mount)
{
    const rl_orbis_hle *binding = rl_orbis_hle_find(UINT64_C(0x1a5eb0e62d09a246));
    CHECK(binding && !strcmp(binding->name, download_space_api));
    CHECK_EQ(binding->profiles, RL_ORBIS_HLE_PS5);
    CHECK(!strcmp(binding->library, "libSceAppContent"));
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-download-space-XXXXXX"));
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir.path), RL_SETTING_OK);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint64_t point = DATA + 128, out = DATA + 160;
    const char mount[16] = "/download0";
    CHECK(rl_orbis_write(point, mount, sizeof mount));
    download_space_refusal(point, out, "not initialized");
    CHECK_EQ(H2("sceAppContentInitialize", DATA, DATA + 64), 0);
    CHECK_EQ(H2(download_space_api, point, 0), UINT32_C(0x80d90002));
    download_space_refusal(point, out, "unavailable");
    rl_orbis_download_mount_configure("TEST00001", 0);
    download_space_refusal(point, out, "unavailable");
    rl_orbis_download_mount_configure("TEST00001", 1);
    download_space_refusal(point, out, "unavailable");
    char title[PATH_MAX], root[PATH_MAX], sub[PATH_MAX], path[PATH_MAX];
    CHECK(snprintf(title, sizeof title, "%s/ps5-TEST00001", dir.path) < (int)sizeof title);
    CHECK_EQ(mkdir(title, 0700), 0);
    CHECK(snprintf(root, sizeof root, "%s/download0", title) < (int)sizeof root);
    CHECK_EQ(mkdir(root, 0700), 0);
    CHECK(snprintf(sub, sizeof sub, "%s/sub", root) < (int)sizeof sub);
    CHECK_EQ(mkdir(sub, 0700), 0);
    const uint64_t guard_value = UINT64_C(0xaabbccdd8899aaff);
    rl_st64(rl_orbis_mem(), out - 8, guard_value);
    rl_st64(rl_orbis_mem(), out + 8, guard_value);
    const int sizes[] = { 1, 1023, 1024, 1025, 1048576 };
    const unsigned remaining[] = { 1024, 1023, 1022, 1021, 1019, 0 };
    for (unsigned i = 0; i < sizeof remaining / sizeof remaining[0]; ++i) {
        if (i) {
            CHECK(snprintf(path, sizeof path, "%s/file%u", i % 2 ? root : sub, i) < (int)sizeof path);
            int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0600);
            CHECK(fd >= 0);
            CHECK_EQ(ftruncate(fd, sizes[i - 1]), 0);
            CHECK_EQ(close(fd), 0);
        }
        rl_st64(rl_orbis_mem(), out, guard_value);
        CHECK_EQ(H2(download_space_api, point, out), 0);
        CHECK_EQ(rl_orbis_ld64(out), remaining[i]);
        CHECK_EQ(rl_orbis_ld64(out - 8), guard_value);
        CHECK_EQ(rl_orbis_ld64(out + 8), guard_value);
    }
    rl_orbis_download_mount_configure("TEST00001", UINT64_MAX);
    download_space_refusal(point, out, "overflow");
    rl_orbis_download_mount_configure("TEST00001", UINT64_MAX / 1024);
    CHECK_EQ(H2(download_space_api, point, out), 0);
    CHECK(rl_orbis_ld64(out) > 0 && rl_orbis_ld64(out) < UINT64_MAX / 2);
    download_space_refusal(point, DATA + RL_ORBIS_PAGE - 4, "output");
    download_space_refusal(point, point, "output");
    download_space_refusal(0, out, "mount point");
    const char other[16] = "/download1";
    CHECK(rl_orbis_write(point, other, sizeof other));
    download_space_refusal(point, out, "mount point");
    CHECK(rl_orbis_write(point, mount, sizeof mount));
    CHECK(snprintf(path, sizeof path, "%s/link", sub) < (int)sizeof path);
    CHECK_EQ(symlink(dir.path, path), 0);
    download_space_refusal(point, out, "unavailable");
    rl_orbis_download_mount_configure(NULL, 0);
}

static int temp_repeat(void *arg)
{
    return (int)H2("sceAppContentTemporaryDataMount2", 1, *(uint64_t *)arg);
}

TEST(orbis_temporary_storage_persists_but_format_starts_a_clean_private_directory)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-temp-data-XXXXXX"));
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir.path), RL_SETTING_OK);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    rl_orbis_download_mount_configure("TEST00001", 0);
    const uint64_t out = DATA + 128, space = DATA + 160, path = DATA + 256;
    CHECK_EQ(H2("sceAppContentTemporaryDataMount2", 0, out), UINT32_C(0x80d90001));
    CHECK_EQ(H2("sceAppContentInitialize", DATA, DATA + 64), 0);
    CHECK_EQ(H2("sceAppContentTemporaryDataMount2", 0, 0), UINT32_C(0x80d90002));
    rl_st64(rl_orbis_mem(), out + 16, 77);
    CHECK_EQ(H2("sceAppContentTemporaryDataMount2", 0, out), 0);
    char point[16], want[16] = "/temp0";
    CHECK(rl_orbis_read(out, point, sizeof point) && !memcmp(point, want, sizeof point));
    CHECK_EQ(rl_orbis_ld64(out + 16), 77);
    char message[2048];
    uint64_t repeated = out;
    CHECK_EQ(in_child(temp_repeat, &repeated, message, sizeof message), 70);
    CHECK(strstr(message, "sceAppContentTemporaryDataMount2: repeated temporary mount"));
    CHECK_EQ(H2("sceAppContentTemporaryDataGetAvailableSpaceKb", out, space), 0);
    CHECK(rl_orbis_ld64(space));
    const char file[] = "/temp0/item", escape[] = "/temp0/../outside", linked[] = "/temp0/link/outside";
    CHECK(rl_orbis_write(path, escape, sizeof escape));
    CHECK_EQ(H3("sceKernelOpen", path, 0xa02, 0600), UINT32_C(0x8002000d));
    char host[PATH_MAX];
    CHECK(snprintf(host, sizeof host, "%s/ps5-TEST00001/temp0/g0/link", dir.path) < (int)sizeof host);
    CHECK_EQ(symlink(dir.path, host), 0);
    CHECK(rl_orbis_write(path, linked, sizeof linked));
    CHECK((int32_t)H3("sceKernelOpen", path, 0xa02, 0600) < 0);
    CHECK(rl_orbis_write(path, file, sizeof file));
    uint64_t fd = H3("sceKernelOpen", path, 0xa02, 0600);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
    CHECK_EQ(H1("sceKernelUnlink", path), 0);
    CHECK_EQ(H3("sceKernelOpen", path, 0, 0), UINT32_C(0x80020002));
    fd = H3("sceKernelOpen", path, 0xa02, 0600);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H3("sceKernelWrite", fd, out, 7), 7);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
    const uint64_t dest = path + 64;
    CHECK(rl_orbis_write(dest, "/temp0/moved", sizeof "/temp0/moved"));
    CHECK_EQ(H2("sceKernelRename", path, dest), 0);
    CHECK_EQ(H3("sceKernelOpen", path, 0, 0), UINT32_C(0x80020002));
    CHECK_EQ(H2("sceKernelRename", dest, path), 0);
    CHECK(rl_orbis_write(dest, "/temp0/link", sizeof "/temp0/link"));
    CHECK_EQ(H1("sceKernelUnlink", dest), UINT32_C(0x8002003e));
    CHECK_EQ(H2("sceKernelRename", path, dest), UINT32_C(0x8002003e));
    struct stat st;
    CHECK(!lstat(host, &st) && S_ISLNK(st.st_mode));
    CHECK(rl_orbis_write(dest, "/download0/moved", sizeof "/download0/moved"));
    uint64_t forward[] = {path, dest}, reverse[] = {dest, path};
    CHECK_EQ(in_child(temp_mutation, forward, message, sizeof message), 70);
    CHECK(strstr(message, "sceKernelRename: cross-mount"));
    CHECK_EQ(in_child(temp_mutation, reverse, message, sizeof message), 70);
    CHECK(strstr(message, "sceKernelRename: cross-mount"));
    CHECK(rl_orbis_write(dest, "/temp0/other", sizeof "/temp0/other"));
    fd = H3("sceKernelOpen", dest, 0xa02, 0600);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
    CHECK_EQ(in_child(temp_mutation, forward, message, sizeof message), 70);
    CHECK(strstr(message, "sceKernelRename: unsupported temporary mutation"));
    uint64_t root[] = {out, 0};
    CHECK_EQ(in_child(temp_mutation, root, message, sizeof message), 70);
    CHECK(strstr(message, "sceKernelUnlink: unsupported temporary mutation"));
    CHECK_EQ(H1("sceKernelUnlink", dest), 0);
    CHECK_EQ(H1("sceAppContentTemporaryDataUnmount", out), 0);
    CHECK_EQ(H3("sceKernelOpen", path, 0, 0), UINT32_C(0x80020002));
    rl_orbis_download_mount_configure("TEST00002", 0);
    CHECK_EQ(H2("sceAppContentTemporaryDataMount2", 0, out), 0);
    CHECK_EQ(H3("sceKernelOpen", path, 0, 0), UINT32_C(0x80020002));
    rl_orbis_download_mount_configure("TEST00001", 0);
    CHECK_EQ(H2("sceAppContentTemporaryDataMount2", 0, out), 0);
    fd = H3("sceKernelOpen", path, 0, 0);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H3("sceKernelRead", fd, space, 7), 7);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
    CHECK_EQ(H1("sceAppContentTemporaryDataFormat", out), 0);
    CHECK_EQ(H3("sceKernelOpen", path, 0, 0), UINT32_C(0x80020002));
    CHECK_EQ(H1("sceAppContentTemporaryDataUnmount", out), 0);
    CHECK_EQ(H1("sceAppContentTemporaryDataUnmount", out), UINT32_C(0x80d90004));
    CHECK_EQ(H1("sceAppContentTemporaryDataMount", out), 0);
    CHECK_EQ(H1("sceAppContentTemporaryDataUnmount", out), 0);
    rl_orbis_download_mount_configure(NULL, 0);
}

TEST(orbis_download_mount_creates_transfers_and_persists_a_file)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-download-file-XXXXXX"));
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir.path), RL_SETTING_OK);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    rl_orbis_download_mount_configure("TEST00001", 1);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint64_t out = DATA + 128, bytes = DATA + 512;
    CHECK(rl_orbis_write(DATA, "/download0/chunk", sizeof "/download0/chunk"));
    CHECK(rl_orbis_write(bytes, "data", 4));
    uint64_t fd = H3("sceKernelOpen", DATA, 0xa02, 0600);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H3("sceKernelOpen", DATA, 0xa02, 0600), 0x80020011u);
    CHECK_EQ(H3("sceKernelWrite", fd, UINT64_MAX, 4), 0x8002000eu);
    CHECK_EQ(H3("sceKernelWrite", fd, bytes, 4), 4);
    CHECK_EQ(H2("sceKernelFstat", fd, out), 0);
    CHECK_EQ(rl_orbis_ld64(out + 72), 4);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
    CHECK_EQ(H1("sceKernelClose", fd), 0x80020009u);
    rl_orbis_download_mount_configure("TEST00002", 1);
    CHECK_EQ(H3("sceKernelOpen", DATA, 0, 0), 0x80020002u);
    rl_orbis_download_mount_configure("TEST00001", 1);
    CHECK_EQ(H2("sceKernelStat", DATA, out), 0);
    CHECK_EQ(rl_orbis_ld64(out + 72), 4);
    fd = H3("sceKernelOpen", DATA, 0, 0);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H3("sceKernelWrite", fd, bytes, 4), 0x80020009u);
    CHECK_EQ(H3("sceKernelRead", fd, out, 8), 4);
    char got[4];
    CHECK(rl_orbis_read(out, got, sizeof got));
    CHECK(!memcmp(got, "data", sizeof got));
    CHECK_EQ(H3("sceKernelRead", fd, out, 8), 0);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
    fd = H3("sceKernelOpen", DATA, 0x409, 0);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H3("sceKernelWrite", fd, bytes, 1), 1);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
    fd = H3("sceKernelOpen", DATA, 0x009, 0);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H3("sceKernelWrite", fd, bytes + 1, 2), 2);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
    fd = H3("sceKernelOpen", DATA, 0, 0);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H3("sceKernelRead", fd, out, 8), 3);
    CHECK(rl_orbis_read(out, got, 3));
    CHECK(!memcmp(got, "dat", 3));
    CHECK_EQ(H1("sceKernelClose", fd), 0);
    rl_orbis_download_mount_configure(NULL, 0);
}

TEST(orbis_download_mount_renames_lists_and_unlinks_without_following_links)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-download-path-XXXXXX"));
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir.path), RL_SETTING_OK);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    rl_orbis_download_mount_configure("TEST00001", 1);
    CHECK_EQ(rl_orbis_map_fixed(DATA, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint64_t to = DATA + 128, out = DATA + 256;
    CHECK(rl_orbis_write(DATA, "/download0/old", sizeof "/download0/old"));
    CHECK(rl_orbis_write(to, "/download0/new", sizeof "/download0/new"));
    uint64_t fd = H3("sceKernelOpen", DATA, 0x201, 0600);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
    CHECK_EQ(H2("sceKernelRename", DATA, to), 0);
    CHECK_EQ(H2("sceKernelStat", DATA, out), 0x80020002u);
    CHECK_EQ(H2("sceKernelStat", to, out), 0);
    CHECK(rl_orbis_write(DATA, "/app0/new", sizeof "/app0/new"));
    CHECK_EQ(H2("sceKernelRename", to, DATA), 0x8002001eu);
    CHECK_EQ(H2("sceKernelRename", DATA, to), 0x8002001eu);
    CHECK_EQ(H2("sceKernelStat", to, out), 0);
    char path[PATH_MAX];
    CHECK(snprintf(path, sizeof path, "%s/ps5-TEST00001/download0/link", dir.path) < (int)sizeof path);
    CHECK_EQ(symlink("new", path), 0);
    CHECK(rl_orbis_write(DATA, "/download0/link", sizeof "/download0/link"));
    CHECK_EQ(H3("sceKernelOpen", DATA, 0x401, 0), 0x8002003eu);
    CHECK_EQ(H2("sceKernelStat", DATA, out), 0x8002003eu);
    CHECK_EQ(H1("sceKernelUnlink", DATA), 0x8002003eu);
    CHECK_EQ(H2("sceKernelRename", to, DATA), 0x8002003eu);
    CHECK_EQ(H2("sceKernelRename", DATA, to), 0x8002003eu);
    CHECK(rl_orbis_write(DATA, "/download0/../escape", sizeof "/download0/../escape"));
    CHECK_EQ(H3("sceKernelOpen", DATA, 0x201, 0600), 0x8002000du);
    CHECK(rl_orbis_write(DATA, "/download0", sizeof "/download0"));
    fd = H3("sceKernelOpen", DATA, 0x20000, 0);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H3("sceKernelGetdents", fd, out, 4), 0x80020016u);
    CHECK_EQ(H3("sceKernelGetdents", fd, out, 128), 12);
    uint8_t entry[12];
    CHECK(rl_orbis_read(out, entry, sizeof entry));
    CHECK_EQ(entry[4], sizeof entry);
    CHECK_EQ(entry[6], 8);
    CHECK_EQ(entry[7], 3);
    CHECK(!memcmp(entry + 8, "new", 4));
    CHECK_EQ(H3("sceKernelGetdents", fd, out, 128), 0);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
    CHECK_EQ(H1("sceKernelUnlink", to), 0);
    CHECK_EQ(H2("sceKernelStat", to, out), 0x80020002u);
    CHECK_EQ(H1("sceKernelUnlink", to), 0x80020002u);
    CHECK_EQ(H1("sceKernelUnlink", DATA), 0x80020001u);
    rl_orbis_download_mount_configure(NULL, 0);
}

static int unsupported_mkdir_report(void *arg)
{
    static const char path[] = "/download0/private-mkdir-fixture";
    g_c = boot(NULL);
    if (!g_c || !rl_orbis_write(DATA, path, sizeof path))
        return 91;
    rl_report_set_dir(arg);
    H2("sceKernelMkdir", DATA, 0777);
    return 92;
}

TEST(orbis_mkdir_reports_unmounted_path_arguments_privately)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-mkdir-report-XXXXXX"));
    char out[4096], detail[8192] = {0};
    CHECK_EQ(in_child(unsupported_mkdir_report, dir.path, out, sizeof out), 70);
    CHECK(strstr(out, "sceKernelMkdir: no writable guest mount registered") != NULL);
    CHECK(strstr(out, "/download0") == NULL);
    CHECK(strstr(out, "argument ") == NULL);
    CHECK(strstr(out, "2f646f776e6c6f6164302f70726976617465") == NULL);
    private_gpu_report(dir.path, detail, sizeof detail);
    CHECK(strstr(detail, "mount root: /download0") != NULL);
    CHECK(strstr(detail, "bytes=2f646f776e6c6f6164302f70726976617465") != NULL);
    CHECK(strstr(detail, "argument rsi=0x00000000000001ff") != NULL);
}
#endif

TEST(orbis_sce_fs_mutations_leave_app0_unchanged)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-roXXXXXX"));
    char path[PATH_MAX + 32];
    snprintf(path, sizeof path, "%s/data", dir.path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fwrite("kept", 1, 4, f), 4);
    CHECK_EQ(fclose(f), 0);
    g_c = boot(dir.path);
    CHECK(g_c != NULL);
    uint64_t src = scratch(), dst = src + 64, st = src + 128;
    CHECK(rl_orbis_write(src, "/app0/data", sizeof "/app0/data"));
    CHECK(rl_orbis_write(dst, "/app0/new", sizeof "/app0/new"));
    CHECK_EQ(H2("sceKernelStat", src, st), 0);
    uint64_t mtime = rl_orbis_ld64(st + 40);
    CHECK_EQ(H1("sceKernelUnlink", src), 0x8002001eu);
    CHECK_EQ(H2("sceKernelRename", src, dst), 0x8002001eu);
    CHECK_EQ(H2("sceKernelUtimes", src, 0), 0x8002001eu);
    CHECK_EQ(H2("sceKernelMkdir", dst, 0700), 0x8002001eu);
    CHECK_EQ(H2("sceKernelStat", src, st), 0);
    CHECK_EQ(rl_orbis_ld64(st + 40), mtime);
    CHECK_EQ(H2("sceKernelStat", dst, st), 0x80020002u);
    char got[4];
    f = fopen(path, "rb");
    CHECK(f != NULL);
    CHECK_EQ(fread(got, 1, sizeof got, f), sizeof got);
    CHECK_EQ(fclose(f), 0);
    CHECK(!memcmp(got, "kept", sizeof got));
}

TEST(orbis_app0_removal_exports_preserve_the_read_only_mount)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-removeXXXXXX"));
    char path[PATH_MAX + 32];
    snprintf(path, sizeof path, "%s/child", dir.path);
#ifdef _WIN32
    CHECK_EQ(_mkdir(path), 0);
#else
    CHECK_EQ(mkdir(path, 0700), 0);
#endif
    snprintf(path, sizeof path, "%s/data", dir.path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fputc(42, f), 42);
    CHECK_EQ(fclose(f), 0);
    g_c = boot(dir.path);
    CHECK(g_c != NULL);
    uint64_t file = scratch(), subdir = file + 64, st = file + 128;
    CHECK(rl_orbis_write(file, "/app0/data", sizeof "/app0/data"));
    CHECK(rl_orbis_write(subdir, "/app0/child", sizeof "/app0/child"));
    uint64_t errno_addr = H0("__error");
    CHECK(errno_addr != 0);
    CHECK_EQ(H1("sceKernelRmdir", subdir), 0x8002001eu);
    CHECK_EQ((uint32_t)H1("rmdir", subdir), UINT32_MAX);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), errno_addr), 30);
    const uint32_t fresh_errno = 0;
    CHECK(rl_orbis_write(errno_addr, &fresh_errno, sizeof fresh_errno));
    CHECK_EQ((uint32_t)H1("unlink", file), UINT32_MAX);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), errno_addr), 30);
    CHECK_EQ(H2("sceKernelStat", subdir, st), 0);
    f = fopen(path, "rb");
    CHECK(f != NULL);
    CHECK_EQ(fgetc(f), 42);
    CHECK_EQ(fclose(f), 0);
}

TEST(orbis_libkernel_underscored_io_exports_share_app0_and_errno)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-rawioXXXXXX"));
    char path[PATH_MAX + 32];
    snprintf(path, sizeof path, "%s/data", dir.path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fwrite("abc", 1, 3, f), 3);
    CHECK_EQ(fclose(f), 0);
    g_c = boot(dir.path);
    CHECK(g_c != NULL);
    uint64_t name = scratch(), out = name + 32, err = H0("__error");
    CHECK(err != 0);
    CHECK(rl_orbis_write(name, "/app0/data", sizeof "/app0/data"));
    uint64_t fd = H3("_open", name, UINT64_C(0xfeedbeef00000000), UINT64_MAX);
    CHECK(fd >= 3 && fd < 128);
    CHECK_EQ(H3("_read", fd | UINT64_C(0xfeedbeef00000000), out, 2), 2);
    char text[2];
    CHECK(rl_orbis_read(out, text, sizeof text));
    CHECK(!memcmp(text, "ab", sizeof text));
    CHECK_EQ(H3("sceKernelRead", fd, out, 2), 1);
    CHECK_EQ(H1("_close", fd | UINT64_C(0xfeedbeef00000000)), 0);
    CHECK_EQ(H3("_read", fd, out, 1), UINT64_MAX);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), err), 9);
    CHECK_EQ(H3("_open", name, 1, 0), UINT64_MAX);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), err), 30);
}

TEST(orbis_ps5_posix_stat_preserves_app0_layout_and_uses_thread_errno)
{
    uint64_t nid;
    CHECK(rl_orbis_nid_parse("E6ao34wPw+U", &nid));
    const rl_orbis_hle *entry = rl_orbis_hle_find(nid);
    CHECK(entry != NULL);
    CHECK(!strcmp(entry->name, "stat"));
    CHECK(entry->library && !strcmp(entry->library, "libkernel"));
    CHECK_EQ(entry->profiles, RL_ORBIS_HLE_PS5);

    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-posix-statXXXXXX"));
    char host[PATH_MAX + 32];
    snprintf(host, sizeof host, "%s/file", dir.path);
    FILE *f = fopen(host, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fwrite("abcdef", 1, 6, f), 6);
    CHECK_EQ(fclose(f), 0);
#ifndef _WIN32
    snprintf(host, sizeof host, "%s/link", dir.path);
    CHECK_EQ(symlink("file", host), 0);
#endif
    g_c = boot(dir.path);
    CHECK(g_c != NULL);
    uint64_t p = scratch(), st = p + 129, sce = p + 256, err = H0("__error");
    CHECK(err != 0);
    uint8_t bytes[122], expected[120], guard[122];
    memset(guard, 0xa5, sizeof guard);
    CHECK(rl_orbis_write(st - 1, guard, sizeof guard));
    CHECK(rl_orbis_write(p, "/app0/file", sizeof "/app0/file"));
    rl_st32(rl_orbis_mem(), err, RL_ORBIS_EINVAL);
    CHECK_EQ(H2("stat", p, st), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), err), RL_ORBIS_EINVAL);
    CHECK_EQ(rl_orbis_ld64(st + 72), 6);
    CHECK_EQ(H2("sceKernelStat", p, sce), 0);
    CHECK(rl_orbis_read(sce, expected, sizeof expected));
    CHECK(rl_orbis_read(st - 1, bytes, sizeof bytes));
    CHECK(!memcmp(bytes + 1, expected, sizeof expected));
    CHECK_EQ(bytes[0], guard[0]);
    CHECK_EQ(bytes[121], guard[121]);
    CHECK_EQ(H2("stat", p, CODE), UINT64_MAX);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), err), RL_ORBIS_EFAULT);
    CHECK_EQ(H2("stat", 0, st), UINT64_MAX);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), err), RL_ORBIS_EFAULT);

    CHECK(rl_orbis_write(st - 1, guard, sizeof guard));
    const struct { const char *path; int error; } failures[] = {
        { "/app0/missing", RL_ORBIS_ENOENT },
        { "/app0/file/", RL_ORBIS_ENOTDIR },
        { "/app0/../file", RL_ORBIS_EACCES },
        { "/other/file", RL_ORBIS_ENOENT },
#ifndef _WIN32
        { "/app0/link", 62 },
#endif
    };
    for (size_t i = 0; i < sizeof failures / sizeof failures[0]; i++) {
        const char *name = failures[i].path;
        CHECK(rl_orbis_write(p, name, strlen(name) + 1));
        CHECK_EQ(H2("stat", p, st), UINT64_MAX);
        CHECK_EQ(rl_ld32(rl_orbis_mem(), err), failures[i].error);
        CHECK(rl_orbis_read(st - 1, bytes, sizeof bytes));
        CHECK(!memcmp(bytes, guard, sizeof guard));
    }
    CHECK(rl_orbis_write(p, "/app0/missing", sizeof "/app0/missing"));
    CHECK_EQ(H2("stat", p, st), UINT64_MAX);
    CHECK_EQ(H2("sceKernelStat", 0, st), UINT32_C(0x8002000e));
    CHECK_EQ(rl_ld32(rl_orbis_mem(), err), RL_ORBIS_ENOENT);
}

TEST(orbis_libkernel_underscored_time_and_mask_preserve_posix_results)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t out = scratch(), err = H0("__error");
    CHECK(err != 0);
    const int64_t zero[2] = { 0, 0 };
    CHECK(rl_orbis_write(out, zero, sizeof zero));
    CHECK_EQ(H2("_nanosleep", out, 0), 0);
    CHECK_EQ(H2("_nanosleep", 0, 0), UINT64_MAX);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), err), 14);
    CHECK_EQ(H3("_sigprocmask", UINT64_C(0xfeedbeef00000003), out, out + 16), 0);
    CHECK_EQ(H3("_sigprocmask", 4, out, 0), UINT64_MAX);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), err), 22);
}

TEST(orbis_sce_pthread_startup_once_uses_ps5_control_state)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t addr = scratch();
    uint32_t control[4] = { 1, 0x88776655, 0x44332211, 0xaabbccdd };
    CHECK(rl_orbis_write(addr, control, sizeof control));
    g_once_hits = 0;
    CHECK_EQ(H2("scePthreadOnce", addr, CODE + 0x340), 0);
    CHECK_EQ(g_once_hits, 0);
    CHECK(rl_orbis_write(addr, &(uint32_t){0}, 4));
    CHECK_EQ(H2("scePthreadOnce", addr, CODE + 0x340), 0);
    CHECK_EQ(H2("scePthreadOnce", addr, CODE + 0x340), 0);
    CHECK_EQ(g_once_hits, 1);
    uint32_t actual[4];
    CHECK(rl_orbis_read(addr, actual, sizeof actual));
    CHECK(!memcmp(actual, control, sizeof actual));
    CHECK_EQ(H2("scePthreadOnce", addr, 0), UINT32_C(0x80020016));
}

TEST(orbis_sce_pthread_startup_guard_size_changes_mapped_worker_stack)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t out = scratch(), attr = out + 8, ret = out + 16;
    CHECK_EQ(H2("scePthreadAttrSetguardsize", 0, 1), UINT32_C(0x80020016));
    CHECK_EQ(H1("scePthreadAttrInit", attr), 0);
    CHECK_EQ(H2("scePthreadAttrSetstacksize", attr, 0x20000), 0);
    CHECK_EQ(H2("scePthreadAttrSetguardsize", attr, RL_ORBIS_PAGE + 1), 0);
    CHECK_EQ(H6("scePthreadCreate", out, attr, CODE + 0x2c0, 2, 0, 0), 0);
    CHECK_EQ(H2("scePthreadJoin", rl_orbis_ld64(out), ret), 0);
    CHECK_EQ(rl_orbis_ld64(ret), 1);
    CHECK_EQ(H2("scePthreadAttrSetguardsize", attr, 0), 0);
    CHECK_EQ(H6("scePthreadCreate", out, attr, CODE + 0x2c0, 0, 0, 0), 0);
    CHECK_EQ(H2("scePthreadJoin", rl_orbis_ld64(out), ret), 0);
    CHECK_EQ(rl_orbis_ld64(ret), 1);
    CHECK_EQ(H1("scePthreadAttrDestroy", attr), 0);
}

TEST(orbis_sce_fs_reads_app0_without_writing_input)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-sceXXXXXX"));
    char path[PATH_MAX + 32];
    snprintf(path, sizeof path, "%s/a.txt", dir.path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fwrite("abcdef", 1, 6, f), 6);
    CHECK_EQ(fclose(f), 0);
    g_c = boot(dir.path);
    CHECK(g_c != NULL);
    uint64_t p = scratch(), st = p + 128, out = p + 256;
    CHECK(rl_orbis_write(p, "/app0/a.txt", sizeof "/app0/a.txt"));
    CHECK_EQ(H2("sceKernelStat", p, st), 0);
    CHECK_EQ(rl_orbis_ld64(st + 72), 6);
    uint64_t fd = H3("sceKernelOpen", p, 0, 0);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H2("sceKernelFstat", fd, st), 0);
    CHECK_EQ(rl_orbis_ld64(st + 72), 6);
    CHECK_EQ(H3("sceKernelRead", fd, CODE, 4), 0x8002000e);
    CHECK_EQ(H3("sceKernelRead", fd, out, 4), 4);
    CHECK_EQ(H3("sceKernelRead", fd, out + 4, 4), 2);
    CHECK_EQ(H3("sceKernelRead", fd, out, 4), 0);
    char got[6];
    CHECK(rl_orbis_read(out, got, sizeof got));
    CHECK(!memcmp(got, "abcdef", sizeof got));
    CHECK_EQ(H1("sceKernelClose", fd), 0);
    CHECK_EQ(H1("sceKernelClose", fd), 0x80020009);
    CHECK_EQ(H3("sceKernelOpen", p, 0x401, 0), 0x8002001e);
    memset(got, 0, sizeof got);
    f = fopen(path, "rb");
    CHECK(f != NULL);
    CHECK_EQ(fread(got, 1, sizeof got, f), sizeof got);
    CHECK_EQ(fclose(f), 0);
    CHECK(!memcmp(got, "abcdef", sizeof got));
    CHECK(rl_orbis_write(p, "/download0/a.txt", sizeof "/download0/a.txt"));
    CHECK_EQ(H3("sceKernelOpen", p, 0x201, 0600), 0x80020002);
    CHECK(rl_orbis_write(p, "/temp0/a.txt", sizeof "/temp0/a.txt"));
    CHECK_EQ(H3("sceKernelOpen", p, 0, 0), 0x80020002);
}

#ifdef __linux__
TEST(orbis_ps5_raw_utimes_download_file)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-times-XXXXXX"));
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir.path), RL_SETTING_OK);
    g_c = boot_profile(NULL, true);
    CHECK(g_c != NULL);
    rl_orbis_download_mount_configure("TEST00001", 1);
    const uint64_t p = scratch(), times = p + 64, st = p + 128;
    CHECK(rl_orbis_write(p, "/download0/times", sizeof "/download0/times"));
    const uint64_t fd = H3("sceKernelOpen", p, 0x201, 0600);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
    const int64_t now = time(NULL);
    CHECK(now > 0);
    const int64_t tv[4] = { now + 3600, 125000, now + 7200, 625000 };
    CHECK(rl_orbis_write(times, tv, sizeof tv));
    CHECK(raw_io_result(138, p, times, 0, 0, 0));
    CHECK(raw_io_result(188, p, st, 0, 0, 0));
    CHECK_EQ(rl_orbis_ld64(st + 24), (uint64_t)tv[0]);
    CHECK_EQ(rl_orbis_ld64(st + 32), 125000000);
    CHECK_EQ(rl_orbis_ld64(st + 40), (uint64_t)tv[2]);
    CHECK_EQ(rl_orbis_ld64(st + 48), 625000000);
    CHECK(raw_io_result(138, p, 0, 0, 0, 0));
    CHECK(raw_io_result(188, p, st, 0, 0, 0));
    CHECK(rl_orbis_ld64(st + 24) >= (uint64_t)now);
    CHECK(rl_orbis_ld64(st + 24) < (uint64_t)tv[0]);
    CHECK_EQ(rl_orbis_ld64(st + 24), rl_orbis_ld64(st + 40));
    CHECK(raw_io_result(138, p, UINT64_MAX, 0, 0, -RL_ORBIS_EFAULT));
    const int64_t invalid[4] = { now, 1000000, now, 0 };
    CHECK(rl_orbis_write(times, invalid, sizeof invalid));
    CHECK(raw_io_result(138, p, times, 0, 0, -RL_ORBIS_EINVAL));
    rl_orbis_download_mount_configure(NULL, 0);
}

#endif

TEST(orbis_ps5_sce_fs_more_seek_preserves_the_shared_cursor)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-seekXXXXXX"));
    char path[PATH_MAX + 32];
    snprintf(path, sizeof path, "%s/data", dir.path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fwrite("abc", 1, 3, f), 3);
    CHECK_EQ(fclose(f), 0);
    g_c = boot(dir.path);
    CHECK(g_c != NULL);
    uint64_t s = scratch(), out = s + 64;
    static const struct { const char *name, *text; } nids[] = {
        { "sceKernelLseek", "oib76F-12fk" }, { "sceKernelWrite", "4wSze92BhLI" },
        { "sceKernelPwrite", "nKWi-N2HBV4" }, { "sceKernelChmod", "fgIsQ10xYVA" },
        { "sceKernelTruncate", "WlyEA-sLDf0" },
    };
    for (size_t i = 0; i < sizeof nids / sizeof nids[0]; i++) {
        uint64_t nid;
        CHECK(rl_orbis_nid_parse(nids[i].text, &nid));
        CHECK_EQ(nid, table_nid(nids[i].name));
        const rl_orbis_hle *h = rl_orbis_hle_find(nid);
        CHECK(h != NULL);
        CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
        CHECK(h->library && !strcmp(h->library, "libkernel"));
    }
    CHECK(rl_orbis_write(s, "/app0/data", sizeof "/app0/data"));
    uint64_t fd = H3("sceKernelOpen", s, 0, 0);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H3("sceKernelLseek", fd, UINT64_C(1) << 33, 0), UINT64_C(1) << 33);
    CHECK_EQ(H3("sceKernelLseek", fd | UINT64_C(0xfeed00000000), UINT64_MAX,
                UINT64_C(0xfeed00000002)), 2);
    CHECK_EQ(H3("sceKernelLseek", fd, 0, 7), 0x80020016u);
    CHECK_EQ(H3("sceKernelRead", fd, out, 1), 1);
    char byte;
    CHECK(rl_orbis_read(out, &byte, 1));
    CHECK_EQ(byte, 'c');
    CHECK_EQ(H3("sceKernelLseek", fd, 0, 1), 3);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
    CHECK_EQ(H3("sceKernelLseek", fd, 0, 0), 0x80020009u);
}

TEST(orbis_ps5_sce_fs_more_write_refuses_read_only_files)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-writeXXXXXX"));
    char path[PATH_MAX + 32];
    snprintf(path, sizeof path, "%s/data", dir.path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fputc('a', f), 'a');
    CHECK_EQ(fclose(f), 0);
    g_c = boot(dir.path);
    CHECK(g_c != NULL);
    uint64_t s = scratch(), data = s + 64;
    CHECK(rl_orbis_write(s, "/app0/data", sizeof "/app0/data"));
    CHECK(rl_orbis_write(data, "x", 1));
    uint64_t fd = H3("sceKernelOpen", s, 0, 0);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H3("sceKernelWrite", fd, data, 1), 0x80020009u);
    CHECK_EQ(H3("sceKernelWrite", fd, 0, 0), 0x80020009u);
    CHECK_EQ(H6("sceKernelPwrite", fd, data, 1, 0, 0, 0), 0x80020009u);
    CHECK_EQ(H3("sceKernelRead", fd, data, 1), 1);
    char byte;
    CHECK(rl_orbis_read(data, &byte, 1));
    CHECK_EQ(byte, 'a');
    CHECK_EQ(H1("sceKernelClose", fd), 0);
}

TEST(orbis_ps5_sce_fs_more_truncate_and_chmod_preserve_app0)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-modeXXXXXX"));
    char path[PATH_MAX + 32];
    snprintf(path, sizeof path, "%s/data", dir.path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fputc('a', f), 'a');
    CHECK_EQ(fclose(f), 0);
    g_c = boot(dir.path);
    CHECK(g_c != NULL);
    uint64_t s = scratch(), st = s + 64;
    CHECK(rl_orbis_write(s, "/app0/data", sizeof "/app0/data"));
    CHECK_EQ(H2("sceKernelStat", s, st), 0);
    uint32_t mode = rl_ld32(rl_orbis_mem(), st + 8) & 0777u;
    CHECK_EQ(H2("sceKernelTruncate", s, 0), 0x8002001eu);
    CHECK_EQ(H2("sceKernelTruncate", s, UINT64_MAX), 0x80020016u);
    CHECK_EQ(H2("sceKernelChmod", s, mode ^ 0100u), 0x8002001eu);
    CHECK_EQ(H2("sceKernelChmod", 0, 0), 0x8002000eu);
    CHECK_EQ(H2("sceKernelStat", s, st), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), st + 8) & 0777u, mode);
    CHECK_EQ(rl_orbis_ld64(st + 72), 1);
}

TEST(orbis_sce_pread_preserves_position_and_reports_file_boundaries)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-preadXXXXXX"));
    char path[PATH_MAX + 32];
    snprintf(path, sizeof path, "%s/data", dir.path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fwrite("abcdef", 1, 6, f), 6);
    CHECK_EQ(fclose(f), 0);
    g_c = boot(dir.path);
    CHECK(g_c != NULL);
    uint64_t p = scratch(), out = p + 128;
    CHECK(rl_orbis_write(p, "/app0/data", sizeof "/app0/data"));
    uint64_t fd = H3("sceKernelOpen", p, 0, 0);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H3("sceKernelRead", fd, out, 1), 1);
    CHECK_EQ(H6("sceKernelPread", fd, out, 4, 4, 0, 0), 2);
    char got[2];
    CHECK(rl_orbis_read(out, got, sizeof got));
    CHECK(!memcmp(got, "ef", sizeof got));
    CHECK_EQ(H6("sceKernelPread", fd, out, 2, 7, 0, 0), 0);
    CHECK_EQ(H6("sceKernelPread", fd, out, 2, UINT64_MAX, 0, 0), 0x80020016u);
    CHECK_EQ(H3("sceKernelRead", fd, out, 2), 2);
    CHECK(rl_orbis_read(out, got, sizeof got));
    CHECK(!memcmp(got, "bc", sizeof got));
    CHECK_EQ(H1("sceKernelClose", fd), 0);
    CHECK(rl_orbis_write(p, "/app0", sizeof "/app0"));
    fd = H3("sceKernelOpen", p, 0, 0);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H6("sceKernelPread", fd, out, 1, 0, 0, 0), 0x80020015u);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
}

TEST(orbis_sce_getdents_packs_bsd_records_and_keeps_directory_position)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-sceXXXXXX"));
    for (unsigned i = 0; i < 2; i++) {
        char path[PATH_MAX + 32];
        snprintf(path, sizeof path, "%s/%s", dir.path, i ? "beta" : "alfa");
        FILE *f = fopen(path, "wb");
        CHECK(f != NULL);
        CHECK_EQ(fclose(f), 0);
    }
    g_c = boot(dir.path);
    CHECK(g_c != NULL);
    uint64_t p = scratch(), out = p + 128, st = p + 256;
    CHECK(rl_orbis_write(p, "/app0", sizeof "/app0"));
    uint64_t fd = H3("sceKernelOpen", p, 0x20000, 0);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H3("sceKernelGetdents", fd, out, 8), 0x80020016);
    CHECK_EQ(H3("sceKernelGetdents", fd, CODE, 16), 0x8002000e);
    unsigned seen = 0;
    for (unsigned i = 0; i < 2; i++) {
        CHECK_EQ(H3("sceKernelGetdents", fd, out, 16), 16);
        uint8_t b[16];
        CHECK(rl_orbis_read(out, b, sizeof b));
        CHECK_EQ(b[4], 16);
        CHECK_EQ(b[5], 0);
        CHECK_EQ(b[6], 8);
        CHECK_EQ(b[7], 4);
        CHECK_EQ(b[12], 0);
        CHECK_EQ(b[15], 0);
        unsigned entry = !memcmp(b + 8, "alfa", 4) ? 1 : !memcmp(b + 8, "beta", 4) ? 2 : 0;
        CHECK(entry && !(seen & entry));
        seen |= entry;
        CHECK(rl_orbis_write(p, entry == 1 ? "/app0/alfa" : "/app0/beta", sizeof "/app0/alfa"));
        CHECK_EQ(H2("sceKernelStat", p, st), 0);
        uint8_t inode[4];
        CHECK(rl_orbis_read(st + 4, inode, sizeof inode));
        CHECK(!memcmp(inode, b, sizeof inode));
    }
    CHECK_EQ(seen, 3);
    CHECK_EQ(H3("sceKernelGetdents", fd, out, 16), 0);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
    CHECK_EQ(H3("sceKernelGetdents", fd, out, 16), 0x80020009);
    fd = H3("sceKernelOpen", p, 0, 0);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H3("sceKernelGetdents", fd, out, 16), 0x80020014);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
}

#ifndef _WIN32

TEST(orbis_sce_fs_refuses_symlinks_but_accepts_hard_links)
{
    T_SCOPED_DIR(root);
    T_SCOPED_DIR(outside);
    CHECK(t_scoped_dir_make(&root, "orbis-appXXXXXX"));
    CHECK(t_scoped_dir_make(&outside, "orbis-otherXXXXXX"));
    char target[PATH_MAX + 32], host[PATH_MAX + 32];
    snprintf(target, sizeof target, "%s/fixture", outside.path);
    FILE *f = fopen(target, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fclose(f), 0);
    snprintf(host, sizeof host, "%s/link", root.path);
    CHECK_EQ(symlink(target, host), 0);
    snprintf(host, sizeof host, "%s/dir", root.path);
    CHECK_EQ(symlink(outside.path, host), 0);
    snprintf(host, sizeof host, "%s/hard", root.path);
    CHECK_EQ(link(target, host), 0);

    g_c = boot(root.path);
    CHECK(g_c != NULL);
    uint64_t p = scratch(), st = p + 128;
    CHECK(rl_orbis_write(p, "/app0/link", sizeof "/app0/link"));
    CHECK_EQ(H3("sceKernelOpen", p, 0, 0), 0x8002003e);
    CHECK_EQ(H2("sceKernelStat", p, st), 0x8002003e);
    CHECK(rl_orbis_write(p, "/app0/dir/fixture", sizeof "/app0/dir/fixture"));
    CHECK((H3("sceKernelOpen", p, 0, 0) & 0x80020000) == 0x80020000);
    CHECK((H2("sceKernelStat", p, st) & 0x80020000) == 0x80020000);
    CHECK(rl_orbis_write(p, "/app0/hard", sizeof "/app0/hard"));
    uint64_t fd = H3("sceKernelOpen", p, 0, 0);
    CHECK(fd >= 3 && fd < 1024);
    CHECK_EQ(H1("sceKernelClose", fd), 0);
    CHECK_EQ(H2("sceKernelStat", p, st), 0);
    CHECK(rl_orbis_write(p, "/app0/../fixture", sizeof "/app0/../fixture"));
    CHECK_EQ(H3("sceKernelOpen", p, 0, 0), 0x8002000d);
}

typedef struct capture {
    int saved, rd;
} capture;

static void capture_begin(capture *cap, int fd)
{
    int p[2];
    if (pipe(p) != 0)
        return;
    fflush(NULL);
    cap->saved = dup(fd);
    dup2(p[1], fd);
    close(p[1]);
    cap->rd = p[0];
}

static size_t capture_end(capture *cap, int fd, char *out, size_t n)
{
    fflush(NULL);
    dup2(cap->saved, fd);
    close(cap->saved);
    ssize_t r = read(cap->rd, out, n - 1);
    close(cap->rd);
    out[r < 0 ? 0 : r] = 0;
    return r < 0 ? 0 : (size_t)r;
}

TEST(orbis_ps5_sce_fs_more_write_uses_the_standard_stream)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t s = scratch();
    CHECK(rl_orbis_write(s, "sce", 3));
    capture cap = { .saved = -1, .rd = -1 };
    char out[16];
    capture_begin(&cap, 1);
    CHECK(cap.saved >= 0 && cap.rd >= 0);
    uint64_t result = H3("sceKernelWrite", UINT64_C(0xfeed00000001), s, 3);
    uint64_t fault = H3("sceKernelWrite", 1, 0, 3);
    uint64_t pwrite = H6("sceKernelPwrite", 1, s, 3, 0, 0, 0);
    uint64_t bad_count = H6("sceKernelPwrite", 1, s, UINT64_MAX, 0, 0, 0);
    capture_end(&cap, 1, out, sizeof out);
    CHECK_EQ(result, 3);
    CHECK_EQ(fault, 0x8002000eu);
    CHECK_EQ(pwrite, 0x8002001du);
    CHECK_EQ(bad_count, 0x80020016u);
    CHECK(!strcmp(out, "sce"));
}

TEST(orbis_write_and_writev_to_stdout_and_stderr_print)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t s = scratch();
    CHECK(rl_orbis_write(s, "hello, ", 7));
    CHECK(rl_orbis_write(s + 16, "orbis\n", 6));
    uint64_t iov[4] = { s, 7, s + 16, 6 };
    CHECK(rl_orbis_write(s + 64, iov, sizeof iov));
    capture cap;
    char out[64];
    capture_begin(&cap, 1);
    uint64_t a = H3("_write", 1, s, 7);
    uint64_t b = H3("_writev", 1, s + 64, UINT64_C(0xa5a5a5a500000002));
    capture_end(&cap, 1, out, sizeof out);
    CHECK_EQ(a, 7);
    CHECK_EQ(b, 13);
    CHECK(!strcmp(out, "hello, hello, orbis\n"));
    capture_begin(&cap, 2);
    CHECK_EQ(H3("_write", 2, s + 16, 6), 6);
    capture_end(&cap, 2, out, sizeof out);
    CHECK(!strcmp(out, "orbis\n"));
    CHECK_EQ(H3("_write", 77, s, 1), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EBADF);
    CHECK_EQ(H3("_write", 1, 0x10, 1), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EFAULT);
    CHECK_EQ(H3("_writev", 1, s + 64, 0), (uint64_t)-1);
    CHECK_EQ(H3("_writev", 1, s + 64, UINT64_C(0x12345678ffffffff)), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EINVAL);
}

#endif

TEST(orbis_errno_is_per_thread_and_reached_through_error)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t addr = H0("__error");
    CHECK(addr != 0);
    CHECK_EQ(H3("close", 99, 0, 0), (uint64_t)-1);
    int32_t e = 0;
    CHECK(rl_orbis_read(addr, &e, 4));
    CHECK_EQ(e, RL_ORBIS_EBADF);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EBADF);
}

TEST(orbis_offline_net_rejects_an_absent_socket)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    CHECK_EQ(H1("sceNetSocketClose", 9999), UINT32_C(0x80410109));
}

TEST(orbis_offline_net_sockinfo_rejects_a_positive_absent_socket)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint8_t expected[0x200], out[sizeof expected];
    memset(expected, 0xcc, sizeof expected);
    CHECK(rl_orbis_write(DATA, expected, sizeof expected));
    CHECK_EQ(H6("sceNetGetSockInfo", 0x7fff, DATA, 1, 0, 0, 0), UINT32_C(0x80410109));
    CHECK_EQ(H6("sceNetGetSockInfo", UINT64_C(0xdeadbeef00000015), DATA, 4, 0, 0, 0), UINT32_C(0x80410109));
    CHECK(rl_orbis_read(DATA, out, sizeof out));
    CHECK(memcmp(expected, out, sizeof out) == 0);
}

#ifndef _WIN32
static int sockinfo_enumeration(void *arg)
{
    (void)arg;
    H6("sceNetGetSockInfo", UINT32_MAX, DATA, 1, 0, 0, 0);
    return 94;
}

TEST(orbis_offline_net_sockinfo_keeps_enumeration_unbound)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    char out[4096];
    CHECK_EQ(in_child(sockinfo_enumeration, NULL, out, sizeof out), 70);
    CHECK(strstr(out, "sceNetGetSockInfo: unsupported socket query") != NULL);
}
#endif

TEST(orbis_offline_net_exposes_sticky_guest_errno)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t error = H0("sceNetErrnoLoc");
    CHECK(error != 0 && error != UINT64_C(0xdeadbeef));
    CHECK_EQ(error, H0("sceNetErrnoLoc"));
    const uint64_t posix = H0("__error");
    CHECK(error != posix);
    const uint32_t guard = UINT32_C(0xa5a5a5a5);
    CHECK(rl_orbis_write(posix, &guard, sizeof guard));
    CHECK_EQ(H1("sceNetSocketClose", 9999), UINT32_C(0x80410109));
    uint32_t value;
    CHECK(rl_orbis_read(error, &value, sizeof value));
    CHECK_EQ(value, 9);
    const char literal[] = "192.168.1.1";
    CHECK(rl_orbis_write(DATA, literal, sizeof literal));
    CHECK_EQ(H3("sceNetInetPton", 2, DATA, 0), 1);
    CHECK(rl_orbis_read(error, &value, sizeof value));
    CHECK_EQ(value, 9);
    CHECK(rl_orbis_read(posix, &value, sizeof value));
    CHECK_EQ(value, guard);
}

TEST(orbis_offline_net_parses_without_transport)
{
    static const struct {
        uint64_t family;
        const char *literal;
        uint32_t result;
        uint32_t error;
        uint8_t count, bytes[16];
    } cases[] = {
        { 2, "192.168.1.2", 1, 0x7777, 4, { 192, 168, 1, 2 } },
        { 2, "1.2.3.4 ", 1, 0x7777, 4, { 1, 2, 3, 4 } },
        { 2, "0.0.0.0", 1, 0x7777, 4, { 0 } },
        { 2, "01.2.3.4", 0, 0x7777, 0, { 0 } },
        { 2, " 1.2.3.4", 0, 0x7777, 0, { 0 } },
        { 2, "256.0.0.1", 0, 0x7777, 0, { 0 } },
        { 28, "::1", 1, 0x7777, 16, { [15] = 1 } },
        { 28, "::ffff:1.2.3.4", 1, 0x7777, 16, { [10] = 255, 255, 1, 2, 3, 4 } },
        { 28, "1111:2222:3333:4444:5555:6666:7777:8888", 1, 0x7777, 16,
          { 0x11, 0x11, 0x22, 0x22, 0x33, 0x33, 0x44, 0x44, 0x55, 0x55, 0x66, 0x66, 0x77, 0x77, 0x88, 0x88 } },
        { 28, "1::2::3", 0, 0x7777, 0, { 0 } },
        { 28, "12345::1", 0, 0x7777, 0, { 0 } },
        { 28, "1111:2222:3333:4444:5555:6666:7777:8888:9999", 0, 0x7777, 0, { 0 } },
        { 99, "1.2.3.4", UINT32_C(0x8041012f), 0x2f, 0, { 0 } },
        { 2, NULL, UINT32_C(0x80410116), 0x16, 0, { 0 } },
    };
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const rl_orbis_hle *h = rl_orbis_hle_find(table_nid("sceNetInetPton"));
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(!strcmp(h->library, "libSceNet"));
    const uint64_t error = H0("sceNetErrnoLoc");
    CHECK(error != 0 && error != UINT64_C(0xdeadbeef));
    uint8_t guard[32];
    memset(guard, 0xa5, sizeof guard);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const uint32_t initial = 0x7777;
        const uint64_t src = cases[i].literal ? DATA : 0;
        if (src)
            CHECK(rl_orbis_write(src, cases[i].literal, strlen(cases[i].literal) + 1));
        CHECK(rl_orbis_write(error, &initial, sizeof initial));
        CHECK(rl_orbis_write(DATA + 64, guard, sizeof guard));
        CHECK_EQ(H3("sceNetInetPton", cases[i].family, src, DATA + 64), cases[i].result);
        uint32_t value;
        CHECK(rl_orbis_read(error, &value, sizeof value));
        CHECK_EQ(value, cases[i].error);
        uint8_t out[sizeof guard];
        CHECK(rl_orbis_read(DATA + 64, out, sizeof out));
        CHECK(!memcmp(out, cases[i].bytes, cases[i].count));
        CHECK(!memcmp(out + cases[i].count, guard, sizeof out - cases[i].count));
    }
}

TEST(orbis_offline_net_errno_is_isolated_between_guest_threads)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t error = H0("sceNetErrnoLoc");
    CHECK(error != 0 && error != UINT64_C(0xdeadbeef));
    const uint32_t marker = 0x7777;
    CHECK(rl_orbis_write(error, &marker, sizeof marker));
    CHECK_EQ(H6("scePthreadCreate", DATA, 0, CODE + 0x3e0, DATA + 16, 0, 0), 0);
    CHECK_EQ(H2("scePthreadJoin", rl_orbis_ld64(DATA), DATA + 8), 0);
    CHECK_EQ(rl_orbis_ld64(DATA + 8), UINT32_C(0x80410109));
    CHECK(rl_orbis_ld64(DATA + 16) != 0 && rl_orbis_ld64(DATA + 16) != error);
    CHECK_EQ(rl_orbis_ld64(DATA + 24), 9);
    CHECK_EQ(H0("sceNetErrnoLoc"), error);
    uint32_t value;
    CHECK(rl_orbis_read(error, &value, sizeof value));
    CHECK_EQ(value, marker);
}

TEST(orbis_time_poll_sleep_and_sysconf)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t t0 = rl_clock_ns();
    CHECK_EQ(H1("sceKernelUsleep", 20000), 0);
    CHECK(rl_clock_ns() - t0 >= 15000000ull);
    uint64_t s = scratch();
    int64_t ts[2] = { 0, 20000000 };
    CHECK(rl_orbis_write(s, ts, sizeof ts));
    t0 = rl_clock_ns();
    CHECK_EQ(H2("nanosleep", s, 0), 0);
    CHECK(rl_clock_ns() - t0 >= 15000000ull);
    ts[1] = 2000000000;
    CHECK(rl_orbis_write(s, ts, sizeof ts));
    CHECK_EQ(H2("nanosleep", s, 0), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EINVAL);
    t0 = rl_clock_ns();
    CHECK_EQ(H3("poll", 0, 0, 20), 0);
    CHECK(rl_clock_ns() - t0 >= 15000000ull);
    CHECK_EQ(H0("sched_yield"), 0);
    CHECK_EQ(H1("sysconf", 47), RL_ORBIS_PAGE);
    CHECK_EQ(H1("sysconf", 58), RL_ORBIS_CPUS);
    CHECK_EQ(H1("sysconf", 100000), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EINVAL);
    CHECK_EQ(H3("poll", s, UINT64_C(0x12345678ffffffff), 0), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EINVAL);
}

TEST(orbis_mutexes_follow_the_freebsd_types)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t s = scratch();
    uint64_t m = s, attr = s + 16;
    CHECK_EQ(H1("pthread_mutexattr_init", attr), 0);
    CHECK_EQ(H2("pthread_mutexattr_settype", attr, 2), 0);
    CHECK_EQ(H2("pthread_mutexattr_settype", attr, 9), RL_ORBIS_EINVAL);
    CHECK_EQ(H2("pthread_mutex_init", m, attr), 0);
    CHECK_EQ(H1("pthread_mutexattr_destroy", attr), 0);
    CHECK_EQ(H1("pthread_mutex_lock", m), 0);
    CHECK_EQ(H1("pthread_mutex_lock", m), 0);
    CHECK_EQ(H1("pthread_mutex_unlock", m), 0);
    CHECK_EQ(H1("pthread_mutex_destroy", m), RL_ORBIS_EBUSY);
    CHECK_EQ(H1("pthread_mutex_unlock", m), 0);
    CHECK_EQ(H1("pthread_mutex_unlock", m), RL_ORBIS_EPERM);
    CHECK_EQ(H1("pthread_mutex_destroy", m), 0);
    CHECK_EQ(H1("pthread_mutex_lock", m), RL_ORBIS_EINVAL);
    uint64_t sm = s + 32;
    CHECK_EQ(H1("pthread_mutex_lock", sm), 0);
    CHECK_EQ(H1("pthread_mutex_lock", sm), RL_ORBIS_EDEADLK);
    CHECK_EQ(H1("pthread_mutex_trylock", sm), RL_ORBIS_EDEADLK);
    CHECK_EQ(H1("pthread_mutex_unlock", sm), 0);
    CHECK_EQ(H1("pthread_mutex_trylock", sm), 0);
    CHECK_EQ(H1("pthread_mutex_unlock", sm), 0);
    uint64_t nm = s + 48, nattr = s + 64;
    CHECK_EQ(H1("pthread_mutexattr_init", nattr), 0);
    CHECK_EQ(H2("pthread_mutexattr_settype", nattr, 3), 0);
    CHECK_EQ(H2("pthread_mutex_init", nm, nattr), 0);
    CHECK_EQ(H1("pthread_mutex_lock", nm), 0);
    CHECK_EQ(H1("pthread_mutex_trylock", nm), RL_ORBIS_EBUSY);
    CHECK_EQ(H1("pthread_mutex_unlock", nm), 0);
}

#ifndef _WIN32

typedef struct waker {
    uint64_t cond;
    volatile int stop;
} waker;

static void *waker_main(void *arg)
{
    waker *w = arg;
    rl_orbis_call k = { .c = g_c, .mem = rl_orbis_mem(), .a = { w->cond } };
    const rl_orbis_hle *h = rl_orbis_hle_find(table_nid("pthread_cond_signal"));
    while (!w->stop) {
        h->fn(&k);
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, NULL);
    }
    return NULL;
}

TEST(orbis_condition_variables_wait_signal_and_time_out)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t s = scratch();
    uint64_t m = s, cv = s + 16, ts = s + 32;
    CHECK_EQ(H1("pthread_mutex_lock", m), 0);
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    int64_t abs[2] = { now.tv_sec, now.tv_nsec + 30000000 };
    if (abs[1] >= 1000000000) {
        abs[0]++;
        abs[1] -= 1000000000;
    }
    CHECK(rl_orbis_write(ts, abs, sizeof abs));
    uint64_t t0 = rl_clock_ns();
    CHECK_EQ(H3("pthread_cond_timedwait", cv, m, ts), RL_ORBIS_ETIMEDOUT);
    CHECK(rl_clock_ns() - t0 >= 20000000ull);
    int64_t bad[2] = { 0, 1000000000 };
    CHECK(rl_orbis_write(ts, bad, sizeof bad));
    CHECK_EQ(H3("pthread_cond_timedwait", cv, m, ts), RL_ORBIS_EINVAL);
    CHECK_EQ(H1("pthread_mutex_unlock", m), 0);
    CHECK_EQ(H2("pthread_cond_wait", cv, m), RL_ORBIS_EPERM);
    CHECK_EQ(H1("pthread_mutex_lock", m), 0);
    waker w = { cv, 0 };
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, waker_main, &w), 0);
    CHECK_EQ(H2("pthread_cond_wait", cv, m), 0);
    w.stop = 1;
    pthread_join(th, NULL);
    CHECK_EQ(H1("pthread_mutex_unlock", m), 0);
    CHECK_EQ(H1("pthread_cond_broadcast", cv), 0);
    CHECK_EQ(H1("pthread_cond_destroy", cv), 0);
    CHECK_EQ(H1("pthread_cond_signal", cv), RL_ORBIS_EINVAL);
}

#endif

TEST(orbis_sce_pthread_rwlock_initializes_and_refuses_live_destruction)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t lock = scratch();
    CHECK_EQ(H3("scePthreadRwlockInit", lock, 0, 0), 0);
    CHECK_EQ(H1("scePthreadRwlockRdlock", lock), 0);
    CHECK_EQ(H1("scePthreadRwlockDestroy", lock), 0x80020010u);
    CHECK_EQ(H1("scePthreadRwlockUnlock", lock), 0);
    CHECK_EQ(H1("scePthreadRwlockDestroy", lock), 0);
    CHECK_EQ(H1("scePthreadRwlockRdlock", lock), 0x80020016u);
    CHECK_EQ(H3("scePthreadRwlockInit", lock, 0, 0), 0);
    CHECK_EQ(H1("scePthreadRwlockDestroy", lock), 0);
}

TEST(orbis_ps5_pthread_timed_locks_use_relative_low_32_bit_microseconds)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t m = scratch(), attr = m + 16, rw = m + 32;
    const uint64_t zero_us = 0xdeadbeef00000000ull;
    const uint64_t short_us = zero_us | 20000;
    CHECK_EQ(H1("scePthreadMutexattrInit", attr), 0);
    CHECK_EQ(H2("scePthreadMutexattrSettype", attr, 3), 0);
    CHECK_EQ(H3("scePthreadMutexInit", m, attr, 0), 0);
    CHECK_EQ(H1("scePthreadMutexattrDestroy", attr), 0);
    CHECK_EQ(H2("scePthreadMutexTimedlock", m, zero_us), 0);
    CHECK_EQ((uint32_t)H2("scePthreadMutexTimedlock", m, zero_us), 0x8002003cu);
    uint64_t start = rl_clock_ns();
    CHECK_EQ((uint32_t)H2("scePthreadMutexTimedlock", m, short_us), 0x8002003cu);
    CHECK(rl_clock_ns() - start >= 15000000ull);
    CHECK_EQ(H1("scePthreadMutexUnlock", m), 0);
    CHECK_EQ(H1("scePthreadMutexDestroy", m), 0);
    CHECK_EQ((uint32_t)H2("scePthreadMutexTimedlock", m, 0), 0x80020016u);

    CHECK_EQ(H3("scePthreadRwlockInit", rw, 0, 0), 0);
    CHECK_EQ(H2("scePthreadRwlockTimedrdlock", rw, zero_us), 0);
    start = rl_clock_ns();
    CHECK_EQ((uint32_t)H2("scePthreadRwlockTimedwrlock", rw, short_us), 0x8002003cu);
    CHECK(rl_clock_ns() - start >= 15000000ull);
    CHECK_EQ(H1("scePthreadRwlockUnlock", rw), 0);
    CHECK_EQ(H2("scePthreadRwlockTimedwrlock", rw, zero_us), 0);
    CHECK_EQ((uint32_t)H2("scePthreadRwlockTimedrdlock", rw, zero_us), 0x8002000bu);
    CHECK_EQ(H1("scePthreadRwlockUnlock", rw), 0);
    CHECK_EQ(H1("scePthreadRwlockDestroy", rw), 0);
    CHECK_EQ((uint32_t)H2("scePthreadRwlockTimedwrlock", rw, 0), 0x80020016u);
}

TEST(orbis_ps5_pthread_timed_locks_read_deadline_and_bindings)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t rw = scratch(), thread = rw + 16, result = rw + 32;
    const char *names[] = { "scePthreadMutexTimedlock", "scePthreadRwlockTimedrdlock", "scePthreadRwlockTimedwrlock" };
    const char *nids[] = { "IafI2PxcPnQ", "iPtZRWICjrM", "adh--6nIqTk" };
    CHECK_EQ(H3("scePthreadRwlockInit", rw, 0, 0), 0);
    CHECK_EQ(H1("scePthreadRwlockWrlock", rw), 0);
    CHECK_EQ(H6("scePthreadCreate", thread, 0, CODE + 0x3f0, rw, 0, 0), 0);
    CHECK_EQ(H2("scePthreadJoin", rl_orbis_ld64(thread), result), 0);
    CHECK_EQ((uint32_t)rl_orbis_ld64(result), 0x8002003cu);
    CHECK(rl_orbis_ld64(rw + 8) >= 15000000ull);
    CHECK_EQ(H1("scePthreadRwlockUnlock", rw), 0);
    CHECK_EQ(H1("scePthreadRwlockDestroy", rw), 0);
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        uint64_t nid;
        CHECK(rl_orbis_nid_parse(nids[i], &nid));
        const rl_orbis_hle *entry = rl_orbis_hle_find(nid);
        CHECK(entry != NULL);
        CHECK(strcmp(entry->name, names[i]) == 0);
        CHECK_EQ(entry->profiles, RL_ORBIS_HLE_PS5);
        CHECK(entry->library != NULL && strcmp(entry->library, "libkernel") == 0);
    }
}

TEST(orbis_sce_pthread_rwlock_try_reports_contention_without_blocking)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t lock = scratch();
    CHECK_EQ(H1("scePthreadRwlockRdlock", lock), 0);
    CHECK_EQ(H1("scePthreadRwlockTrywrlock", lock), 0x80020010u);
    CHECK_EQ(H1("scePthreadRwlockTryrdlock", lock), 0);
    CHECK_EQ(H1("scePthreadRwlockUnlock", lock), 0);
    CHECK_EQ(H1("scePthreadRwlockUnlock", lock), 0);
    CHECK_EQ(H1("scePthreadRwlockTrywrlock", lock), 0);
    CHECK_EQ(H1("scePthreadRwlockTryrdlock", lock), 0x80020010u);
    CHECK_EQ(H1("scePthreadRwlockTrywrlock", lock), 0x80020010u);
    CHECK_EQ(H1("scePthreadRwlockUnlock", lock), 0);
    CHECK_EQ(H1("scePthreadRwlockDestroy", lock), 0);
}

static uint64_t key_worker_fn(rl_ctx *c, uint8_t *mem)
{
    uint64_t key = c->r[RL_X64_RDI];
    c->r[RL_X64_RAX] = 1;
    if (H1("scePthreadGetspecific", key) == 0 && H2("scePthreadSetspecific", key, KEY_LOG) == 0) {
        c->r[RL_X64_RAX] = 0;
        if (rl_ld32(mem, KEY_LOG + 8)) {
            if (H1("scePthreadKeyDelete", key) != 0 || H2("scePthreadKeyCreate", KEY_LOG + 12, KEY_DESTRUCTOR) != 0 ||
                rl_ld32(mem, KEY_LOG + 12) != key || H1("scePthreadGetspecific", key) != 0)
                c->r[RL_X64_RAX] = 2;
        }
    }
    return pop64(c, mem);
}

static uint64_t key_destructor_fn(rl_ctx *c, uint8_t *mem)
{
    uint32_t key = rl_ld32(mem, KEY_LOG + 12);
    uint64_t value = c->r[RL_X64_RDI];
    rl_st32(mem, KEY_LOG, rl_ld32(mem, KEY_LOG) + 1);
    if (value != KEY_LOG || H1("scePthreadGetspecific", key) != 0 || H2("scePthreadSetspecific", key, value) != 0)
        rl_st32(mem, KEY_LOG + 4, 1);
    return pop64(c, mem);
}

TEST(orbis_ps5_pthread_keys_reuse_and_cleanup)
{
    const char *const nids[] = { "geDaqgH9lTg", "PrdHuuDekhY", "eoht7mQOCmo", "+BzXYkqYeLE" };
    const char *const names[] = { "scePthreadKeyCreate", "scePthreadKeyDelete", "scePthreadGetspecific", "scePthreadSetspecific" };
    for (size_t i = 0; i < sizeof nids / sizeof *nids; i++) {
        uint64_t nid;
        CHECK(rl_orbis_nid_parse(nids[i], &nid));
        const rl_orbis_hle *row = rl_orbis_hle_find(nid);
        CHECK(row != NULL);
        CHECK(!strcmp(row->name, names[i]));
        CHECK(row->library && !strcmp(row->library, "libkernel"));
        CHECK_EQ(row->profiles, RL_ORBIS_HLE_PS5);
    }
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint8_t *mem = rl_orbis_mem();
    uint64_t out = scratch(), thread = out + 8, result = out + 16;
    CHECK(out != 0);
    rl_st64(mem, out, UINT64_C(0xfeedcafebabebeef));
    CHECK_EQ(H2("scePthreadKeyCreate", out, KEY_DESTRUCTOR), 0);
    CHECK_EQ(rl_ld32(mem, out + 4), 0xfeedcafeu);
    uint32_t key = rl_ld32(mem, out);
    CHECK(key < 256);
    CHECK_EQ(H1("scePthreadGetspecific", key), 0);
    uint64_t wide_key = key | UINT64_C(0xdeadbeef00000000), value = UINT64_C(0xfaab12340000cad0);
    CHECK_EQ(H2("scePthreadSetspecific", wide_key, value), 0);
    CHECK_EQ(H1("scePthreadGetspecific", wide_key), value);
    CHECK_EQ(H1("scePthreadKeyDelete", wide_key), 0);
    CHECK_EQ(H1("scePthreadKeyDelete", key), 0x80020016u);
    CHECK_EQ(H2("scePthreadSetspecific", key, 1), 0x80020016u);
    CHECK_EQ(H1("scePthreadGetspecific", key), 0);
    CHECK_EQ(H2("pthread_key_create", out, KEY_DESTRUCTOR), 0);
    CHECK_EQ(rl_ld32(mem, out), key);
    CHECK_EQ(H1("pthread_getspecific", key), 0);
    CHECK_EQ(H2("pthread_setspecific", key, value), 0);
    CHECK_EQ(H1("scePthreadGetspecific", key), value);

    rl_st32(mem, KEY_LOG + 8, 1);
    CHECK_EQ(H6("scePthreadCreate", thread, 0, KEY_WORKER, key, 0, 0), 0);
    CHECK_EQ(H2("scePthreadJoin", rl_ld64(mem, thread), result), 0);
    CHECK_EQ(rl_ld64(mem, result), 0);
    CHECK_EQ(rl_ld32(mem, KEY_LOG), 0);
    CHECK_EQ(H1("scePthreadGetspecific", key), 0);

    rl_st32(mem, KEY_LOG + 8, 0);
    CHECK_EQ(H6("scePthreadCreate", thread, 0, KEY_WORKER, key, 0, 0), 0);
    CHECK_EQ(H2("scePthreadJoin", rl_ld64(mem, thread), result), 0);
    CHECK_EQ(rl_ld64(mem, result), 0);
    CHECK_EQ(rl_ld32(mem, KEY_LOG), 4);
    CHECK_EQ(rl_ld32(mem, KEY_LOG + 4), 0);
    CHECK_EQ(H1("scePthreadKeyDelete", key), 0);
}

TEST(orbis_ps5_pthread_keys_report_exhaustion_and_bounds)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t out = scratch();
    CHECK(out != 0);
    CHECK_EQ(H2("scePthreadKeyCreate", CODE, 0), 0x8002000eu);
    for (unsigned i = 0; i < 256; i++)
        CHECK_EQ(H2("scePthreadKeyCreate", out + 4 * i, 0), 0);
    rl_st32(rl_orbis_mem(), out + 1024, 0x12345678);
    CHECK_EQ(H2("scePthreadKeyCreate", out + 1024, 0), 0x80020023u);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), out + 1024), 0x12345678u);
    CHECK_EQ(H1("scePthreadKeyDelete", UINT32_MAX), 0x80020016u);
    CHECK_EQ(H2("scePthreadSetspecific", UINT32_MAX, 1), 0x80020016u);
    CHECK_EQ(H1("scePthreadGetspecific", UINT32_MAX), 0);
    for (unsigned i = 0; i < 256; i++)
        CHECK_EQ(H1("scePthreadKeyDelete", rl_ld32(rl_orbis_mem(), out + 4 * i)), 0);
}

TEST(orbis_rwlocks_keys_once_and_thread_identity)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t s = scratch();
    uint64_t rw = s;
    CHECK_EQ(H1("pthread_rwlock_rdlock", rw), 0);
    CHECK_EQ(H1("pthread_rwlock_rdlock", rw), 0);
    CHECK_EQ(H1("pthread_rwlock_unlock", rw), 0);
    CHECK_EQ(H1("pthread_rwlock_unlock", rw), 0);
    CHECK_EQ(H1("pthread_rwlock_unlock", rw), RL_ORBIS_EPERM);
    CHECK_EQ(H1("pthread_rwlock_wrlock", rw), 0);
    CHECK_EQ(H1("pthread_rwlock_wrlock", rw), RL_ORBIS_EDEADLK);
    CHECK_EQ(H1("pthread_rwlock_unlock", rw), 0);
    uint64_t key = s + 16;
    CHECK_EQ(H2("pthread_key_create", key, 0), 0);
    uint32_t k = 99999;
    CHECK(rl_orbis_read(key, &k, 4));
    CHECK(k < 256);
    CHECK_EQ(H1("pthread_getspecific", k), 0);
    CHECK_EQ(H2("pthread_setspecific", k, 0x1234), 0);
    CHECK_EQ(H1("pthread_getspecific", k), 0x1234);
    CHECK_EQ(H2("pthread_setspecific", 250, 1), RL_ORBIS_EINVAL);
    uint64_t self = H0("pthread_self");
    CHECK(self != 0);
    CHECK_EQ(H2("pthread_equal", self, self), 1);
    CHECK_EQ(H2("pthread_equal", self, self + 8), 0);
    CHECK_EQ(H2("pthread_join", self, 0), RL_ORBIS_EDEADLK);
    CHECK_EQ(H2("pthread_join", 0x1234, 0), RL_ORBIS_ESRCH);
    CHECK_EQ(H1("pthread_detach", 0x1234), RL_ORBIS_ESRCH);
    CHECK_EQ(H1("pthread_detach", self), 0);
    CHECK_EQ(H1("pthread_detach", self), RL_ORBIS_EINVAL);
    uint64_t once = s + 32;
    g_once_hits = 0;
    CHECK_EQ(H2("pthread_once", once, CODE + 0x340), 0);
    CHECK_EQ(H2("pthread_once", once, CODE + 0x340), 0);
    CHECK_EQ(g_once_hits, 1);
}

TEST(orbis_offline_netctl_polls_without_invoking_registered_callbacks)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t callback = CODE + 0x300;
    g_handler_hits = 0;
    (void)rl_orbis_call_guest(g_c, callback, 0, 0, 0);
    CHECK_EQ(g_handler_hits, 1);
    CHECK_EQ(H0("sceNetCtlCheckCallback"), 0);
    for (uint64_t i = 0; i < 8; i++) {
        CHECK_EQ(H3("sceNetCtlRegisterCallback", callback, i, DATA), 0);
        CHECK_EQ(rl_orbis_ld64(DATA), i);
    }
    for (unsigned i = 0; i < 3; i++) {
        CHECK_EQ(H0("sceNetCtlCheckCallback"), 0);
        CHECK_EQ(g_handler_hits, 1);
    }
}

TEST(orbis_cxx_finalizes_guest_registrations_in_reverse_dso_order)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    CHECK_EQ(rl_orbis_protect(CODE, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC), 0);
    const uint64_t dso_a = scratch(), dso_b = scratch();
    const uint64_t callback = CODE + 0x300;
    g_handler_hits = 0;
    CHECK_EQ(H3("__cxa_atexit", callback, 101, dso_a), 0);
    CHECK_EQ(H3("__cxa_atexit", callback, 202, dso_b), 0);
    CHECK_EQ(H3("__cxa_atexit", callback, 303, dso_a), 0);
    CHECK_EQ(g_handler_hits, 0);
    (void)H1("__cxa_finalize", dso_a);
    CHECK_EQ(g_handler_hits, 2);
    CHECK_EQ(g_handler_sig, 101);
    (void)H1("__cxa_finalize", dso_a);
    CHECK_EQ(g_handler_hits, 2);
    (void)H1("__cxa_finalize", 0);
    CHECK_EQ(g_handler_hits, 3);
    CHECK_EQ(g_handler_sig, 202);
}

TEST(orbis_signals_are_stored_blocked_and_raised_into_handlers)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t s = scratch();
    uint8_t act[32] = { 0 };
    uint64_t handler = CODE + 0x300;
    memcpy(act, &handler, 8);
    CHECK(rl_orbis_write(s, act, sizeof act));
    CHECK_EQ(H3("sigaction", 9, s, 0), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EINVAL);
    CHECK_EQ(H3("sigaction", 0, s, 0), (uint64_t)-1);
    CHECK_EQ(H3("sigaction", 10, s, 0), 0);
    CHECK_EQ(H3("sigaction", UINT64_C(0xa5a5a5a50000000a), 0, s + 64), 0);
    uint64_t got = 0;
    CHECK(rl_orbis_read(s + 64, &got, 8));
    CHECK_EQ(got, handler);
    g_handler_hits = 0;
    CHECK_EQ(H1("raise", 10), 0);
    CHECK_EQ(g_handler_hits, 1);
    CHECK_EQ(g_handler_sig, 10);
    uint32_t set[4] = { 1u << 9, 0, 0, 0 };
    CHECK(rl_orbis_write(s + 128, set, sizeof set));
    CHECK_EQ(H3("sigprocmask", 1, s + 128, s + 160), 0);
    CHECK_EQ(H1("raise", 10), 0);
    CHECK_EQ(g_handler_hits, 1);
    CHECK_EQ(H3("sigprocmask", 2, s + 128, s + 160), 0);
    CHECK_EQ(g_handler_hits, 2);
    uint32_t old[4];
    CHECK(rl_orbis_read(s + 160, old, sizeof old));
    CHECK_EQ(old[0], 1u << 9);
    CHECK_EQ(H3("sigprocmask", 9, s + 128, 0), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EINVAL);
    CHECK_EQ(H1("raise", 500), (uint64_t)-1);
    CHECK_EQ(H1("raise", 20), 0);
}

static void lib_sigaction_mask_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch();
    const uint64_t handler = CODE + 0x300;
    const uint32_t words[6] = { 2, 0x400, 0x10, 0x20, 0x40, 0xa5a5a5a5 };
    const uint8_t guard = 0x5a;
    CHECK(rl_orbis_write(p, &handler, sizeof handler));
    CHECK(rl_orbis_write(p + 8, words, sizeof words));
    CHECK(rl_orbis_write(p + 63, &guard, 1));
    CHECK(rl_orbis_write(p + 96, &guard, 1));
    CHECK_EQ(H3("sigaction", 10, p, 0), 0);
    CHECK_EQ(H3("sigaction", 10, 0, p + 64), 0);
    uint8_t record[34];
    CHECK(rl_orbis_read(p + 63, record, sizeof record));
    CHECK_EQ(record[0], guard);
    CHECK_EQ(rl_ld64(record, 1), handler);
    CHECK_EQ(rl_ld32(record, 9), words[0]);
    for (unsigned i = 0; i < 4; i++)
        CHECK_EQ(rl_ld32(record, 13 + i * 4), words[1 + i]);
    CHECK_EQ(rl_ld32(record, 29), 0);
    CHECK_EQ(record[33], guard);
    rl_orbis_call call = { .c = g_c };
    CHECK_EQ(rl_orbis_signal_post(rl_orbis_self(), 10, false), 0);
    CHECK(rl_orbis_signal_take(&call));
    CHECK_EQ(call.wait_signal.number, 10);
    for (unsigned i = 0; i < 4; i++)
        CHECK_EQ(call.wait_signal.mask[i], words[1 + i]);
}

TEST(orbis_ps4_lib_sigaction_mask_contract) { lib_sigaction_mask_contract(false); }
TEST(orbis_ps5_lib_sigaction_mask_contract) { lib_sigaction_mask_contract(true); }

static void lib_sigaction_rights(bool ps5, bool output)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = DATA + RL_ORBIS_PAGE;
    uint64_t record[4] = { CODE + 0x300, 2, 0, 0 };
    CHECK_EQ(rl_orbis_map_fixed(p, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK(rl_orbis_write(p, record, sizeof record));
    CHECK_EQ(rl_orbis_protect(p, RL_ORBIS_PAGE, output ? RL_ORBIS_PROT_READ : 0), 0);
    CHECK_EQ(H3("sigaction", 10, output ? 0 : p, output ? p : 0), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EFAULT);
    CHECK_EQ(rl_orbis_protect(p, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(rl_orbis_ld64(p), record[0]);
    CHECK_EQ(H3("sigaction", 10, 0, p), 0);
    CHECK_EQ(rl_orbis_ld64(p), 0);
}

TEST(orbis_ps4_lib_sigaction_rights_input) { lib_sigaction_rights(false, false); }
TEST(orbis_ps4_lib_sigaction_rights_output) { lib_sigaction_rights(false, true); }
TEST(orbis_ps5_lib_sigaction_rights_input) { lib_sigaction_rights(true, false); }
TEST(orbis_ps5_lib_sigaction_rights_output) { lib_sigaction_rights(true, true); }

static void raw_signal_request(uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, int error)
{
    g_c->r[RL_X64_RAX] = nr;
    g_c->r[RL_X64_RDI] = a0;
    g_c->r[RL_X64_RSI] = a1;
    g_c->r[RL_X64_RDX] = a2;
    g_c->cf = !error;
    CHECK_EQ(rl_x64_trap(g_c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL), RL_OK);
    CHECK_EQ(g_c->cf, !!error);
    CHECK_EQ(g_c->r[RL_X64_RAX], error);
}

static void raw_sigaction_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch();
    const uint64_t handler = CODE + 0x300;
    const uint32_t flags_and_mask[6] = { 2, 0x10500, 0x10, 0x20, 0x40, 0xa5a5a5a5 };
    const uint64_t sent = UINT64_C(0xfedcba9876543210);
    CHECK(rl_orbis_write(p, &handler, sizeof handler));
    CHECK(rl_orbis_write(p + 8, flags_and_mask, sizeof flags_and_mask));
    CHECK(rl_orbis_write(p + 96, &sent, sizeof sent));
    rl_orbis_set_errno(RL_ORBIS_EEXIST);
    raw_signal_request(416, 0, UINT64_MAX, 0, RL_ORBIS_EFAULT);
    raw_signal_request(416, 0, 0, 0, RL_ORBIS_EINVAL);
    raw_signal_request(416, 9, p, 0, RL_ORBIS_EINVAL);
    raw_signal_request(416, UINT64_C(0xfeedbeef0000000a), p, CODE, RL_ORBIS_EFAULT);
    raw_signal_request(416, 10, 0, p + 64, 0);
    CHECK_EQ(rl_orbis_ld64(p + 64), handler);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), p + 72), 2);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), p + 76), 0x400);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), p + 88), 0x40);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), p + 92), 0);
    CHECK_EQ(rl_orbis_ld64(p + 96), sent);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EEXIST);
}

TEST(orbis_ps4_raw_sigaction_contract) { raw_sigaction_contract(false); }
TEST(orbis_ps5_raw_sigaction_contract) { raw_sigaction_contract(true); }

static void raw_thread_signal_liveness(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t out = scratch();
    CHECK_EQ(raw_thr_self(out), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    const uint64_t id = rl_orbis_ld64(out);
    CHECK(id > 0);
    CHECK(id < INT32_MAX);
    rl_orbis_set_errno(RL_ORBIS_EEXIST);
    raw_signal_request(433, id, 0, 0, 0);
    raw_signal_request(433, id + 1, 0, 0, RL_ORBIS_ESRCH);
    raw_signal_request(433, 0, 0, 0, RL_ORBIS_ESRCH);
    raw_signal_request(433, id | (1ull << 32), 0, 0, RL_ORBIS_ESRCH);
    raw_signal_request(433, UINT64_MAX, 0, 0, RL_ORBIS_ESRCH);
    raw_signal_request(343, out + 32, 0, 0, 0);
    CHECK_EQ(rl_orbis_ld64(out + 32), 0);
    CHECK_EQ(rl_orbis_ld64(out + 40), 0);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EEXIST);
}

TEST(orbis_ps4_raw_thread_signal_liveness) { raw_thread_signal_liveness(false); }
TEST(orbis_ps5_raw_thread_signal_liveness) { raw_thread_signal_liveness(true); }

static void raw_thr_name_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch();
    CHECK_EQ(raw_thr_self(p), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    const uint64_t id = rl_orbis_ld64(p);
    const char good[] = "guest worker";
    const char too_long[] = "12345678901234567890";
    CHECK(rl_orbis_write(p + 32, good, sizeof good));
    CHECK(rl_orbis_write(p + 64, too_long, sizeof too_long));
    rl_orbis_set_errno(RL_ORBIS_EEXIST);
    raw_signal_request(464, id, p + 32, 0, 0);
    CHECK(strcmp(rl_orbis_self()->name, good) == 0);
    raw_signal_request(464, id, p + 64, 0, RL_ORBIS_ENAMETOOLONG);
    CHECK(strcmp(rl_orbis_self()->name, good) == 0);
    raw_signal_request(464, id + 1, UINT64_MAX, 0, RL_ORBIS_EFAULT);
    raw_signal_request(464, id + 1, p + 32, 0, RL_ORBIS_ESRCH);
    raw_signal_request(464, id, 0, 0, 0);
    CHECK_EQ(rl_orbis_self()->name[0], 0);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EEXIST);
}

TEST(orbis_ps4_raw_thr_name_contract) { raw_thr_name_contract(false); }
TEST(orbis_ps5_raw_thr_name_contract) { raw_thr_name_contract(true); }

static void raw_thr_kill2_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch();
    CHECK_EQ(raw_thr_self(p), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    const uint64_t id = rl_orbis_ld64(p);
    const uint64_t args[6] = { 0 };
    CHECK_EQ(raw_vm_call(20, args), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    const uint64_t pid = g_c->r[RL_X64_RAX];
    rl_orbis_set_errno(RL_ORBIS_EEXIST);
    raw_signal_request(481, pid, id, 0, 0);
    raw_signal_request(481, pid, id + 1, 0, RL_ORBIS_ESRCH);
    raw_signal_request(481, pid + 1, id, 0, RL_ORBIS_ESRCH);
    raw_signal_request(481, pid, UINT64_MAX, 0, RL_ORBIS_ESRCH);
    raw_signal_request(481, pid, id, 129, RL_ORBIS_EINVAL);
    raw_signal_request(343, p + 32, 0, 0, 0);
    CHECK_EQ(rl_orbis_ld64(p + 32), 0);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EEXIST);
}

TEST(orbis_ps4_raw_thr_kill2_contract) { raw_thr_kill2_contract(false); }
TEST(orbis_ps5_raw_thr_kill2_contract) { raw_thr_kill2_contract(true); }

static void raw_signal_followup(bool ps5, uint32_t nr)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch();
    const uint64_t zero[3] = { 0, 0, 0 };
    CHECK(rl_orbis_write(p, zero, sizeof zero));
    switch (nr) {
    case 346: {
        const uint32_t mask[4] = { 1u << 9, 0, 0, 0 };
        const uint64_t action[4] = { CODE + 0x300, 0, 0, 0 };
        const uint64_t args[6] = { p, 0, UINT64_MAX };
        CHECK(rl_orbis_write(p, mask, sizeof mask));
        CHECK(rl_orbis_write(p + 32, action, sizeof action));
        CHECK_EQ(H3("sigaction", 10, p + 32, 0), 0);
        raw_signal_request(340, 1, p, 0, 0);
        g_handler_hits = 0;
        CHECK_EQ(H1("raise", 10), 0);
        CHECK_EQ(raw_vm_call(346, args), RL_OK);
        CHECK_EQ(g_c->cf, 0);
        CHECK_EQ(g_c->r[RL_X64_RAX], 10);
        CHECK_EQ(g_handler_hits, 0);
        raw_signal_request(343, p + 64, 0, 0, 0);
        CHECK_EQ(rl_orbis_ld64(p + 64), 0);
        raw_signal_request(346, UINT64_MAX, 0, 0, RL_ORBIS_EFAULT);
        break;
    }
    case 442:
        raw_signal_request(442, p, 0, 0, RL_ORBIS_ETIMEDOUT);
        raw_signal_request(442, UINT64_MAX, 0, 0, RL_ORBIS_EFAULT);
        break;
    case 443:
        CHECK_EQ(raw_thr_self(p + 32), RL_OK);
        CHECK_EQ(g_c->cf, 0);
        raw_signal_request(443, rl_orbis_ld64(p + 32), 0, 0, 0);
        raw_signal_request(443, rl_orbis_ld64(p + 32), 0, 0, 0);
        raw_signal_request(442, p, 0, 0, 0);
        raw_signal_request(442, p, 0, 0, RL_ORBIS_ETIMEDOUT);
        raw_signal_request(443, 0, 0, 0, RL_ORBIS_ESRCH);
        break;
    case 456: {
        raw_process_call(20, 0, 0, false, 1);
        const uint64_t pid = g_c->r[RL_X64_RAX];
        raw_signal_request(456, pid, 0, 0, 0);
        raw_signal_request(456, pid + 1, 0, 0, RL_ORBIS_ESRCH);
        raw_signal_request(456, 0, 0, 0, RL_ORBIS_EINVAL);
        raw_signal_request(456, pid, 129, 0, RL_ORBIS_EINVAL);
        raw_signal_request(343, p + 64, 0, 0, 0);
        CHECK_EQ(rl_orbis_ld64(p + 64), 0);
        break;
    }
    }
}

TEST(orbis_ps4_raw_signal_followup_waitinfo) { raw_signal_followup(false, 346); }
TEST(orbis_ps5_raw_signal_followup_waitinfo) { raw_signal_followup(true, 346); }
TEST(orbis_ps4_raw_signal_followup_suspend) { raw_signal_followup(false, 442); }
TEST(orbis_ps5_raw_signal_followup_suspend) { raw_signal_followup(true, 442); }
TEST(orbis_ps4_raw_signal_followup_wake) { raw_signal_followup(false, 443); }
TEST(orbis_ps5_raw_signal_followup_wake) { raw_signal_followup(true, 443); }
TEST(orbis_ps4_raw_signal_followup_queue) { raw_signal_followup(false, 456); }
TEST(orbis_ps5_raw_signal_followup_queue) { raw_signal_followup(true, 456); }

static void raw_process_group_followup(bool ps5, uint32_t nr)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch();
    const uint64_t guard = UINT64_C(0x9678574021322314);
    CHECK(rl_orbis_write(p, &guard, sizeof guard));
    switch (nr) {
    case 7: {
        const uint64_t args[6] = { UINT32_MAX, p, 1, UINT64_MAX };
        CHECK_EQ(raw_vm_call(7, args), RL_OK);
        CHECK_EQ(g_c->cf, 1);
        CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_ECHILD);
        CHECK_EQ(rl_orbis_ld64(p), guard);
        raw_signal_request(7, UINT32_MAX, p, 0x40000000, RL_ORBIS_EINVAL);
        break;
    }
    case 82:
        raw_signal_request(82, 2, 0, 0, RL_ORBIS_ESRCH);
        raw_signal_request(82, 0, UINT32_MAX, 0, RL_ORBIS_EINVAL);
        raw_signal_request(82, 0, 2, 0, RL_ORBIS_EPERM);
        break;
    case 147:
        raw_signal_request(147, 0, 0, 0, RL_ORBIS_EPERM);
        break;
    case 310: {
        raw_signal_request(310, 2, 0, 0, RL_ORBIS_ESRCH);
        const uint64_t args[6] = { 0 };
        CHECK_EQ(raw_vm_call(310, args), RL_PENDING);
        break;
    }
    case 677: {
        uint64_t args[6] = { 7, 0, p, 17, UINT64_MAX, UINT64_MAX };
        CHECK_EQ(raw_vm_call(677, args), RL_OK);
        CHECK_EQ(g_c->cf, 1);
        CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_ECHILD);
        CHECK_EQ(rl_orbis_ld64(p), guard);
        args[3] = 1;
        CHECK_EQ(raw_vm_call(677, args), RL_OK);
        CHECK_EQ(g_c->cf, 1);
        CHECK_EQ(g_c->r[RL_X64_RAX], RL_ORBIS_EINVAL);
        CHECK_EQ(rl_orbis_ld64(p), guard);
        break;
    }
    }
}

TEST(orbis_ps4_raw_proc_next_wait4) { raw_process_group_followup(false, 7); }
TEST(orbis_ps5_raw_proc_next_wait4) { raw_process_group_followup(true, 7); }
TEST(orbis_ps4_raw_proc_next_setpgid) { raw_process_group_followup(false, 82); }
TEST(orbis_ps5_raw_proc_next_setpgid) { raw_process_group_followup(true, 82); }
TEST(orbis_ps4_raw_proc_next_setsid) { raw_process_group_followup(false, 147); }
TEST(orbis_ps5_raw_proc_next_setsid) { raw_process_group_followup(true, 147); }
TEST(orbis_ps4_raw_proc_next_getsid) { raw_process_group_followup(false, 310); }
TEST(orbis_ps5_raw_proc_next_getsid) { raw_process_group_followup(true, 310); }
TEST(orbis_ps5_raw_proc_next_wait6) { raw_process_group_followup(true, 677); }

static void raw_sched_followup(bool ps5, uint32_t nr)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch();
    const uint32_t priority = 444;
    CHECK(rl_orbis_write(p, &priority, sizeof priority));
    if (nr == 96 || nr == 100) {
        raw_signal_request(nr, 0, 2, 0, RL_ORBIS_ESRCH);
        raw_signal_request(nr, 3, 0, 0, RL_ORBIS_EINVAL);
        if (nr == 96) {
            raw_signal_request(96, 0, 0, 5, 0);
            raw_process_call(100, 0, 1, false, 5);
            raw_process_call(100, 1, 0, false, 5);
            raw_process_call(100, 2, 1000, false, 5);
            raw_signal_request(96, 1, 1, 100, 0);
            raw_process_call(100, 0, 0, false, 20);
            raw_signal_request(96, 2, 0, UINT32_MAX, RL_ORBIS_EACCES);
            raw_process_call(100, 2, 0, false, 20);
        } else {
            raw_process_call(100, 0, 0, false, 0);
            raw_process_call(100, 1, 1, false, 0);
            raw_process_call(100, 2, 1000, false, 0);
        }
    } else if (nr == 327) {
        raw_signal_request(327, 0, p, 0, 0);
        raw_signal_request(328, 0, p + 16, 0, 0);
        CHECK_EQ(rl_orbis_ld64(p + 16), priority);
        raw_signal_request(327, 2, p, 0, RL_ORBIS_ESRCH);
        raw_signal_request(327, 2, UINT64_MAX, 0, RL_ORBIS_EFAULT);
    } else {
        raw_signal_request(329, 0, 1, p, RL_ORBIS_EPERM);
        raw_signal_request(329, 2, 1, p, RL_ORBIS_ESRCH);
        raw_signal_request(329, 2, 1, UINT64_MAX, RL_ORBIS_EFAULT);
        raw_signal_request(328, 0, p + 16, 0, 0);
        CHECK_EQ(rl_orbis_ld64(p + 16), RL_ORBIS_PRIO_DEFAULT);
    }
}

TEST(orbis_ps4_raw_sched_next_setpriority) { raw_sched_followup(false, 96); }
TEST(orbis_ps5_raw_sched_next_setpriority) { raw_sched_followup(true, 96); }
TEST(orbis_ps4_raw_sched_next_getpriority) { raw_sched_followup(false, 100); }
TEST(orbis_ps5_raw_sched_next_getpriority) { raw_sched_followup(true, 100); }
TEST(orbis_ps4_raw_sched_next_setparam) { raw_sched_followup(false, 327); }
TEST(orbis_ps5_raw_sched_next_setparam) { raw_sched_followup(true, 327); }
TEST(orbis_ps4_raw_sched_next_setscheduler) { raw_sched_followup(false, 329); }
TEST(orbis_ps5_raw_sched_next_setscheduler) { raw_sched_followup(true, 329); }

static void raw_id_followup(bool ps5, uint32_t nr)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch();
    const bool group = nr == 80 || nr == 127 || nr == 181 || nr == 182 || nr == 312;
    CHECK_EQ(raw_vm_call(group ? 47 : 25, (uint64_t[6]){0}), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    const uint32_t id = (uint32_t)g_c->r[RL_X64_RAX];
    CHECK(id != 0 && id != UINT32_MAX);
    if (nr == 80) {
        CHECK(rl_orbis_write(p, &id, sizeof id));
        raw_signal_request(nr, 1, p, 0, RL_ORBIS_EPERM);
        raw_signal_request(nr, 0, UINT64_MAX, 0, RL_ORBIS_EPERM);
        raw_signal_request(nr, 1, UINT64_MAX, 0, RL_ORBIS_EFAULT);
        raw_signal_request(nr, UINT32_MAX, p, 0, RL_ORBIS_EINVAL);
        CHECK_EQ(raw_vm_call(79, (uint64_t[6]){1, p + 32}), RL_OK);
        CHECK_EQ(g_c->cf, 0);
        CHECK_EQ(g_c->r[RL_X64_RAX], 1);
        CHECK_EQ(rl_orbis_ld64(p + 32), id);
    } else {
        const bool pair = nr == 126 || nr == 127;
        const bool triple = nr == 311 || nr == 312;
        raw_signal_request(nr, id, id, id, 0);
        raw_signal_request(nr, 0, id, id, RL_ORBIS_EPERM);
        if (pair || triple) {
            raw_signal_request(nr, UINT32_MAX, UINT32_MAX, UINT32_MAX, 0);
            raw_signal_request(nr, id, 0, id, RL_ORBIS_EPERM);
        } else {
            raw_signal_request(nr, UINT32_MAX, 0, 0, RL_ORBIS_EPERM);
        }
        if (triple)
            raw_signal_request(nr, id, id, 0, RL_ORBIS_EPERM);
        raw_signal_request(group ? 361 : 360, p, p + 8, p + 16, 0);
        CHECK_EQ(rl_orbis_ld64(p), id);
        CHECK_EQ(rl_orbis_ld64(p + 8), id);
        CHECK_EQ(rl_orbis_ld64(p + 16), id);
    }
}

TEST(orbis_ps4_raw_id_next_setuid) { raw_id_followup(false, 23); }
TEST(orbis_ps5_raw_id_next_setuid) { raw_id_followup(true, 23); }
TEST(orbis_ps4_raw_id_next_setgroups) { raw_id_followup(false, 80); }
TEST(orbis_ps5_raw_id_next_setgroups) { raw_id_followup(true, 80); }
TEST(orbis_ps4_raw_id_next_setreuid) { raw_id_followup(false, 126); }
TEST(orbis_ps5_raw_id_next_setreuid) { raw_id_followup(true, 126); }
TEST(orbis_ps4_raw_id_next_setregid) { raw_id_followup(false, 127); }
TEST(orbis_ps5_raw_id_next_setregid) { raw_id_followup(true, 127); }
TEST(orbis_ps4_raw_id_next_setgid) { raw_id_followup(false, 181); }
TEST(orbis_ps5_raw_id_next_setgid) { raw_id_followup(true, 181); }
TEST(orbis_ps4_raw_id_next_setegid) { raw_id_followup(false, 182); }
TEST(orbis_ps5_raw_id_next_setegid) { raw_id_followup(true, 182); }
TEST(orbis_ps4_raw_id_next_seteuid) { raw_id_followup(false, 183); }
TEST(orbis_ps5_raw_id_next_seteuid) { raw_id_followup(true, 183); }
TEST(orbis_ps4_raw_id_next_setresuid) { raw_id_followup(false, 311); }
TEST(orbis_ps5_raw_id_next_setresuid) { raw_id_followup(true, 311); }
TEST(orbis_ps4_raw_id_next_setresgid) { raw_id_followup(false, 312); }
TEST(orbis_ps5_raw_id_next_setresgid) { raw_id_followup(true, 312); }

static void raw_sigprocmask_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    uint64_t s = scratch();
    const uint32_t sig10 = 1u << 9;
    const uint32_t input[4] = { sig10 | (1u << 8) | (1u << 16), 0, 0, 0x10 };
    const uint64_t sentinel = UINT64_C(0x0123456789abcdef);
    CHECK(rl_orbis_write(s, input, sizeof input));
    CHECK(rl_orbis_write(s + 48, &sentinel, sizeof sentinel));
    raw_signal_request(340, 9, 0, s + 32, 0);
    CHECK_EQ(rl_orbis_ld64(s + 32), 0);
    CHECK_EQ(rl_orbis_ld64(s + 40), 0);
    CHECK_EQ(rl_orbis_ld64(s + 48), sentinel);
    raw_signal_request(340, 9, s, s + 32, RL_ORBIS_EINVAL);
    raw_signal_request(340, 9, UINT64_MAX, 0, RL_ORBIS_EFAULT);
    raw_signal_request(340, 1, s, CODE, RL_ORBIS_EFAULT);
    raw_signal_request(340, 0, 0, s + 32, 0);
    CHECK_EQ(rl_orbis_ld64(s + 32), sig10);
    CHECK_EQ(rl_orbis_ld64(s + 40), UINT64_C(0x10) << 32);
    const uint64_t handler[4] = { CODE + 0x300, 0, 0, 0 };
    CHECK(rl_orbis_write(s + 64, handler, sizeof handler));
    CHECK_EQ(H3("sigaction", 10, s + 64, 0), 0);
    g_handler_hits = 0;
    CHECK_EQ(H1("raise", 10), 0);
    CHECK_EQ(g_handler_hits, 0);
    raw_signal_request(340, 2, s, s + 32, 0);
    CHECK_EQ(rl_orbis_ld64(s + 32), sig10);
    CHECK_EQ(g_handler_hits, 1);
    raw_signal_request(340, 3, s, 0, 0);
    raw_signal_request(340, 0, 0, s + 32, 0);
    CHECK_EQ(rl_orbis_ld64(s + 32), sig10);
}

TEST(orbis_ps5_raw_sigprocmask_contract) { raw_sigprocmask_contract(true); }
TEST(orbis_ps4_raw_sigprocmask_contract) { raw_sigprocmask_contract(false); }

static void raw_sigsuspend_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch();
    const uint32_t sig10 = 1u << 9;
    const uint32_t previous[4] = { sig10, 0, 0, 0 };
    const uint32_t temporary[4] = { 0 };
    const uint64_t handler[4] = { CODE + 0x300, 0, 0, 0 };
    CHECK(rl_orbis_write(p, previous, sizeof previous));
    CHECK(rl_orbis_write(p + 16, temporary, sizeof temporary));
    CHECK(rl_orbis_write(p + 32, handler, sizeof handler));
    CHECK_EQ(H3("sigaction", 10, p + 32, 0), 0);
    raw_signal_request(340, 1, p, 0, 0);
    g_handler_hits = 0;
    CHECK_EQ(H1("raise", 10), 0);
    CHECK_EQ(g_handler_hits, 0);
    raw_signal_request(341, UINT64_MAX, 0, 0, RL_ORBIS_EFAULT);
    CHECK_EQ(g_handler_hits, 0);
    raw_signal_request(343, p + 64, 0, 0, 0);
    CHECK_EQ(rl_orbis_ld64(p + 64), sig10);
    rl_orbis_set_errno(RL_ORBIS_EEXIST);
    raw_signal_request(341, p + 16, 0, 0, RL_ORBIS_EINTR);
    CHECK_EQ(g_handler_hits, 1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EEXIST);
    raw_signal_request(340, 0, 0, p + 64, 0);
    CHECK_EQ(rl_orbis_ld64(p + 64), sig10);
    CHECK_EQ(rl_orbis_ld64(p + 72), 0);
    raw_signal_request(343, p + 64, 0, 0, 0);
    CHECK_EQ(rl_orbis_ld64(p + 64), 0);
    CHECK_EQ(rl_orbis_ld64(p + 72), 0);
}

TEST(orbis_ps4_raw_sigsuspend_contract) { raw_sigsuspend_contract(false); }
TEST(orbis_ps5_raw_sigsuspend_contract) { raw_sigsuspend_contract(true); }

static void raw_sigwait_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch();
    const uint32_t mask[4] = { 1u << 9, 0, 0, 0 };
    const uint64_t handler[4] = { CODE + 0x300, 0, 0, 0 };
    CHECK(rl_orbis_write(p, mask, sizeof mask));
    CHECK(rl_orbis_write(p + 32, handler, sizeof handler));
    CHECK_EQ(H3("sigaction", 10, p + 32, 0), 0);
    raw_signal_request(340, 1, p, 0, 0);
    g_handler_hits = 0;
    CHECK_EQ(H1("raise", 10), 0);
    rl_orbis_set_errno(RL_ORBIS_EEXIST);
    raw_process_call(429, p, p + 64, false, 0);
    CHECK_EQ(rl_orbis_ld64(p + 64), 10);
    CHECK_EQ(g_handler_hits, 0);
    raw_signal_request(343, p + 80, 0, 0, 0);
    CHECK_EQ(rl_orbis_ld64(p + 80), 0);
    raw_signal_request(340, 0, 0, p + 80, 0);
    CHECK_EQ(rl_orbis_ld64(p + 80), mask[0]);
    raw_process_call(429, UINT64_MAX, p + 64, false, RL_ORBIS_EFAULT);
    CHECK_EQ(H1("raise", 10), 0);
    raw_process_call(429, p, UINT64_MAX, false, RL_ORBIS_EFAULT);
    raw_signal_request(343, p + 80, 0, 0, 0);
    CHECK_EQ(rl_orbis_ld64(p + 80), 0);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EEXIST);
}

TEST(orbis_ps4_raw_sigwait_contract) { raw_sigwait_contract(false); }
TEST(orbis_ps5_raw_sigwait_contract) { raw_sigwait_contract(true); }

static void raw_sigtimedwait_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch();
    const uint32_t mask[4] = { 1u << 9, 0, 0, 0 };
    const uint64_t handler[4] = { CODE + 0x300, 0, 0, 0 };
    const int64_t timeout[2] = { 0, 0 };
    CHECK(rl_orbis_write(p, mask, sizeof mask));
    CHECK(rl_orbis_write(p + 16, timeout, sizeof timeout));
    CHECK(rl_orbis_write(p + 32, handler, sizeof handler));
    CHECK_EQ(H3("sigaction", 10, p + 32, 0), 0);
    raw_signal_request(340, 1, p, 0, 0);
    g_handler_hits = 0;
    CHECK_EQ(H1("raise", 10), 0);
    const uint64_t args[6] = { p, 0, p + 16 };
    CHECK_EQ(raw_vm_call(345, args), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    CHECK_EQ(g_c->r[RL_X64_RAX], 10);
    CHECK_EQ(g_handler_hits, 0);
    raw_signal_request(345, p, 0, p + 16, RL_ORBIS_EAGAIN);
    raw_signal_request(345, p, 0, UINT64_MAX, RL_ORBIS_EFAULT);
}

TEST(orbis_ps4_raw_sigtimedwait_contract) { raw_sigtimedwait_contract(false); }
TEST(orbis_ps5_raw_sigtimedwait_contract) { raw_sigtimedwait_contract(true); }

static void raw_wait_signal_interrupt(bool ps5, bool timed)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch();
    const uint32_t set[4] = { 1u << 9, 0, 0, 0 };
    const uint64_t handler[4] = { CODE + 0x300, 0, 0, 0 };
    const int64_t delay[2] = { 0, 1000000 };
    CHECK(rl_orbis_write(p, set, sizeof set));
    CHECK(rl_orbis_write(p + 16, delay, sizeof delay));
    CHECK(rl_orbis_write(p + 32, handler, sizeof handler));
    CHECK_EQ(H3("sigaction", 12, p + 32, 0), 0);
    if (timed)
        raw_signal_request(345, p, 0, p + 16, RL_ORBIS_EAGAIN);
    CHECK_EQ(rl_orbis_signal_post(rl_orbis_self(), 12, false), 0);
    g_handler_hits = 0;
    if (timed)
        raw_signal_request(345, p, 0, p + 16, RL_ORBIS_EINTR);
    else
        raw_process_call(429, p, p + 64, false, RL_ORBIS_EINTR);
    CHECK_EQ(g_handler_hits, 1);
    CHECK_EQ(g_handler_sig, 12);
    raw_signal_request(343, p + 80, 0, 0, 0);
    CHECK_EQ(rl_orbis_ld64(p + 80), 0);
}

TEST(orbis_ps4_raw_wait_signal_interrupt) { raw_wait_signal_interrupt(false, false); }
TEST(orbis_ps5_raw_wait_signal_interrupt) { raw_wait_signal_interrupt(true, false); }
TEST(orbis_ps4_raw_wait_signal_interrupt_timed) { raw_wait_signal_interrupt(false, true); }
TEST(orbis_ps5_raw_wait_signal_interrupt_timed) { raw_wait_signal_interrupt(true, true); }

static void raw_sigpending_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    uint64_t s = scratch();
    const uint32_t sig10 = 1u << 9;
    const uint32_t blocked[4] = { sig10, 0, 0, 0 };
    const uint64_t handler[4] = { CODE + 0x300, 0, 0, 0 };
    const uint64_t sentinel = UINT64_C(0x0123456789abcdef);
    CHECK(rl_orbis_write(s, blocked, sizeof blocked));
    CHECK(rl_orbis_write(s + 16, handler, sizeof handler));
    CHECK(rl_orbis_write(s + 64, &sentinel, sizeof sentinel));
    CHECK_EQ(H3("sigaction", 10, s + 16, 0), 0);
    CHECK_EQ(H3("sigprocmask", 1, s, 0), 0);
    g_handler_hits = 0;
    CHECK_EQ(H1("raise", 10), 0);
    CHECK_EQ(H1("raise", 10), 0);
    CHECK_EQ(g_handler_hits, 0);
    for (unsigned i = 0; i < 2; ++i) {
        raw_signal_request(343, s + 48, 0, 0, 0);
        CHECK_EQ(rl_orbis_ld64(s + 48), sig10);
        CHECK_EQ(rl_orbis_ld64(s + 56), 0);
        CHECK_EQ(rl_orbis_ld64(s + 64), sentinel);
    }
    raw_signal_request(343, 0, 0, 0, RL_ORBIS_EFAULT);
    raw_signal_request(343, CODE, 0, 0, RL_ORBIS_EFAULT);
    CHECK_EQ(H3("sigprocmask", 2, s, 0), 0);
    CHECK_EQ(g_handler_hits, 1);
    raw_signal_request(343, s + 48, 0, 0, 0);
    CHECK_EQ(rl_orbis_ld64(s + 48), 0);
    CHECK_EQ(rl_orbis_ld64(s + 56), 0);
}

TEST(orbis_ps5_raw_sigpending_contract) { raw_sigpending_contract(true); }
TEST(orbis_ps4_raw_sigpending_contract) { raw_sigpending_contract(false); }

static void raw_process_sigpending_contract(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t s = scratch();
    const uint32_t thread_bit = 1u << 9, process_bit = 1u << 11;
    const uint32_t blocked[4] = { thread_bit | process_bit, 0, 0, 0 };
    const uint64_t handler[4] = { CODE + 0x300, 0, 0, 0 };
    CHECK(rl_orbis_write(s, blocked, sizeof blocked));
    CHECK(rl_orbis_write(s + 16, handler, sizeof handler));
    CHECK_EQ(H3("sigaction", 10, s + 16, 0), 0);
    CHECK_EQ(H3("sigaction", 12, s + 16, 0), 0);
    raw_signal_request(340, 1, s, 0, 0);
    g_handler_hits = 0;
    CHECK_EQ(H1("raise", 10), 0);
    const uint64_t args[6] = { 0 };
    CHECK_EQ(raw_vm_call(20, args), RL_OK);
    CHECK_EQ(g_c->cf, 0);
    const uint64_t pid = g_c->r[RL_X64_RAX];
    raw_signal_request(37, pid, 12, 0, 0);
    CHECK_EQ(g_handler_hits, 0);
    raw_signal_request(343, s + 48, 0, 0, 0);
    CHECK_EQ(rl_orbis_ld64(s + 48), thread_bit | process_bit);
    CHECK_EQ(rl_orbis_ld64(s + 56), 0);
    CHECK(rl_orbis_write(s, &process_bit, sizeof process_bit));
    raw_signal_request(340, 2, s, 0, 0);
    CHECK_EQ(g_handler_hits, 1);
    CHECK_EQ(g_handler_sig, 12);
    raw_signal_request(343, s + 48, 0, 0, 0);
    CHECK_EQ(rl_orbis_ld64(s + 48), thread_bit);
    raw_signal_request(37, pid + 1, 12, 0, RL_ORBIS_ESRCH);
    raw_signal_request(37, pid, 129, 0, RL_ORBIS_EINVAL);
}

TEST(orbis_ps4_raw_process_sigpending_contract) { raw_process_sigpending_contract(false); }

static void raw_timer_expiry(bool ps5, bool posix)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t s = scratch(), in = s + 64, out = s + 104, idp = s + 160, nap = s + 192;
    const uint64_t action[4] = { CODE + 0x300, 0, 0, 0 };
    const uint64_t delay[2] = { 1, 0 };
    const int64_t timer[4] = { 0, 0, 0, posix ? 20000000 : 20000 };
    const uint64_t guard = UINT64_C(0xa5b6c7d8e9f00123);
    CHECK(rl_orbis_write(s, action, sizeof action));
    CHECK_EQ(H3("sigaction", 14, s, 0), 0);
    CHECK(rl_orbis_write(in, timer, sizeof timer));
    CHECK(rl_orbis_write(nap, delay, sizeof delay));
    CHECK(rl_orbis_write(out - 8, &guard, sizeof guard));
    CHECK(rl_orbis_write(out + 32, &guard, sizeof guard));
    CHECK(rl_orbis_write(idp, &guard, sizeof guard));
    g_handler_hits = 0;
    uint32_t id = 0;
    if (posix) {
        raw_signal_request(235, 0, 0, idp, 0);
        CHECK(rl_orbis_read(idp, &id, sizeof id));
        CHECK(id >= 3);
        CHECK_EQ(rl_orbis_ld64(idp) >> 32, guard >> 32);
        raw_signal_request(238, id, out, 0, 0);
        raw_signal_request(239, id, 0, 0, 0);
        raw_signal_request(237, id, 0, in, 0);
    } else {
        raw_signal_request(83, 0, in, 0, 0);
    }
    if (!g_handler_hits) {
        const int rc = raw_clock_trap(240, nap, 0);
        CHECK_EQ(rc, RL_OK);
    }
    CHECK_EQ(g_handler_hits, 1);
    CHECK_EQ(g_handler_sig, 14);
    raw_signal_request(posix ? 238 : 86, id, out, 0, 0);
    for (unsigned i = 0; i < 4; ++i)
        CHECK_EQ(rl_orbis_ld64(out + 8 * i), 0);
    CHECK_EQ(rl_orbis_ld64(out - 8), guard);
    CHECK_EQ(rl_orbis_ld64(out + 32), guard);
    if (posix) {
        raw_signal_request(236, id, 0, 0, 0);
        raw_signal_request(238, id, out, 0, RL_ORBIS_EINVAL);
    }
}

static void raw_timer_absolute_mono(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t s = scratch(), in = s + 32, out = s + 64, idp = s + 96, nap = s + 112;
    const uint64_t action[4] = { CODE + 0x300, 0, 0, 0 };
    const int64_t delay[2] = { 1, 0 };
    int64_t timer[4] = { 0, 0, 0, 0 };
    CHECK(rl_orbis_write(s, action, sizeof action));
    CHECK_EQ(H3("sigaction", 14, s, 0), 0);
    CHECK(rl_orbis_write(nap, delay, sizeof delay));
    CHECK(raw_io_result(235, 4, 0, idp, 0, 0));
    uint32_t id;
    CHECK(rl_orbis_read(idp, &id, sizeof id));
    CHECK(raw_io_result(232, 4, out, 0, 0, 0));
    timer[2] = (int64_t)rl_orbis_ld64(out) + 5;
    timer[3] = (int64_t)rl_orbis_ld64(out + 8);
    CHECK(rl_orbis_write(in, timer, sizeof timer));
    CHECK(raw_io_result(237, id, 1, in, 0, 0));
    CHECK(raw_io_result(238, id, out, 0, 0, 0));
    CHECK(rl_orbis_ld64(out + 16) <= 5);
    CHECK(rl_orbis_ld64(out + 16) || rl_orbis_ld64(out + 24));
    timer[2] = 0;
    timer[3] = 1;
    CHECK(rl_orbis_write(in, timer, sizeof timer));
    g_handler_hits = 0;
    CHECK(raw_io_result(237, id, 1, in, 0, 0));
    if (!g_handler_hits)
        CHECK_EQ(raw_clock_trap(240, nap, 0), RL_OK);
    CHECK_EQ(g_handler_hits, 1);
    CHECK_EQ(g_handler_sig, 14);
    CHECK(raw_io_result(238, id, out, 0, 0, 0));
    CHECK_EQ(rl_orbis_ld64(out + 16), 0);
    CHECK_EQ(rl_orbis_ld64(out + 24), 0);
    CHECK(raw_io_result(236, id, 0, 0, 0, 0));
}

TEST(orbis_ps4_raw_timer_absolute_mono) { raw_timer_absolute_mono(false); }
TEST(orbis_ps5_raw_timer_absolute_mono) { raw_timer_absolute_mono(true); }

static void raw_timer_invalid(bool ps5, uint32_t nr)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t s = scratch();
    const uint64_t zero[4] = { 0 };
    CHECK(rl_orbis_write(s, zero, sizeof zero));
    raw_signal_request(nr, UINT32_MAX, nr == 86 || nr == 238 ? s : 0, nr == 237 ? s : 0, RL_ORBIS_EINVAL);
}

TEST(orbis_ps4_raw_timer_interval_expiry) { raw_timer_expiry(false, false); }
TEST(orbis_ps5_raw_timer_interval_expiry) { raw_timer_expiry(true, false); }
TEST(orbis_ps4_raw_timer_posix_expiry) { raw_timer_expiry(false, true); }
TEST(orbis_ps5_raw_timer_posix_expiry) { raw_timer_expiry(true, true); }
TEST(orbis_ps4_raw_timer_getitimer_invalid) { raw_timer_invalid(false, 86); }
TEST(orbis_ps5_raw_timer_getitimer_invalid) { raw_timer_invalid(true, 86); }
TEST(orbis_ps4_raw_timer_delete_invalid) { raw_timer_invalid(false, 236); }
TEST(orbis_ps5_raw_timer_delete_invalid) { raw_timer_invalid(true, 236); }
TEST(orbis_ps4_raw_timer_settime_invalid) { raw_timer_invalid(false, 237); }
TEST(orbis_ps5_raw_timer_settime_invalid) { raw_timer_invalid(true, 237); }
TEST(orbis_ps4_raw_timer_gettime_invalid) { raw_timer_invalid(false, 238); }
TEST(orbis_ps5_raw_timer_gettime_invalid) { raw_timer_invalid(true, 238); }
TEST(orbis_ps4_raw_timer_getoverrun_invalid) { raw_timer_invalid(false, 239); }
TEST(orbis_ps5_raw_timer_getoverrun_invalid) { raw_timer_invalid(true, 239); }

static bool g_timer_restart;
static bool g_timer_hard_exit;
static uint32_t g_timer_first_id;
static uint64_t g_timer_exit_started;
static unsigned g_timer_runs;

static void timer_restart_checks(void)
{
    const uint64_t p = DATA + 128;
    const uint64_t iv[4] = { 0, 0, 0, 500000 };
    const uint64_t pt[4] = { 0, 0, 0, 600000000 };
    const uint64_t nap[2] = { 0, 700000000 };
    const uint32_t alarm[4] = { 1u << 13, 0, 0, 0 };
    CHECK(rl_orbis_write(p + 96, alarm, sizeof alarm));
    raw_signal_request(340, 1, p + 96, 0, 0);
    if (!g_timer_restart) {
        CHECK(rl_orbis_write(p, iv, sizeof iv));
        CHECK(rl_orbis_write(p + 32, pt, sizeof pt));
        raw_signal_request(235, 0, 0, p + 64, 0);
        CHECK(rl_orbis_read(p + 64, &g_timer_first_id, sizeof g_timer_first_id));
        raw_signal_request(83, 0, p, 0, 0);
        raw_signal_request(237, g_timer_first_id, 0, p + 32, 0);
        raw_signal_request(86, 0, p, 0, 0);
        CHECK(rl_orbis_ld64(p + 24) > 0);
        raw_signal_request(238, g_timer_first_id, p + 32, 0, 0);
        CHECK(rl_orbis_ld64(p + 56) > 0);
        g_timer_exit_started = rl_clock_ns();
    } else {
        raw_signal_request(86, 0, p, 0, 0);
        for (unsigned i = 0; i < 4; ++i)
            CHECK_EQ(rl_orbis_ld64(p + 8 * i), 0);
        raw_signal_request(238, g_timer_first_id, p + 32, 0, RL_ORBIS_EINVAL);
        CHECK(rl_orbis_write(p + 64, nap, sizeof nap));
        raw_signal_request(240, p + 64, 0, 0, 0);
        raw_signal_request(343, p + 96, 0, 0, 0);
        CHECK_EQ(rl_orbis_ld64(p + 96), 0);
    }
    ++g_timer_runs;
}

static uint64_t timer_restart_entry(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    g_c = c;
    timer_restart_checks();
    if (g_timer_hard_exit) {
        const uint64_t args[6] = { g_timer_runs == 1 ? 27 : 96 };
        return raw_vm_call(1, args);
    }
    c->pend.kind = RL_PEND_RETURN;
    return RL_PENDING;
}

static int run_armed_timer_program(bool ps5)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_program p = make_program(segs, NULL, 0, NULL, 0);
    const rl_fn_entry entry = { CODE, 0x10, 0, timer_restart_entry };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    p.gfx10 = ps5;
    return rl_orbis_run(&p);
}

#ifndef _WIN32
static int raw_timer_exit_child(void *profile)
{
    g_timer_hard_exit = true;
    g_timer_restart = false;
    g_timer_runs = 0;
    return run_armed_timer_program(*(const bool *)profile);
}

static int raw_timer_clock_stop_child(void *profile)
{
    g_c = boot_profile(NULL, *(const bool *)profile);
    if (!g_c)
        return 96;
    (void)raw_clock_trap(234, UINT32_C(0x12345678), scratch());
    return 97;
}
#endif

static void raw_timer_restart(bool ps5)
{
#ifndef _WIN32
    char log[4096];
    const int exit_code = in_child(raw_timer_exit_child, &ps5, log, sizeof log);
    if (exit_code != 27)
        fputs(log, stderr);
    CHECK_EQ(exit_code, 27);
#endif
    g_timer_hard_exit = false;
    g_timer_restart = false;
    g_timer_runs = 0;
    CHECK_EQ(run_armed_timer_program(ps5), 1);
    CHECK_EQ(g_timer_runs, 1);
    CHECK(g_timer_exit_started != 0 && rl_clock_ns() - g_timer_exit_started < UINT64_C(3000000000));
    g_timer_restart = true;
    g_c->pend = (rl_pending){ 0 };
    timer_restart_checks();
    CHECK_EQ(g_timer_runs, 2);
}

static void raw_timer_horizon(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch();
    const int64_t malformed[4] = { 0, 0, 0, -1 };
    const int64_t beyond[4] = { 0, 0, INT64_C(10000000000), 0 };
    const int64_t edge[4] = { 0, 0, INT64_MAX / 1000000000, INT64_MAX % 1000000000 };
    const int64_t legacy_limit[4] = { 0, 0, INT32_MAX / 2 + 1, 0 };
    raw_signal_request(235, 0, 0, p, 0);
    uint32_t id;
    CHECK(rl_orbis_read(p, &id, sizeof id));
    CHECK(rl_orbis_write(p + 16, legacy_limit, sizeof legacy_limit));
    raw_signal_request(83, 0, p + 16, 0, RL_ORBIS_EINVAL);
    CHECK(rl_orbis_write(p + 16, edge, sizeof edge));
    raw_signal_request(237, id, 0, p + 16, 0);
    raw_signal_request(238, id, p + 64, 0, 0);
    CHECK(rl_orbis_ld64(p + 80) > 0);
    CHECK(rl_orbis_write(p + 16, malformed, sizeof malformed));
    raw_signal_request(237, id, 0, p + 16, RL_ORBIS_EINVAL);
    CHECK(rl_orbis_write(p + 16, beyond, sizeof beyond));
    const uint64_t args[6] = { id, 0, p + 16 };
    CHECK_EQ(raw_vm_call(237, args), RL_PENDING);
    rl_orbis_timers_reset();
}

TEST(orbis_ps4_raw_pipe2_is_unknown)
{
    g_c = boot_profile(NULL, false);
    CHECK(g_c != NULL);
    const uint64_t p = scratch(), guard = UINT64_C(0xf2d9671b5e0834ca);
    CHECK(rl_orbis_write(p, &guard, sizeof guard));
    const uint64_t args[6] = { p, 4 };
    CHECK_EQ(raw_vm_call(687, args), RL_PENDING);
    CHECK_EQ(rl_orbis_ld64(p), guard);
}

TEST(orbis_ps4_raw_timer_armed_restart) { raw_timer_restart(false); }
TEST(orbis_ps5_raw_timer_armed_restart) { raw_timer_restart(true); }
TEST(orbis_ps4_raw_timer_horizon_stop) { raw_timer_horizon(false); }
TEST(orbis_ps5_raw_timer_horizon_stop) { raw_timer_horizon(true); }

static void raw_timer_storage_stop(bool ps5)
{
    g_c = boot_profile(NULL, ps5);
    CHECK(g_c != NULL);
    const uint64_t p = scratch();
    raw_signal_request(235, 0, 0, CODE, RL_ORBIS_EFAULT);
    for (uint32_t i = 3; i < 32; ++i) {
        raw_signal_request(235, 0, 0, p, 0);
        uint32_t id;
        CHECK(rl_orbis_read(p, &id, sizeof id));
        CHECK_EQ(id, i);
    }
    const uint64_t args[6] = { 0, 0, p };
    CHECK_EQ(raw_vm_call(235, args), RL_PENDING);
}

TEST(orbis_ps4_raw_timer_storage_stop) { raw_timer_storage_stop(false); }
TEST(orbis_ps5_raw_timer_storage_stop) { raw_timer_storage_stop(true); }
#ifndef _WIN32
static void raw_timer_clock_stop(bool ps5)
{
    char log[8192];
    CHECK_EQ(in_child(raw_timer_clock_stop_child, &ps5, log, sizeof log), RL_EXIT_SOFTWARE);
    CHECK(strstr(log, "sys_clock_getres") != NULL);
    CHECK(strstr(log, "unsupported clock ID") != NULL);
}

TEST(orbis_ps4_raw_timer_unknown_clock_stop) { raw_timer_clock_stop(false); }
TEST(orbis_ps5_raw_timer_unknown_clock_stop) { raw_timer_clock_stop(true); }
#endif
TEST(orbis_ps5_raw_process_sigpending_contract) { raw_process_sigpending_contract(true); }

TEST(orbis_raise_uses_the_low_signed_signal_word)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint64_t s = scratch();
    uint64_t act[4] = { CODE + 0x300, 0, 0, 0 };
    CHECK(rl_orbis_write(s, act, sizeof act));
    CHECK_EQ(H3("sigaction", 10, s, 0), 0);
    g_handler_hits = 0;
    CHECK_EQ(H1("raise", UINT64_C(0xa5a5a5a50000000a)), 0);
    CHECK_EQ(g_handler_hits, 1);
    CHECK_EQ(g_handler_sig, 10);
    CHECK_EQ(H1("raise", UINT64_C(0x12345678ffffffff)), (uint64_t)-1);
    CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EINVAL);
    CHECK_EQ(g_handler_hits, 1);
}

#ifndef _WIN32
enum {
    VO_START, VO_INIT, VO_THREADS, VO_CREATE, VO_CONNECT, VO_INFO, VO_DISCONNECT,
    VO_DELETE, VO_RATE, VO_STOP, VO_END, VO_READ, VO_WRITE, VO_INIT_HQ, VO_EXIT,
    VO_PARAM = DATA + 0x900, VO_OUT = DATA + 0x940, VO_INPUT = DATA + 0x990,
};

static unsigned voice_mode;

static uint64_t voice_probe(rl_ctx *c, uint8_t *mem)
{
    enum { NOT_INIT = 0x804e0801u, INITIALIZED = 0x804e0802u, BAD_ARG = 0x804e0805u,
           BAD_ARENA = 0x804e0806u, NOT_FOUND = 0x804e0807u, NEVER_STARTED = 0x804e080au };
    unsigned step = 0;
    rl_log(RL_LOG_WARN, "voice-test", "entered authored voice fixture");
#define VO_CALL(slot, a, b, d, expect) do { \
        ++step; \
        c->r[RL_X64_RDI] = (a); c->r[RL_X64_RSI] = (b); c->r[RL_X64_RDX] = (d); c->r[RL_X64_RCX] = 0; \
        CALL_SLOT(SLOTS + 8 * (slot), CODE + 4, CODE); \
        if (c->r[RL_X64_RAX] != (expect)) \
            return rl_guest_fatal(c, "voice-test", "step %u: result 0x%" PRIx64, step, c->r[RL_X64_RAX]); \
    } while (0)
    const uint64_t arena = rl_orbis_alloc(0xc0000, RL_ORBIS_PAGE, rl_orbis_mmap_lo(), rl_orbis_mmap_hi(), RL_ORBIS_TAG_MMAP, 3);
    uint64_t args[6] = { arena, 0x40000 };
    if (!arena || !rl_orbis_write(VO_PARAM, args, sizeof args))
        return rl_guest_fatal(c, "voice-test", "arena setup");
    if (voice_mode == 2) {
        VO_CALL(VO_START, VO_PARAM, 0, 0, 0);
        VO_CALL(VO_START, VO_PARAM, 0, 0, 0);
        VO_CALL(VO_STOP, 0, 0, 0, 0);
        VO_CALL(VO_END, 0, 0, 0, 0);
    } else {
        if (voice_mode != 4)
            VO_CALL(VO_START, VO_PARAM, 0, 0, NOT_INIT);
        args[0] = 0x08000000;
        args[1] = voice_mode == 3 || voice_mode == 4 ? CODE + 0x100 : 0;
        if (!rl_orbis_write(VO_PARAM, args, sizeof args))
            return rl_guest_fatal(c, "voice-test", "init setup");
        VO_CALL(VO_INIT, VO_PARAM, 99, 0, BAD_ARG);
        VO_CALL(VO_INIT, VO_PARAM, 100, 0, 0);
        VO_CALL(VO_INIT_HQ, VO_PARAM, 100, 0, INITIALIZED);
        memset(args, 0, sizeof args);
        if (!rl_orbis_write(VO_PARAM, args, sizeof args))
            return rl_guest_fatal(c, "voice-test", "thread setup");
        VO_CALL(VO_THREADS, VO_PARAM, 0, 0, 0);
        VO_CALL(VO_START, 0, 0, 0, BAD_ARG);
        const uint32_t input[6] = { 0, 0, 0x3f800000, 1, 0, 0 };
        const uint32_t output[6] = { 4, 10, 0x3f800000, 7300, 0, 0 };
        uint8_t info[64];
        memset(info, 0xcc, sizeof info);
        if (!rl_orbis_write(VO_PARAM, input, sizeof input) || !rl_orbis_write(VO_OUT, info, sizeof info))
            return rl_guest_fatal(c, "voice-test", "port setup");
        VO_CALL(VO_CREATE, VO_INPUT, VO_PARAM, 0, 0);
        if (rl_ld32(mem, VO_INPUT) != 0 || !rl_orbis_write(VO_PARAM, output, sizeof output))
            return rl_guest_fatal(c, "voice-test", "input port ID");
        VO_CALL(VO_CREATE, VO_INPUT, VO_PARAM, 0, 0);
        if (rl_ld32(mem, VO_INPUT) != 1)
            return rl_guest_fatal(c, "voice-test", "output port ID");
        VO_CALL(VO_CONNECT, 0, 1, 0, 0);
        VO_CALL(VO_INFO, 1, VO_OUT, 0, NEVER_STARTED);
        if (!rl_orbis_read(VO_OUT, info, sizeof info))
            return rl_guest_fatal(c, "voice-test", "info readback");
        for (size_t i = 0; i < sizeof info; ++i)
            if (info[i] != (i < 32 ? 0 : 0xcc))
                return rl_guest_fatal(c, "voice-test", "info write span at %zu", i);
        VO_CALL(VO_RATE, 1, VO_INPUT, 0, 0);
        if (rl_ld32(mem, VO_INPUT) != 7300)
            return rl_guest_fatal(c, "voice-test", "codec rate readback");
        VO_CALL(VO_DISCONNECT, 0, 1, 0, 0);
        VO_CALL(VO_DISCONNECT, 0, 1, 0, NOT_FOUND);
        VO_CALL(VO_CONNECT, 0, 1, 0, 0);
        if (voice_mode == 4) {
            args[0] = arena; args[1] = 0x40000;
            if (!rl_orbis_write(VO_PARAM, args, sizeof args))
                return rl_guest_fatal(c, "voice-test", "small arena setup");
            VO_CALL(VO_START, VO_PARAM, 0, 0, BAD_ARENA);
            args[1] = 0xc0000;
            if (!rl_orbis_write(VO_PARAM, args, sizeof args))
                return rl_guest_fatal(c, "voice-test", "full arena setup");
            VO_CALL(VO_START, VO_PARAM, 0, 0, 0);
            VO_CALL(VO_INFO, 1, VO_OUT, 0, 0);
            if (rl_ld32(mem, VO_OUT) != 4 || rl_ld32(mem, VO_OUT + 20) != 19)
                return rl_guest_fatal(c, "voice-test", "offline info fields");
            VO_CALL(VO_WRITE, 0, VO_OUT, VO_INPUT, 0);
            if (rl_ld32(mem, VO_INPUT))
                return rl_guest_fatal(c, "voice-test", "offline write count");
            uint32_t size = 19;
            if (!rl_orbis_write(VO_INPUT, &size, sizeof size))
                return rl_guest_fatal(c, "voice-test", "transfer setup");
            VO_CALL(VO_READ, 1, VO_OUT + 32, VO_INPUT, 0);
            if (rl_ld32(mem, VO_INPUT) || rl_ld32(mem, VO_OUT + 32) != 0xcccccccc)
                return rl_guest_fatal(c, "voice-test", "offline read changed payload or count");
        }
        if (voice_mode == 5) {
            args[0] = arena; args[1] = 0xc0000;
            if (!rl_orbis_write(VO_PARAM, args, sizeof args))
                return rl_guest_fatal(c, "voice-test", "valid arena setup");
            VO_CALL(VO_START, VO_PARAM, 0, 0, 0);
        }
        if (voice_mode == 6)
            VO_CALL(VO_READ, 1, VO_OUT, VO_INPUT, 0);
        VO_CALL(VO_STOP, 0, 0, 0, 0);
        VO_CALL(VO_DELETE, 1, 0, 0, 0);
        VO_CALL(VO_DISCONNECT, 0, 1, 0, NOT_FOUND);
        VO_CALL(VO_DELETE, 1, 0, 0, NOT_FOUND);
        VO_CALL(VO_END, 0, 0, 0, 0);
        VO_CALL(VO_DELETE, 0, 0, 0, NOT_INIT);
    }
    c->r[RL_X64_RDI] = 43;
    CALL_SLOT(SLOTS + 8 * VO_EXIT, CODE + 4, CODE);
#undef VO_CALL
    return rl_guest_fatal(c, "voice-test", "_exit returned");
}

static int voice_child(void *arg)
{
    voice_mode = *(unsigned *)arg;
    const char *assume = voice_mode == 2 || voice_mode == 4 ? "unrelated,voice-offline,other" : "voice-offline-suffix";
    if (voice_mode == 7) {
        voice_mode = 2;
        assume = "unrelated,voice-offline";
    }
    if (setenv("RELIFT_ORBIS_ASSUME", assume, 1))
        return 78;
    rl_orbis_segment segs[2];
    fill_segments(segs);
    const uint64_t nids[VO_EXIT] = {
        UINT64_C(0xe78a613c7d8b665b), UINT64_C(0xf53ae1b86cdb7ab4), UINT64_C(0x725c8a5328b74585),
        UINT64_C(0x9d7a637b9c8da5a1), UINT64_C(0xa15f4601d276dc6c), UINT64_C(0x0ab2ea0f058ba173),
        UINT64_C(0x6a3563dd01b6ba6e), UINT64_C(0x6fb90923e9f1da18), UINT64_C(0x7092ee7f3a2ee9b7),
        UINT64_C(0x028d9835203bfd0a), UINT64_C(0x3a8d12e4f1fb1484), UINT64_C(0x710e831ac4048d5e),
        UINT64_C(0x61e265eb20e5856d), UINT64_C(0x20f1ef9cce7e834e),
    };
    rl_orbis_import imports[VO_EXIT + 1];
    for (unsigned i = 0; i < VO_EXIT; ++i)
        imports[i] = (rl_orbis_import){ SLOTS + i * 8, nids[i], "libSceVoice", "libSceVoice" };
    imports[VO_EXIT] = (rl_orbis_import){ SLOTS + VO_EXIT * 8, table_nid("_exit"), "libkernel", "libkernel" };
    rl_orbis_program p = make_program(segs, imports, VO_EXIT + 1, NULL, 0);
    p.gfx10 = voice_mode != 1;
    const rl_fn_entry entry = { CODE, 8, 0, voice_probe };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    return rl_orbis_run(&p);
}

TEST(orbis_ps5_voice_imports_prove_offline_lifecycle)
{
    for (unsigned i = 0; i < 8; ++i) {
        char out[8192];
        int rc = in_child(voice_child, &i, out, sizeof out);
        int expected = i == 1 || i == 3 || i == 5 || i == 6 ? 70 : 43;
        if (rc != expected)
            fputs(out, stderr);
        CHECK(strstr(out, "entered authored voice fixture") != NULL);
        CHECK_EQ(rc, expected);
        if (i == 1)
            CHECK(strstr(out, "0xe78a613c7d8b665b") != NULL && strstr(out, "libSceVoice") != NULL);
        if (i == 2 || i == 7) {
            const char text[] = "sceVoiceStart: assuming offline startup without observed Init";
            const char *warning = strstr(out, text);
            CHECK(warning != NULL);
            CHECK(strstr(warning + sizeof text - 1, text) == NULL);
        }
        if (i == 3)
            CHECK(strstr(out, "callbacks are not supported offline") != NULL);
        if (i == 4)
            CHECK(strstr(out, "assuming offline Init with callback delivery disabled") != NULL);
        if (i == 5)
            CHECK(strstr(out, "sceVoiceStart: valid-arena startup is not verified") != NULL);
        if (i == 6)
            CHECK(strstr(out, "sceVoiceReadFromOPort: audio transfer is not implemented") != NULL);
    }
}

enum { WEB_INIT = SLOTS + 0x80, WEB_OPEN = SLOTS + 0x88, WEB_OTHER = SLOTS + 0x90, INTENT_INIT = SLOTS + 0x98 };
static unsigned offline_startup_mode;

static uint64_t offline_startup_probe(rl_ctx *c, uint8_t *mem)
{
    rl_log(RL_LOG_WARN, "startup-test", "entered offline startup fixture");
    if (offline_startup_mode >= 8) {
        c->r[RL_X64_RDI] = 0;
        CALL_SLOT(INTENT_INIT, CODE + 4, CODE);
        if (c->r[RL_X64_RAX] != UINT32_C(0x80553804))
            return rl_guest_fatal(c, "startup-test", "wrong GameIntent cold null refusal");
        const uint64_t record[] = { 0x28, 0, 0, 0, 0, 0xbb66f00d55668844 };
        uint64_t after[sizeof record / sizeof *record];
        if (!rl_orbis_write(MSG, record, sizeof record))
            return rl_guest_fatal(c, "startup-test", "could not seed GameIntent record");
        c->r[RL_X64_RDI] = MSG;
        CALL_SLOT(INTENT_INIT, CODE + 4, CODE);
        if (c->r[RL_X64_RAX] || !rl_orbis_read(MSG, after, sizeof after) || memcmp(record, after, sizeof record))
            return rl_guest_fatal(c, "startup-test", "GameIntent null refusal initialized or changed the guarded record");
        if (offline_startup_mode == 9) {
            c->r[RL_X64_RDI] = 0;
            CALL_SLOT(INTENT_INIT, CODE + 4, CODE);
        }
    } else {
        if (offline_startup_mode == 2) {
            c->r[RL_X64_RDI] = 0;
            CALL_SLOT(WEB_OPEN, CODE + 4, CODE);
        }
        c->r[RL_X64_RDI] = UINT64_MAX;
        CALL_SLOT(WEB_INIT, CODE + 4, CODE);
        if (c->r[RL_X64_RAX])
            return rl_guest_fatal(c, "startup-test", "wrong browser first init result");
        CALL_SLOT(WEB_INIT, CODE + 4, CODE);
        if (c->r[RL_X64_RAX] != UINT32_C(0x80b80004))
            return rl_guest_fatal(c, "startup-test", "wrong browser duplicate init result");
        if (offline_startup_mode == 3) {
            c->r[RL_X64_RDI] = MSG;
            CALL_SLOT(WEB_OPEN, CODE + 4, CODE);
        }
        c->r[RL_X64_RDI] = 0;
        CALL_SLOT(WEB_OPEN, CODE + 4, CODE);
        if (c->r[RL_X64_RAX] != UINT32_C(0x80b8000d))
            return rl_guest_fatal(c, "startup-test", "wrong browser initialized null refusal");
        if (offline_startup_mode >= 4)
            CALL_SLOT(WEB_OTHER, CODE + 4, CODE);
    }
    c->r[RL_X64_RDI] = 43;
    CALL_SLOT(SLOT_EXIT, CODE + 4, CODE);
    return rl_guest_fatal(c, "startup-test", "_exit returned");
}

static int offline_startup_child(void *arg)
{
    offline_startup_mode = *(unsigned *)arg;
    const uint64_t still_stops[] = {
        UINT64_C(0xa1c1edc81c077f2b), UINT64_C(0x3d22be12293dd7d4),
        UINT64_C(0xbc2696d1f8154267), UINT64_C(0x875751fede484a08),
    };
    const bool other = offline_startup_mode >= 4 && offline_startup_mode < 8;
    const char *web = "libSceWebBrowserDialog";
    const char *intent = "libSceNpGameIntent";
    rl_orbis_import imports[] = {
        { WEB_INIT, UINT64_C(0x8ea6fb1e7b454057), web, web },
        { WEB_OPEN, UINT64_C(0x16b68fedd79b71d8), web, web },
        { INTENT_INIT, UINT64_C(0x9bcec11f1b7f1fad), intent, intent },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
        { WEB_OTHER, other ? still_stops[offline_startup_mode - 4] : 0, web, web },
    };
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_program p = make_program(segs, imports, other ? 5 : 4, NULL, 0);
    p.gfx10 = offline_startup_mode != 1;
    const rl_fn_entry entry = { CODE, 8, 0, offline_startup_probe };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    return rl_orbis_run(&p);
}

TEST(orbis_ps5_offline_startup_web_browser_refusals)
{
    const char *stops[] = {
        NULL, "0x8ea6fb1e7b454057", "sceWebBrowserDialogOpen", "sceWebBrowserDialogOpen",
        "sceWebBrowserDialogTerminate", "sceWebBrowserDialogClose", "sceWebBrowserDialogGetResult",
        "sceWebBrowserDialogUpdateStatus",
    };
    for (unsigned i = 0; i < sizeof stops / sizeof *stops; ++i) {
        char out[8192];
        int rc = in_child(offline_startup_child, &i, out, sizeof out);
        if (rc != (stops[i] ? 70 : 43))
            fputs(out, stderr);
        CHECK(strstr(out, "entered offline startup fixture") != NULL);
        CHECK_EQ(rc, stops[i] ? 70 : 43);
        if (stops[i])
            CHECK(strstr(out, stops[i]) != NULL);
    }
}

TEST(orbis_ps5_offline_startup_game_intent_null_is_not_init)
{
    for (unsigned i = 8; i < 10; ++i) {
        char out[8192];
        int rc = in_child(offline_startup_child, &i, out, sizeof out);
        if (rc != (i == 8 ? 43 : 70))
            fputs(out, stderr);
        CHECK(strstr(out, "entered offline startup fixture") != NULL);
        CHECK_EQ(rc, i == 8 ? 43 : 70);
        if (i == 9)
            CHECK(strstr(out, "sceNpGameIntentInitialize: game intent options are not verified") != NULL);
    }
}

static unsigned entitlement_mode;

static uint64_t entitlement_probe(rl_ctx *c, uint8_t *mem)
{
    rl_log(RL_LOG_WARN, "entitlement-test", "entered authored count query");
    const uint32_t before[] = { 0xaabbccdd, 0x12345678, 0x55667788 };
    uint32_t after[3];
    if (!rl_orbis_write(MSG, before, sizeof before))
        return rl_guest_fatal(c, "entitlement-test", "could not seed the guarded count");
    for (unsigned i = 0; i < 2; ++i) {
        c->r[RL_X64_RDI] = entitlement_mode == 3 ? 1 : 0;
        c->r[RL_X64_RSI] = entitlement_mode == 4 ? MSG : 0;
        c->r[RL_X64_RDX] = entitlement_mode == 5 ? 1 : 0;
        c->r[RL_X64_RCX] = entitlement_mode == 6 ? 0 : entitlement_mode == 7 ? CODE : MSG + 4;
        c->r[RL_X64_R8] = 0;
        c->r[RL_X64_R9] = 0;
        CALL_SLOT(SLOT_MISSING, CODE + 4, CODE);
        if (c->r[RL_X64_RAX] || !rl_orbis_read(MSG, after, sizeof after) ||
            after[0] != before[0] || after[1] || after[2] != before[2])
            return rl_guest_fatal(c, "entitlement-test", "wrong four-byte empty count");
    }
    c->r[RL_X64_RDI] = 43;
    CALL_SLOT(SLOT_EXIT, CODE + 4, CODE);
    return rl_guest_fatal(c, "entitlement-test", "_exit returned");
}

static int entitlement_child(void *arg)
{
    entitlement_mode = *(unsigned *)arg;
    const char *setting = entitlement_mode == 1 ? "" : entitlement_mode == 2 ?
        "sceNpEntitlementAccessGetAddcontEntitlementInfoList-suffix" :
        "other,sceNpEntitlementAccessGetAddcontEntitlementInfoList,another";
    if (setenv("RELIFT_ORBIS_ASSUME", setting, 1))
        return 78;
    const char *lib = "libSceNpEntitlementAccess";
    rl_orbis_import imports[] = {
        { SLOT_MISSING, UINT64_C(0x4c5c94f8a141bf9e), lib, lib },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_program p = make_program(segs, imports, 2, NULL, 0);
    p.gfx10 = entitlement_mode != 8;
    const rl_fn_entry entry = { CODE, 8, 0, entitlement_probe };
    g_unit.fns = &entry;
    g_unit.fn_count = 1;
    return rl_orbis_run(&p);
}

TEST(orbis_ps5_entitlement_empty_count_requires_exact_local_control)
{
    for (unsigned i = 0; i < 9; ++i) {
        char out[8192];
        int rc = in_child(entitlement_child, &i, out, sizeof out);
        if (rc != (i == 0 ? 43 : 70))
            fputs(out, stderr);
        CHECK(strstr(out, "entered authored count query") != NULL);
        CHECK_EQ(rc, i == 0 ? 43 : 70);
        const char warning[] = "assuming a local empty entitlement count";
        const char *seen = strstr(out, warning);
        if (!i) {
            CHECK(seen != NULL);
            CHECK(strstr(seen + sizeof warning - 1, warning) == NULL);
        } else {
            CHECK(seen == NULL);
            CHECK(strstr(out, i == 8 ? "0x4c5c94f8a141bf9e" : "sceNpEntitlementAccessGetAddcontEntitlementInfoList") != NULL);
        }
    }
}

enum { SHARE_INIT = SLOTS + 0x80, SHARE_REG = SLOTS + 0x88, SHARE_UNREG = SLOTS + 0x90, SHARE_END = SLOTS + 0x98 };
static unsigned share_mode;
static unsigned share_callback_calls;

static uint64_t share_unexpected_callback(rl_ctx *c, uint8_t *mem)
{
    ++share_callback_calls;
    return pop64(c, mem);
}

static uint64_t share_probe(rl_ctx *c, uint8_t *mem)
{
    rl_log(RL_LOG_WARN, "share-test", "entered authored Share fixture");
#define SHARE_CALL(slot, a, b, d, wanted) do { \
        c->r[RL_X64_RDI] = (a); c->r[RL_X64_RSI] = (b); c->r[RL_X64_RDX] = (d); \
        CALL_SLOT(slot, CODE + 4, CODE); \
        if (c->r[RL_X64_RAX] != (wanted)) \
            return rl_guest_fatal(c, "share-test", "unexpected result 0x%" PRIx64, c->r[RL_X64_RAX]); \
    } while (0)
    uint64_t record[] = { CODE + 8, CODE + 16, 0, 0, 0, 0, UINT64_C(0x8675309867530986) };
    uint64_t after[sizeof record / sizeof *record];
    if (!rl_orbis_write(MSG, record, sizeof record))
        return rl_guest_fatal(c, "share-test", "could not seed the callback record");
    if (share_mode == 4)
        SHARE_CALL(SHARE_REG, MSG, 0, 0, 0);
    SHARE_CALL(SHARE_INIT, 0x20000, share_mode == 3 ? 701 : 700, 0x1fff, 0);
    SHARE_CALL(SHARE_INIT, 0x20000, 700, 0x1fff, UINT32_C(0x8196000d));
    SHARE_CALL(SHARE_INIT, 0x20000, 700, 0x1fff, UINT32_C(0x8196000d));
    if (share_mode == 6)
        SHARE_CALL(SHARE_UNREG, 0, 0, 0, UINT32_C(0x81960002));
    if (share_mode == 7) {
        record[5] = 1;
        if (!rl_orbis_write(MSG, record, sizeof record))
            return rl_guest_fatal(c, "share-test", "could not seed bad reserved bytes");
    }
    SHARE_CALL(SHARE_REG, MSG, 0, 0, 0);
    if (!rl_orbis_read(MSG, after, sizeof after) || memcmp(record, after, sizeof record))
        return rl_guest_fatal(c, "share-test", "registration changed its record or guard");
    if (share_mode == 5) {
        record[1] = CODE + 8;
        if (!rl_orbis_write(MSG, record, sizeof record))
            return rl_guest_fatal(c, "share-test", "could not seed a changed callback");
    }
    SHARE_CALL(SHARE_REG, MSG, 0, 0, UINT32_C(0x81960002));
    SHARE_CALL(SHARE_UNREG, 0, 0, 0, UINT32_C(0x81960002));
    SHARE_CALL(SHARE_END, 0, 0, 0, 0);
    if (share_mode == 8)
        SHARE_CALL(SHARE_END, 0, 0, 0, 0);
    if (share_mode == 9)
        SHARE_CALL(SLOT_MISSING, 0, 0, 0, 0);
    if (share_callback_calls)
        return rl_guest_fatal(c, "share-test", "offline Share delivered a callback");
    SHARE_CALL(SLOT_EXIT, 43, 0, 0, 0);
#undef SHARE_CALL
    return rl_guest_fatal(c, "share-test", "_exit returned");
}

static int share_child(void *arg)
{
    share_mode = *(unsigned *)arg;
    share_callback_calls = 0;
    const char *setting = share_mode == 1 ? "" : share_mode == 2 ? "share-offline-suffix" : "other,share-offline,another";
    if (setenv("RELIFT_ORBIS_ASSUME", setting, 1))
        return 78;
    const char *lib = "libSceShare";
    rl_orbis_import imports[] = {
        { SHARE_INIT, UINT64_C(0x9c10c3eba922156f), lib, lib },
        { SHARE_REG, UINT64_C(0x4b282793d76be564), lib, lib },
        { SHARE_UNREG, UINT64_C(0x2a7b1f1ca999a850), lib, lib },
        { SHARE_END, UINT64_C(0xd082f591e20d1314), lib, lib },
        { SLOT_MISSING, UINT64_C(0x12b1fab4a4bb7f31), lib, lib },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof *imports, NULL, 0);
    p.gfx10 = share_mode != 10;
    const rl_fn_entry entries[] = {
        { CODE, 8, 0, share_probe },
        { CODE + 8, 8, 0, share_unexpected_callback },
        { CODE + 16, 8, 0, share_unexpected_callback },
    };
    g_unit.fns = entries;
    g_unit.fn_count = sizeof entries / sizeof *entries;
    return rl_orbis_run(&p);
}

TEST(orbis_ps5_share_offline_measured_sequence)
{
    const char *stops[] = {
        NULL, "sceShareInitialize", "sceShareInitialize", "sceShareInitialize",
        "sceShareRegisterContentEventCallback", "sceShareRegisterContentEventCallback",
        "sceShareUnregisterContentEventCallback", "sceShareRegisterContentEventCallback",
        "sceShareTerminate", "sceShareCaptureScreenshot", "0x9c10c3eba922156f",
    };
    for (unsigned i = 0; i < sizeof stops / sizeof *stops; ++i) {
        char out[8192];
        int rc = in_child(share_child, &i, out, sizeof out);
        if (rc != (stops[i] ? 70 : 43))
            fputs(out, stderr);
        CHECK(strstr(out, "entered authored Share fixture") != NULL);
        CHECK_EQ(rc, stops[i] ? 70 : 43);
        if (stops[i])
            CHECK(strstr(out, stops[i]) != NULL);
        const char warning[] = "assuming offline Share startup without callback delivery";
        const char *seen = strstr(out, warning);
        if (!i) {
            CHECK(seen != NULL);
            CHECK(strstr(seen + sizeof warning - 1, warning) == NULL);
        } else if (i <= 4 || i == 10) {
            CHECK(seen == NULL);
        }
    }
}
#endif

TEST(orbis_ps5_libkernel_has_trinity_mode_reports_the_base_profile)
{
    uint64_t nid;
    CHECK(rl_orbis_nid_parse("yu17wG8L5FI", &nid));
    CHECK_EQ(nid, UINT64_C(0xcaed7bc06f0be452));
    const rl_orbis_hle *entry = rl_orbis_hle_find(nid);
    CHECK(entry != NULL);
    CHECK(!strcmp(entry->name, "sceKernelHasTrinityMode"));
    CHECK(entry->library && !strcmp(entry->library, "libkernel"));
    CHECK_EQ(entry->profiles, RL_ORBIS_HLE_PS5);
    const rl_orbis_hle *mode = rl_orbis_hle_find(UINT64_C(0xb54e5eddff604a25));
    const rl_orbis_hle *agc = rl_orbis_hle_find(UINT64_C(0x05f0436466ed8bb0));
    CHECK(mode != NULL && agc != NULL);
    CHECK(mode->library && !strcmp(mode->library, "libkernel"));
    CHECK(agc->library && !strcmp(agc->library, "libSceAgc"));
    CHECK_EQ(mode->profiles, RL_ORBIS_HLE_PS5);
    CHECK_EQ(agc->profiles, RL_ORBIS_HLE_PS5);
    const rl_orbis_call call = { .a = { 1, 2, 3, 4, 5, UINT64_MAX } };
    rl_orbis_call k = call;
    CHECK_EQ((uint32_t)entry->fn(&k), 0);
    CHECK_EQ((uint32_t)mode->fn(&k), 0);
    CHECK_EQ((uint32_t)agc->fn(&k), 0);
    CHECK(!memcmp(k.a, call.a, sizeof k.a));
}

#ifndef _WIN32
enum {
    ERRDLG_INIT = SLOTS + 0xa0, ERRDLG_OPEN = SLOTS + 0xa8, ERRDLG_GET = SLOTS + 0xb0,
    ERRDLG_UPDATE = SLOTS + 0xb8, ERRDLG_CLOSE = SLOTS + 0xc0, ERRDLG_END = SLOTS + 0xc8,
    ERRDLG_DETAIL = SLOTS + 0xd0,
};
static unsigned error_dialog_mode;

static uint64_t error_dialog_probe(rl_ctx *c, uint8_t *mem)
{
    rl_log(RL_LOG_WARN, "error-dialog-test", "entered authored ErrorDialog fixture");
#define ERRDLG_CALL(slot, arg, expected) do { \
        c->r[RL_X64_RDI] = (arg); \
        CALL_SLOT(slot, CODE + 4, CODE); \
        if (c->r[RL_X64_RAX] != (expected)) \
            return rl_guest_fatal(c, "error-dialog-test", "unexpected result 0x%" PRIx64, c->r[RL_X64_RAX]); \
    } while (0)
    uint32_t record[] = { 16, UINT32_C(0x80020001), 0, 0, UINT32_C(0x87654321) };
    uint32_t after[sizeof record / sizeof *record];
    if (error_dialog_mode == 2)
        record[1] ^= 1;
    if (!rl_orbis_write(MSG, record, sizeof record))
        return rl_guest_fatal(c, "error-dialog-test", "could not seed the open record");
    if (error_dialog_mode == 1)
        ERRDLG_CALL(ERRDLG_OPEN, MSG, UINT32_C(0x80ed0007));
    ERRDLG_CALL(ERRDLG_INIT, 0, 0);
    if (error_dialog_mode == 3)
        ERRDLG_CALL(ERRDLG_CLOSE, 0, 0);
    if (error_dialog_mode == 4)
        ERRDLG_CALL(ERRDLG_DETAIL, MSG, 0);
    ERRDLG_CALL(ERRDLG_OPEN, MSG, UINT32_C(0x80ed0007));
    if (!rl_orbis_read(MSG, after, sizeof after) || memcmp(record, after, sizeof record))
        return rl_guest_fatal(c, "error-dialog-test", "open refusal changed the record or guard");
    ERRDLG_CALL(ERRDLG_UPDATE, 0, 1);
    ERRDLG_CALL(ERRDLG_GET, 0, 1);
    ERRDLG_CALL(ERRDLG_CLOSE, 0, 0);
    ERRDLG_CALL(ERRDLG_GET, 0, 1);
    ERRDLG_CALL(ERRDLG_END, 0, 0);
    ERRDLG_CALL(SLOT_EXIT, 44, 0);
#undef ERRDLG_CALL
    return rl_guest_fatal(c, "error-dialog-test", "_exit returned");
}

static int error_dialog_child(void *arg)
{
    error_dialog_mode = *(unsigned *)arg;
    const char *lib = "libSceErrorDialog";
    rl_orbis_import imports[] = {
        { ERRDLG_INIT, UINT64_C(0x23cf0a0a19729d2b), lib, lib },
        { ERRDLG_OPEN, UINT64_C(0x336645fc294b8606), lib, lib },
        { ERRDLG_GET, UINT64_C(0xb7616f1d15f382a9), lib, lib },
        { ERRDLG_UPDATE, UINT64_C(0x596886ba1f577e04), lib, lib },
        { ERRDLG_CLOSE, UINT64_C(0x7a45c76f5903065d), lib, lib },
        { ERRDLG_END, UINT64_C(0xf570312b63ccc24f), lib, lib },
        { ERRDLG_DETAIL, UINT64_C(0x8eba675507c96204), lib, lib },
        { SLOT_EXIT, table_nid("_exit"), "libkernel", "libkernel" },
    };
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_program p = make_program(segs, imports, sizeof imports / sizeof *imports, NULL, 0);
    p.gfx10 = error_dialog_mode != 5;
    const rl_fn_entry entries[] = { { CODE, 8, 0, error_dialog_probe } };
    g_unit.fns = entries;
    g_unit.fn_count = sizeof entries / sizeof *entries;
    return rl_orbis_run(&p);
}

TEST(orbis_ps5_error_dialog_measured_refusal_lifecycle)
{
    const char *stops[] = {
        NULL, "sceErrorDialogOpen", "sceErrorDialogOpen", "sceErrorDialogClose",
        "sceErrorDialogOpenDetail", "0x23cf0a0a19729d2b",
    };
    for (unsigned i = 0; i < sizeof stops / sizeof *stops; ++i) {
        char out[8192];
        const int rc = in_child(error_dialog_child, &i, out, sizeof out);
        if (rc != (stops[i] ? 70 : 44))
            fputs(out, stderr);
        CHECK(strstr(out, "entered authored ErrorDialog fixture") != NULL);
        CHECK_EQ(rc, stops[i] ? 70 : 44);
        if (stops[i])
            CHECK(strstr(out, stops[i]) != NULL);
    }
}
#endif

TEST(orbis_ps5_libkernel_signal_installs_a_persistent_guest_handler)
{
    uint64_t nid;
    CHECK(rl_orbis_nid_parse("VADc3MNQ3cM", &nid));
    const rl_orbis_hle *entry = rl_orbis_hle_find(nid);
    CHECK(entry != NULL);
    CHECK(!strcmp(entry->name, "signal"));
    CHECK(entry->library && !strcmp(entry->library, "libkernel"));
    CHECK_EQ(entry->profiles, RL_ORBIS_HLE_PS5);

    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint64_t signum = UINT64_C(0xa5a5a5a50000000a);
    const uint64_t handler = CODE + 0x300;
    const uint64_t old_handler = UINT64_C(0x1200400300);
    const uint32_t errno_marker = 0x7777;
    CHECK(rl_orbis_write(H0("__error"), &errno_marker, sizeof errno_marker));
    CHECK_EQ(H2("signal", signum, old_handler), 0);
    CHECK_EQ(rl_orbis_errno(), errno_marker);
    CHECK_EQ(H3("sigaction", 10, 0, DATA), 0);
    CHECK_EQ(rl_orbis_ld64(DATA), old_handler);

    uint64_t act[4] = { old_handler, 0x44, UINT64_MAX, UINT64_MAX };
    CHECK(rl_orbis_write(DATA, act, sizeof act));
    CHECK_EQ(H3("sigaction", 10, DATA, 0), 0);
    CHECK_EQ(H2("signal", signum, handler), old_handler);
    CHECK_EQ(H3("sigaction", 10, 0, DATA), 0);
    CHECK(rl_orbis_read(DATA, act, sizeof act));
    CHECK_EQ(act[0], handler);
    CHECK_EQ(act[1], 2);
    CHECK_EQ(act[2], 0);
    CHECK_EQ(act[3], 0);

    const uint64_t invalid[] = { UINT64_C(0x12345678ffffffff), 0, 9, 17, 129 };
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; i++) {
        CHECK_EQ(H2("signal", invalid[i], 1), UINT64_MAX);
        CHECK_EQ(rl_orbis_errno(), RL_ORBIS_EINVAL);
    }
    g_handler_hits = 0;
    CHECK_EQ(H1("raise", 10), 0);
    CHECK_EQ(g_handler_hits, 1);
    CHECK_EQ(g_handler_sig, 10);
    CHECK_EQ(H1("raise", 10), 0);
    CHECK_EQ(g_handler_hits, 2);
    CHECK_EQ(H2("signal", signum, 1), handler);
    CHECK_EQ(H1("raise", 10), 0);
    CHECK_EQ(g_handler_hits, 2);
    CHECK_EQ(H2("signal", signum, 0), 1);
}

TEST(orbis_return_stubs_follow_the_last_import)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    size_t count = 65537;
    rl_orbis_import *imports = calloc(count, sizeof *imports);
    CHECK(imports != NULL);
    uint64_t slots = rl_orbis_kernel_alloc(count * 8);
    CHECK(slots != 0);
    for (size_t i = 0; i < count; i++)
        imports[i].slot = slots + i * 8;
    int result = rl_orbis_bind_imports(imports, count);
    free(imports);
    CHECK_EQ(result, 0);
    uint64_t last = rl_orbis_stub_base() + (count - 1) * RL_ORBIS_STUB_SIZE;
    CHECK_EQ(rl_orbis_ld64(slots + (count - 1) * 8), last);
    CHECK_EQ(rl_orbis_thread_return_address(), last + RL_ORBIS_STUB_SIZE);
    CHECK_EQ(rl_orbis_host_return(), last + 2 * RL_ORBIS_STUB_SIZE);
    CHECK_EQ(rl_orbis_bind_imports(NULL, 0), 0);
    CHECK_EQ(rl_orbis_thread_return_address(), rl_orbis_stub_base());
    uint64_t capacity = (rl_orbis_vm()->size - rl_orbis_stub_base()) / RL_ORBIS_STUB_SIZE;
    rl_orbis_import imp = { slots, 0, NULL, NULL };
    CHECK_EQ(rl_orbis_bind_imports(&imp, (size_t)capacity - 1), -1);
    rl_orbis_release(slots, count * 8);
}

TEST(orbis_the_miss_hook_binds_a_lifted_entry_and_answers_stubs)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    rl_fn f = rl_orbis_miss(g_c, CODE + 0x380);
    CHECK(f != NULL);
    CHECK(f == rl_dispatch_find(CODE + 0x380));
    rl_orbis_import imp = { SLOTS, table_nid("sched_yield"), "libkernel", "libkernel" };
    CHECK_EQ(rl_orbis_bind_imports(&imp, 1), 0);
    CHECK_EQ(rl_orbis_ld64(SLOTS), rl_orbis_stub_base());
    CHECK(rl_orbis_miss(g_c, rl_orbis_stub_base()) != NULL);
    CHECK(rl_orbis_miss(g_c, rl_orbis_thread_return_address()) != NULL);
}
