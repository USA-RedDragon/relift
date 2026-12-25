/**
 * @file table.c
 * @brief Every xboxkrnl export by ordinal: its name, its calling convention
 * and the bytes of arguments the callee pops (nxdk's xboxkrnl.exe.def).
 */
#include "xbox_int.h"

const xb_export xb_exports[RL_XBOX_ORDINALS + 1] = {
    {NULL, XB_NONE, 0},
    {"AvGetSavedDataAddress", XB_STD, 0},
    {"AvSendTVEncoderOption", XB_STD, 16},
    {"AvSetDisplayMode", XB_STD, 24},
    {"AvSetSavedDataAddress", XB_STD, 4},
    {"DbgBreakPoint", XB_STD, 0},
    {"DbgBreakPointWithStatus", XB_STD, 4},
    {"DbgLoadImageSymbols", XB_STD, 12},
    {"DbgPrint", XB_CDECL, 0},
    {"HalReadSMCTrayState", XB_STD, 8},
    {"DbgPrompt", XB_STD, 12},
    {"DbgUnLoadImageSymbols", XB_STD, 12},
    {"ExAcquireReadWriteLockExclusive", XB_STD, 4},
    {"ExAcquireReadWriteLockShared", XB_STD, 4},
    {"ExAllocatePool", XB_STD, 4},
    {"ExAllocatePoolWithTag", XB_STD, 8},
    {"ExEventObjectType", XB_DATA, 0},
    {"ExFreePool", XB_STD, 4},
    {"ExInitializeReadWriteLock", XB_STD, 4},
    {"ExInterlockedAddLargeInteger", XB_STD, 16},
    {"ExInterlockedAddLargeStatistic", XB_FAST, 8},
    {"ExInterlockedCompareExchange64", XB_FAST, 12},
    {"ExMutantObjectType", XB_DATA, 0},
    {"ExQueryPoolBlockSize", XB_STD, 4},
    {"ExQueryNonVolatileSetting", XB_STD, 20},
    {"ExReadWriteRefurbInfo", XB_STD, 12},
    {"ExRaiseException", XB_STD, 4},
    {"ExRaiseStatus", XB_STD, 4},
    {"ExReleaseReadWriteLock", XB_STD, 4},
    {"ExSaveNonVolatileSetting", XB_STD, 16},
    {"ExSemaphoreObjectType", XB_DATA, 0},
    {"ExTimerObjectType", XB_DATA, 0},
    {"ExfInterlockedInsertHeadList", XB_FAST, 8},
    {"ExfInterlockedInsertTailList", XB_FAST, 8},
    {"ExfInterlockedRemoveHeadList", XB_FAST, 4},
    {"FscGetCacheSize", XB_STD, 0},
    {"FscInvalidateIdleBlocks", XB_STD, 0},
    {"FscSetCacheSize", XB_STD, 4},
    {"HalClearSoftwareInterrupt", XB_FAST, 4},
    {"HalDisableSystemInterrupt", XB_STD, 4},
    {"HalDiskCachePartitionCount", XB_DATA, 0},
    {"HalDiskModelNumber", XB_DATA, 0},
    {"HalDiskSerialNumber", XB_DATA, 0},
    {"HalEnableSystemInterrupt", XB_STD, 8},
    {"HalGetInterruptVector", XB_STD, 8},
    {"HalReadSMBusValue", XB_STD, 16},
    {"HalReadWritePCISpace", XB_STD, 24},
    {"HalRegisterShutdownNotification", XB_STD, 8},
    {"HalRequestSoftwareInterrupt", XB_FAST, 4},
    {"HalReturnToFirmware", XB_STD, 4},
    {"HalWriteSMBusValue", XB_STD, 16},
    {"InterlockedCompareExchange", XB_FAST, 12},
    {"InterlockedDecrement", XB_FAST, 4},
    {"InterlockedIncrement", XB_FAST, 4},
    {"InterlockedExchange", XB_FAST, 8},
    {"InterlockedExchangeAdd", XB_FAST, 8},
    {"InterlockedFlushSList", XB_FAST, 4},
    {"InterlockedPopEntrySList", XB_FAST, 4},
    {"InterlockedPushEntrySList", XB_FAST, 8},
    {"IoAllocateIrp", XB_STD, 4},
    {"IoBuildAsynchronousFsdRequest", XB_STD, 24},
    {"IoBuildDeviceIoControlRequest", XB_STD, 36},
    {"IoBuildSynchronousFsdRequest", XB_STD, 28},
    {"IoCheckShareAccess", XB_STD, 20},
    {"IoCompletionObjectType", XB_DATA, 0},
    {"IoCreateDevice", XB_STD, 24},
    {"IoCreateFile", XB_STD, 40},
    {"IoCreateSymbolicLink", XB_STD, 8},
    {"IoDeleteDevice", XB_STD, 4},
    {"IoDeleteSymbolicLink", XB_STD, 4},
    {"IoDeviceObjectType", XB_DATA, 0},
    {"IoFileObjectType", XB_DATA, 0},
    {"IoFreeIrp", XB_STD, 4},
    {"IoInitializeIrp", XB_STD, 12},
    {"IoInvalidDeviceRequest", XB_STD, 8},
    {"IoQueryFileInformation", XB_STD, 20},
    {"IoQueryVolumeInformation", XB_STD, 20},
    {"IoQueueThreadIrp", XB_STD, 4},
    {"IoRemoveShareAccess", XB_STD, 8},
    {"IoSetIoCompletion", XB_STD, 20},
    {"IoSetShareAccess", XB_STD, 16},
    {"IoStartNextPacket", XB_STD, 4},
    {"IoStartNextPacketByKey", XB_STD, 8},
    {"IoStartPacket", XB_STD, 12},
    {"IoSynchronousDeviceIoControlRequest", XB_STD, 32},
    {"IoSynchronousFsdRequest", XB_STD, 20},
    {"IofCallDriver", XB_FAST, 8},
    {"IofCompleteRequest", XB_FAST, 8},
    {"KdDebuggerEnabled", XB_DATA, 0},
    {"KdDebuggerNotPresent", XB_DATA, 0},
    {"IoDismountVolume", XB_STD, 4},
    {"IoDismountVolumeByName", XB_STD, 4},
    {"KeAlertResumeThread", XB_STD, 4},
    {"KeAlertThread", XB_STD, 8},
    {"KeBoostPriorityThread", XB_STD, 8},
    {"KeBugCheck", XB_STD, 4},
    {"KeBugCheckEx", XB_STD, 20},
    {"KeCancelTimer", XB_STD, 4},
    {"KeConnectInterrupt", XB_STD, 4},
    {"KeDelayExecutionThread", XB_STD, 12},
    {"KeDisconnectInterrupt", XB_STD, 4},
    {"KeEnterCriticalRegion", XB_STD, 0},
    {"MmGlobalData", XB_DATA, 0},
    {"KeGetCurrentIrql", XB_STD, 0},
    {"KeGetCurrentThread", XB_STD, 0},
    {"KeInitializeApc", XB_STD, 28},
    {"KeInitializeDeviceQueue", XB_STD, 4},
    {"KeInitializeDpc", XB_STD, 12},
    {"KeInitializeEvent", XB_STD, 12},
    {"KeInitializeInterrupt", XB_STD, 28},
    {"KeInitializeMutant", XB_STD, 8},
    {"KeInitializeQueue", XB_STD, 8},
    {"KeInitializeSemaphore", XB_STD, 12},
    {"KeInitializeTimerEx", XB_STD, 8},
    {"KeInsertByKeyDeviceQueue", XB_STD, 12},
    {"KeInsertDeviceQueue", XB_STD, 8},
    {"KeInsertHeadQueue", XB_STD, 8},
    {"KeInsertQueue", XB_STD, 8},
    {"KeInsertQueueApc", XB_STD, 16},
    {"KeInsertQueueDpc", XB_STD, 12},
    {"KeInterruptTime", XB_DATA, 0},
    {"KeIsExecutingDpc", XB_STD, 0},
    {"KeLeaveCriticalRegion", XB_STD, 0},
    {"KePulseEvent", XB_STD, 12},
    {"KeQueryBasePriorityThread", XB_STD, 4},
    {"KeQueryInterruptTime", XB_STD, 0},
    {"KeQueryPerformanceCounter", XB_STD, 0},
    {"KeQueryPerformanceFrequency", XB_STD, 0},
    {"KeQuerySystemTime", XB_STD, 4},
    {"KeRaiseIrqlToDpcLevel", XB_STD, 0},
    {"KeRaiseIrqlToSynchLevel", XB_STD, 0},
    {"KeReleaseMutant", XB_STD, 16},
    {"KeReleaseSemaphore", XB_STD, 16},
    {"KeRemoveByKeyDeviceQueue", XB_STD, 8},
    {"KeRemoveDeviceQueue", XB_STD, 4},
    {"KeRemoveEntryDeviceQueue", XB_STD, 8},
    {"KeRemoveQueue", XB_STD, 12},
    {"KeRemoveQueueDpc", XB_STD, 4},
    {"KeResetEvent", XB_STD, 4},
    {"KeRestoreFloatingPointState", XB_STD, 4},
    {"KeResumeThread", XB_STD, 4},
    {"KeRundownQueue", XB_STD, 4},
    {"KeSaveFloatingPointState", XB_STD, 4},
    {"KeSetBasePriorityThread", XB_STD, 8},
    {"KeSetDisableBoostThread", XB_STD, 8},
    {"KeSetEvent", XB_STD, 12},
    {"KeSetEventBoostPriority", XB_STD, 8},
    {"KeSetPriorityProcess", XB_STD, 8},
    {"KeSetPriorityThread", XB_STD, 8},
    {"KeSetTimer", XB_STD, 16},
    {"KeSetTimerEx", XB_STD, 20},
    {"KeStallExecutionProcessor", XB_STD, 4},
    {"KeSuspendThread", XB_STD, 4},
    {"KeSynchronizeExecution", XB_STD, 12},
    {"KeSystemTime", XB_DATA, 0},
    {"KeTestAlertThread", XB_STD, 4},
    {"KeTickCount", XB_DATA, 0},
    {"KeTimeIncrement", XB_DATA, 0},
    {"KeWaitForMultipleObjects", XB_STD, 32},
    {"KeWaitForSingleObject", XB_STD, 20},
    {"KfRaiseIrql", XB_FAST, 4},
    {"KfLowerIrql", XB_FAST, 4},
    {"KiBugCheckData", XB_DATA, 0},
    {"KiUnlockDispatcherDatabase", XB_FAST, 4},
    {"LaunchDataPage", XB_DATA, 0},
    {"MmAllocateContiguousMemory", XB_STD, 4},
    {"MmAllocateContiguousMemoryEx", XB_STD, 20},
    {"MmAllocateSystemMemory", XB_STD, 8},
    {"MmClaimGpuInstanceMemory", XB_STD, 8},
    {"MmCreateKernelStack", XB_STD, 8},
    {"MmDeleteKernelStack", XB_STD, 8},
    {"MmFreeContiguousMemory", XB_STD, 4},
    {"MmFreeSystemMemory", XB_STD, 8},
    {"MmGetPhysicalAddress", XB_STD, 4},
    {"MmIsAddressValid", XB_STD, 4},
    {"MmLockUnlockBufferPages", XB_STD, 12},
    {"MmLockUnlockPhysicalPage", XB_STD, 8},
    {"MmMapIoSpace", XB_STD, 12},
    {"MmPersistContiguousMemory", XB_STD, 12},
    {"MmQueryAddressProtect", XB_STD, 4},
    {"MmQueryAllocationSize", XB_STD, 4},
    {"MmQueryStatistics", XB_STD, 4},
    {"MmSetAddressProtect", XB_STD, 12},
    {"MmUnmapIoSpace", XB_STD, 8},
    {"NtAllocateVirtualMemory", XB_STD, 20},
    {"NtCancelTimer", XB_STD, 8},
    {"NtClearEvent", XB_STD, 4},
    {"NtClose", XB_STD, 4},
    {"NtCreateDirectoryObject", XB_STD, 8},
    {"NtCreateEvent", XB_STD, 16},
    {"NtCreateFile", XB_STD, 36},
    {"NtCreateIoCompletion", XB_STD, 16},
    {"NtCreateMutant", XB_STD, 12},
    {"NtCreateSemaphore", XB_STD, 16},
    {"NtCreateTimer", XB_STD, 12},
    {"NtDeleteFile", XB_STD, 4},
    {"NtDeviceIoControlFile", XB_STD, 40},
    {"NtDuplicateObject", XB_STD, 12},
    {"NtFlushBuffersFile", XB_STD, 8},
    {"NtFreeVirtualMemory", XB_STD, 12},
    {"NtFsControlFile", XB_STD, 40},
    {"NtOpenDirectoryObject", XB_STD, 8},
    {"NtOpenFile", XB_STD, 24},
    {"NtOpenSymbolicLinkObject", XB_STD, 8},
    {"NtProtectVirtualMemory", XB_STD, 16},
    {"NtPulseEvent", XB_STD, 8},
    {"NtQueueApcThread", XB_STD, 20},
    {"NtQueryDirectoryFile", XB_STD, 40},
    {"NtQueryDirectoryObject", XB_STD, 24},
    {"NtQueryEvent", XB_STD, 8},
    {"NtQueryFullAttributesFile", XB_STD, 8},
    {"NtQueryInformationFile", XB_STD, 20},
    {"NtQueryIoCompletion", XB_STD, 8},
    {"NtQueryMutant", XB_STD, 8},
    {"NtQuerySemaphore", XB_STD, 8},
    {"NtQuerySymbolicLinkObject", XB_STD, 12},
    {"NtQueryTimer", XB_STD, 8},
    {"NtQueryVirtualMemory", XB_STD, 8},
    {"NtQueryVolumeInformationFile", XB_STD, 20},
    {"NtReadFile", XB_STD, 32},
    {"NtReadFileScatter", XB_STD, 32},
    {"NtReleaseMutant", XB_STD, 8},
    {"NtReleaseSemaphore", XB_STD, 12},
    {"NtRemoveIoCompletion", XB_STD, 20},
    {"NtResumeThread", XB_STD, 8},
    {"NtSetEvent", XB_STD, 8},
    {"NtSetInformationFile", XB_STD, 20},
    {"NtSetIoCompletion", XB_STD, 20},
    {"NtSetSystemTime", XB_STD, 8},
    {"NtSetTimerEx", XB_STD, 32},
    {"NtSignalAndWaitForSingleObjectEx", XB_STD, 20},
    {"NtSuspendThread", XB_STD, 8},
    {"NtUserIoApcDispatcher", XB_STD, 12},
    {"NtWaitForSingleObject", XB_STD, 12},
    {"NtWaitForSingleObjectEx", XB_STD, 16},
    {"NtWaitForMultipleObjectsEx", XB_STD, 24},
    {"NtWriteFile", XB_STD, 32},
    {"NtWriteFileGather", XB_STD, 32},
    {"NtYieldExecution", XB_STD, 0},
    {"ObCreateObject", XB_STD, 16},
    {"ObDirectoryObjectType", XB_DATA, 0},
    {"ObInsertObject", XB_STD, 16},
    {"ObMakeTemporaryObject", XB_STD, 4},
    {"ObOpenObjectByName", XB_STD, 16},
    {"ObOpenObjectByPointer", XB_STD, 12},
    {"ObpObjectHandleTable", XB_DATA, 0},
    {"ObReferenceObjectByHandle", XB_STD, 12},
    {"ObReferenceObjectByName", XB_STD, 20},
    {"ObReferenceObjectByPointer", XB_STD, 8},
    {"ObSymbolicLinkObjectType", XB_DATA, 0},
    {"ObfDereferenceObject", XB_FAST, 4},
    {"ObfReferenceObject", XB_FAST, 4},
    {"PhyGetLinkState", XB_STD, 4},
    {"PhyInitialize", XB_STD, 8},
    {"PsCreateSystemThread", XB_STD, 20},
    {"PsCreateSystemThreadEx", XB_STD, 40},
    {"PsQueryStatistics", XB_STD, 4},
    {"PsSetCreateThreadNotifyRoutine", XB_STD, 4},
    {"PsTerminateSystemThread", XB_STD, 4},
    {"PsThreadObjectType", XB_DATA, 0},
    {"RtlAnsiStringToUnicodeString", XB_STD, 12},
    {"RtlAppendStringToString", XB_STD, 8},
    {"RtlAppendUnicodeStringToString", XB_STD, 8},
    {"RtlAppendUnicodeToString", XB_STD, 8},
    {"RtlAssert", XB_STD, 16},
    {"RtlCaptureContext", XB_STD, 4},
    {"RtlCaptureStackBackTrace", XB_STD, 16},
    {"RtlCharToInteger", XB_STD, 12},
    {"RtlCompareMemory", XB_STD, 12},
    {"RtlCompareMemoryUlong", XB_STD, 12},
    {"RtlCompareString", XB_STD, 12},
    {"RtlCompareUnicodeString", XB_STD, 12},
    {"RtlCopyString", XB_STD, 8},
    {"RtlCopyUnicodeString", XB_STD, 8},
    {"RtlCreateUnicodeString", XB_STD, 8},
    {"RtlDowncaseUnicodeChar", XB_STD, 4},
    {"RtlDowncaseUnicodeString", XB_STD, 12},
    {"RtlEnterCriticalSection", XB_STD, 4},
    {"RtlEnterCriticalSectionAndRegion", XB_STD, 4},
    {"RtlEqualString", XB_STD, 12},
    {"RtlEqualUnicodeString", XB_STD, 12},
    {"RtlExtendedIntegerMultiply", XB_STD, 12},
    {"RtlExtendedLargeIntegerDivide", XB_STD, 16},
    {"RtlExtendedMagicDivide", XB_STD, 20},
    {"RtlFillMemory", XB_STD, 12},
    {"RtlFillMemoryUlong", XB_STD, 12},
    {"RtlFreeAnsiString", XB_STD, 4},
    {"RtlFreeUnicodeString", XB_STD, 4},
    {"RtlGetCallersAddress", XB_STD, 8},
    {"RtlInitAnsiString", XB_STD, 8},
    {"RtlInitUnicodeString", XB_STD, 8},
    {"RtlInitializeCriticalSection", XB_STD, 4},
    {"RtlIntegerToChar", XB_STD, 16},
    {"RtlIntegerToUnicodeString", XB_STD, 12},
    {"RtlLeaveCriticalSection", XB_STD, 4},
    {"RtlLeaveCriticalSectionAndRegion", XB_STD, 4},
    {"RtlLowerChar", XB_STD, 4},
    {"RtlMapGenericMask", XB_STD, 8},
    {"RtlMoveMemory", XB_STD, 12},
    {"RtlMultiByteToUnicodeN", XB_STD, 20},
    {"RtlMultiByteToUnicodeSize", XB_STD, 12},
    {"RtlNtStatusToDosError", XB_STD, 4},
    {"RtlRaiseException", XB_STD, 4},
    {"RtlRaiseStatus", XB_STD, 4},
    {"RtlTimeFieldsToTime", XB_STD, 8},
    {"RtlTimeToTimeFields", XB_STD, 8},
    {"RtlTryEnterCriticalSection", XB_STD, 4},
    {"RtlUlongByteSwap", XB_FAST, 4},
    {"RtlUnicodeStringToAnsiString", XB_STD, 12},
    {"RtlUnicodeStringToInteger", XB_STD, 12},
    {"RtlUnicodeToMultiByteN", XB_STD, 20},
    {"RtlUnicodeToMultiByteSize", XB_STD, 12},
    {"RtlUnwind", XB_STD, 16},
    {"RtlUpcaseUnicodeChar", XB_STD, 4},
    {"RtlUpcaseUnicodeString", XB_STD, 12},
    {"RtlUpcaseUnicodeToMultiByteN", XB_STD, 20},
    {"RtlUpperChar", XB_STD, 4},
    {"RtlUpperString", XB_STD, 8},
    {"RtlUshortByteSwap", XB_FAST, 4},
    {"RtlWalkFrameChain", XB_STD, 12},
    {"RtlZeroMemory", XB_STD, 8},
    {"XboxEEPROMKey", XB_DATA, 0},
    {"XboxHardwareInfo", XB_DATA, 0},
    {"XboxHDKey", XB_DATA, 0},
    {"XboxKrnlVersion", XB_DATA, 0},
    {"XboxSignatureKey", XB_DATA, 0},
    {"XeImageFileName", XB_DATA, 0},
    {"XeLoadSection", XB_STD, 4},
    {"XeUnloadSection", XB_STD, 4},
    {"READ_PORT_BUFFER_UCHAR", XB_STD, 12},
    {"READ_PORT_BUFFER_USHORT", XB_STD, 12},
    {"READ_PORT_BUFFER_ULONG", XB_STD, 12},
    {"WRITE_PORT_BUFFER_UCHAR", XB_STD, 12},
    {"WRITE_PORT_BUFFER_USHORT", XB_STD, 12},
    {"WRITE_PORT_BUFFER_ULONG", XB_STD, 12},
    {"XcSHAInit", XB_STD, 4},
    {"XcSHAUpdate", XB_STD, 12},
    {"XcSHAFinal", XB_STD, 8},
    {"XcRC4Key", XB_STD, 12},
    {"XcRC4Crypt", XB_STD, 12},
    {"XcHMAC", XB_STD, 28},
    {"XcPKEncPublic", XB_STD, 12},
    {"XcPKDecPrivate", XB_STD, 12},
    {"XcPKGetKeyLen", XB_STD, 4},
    {"XcVerifyPKCS1Signature", XB_STD, 12},
    {"XcModExp", XB_STD, 20},
    {"XcDESKeyParity", XB_STD, 8},
    {"XcKeyTable", XB_STD, 12},
    {"XcBlockCrypt", XB_STD, 20},
    {"XcBlockCryptCBC", XB_STD, 28},
    {"XcCryptService", XB_STD, 8},
    {"XcUpdateCrypto", XB_STD, 8},
    {"RtlRip", XB_STD, 12},
    {"XboxLANKey", XB_DATA, 0},
    {"XboxAlternateSignatureKeys", XB_DATA, 0},
    {"XePublicKeyData", XB_DATA, 0},
    {"HalBootSMCVideoMode", XB_DATA, 0},
    {"IdexChannelObject", XB_DATA, 0},
    {"HalIsResetOrShutdownPending", XB_STD, 0},
    {"IoMarkIrpMustComplete", XB_STD, 4},
    {"HalInitiateShutdown", XB_STD, 0},
    {"RtlSnprintf", XB_CDECL, 0},
    {"RtlSprintf", XB_CDECL, 0},
    {"RtlVsnprintf", XB_CDECL, 0},
    {"RtlVsprintf", XB_CDECL, 0},
    {"HalEnableSecureTrayEject", XB_STD, 0},
    {"HalWriteSMCScratchRegister", XB_STD, 4},
    {NULL, XB_NONE, 0},
    {NULL, XB_NONE, 0},
    {NULL, XB_NONE, 0},
    {"XProfpControl", XB_NONE, 0},
    {"XProfpGetData", XB_NONE, 0},
    {"IrtClientInitFast", XB_NONE, 0},
    {"IrtSweep", XB_NONE, 0},
    {"MmDbgAllocateMemory", XB_STD, 8},
    {"MmDbgFreeMemory", XB_STD, 8},
    {"MmDbgQueryAvailablePages", XB_STD, 0},
    {"MmDbgReleaseAddress", XB_STD, 8},
    {"MmDbgWriteCheck", XB_STD, 8},
};
#define K(n)                                                                     \
    static uint64_t k_##n(rl_ctx *c, uint8_t *mem) { return rl_xbox_kcall(c, mem, n); }
K(1)
K(2)
K(3)
K(4)
K(5)
K(6)
K(7)
K(8)
K(9)
K(10)
K(11)
K(12)
K(13)
K(14)
K(15)
K(17)
K(18)
K(19)
K(20)
K(21)
K(23)
K(24)
K(25)
K(26)
K(27)
K(28)
K(29)
K(32)
K(33)
K(34)
K(35)
K(36)
K(37)
K(38)
K(39)
K(43)
K(44)
K(45)
K(46)
K(47)
K(48)
K(49)
K(50)
K(51)
K(52)
K(53)
K(54)
K(55)
K(56)
K(57)
K(58)
K(59)
K(60)
K(61)
K(62)
K(63)
K(65)
K(66)
K(67)
K(68)
K(69)
K(72)
K(73)
K(74)
K(75)
K(76)
K(77)
K(78)
K(79)
K(80)
K(81)
K(82)
K(83)
K(84)
K(85)
K(86)
K(87)
K(90)
K(91)
K(92)
K(93)
K(94)
K(95)
K(96)
K(97)
K(98)
K(99)
K(100)
K(101)
K(103)
K(104)
K(105)
K(106)
K(107)
K(108)
K(109)
K(110)
K(111)
K(112)
K(113)
K(114)
K(115)
K(116)
K(117)
K(118)
K(119)
K(121)
K(122)
K(123)
K(124)
K(125)
K(126)
K(127)
K(128)
K(129)
K(130)
K(131)
K(132)
K(133)
K(134)
K(135)
K(136)
K(137)
K(138)
K(139)
K(140)
K(141)
K(142)
K(143)
K(144)
K(145)
K(146)
K(147)
K(148)
K(149)
K(150)
K(151)
K(152)
K(153)
K(155)
K(158)
K(159)
K(160)
K(161)
K(163)
K(165)
K(166)
K(167)
K(168)
K(169)
K(170)
K(171)
K(172)
K(173)
K(174)
K(175)
K(176)
K(177)
K(178)
K(179)
K(180)
K(181)
K(182)
K(183)
K(184)
K(185)
K(186)
K(187)
K(188)
K(189)
K(190)
K(191)
K(192)
K(193)
K(194)
K(195)
K(196)
K(197)
K(198)
K(199)
K(200)
K(201)
K(202)
K(203)
K(204)
K(205)
K(206)
K(207)
K(208)
K(209)
K(210)
K(211)
K(212)
K(213)
K(214)
K(215)
K(216)
K(217)
K(218)
K(219)
K(220)
K(221)
K(222)
K(223)
K(224)
K(225)
K(226)
K(227)
K(228)
K(229)
K(230)
K(231)
K(232)
K(233)
K(234)
K(235)
K(236)
K(237)
K(238)
K(239)
K(241)
K(242)
K(243)
K(244)
K(246)
K(247)
K(248)
K(250)
K(251)
K(252)
K(253)
K(254)
K(255)
K(256)
K(257)
K(258)
K(260)
K(261)
K(262)
K(263)
K(264)
K(265)
K(266)
K(267)
K(268)
K(269)
K(270)
K(271)
K(272)
K(273)
K(274)
K(275)
K(276)
K(277)
K(278)
K(279)
K(280)
K(281)
K(282)
K(283)
K(284)
K(285)
K(286)
K(287)
K(288)
K(289)
K(290)
K(291)
K(292)
K(293)
K(294)
K(295)
K(296)
K(297)
K(298)
K(299)
K(300)
K(301)
K(302)
K(303)
K(304)
K(305)
K(306)
K(307)
K(308)
K(309)
K(310)
K(311)
K(312)
K(313)
K(314)
K(315)
K(316)
K(317)
K(318)
K(319)
K(320)
K(327)
K(328)
K(329)
K(330)
K(331)
K(332)
K(333)
K(334)
K(335)
K(336)
K(337)
K(338)
K(339)
K(340)
K(341)
K(342)
K(343)
K(344)
K(345)
K(346)
K(347)
K(348)
K(349)
K(350)
K(351)
K(352)
K(358)
K(359)
K(360)
K(361)
K(362)
K(363)
K(364)
K(365)
K(366)
K(374)
K(375)
K(376)
K(377)
K(378)
#undef K

#define E(n) {RL_XBOX_KSTUBS + (n) * RL_XBOX_KSTUB_SIZE, RL_XBOX_KSTUB_SIZE, 0, k_##n}
static const rl_fn_entry stub_fns[] = {
    E(1),
    E(2),
    E(3),
    E(4),
    E(5),
    E(6),
    E(7),
    E(8),
    E(9),
    E(10),
    E(11),
    E(12),
    E(13),
    E(14),
    E(15),
    E(17),
    E(18),
    E(19),
    E(20),
    E(21),
    E(23),
    E(24),
    E(25),
    E(26),
    E(27),
    E(28),
    E(29),
    E(32),
    E(33),
    E(34),
    E(35),
    E(36),
    E(37),
    E(38),
    E(39),
    E(43),
    E(44),
    E(45),
    E(46),
    E(47),
    E(48),
    E(49),
    E(50),
    E(51),
    E(52),
    E(53),
    E(54),
    E(55),
    E(56),
    E(57),
    E(58),
    E(59),
    E(60),
    E(61),
    E(62),
    E(63),
    E(65),
    E(66),
    E(67),
    E(68),
    E(69),
    E(72),
    E(73),
    E(74),
    E(75),
    E(76),
    E(77),
    E(78),
    E(79),
    E(80),
    E(81),
    E(82),
    E(83),
    E(84),
    E(85),
    E(86),
    E(87),
    E(90),
    E(91),
    E(92),
    E(93),
    E(94),
    E(95),
    E(96),
    E(97),
    E(98),
    E(99),
    E(100),
    E(101),
    E(103),
    E(104),
    E(105),
    E(106),
    E(107),
    E(108),
    E(109),
    E(110),
    E(111),
    E(112),
    E(113),
    E(114),
    E(115),
    E(116),
    E(117),
    E(118),
    E(119),
    E(121),
    E(122),
    E(123),
    E(124),
    E(125),
    E(126),
    E(127),
    E(128),
    E(129),
    E(130),
    E(131),
    E(132),
    E(133),
    E(134),
    E(135),
    E(136),
    E(137),
    E(138),
    E(139),
    E(140),
    E(141),
    E(142),
    E(143),
    E(144),
    E(145),
    E(146),
    E(147),
    E(148),
    E(149),
    E(150),
    E(151),
    E(152),
    E(153),
    E(155),
    E(158),
    E(159),
    E(160),
    E(161),
    E(163),
    E(165),
    E(166),
    E(167),
    E(168),
    E(169),
    E(170),
    E(171),
    E(172),
    E(173),
    E(174),
    E(175),
    E(176),
    E(177),
    E(178),
    E(179),
    E(180),
    E(181),
    E(182),
    E(183),
    E(184),
    E(185),
    E(186),
    E(187),
    E(188),
    E(189),
    E(190),
    E(191),
    E(192),
    E(193),
    E(194),
    E(195),
    E(196),
    E(197),
    E(198),
    E(199),
    E(200),
    E(201),
    E(202),
    E(203),
    E(204),
    E(205),
    E(206),
    E(207),
    E(208),
    E(209),
    E(210),
    E(211),
    E(212),
    E(213),
    E(214),
    E(215),
    E(216),
    E(217),
    E(218),
    E(219),
    E(220),
    E(221),
    E(222),
    E(223),
    E(224),
    E(225),
    E(226),
    E(227),
    E(228),
    E(229),
    E(230),
    E(231),
    E(232),
    E(233),
    E(234),
    E(235),
    E(236),
    E(237),
    E(238),
    E(239),
    E(241),
    E(242),
    E(243),
    E(244),
    E(246),
    E(247),
    E(248),
    E(250),
    E(251),
    E(252),
    E(253),
    E(254),
    E(255),
    E(256),
    E(257),
    E(258),
    E(260),
    E(261),
    E(262),
    E(263),
    E(264),
    E(265),
    E(266),
    E(267),
    E(268),
    E(269),
    E(270),
    E(271),
    E(272),
    E(273),
    E(274),
    E(275),
    E(276),
    E(277),
    E(278),
    E(279),
    E(280),
    E(281),
    E(282),
    E(283),
    E(284),
    E(285),
    E(286),
    E(287),
    E(288),
    E(289),
    E(290),
    E(291),
    E(292),
    E(293),
    E(294),
    E(295),
    E(296),
    E(297),
    E(298),
    E(299),
    E(300),
    E(301),
    E(302),
    E(303),
    E(304),
    E(305),
    E(306),
    E(307),
    E(308),
    E(309),
    E(310),
    E(311),
    E(312),
    E(313),
    E(314),
    E(315),
    E(316),
    E(317),
    E(318),
    E(319),
    E(320),
    E(327),
    E(328),
    E(329),
    E(330),
    E(331),
    E(332),
    E(333),
    E(334),
    E(335),
    E(336),
    E(337),
    E(338),
    E(339),
    E(340),
    E(341),
    E(342),
    E(343),
    E(344),
    E(345),
    E(346),
    E(347),
    E(348),
    E(349),
    E(350),
    E(351),
    E(352),
    E(358),
    E(359),
    E(360),
    E(361),
    E(362),
    E(363),
    E(364),
    E(365),
    E(366),
    E(374),
    E(375),
    E(376),
    E(377),
    E(378),
};
#undef E

static rl_unit kernel_unit;

const rl_unit *rl_xbox_kernel_unit(void)
{
    kernel_unit.abi_version = RL_ABI_VERSION;
    kernel_unit.ctx_size = sizeof(rl_ctx);
    kernel_unit.fn_count = (uint32_t)(sizeof stub_fns / sizeof stub_fns[0]);
    kernel_unit.fns = stub_fns;
    kernel_unit.name = "xboxkrnl";
    return &kernel_unit;
}
