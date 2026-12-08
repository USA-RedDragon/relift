# Cafe OS surface relift owns: coverage

Status of the Wii U guest (branch `wiiu-r15`, lane 2026-12-07). Facts from public documentation: the Cafe OS
kernel page and the coreinit page of WiiUBrew, and the declarations of wut's headers (the homebrew SDK, 
`/opt/devkitpro/wut/include`, counted from the headers at lane time). No emulator source was read.

relift replaces Cafe OS at the library call (design note `wiiu-guest.md`): no guest instruction of coreinit,
gx2 or any other system RPL is lifted. Each import of a program's RPX is bound to a host function in
`runtime/guests/wiiu`; an import with no function stops the program naming it (`coreinit.FSAMount is not
implemented`), never a made-up answer. **Counts below are declared functions in wut's headers**, the
best public list of what titles import; a title may import fewer, and a few exports are not in wut.

## 1. Import tables and the loader (RPL side)

| Piece | What Cafe OS does | relift |
|---|---|---|
| RPX/RPL parse: deflated sections, CRC table, file info | the loader (`loader.elf`) | **done** (`guests/wiiu/formats`) |
| Relocations (ADDR32, ADDR16_LO/HI/HA, REL24, REL14, REL32, EMB_SDA21, GHS_REL16_*) | loader applies them | **done**, every type of the fixtures |
| Function imports (`.fimport_<rpl>`), one stub per symbol | loader resolves to the library's export | **done**: stub address per import, bound to a host function in the dispatch table (`runtime/guests/wiiu/run.c`) |
| Data imports (`.dimport_<rpl>`): an address holding a value the library exports (`MEMAllocFromDefaultHeap` is a function pointer) | loader resolves to the export's address | **done for function-pointer cells**: the cell holds the address of a slot bound to the host function; other data exports stop |
| Exports (`.fexports`, `.dexports`), `__preinit_user(&mem1, &foreground, &mem2)` called before the entry | loader | **done**: `__preinit_user` is called with the three heap handles |
| `r13`/`r2` small-data bases from the file info | loader sets them for each thread | **done for the main thread** (this fixture's file info says 0: no small data is used) |
| Thread-local relocations (DTPMOD32/DTPREL32) | loader + `__tls_get_addr`-style per thread | parsed and deferred; **runtime side missing** |
| RPL-to-RPL imports, `OSDynLoad_Acquire/FindExport` | loader | **missing** (only system libraries are imported by the fixtures) |
| Address-space layout: code at `0x02000000`, data at `0x10000000`, loader area `0xC0000000`, MEM1 `0xF4000000`, foreground `0xE0000000`, MEM2 in the app data area | kernel maps | **done** in `run.c`: segments at their addresses, MEM1/foreground/MEM2 heaps, a 1 MiB stack below `0x30000000`; the loader area is replaced by the import binding |
| W^X, per-process address spaces, `KeMapMemory` | kernel | not needed by one process; the VM gives code RX and data RW |

## 2. Kernel syscalls (`sc` with the number in r0, `li r0, N<<8`)

WiiUBrew lists **103** named process syscalls, **32** loader-only entries and **32** fastcalls (`0x0`-`0x1F`).
Titles do not issue them: coreinit wraps every one, and relift replaces coreinit, so a lifted title executes
`sc` only when its own code inlines one (none of the fixtures does). The runtime's trap hook receives `sc`
as `RL_PPC_TRAP_SC`; today it stops with the call number. What each call means to the runtime, by group:

| Group | Syscalls | relift |
|---|---|---|
| Console and panic | 10 named here: KeConsoleWrite, KeAppPanic, KeLogBuffer, KeLogArgs, KeLogFunc, KeLogReport, ... | `OSReport` and `OSConsoleWrite` go to the host log (**OSReport done**); panic stops the program |
| Address translation, memory map | 13 named here: KeEffectiveToPhysical, KePhysicalToEffectiveCached, KePhysicalToEffectiveUncached, KeValidateAddressSpaceRange, KeAllocVirtAddr, KeFreeVirtAddr, ... | host address space owns the map; `OSEffectiveToPhysical` and the map calls: not written |
| Timers, time | 8 named here: KeAllocateTimer, KeFreeTimer, KePrimeTimer, KeStopTimer, KeGetAbsoluteSystemTime, KeSetAbsoluteSystemTime, ... | tick rate fixed at 62,156,250 Hz (`RL_WIIU_TICK_HZ`); `OSGetTime` not written |
| Interrupts | 8 named here: KeSetInterruptHandler, KeGetInterruptHandler, KeDisableInterrupt, KeEnableInterrupt, KeClearAndEnableInterrupt, KeGetInterruptStatus, ... | hardware interrupts are device models; none yet |
| Process, foreground, launch | 25 named here: KeAppExit, KeProcReleaseForeground, KeProcGetForeground, KeProcRequestSwitch, KeLaunchTitle, KeProcYieldCore, ... | ProcUI lifecycle is a runtime state machine (design note); `exit` done |
| Exceptions, cores, cache | 16 named here: KeSetUserModeExHandler, KeReleaseCore, KeSendICI, KeFlushFPUContext, KeDeferLoadContext, KeDeferYieldCore, ... | thread contexts are the lifted code's `rl_ctx`; not written |
| IPC to IOSU | 5 named here: KeIPCKDriver_UserOpen, KeIPCKDriver_UserClose, KeIPCKDriver_SubmitUserRequest, KeIopShell_RegisterCallback, IopShell_InjectCommand | relift replaces at the library call, so no IOS request is ever built (design note) |
| Loader, modules, codegen | 11 named here: KeFindRPLExport, KeRPLLoaderEntry, KeFindClosestRPLandSymbol, KeDumpModuleList, KeSwitchSecCodeGenMode, GetCodegenInfo, ... | `OSDynLoad_*` missing; `OSCodegenCopy` (JIT area) is out of scope: no JIT may be needed in a release build |
| Fastcalls | 8 named here: KsDispatchToKernel, KsGetMSR, KsWriteDMAUL, KsUpdateCoretime, KsReadRegister32Ex, KsWriteRegister32Ex, ... | user code does not issue them (they serve coreinit and the kernel) |

Not in a group above (51, debug, test and internal calls and unclear ones): DisableOverlayArena, EnableOverlayArena, GetProcessIndex, HandlePowerEvents, KeContinueStartCore1, KeGetInfo, KeGetProcNotifyTarget, KeGetProcessInfo, KeGetProfileLog, KeIPCKDriver_LoaderReset, KeIPCKDriver_PollLoaderCompletion, KeIPCKDriver_SubmitLoaderRequest, KeLoaderBusClockSpeed, KeLoaderFlushCode, KeLoaderFlushData, KeLoaderGetSymbolName, KeLoaderProfile, KeOpenMCP, KeProcDriverCopyFromSave, KeProcDriverCopyToSave, KeProcDriverGetInstance, KeProcDriverPurgeMaster, KeProcess_FinishChainLoad, KeProcess_FinishInitAndPreload, KeRPLLoader_ResumeUserContext, KeSetInfo, KeTestAssist, KiGetEnvironmentVariable, KiMemclr, KiUpdateAllHeartBeats, KiWaitIopComplete, KsDisableInterrupts, KsEnableInterrupts, KsFastCall26, KsFastCall27, KsFastCall28, KsFastCall29, KsFastCall30, KsFastCall31, KsFlushFPUContext, KsGetInterruptsEnabled, KsRestoreInterrupts, KsSetPerformanceMonitor, KsWGInitBaseAndTop, KsWGInitThreshold, KsWGInitWritePtr, KsWGReadWritePtr, KsWGReset, Proc_Recycle, ValidateOverlayRange, ZeroProcessMemory.

## 3. coreinit as an HLE boundary: functions by area

wut declares **637** coreinit functions in 62 headers. relift implements **79**.

| Area | wut functions | implemented | Headers |
|---|---:|---:|---|
| Threads and scheduling | 111 | 21 | thread, threadqueue, scheduler, core, fiber, coroutine, context, exception, interrupts, rendezvous, taskqueue, alarm |
| Synchronisation | 69 | 18 | mutex, fastmutex, condition, fastcondition, event, semaphore, spinlock, messagequeue, atomic, atomic64, ipcbufpool |
| Memory | 112 | 14 | memory, memheap, memexpheap, memfrmheap, memunitheap, memblockheap, memlist, memallocator, memdefaultheap, memorymap, cache, codegen, copydata |
| Time and system info | 27 | 2 | time, stopwatch, stopwatchatomic, systeminfo, performancemonitor |
| Filesystem | 123 | 10 | filesystem, filesystem_fsa |
| Debug and log | 41 | 5 | debug, cosreport, savedframe, internal |
| Loader, lifecycle | 31 | 9 | dynload, launch, title, foreground, exit, transition |
| IOS, MCP, power, config, screen | 116 | 0 | ios, mcp, bsp, im, energysaver, smd, userconfig, screen |
| Other (kernel) | 7 | 0 |  |
| **Total** | **637** | **79** | |

Implemented (`runtime/guests/wiiu/coreinit.c`, `threads.c`, `gx2.c` and `sysmods.c`, coreinit and the other
libraries together; each is checked against this list by `tests/coverage.rs`):

IMPLEMENTED_BEGIN
- `ACClose`
- `ACConnectAsync`
- `ACFinalize`
- `ACInitialize`
- `FSAAddClient`
- `FSACloseFile`
- `FSADelClient`
- `FSAGetStat`
- `FSAGetStatFile`
- `FSAInit`
- `FSAMount`
- `FSAOpenFileEx`
- `FSAReadFile`
- `FSASetPosFile`
- `GX2CalcDRCSize`
- `GX2CalcFetchShaderSizeEx`
- `GX2CalcSurfaceSizeAndAlignment`
- `GX2CalcTVSize`
- `GX2ClearColor`
- `GX2ClearDepthStencilEx`
- `GX2CopyColorBufferToScanBuffer`
- `GX2DrawDone`
- `GX2DrawEx`
- `GX2DrawIndexedImmediateEx`
- `GX2Flush`
- `GX2GetSwapStatus`
- `GX2GetSystemDRCMode`
- `GX2GetSystemTVAspectRatio`
- `GX2GetSystemTVScanMode`
- `GX2Init`
- `GX2InitColorBufferRegs`
- `GX2InitDepthBufferRegs`
- `GX2InitFetchShaderEx`
- `GX2Invalidate`
- `GX2RCreateBuffer`
- `GX2RDestroyBufferEx`
- `GX2RLockBufferEx`
- `GX2RSetAllocator`
- `GX2RSetAttributeBuffer`
- `GX2RUnlockBufferEx`
- `GX2ResetGPU`
- `GX2SetBlendConstantColor`
- `GX2SetBlendControl`
- `GX2SetColorBuffer`
- `GX2SetColorControl`
- `GX2SetContextState`
- `GX2SetCullOnlyControl`
- `GX2SetDRCBuffer`
- `GX2SetDRCEnable`
- `GX2SetDRCScale`
- `GX2SetDepthBuffer`
- `GX2SetDepthOnlyControl`
- `GX2SetFetchShader`
- `GX2SetPixelShader`
- `GX2SetScissor`
- `GX2SetSwapInterval`
- `GX2SetTVBuffer`
- `GX2SetTVEnable`
- `GX2SetTVScale`
- `GX2SetVertexShader`
- `GX2SetVertexUniformReg`
- `GX2SetViewport`
- `GX2SetupContextStateEx`
- `GX2Shutdown`
- `GX2SwapScanBuffers`
- `GX2WaitForVsync`
- `MEMAllocFromDefaultHeap`
- `MEMAllocFromDefaultHeapEx`
- `MEMAllocFromExpHeapEx`
- `MEMAllocFromFrmHeapEx`
- `MEMCreateExpHeapEx`
- `MEMDestroyExpHeap`
- `MEMFreeByStateToFrmHeap`
- `MEMFreeToDefaultHeap`
- `MEMFreeToExpHeap`
- `MEMFreeToFrmHeap`
- `MEMGetAllocatableSizeForExpHeapEx`
- `MEMGetAllocatableSizeForFrmHeapEx`
- `MEMGetBaseHeapHandle`
- `MEMRecordStateForFrmHeap`
- `OSCompareAndSwapAtomicEx`
- `OSCreateThread`
- `OSDetachThread`
- `OSDynLoad_Acquire`
- `OSDynLoad_FindExport`
- `OSDynLoad_IsModuleLoaded`
- `OSDynLoad_Release`
- `OSDynLoad_SetAllocator`
- `OSDynLoad_SetTLSAllocator`
- `OSEnableHomeButtonMenu`
- `OSExitThread`
- `OSFastMutex_Init`
- `OSFastMutex_Lock`
- `OSFastMutex_Unlock`
- `OSFatal`
- `OSGetCoreCount`
- `OSGetCoreId`
- `OSGetCurrentThread`
- `OSGetMainCoreId`
- `OSGetSystemInfo`
- `OSGetThreadAffinity`
- `OSGetThreadName`
- `OSGetThreadPriority`
- `OSGetThreadSpecific`
- `OSGetTitleID`
- `OSInitMessageQueue`
- `OSInitMessageQueueEx`
- `OSInitMutex`
- `OSInitMutexEx`
- `OSInitSpinLock`
- `OSIsDebuggerInitialized`
- `OSIsDebuggerPresent`
- `OSIsThreadSuspended`
- `OSJoinThread`
- `OSLockMutex`
- `OSPeekMessage`
- `OSReceiveMessage`
- `OSReport`
- `OSResumeThread`
- `OSSavesDone_ReadyToRelease`
- `OSSendMessage`
- `OSSetThreadCleanupCallback`
- `OSSetThreadName`
- `OSSetThreadPriority`
- `OSSetThreadSpecific`
- `OSSleepTicks`
- `OSSuspendThread`
- `OSTryLockMutex`
- `OSUninterruptibleSpinLock_Acquire`
- `OSUninterruptibleSpinLock_Release`
- `OSUninterruptibleSpinLock_TryAcquire`
- `OSUnlockMutex`
- `OSYieldThread`
- `ProcUIDrawDoneRelease`
- `ProcUIInit`
- `ProcUIInitEx`
- `ProcUIProcessMessages`
- `ProcUIRegisterCallback`
- `ProcUIShutdown`
- `ProcUISubProcessMessages`
- `VPADRead`
- `VPADSetGyroAngle`
- `__os_snprintf`
- `exit`
- `htonl`
- `htons`
- `recv`
- `send`
- `sendto`
- `set_multicast_state`
- `setsockopt`
- `shutdown`
- `socket`
- `socket_lib_finish`
- `socket_lib_init`
- `socketclose`
- `socketlasterr`
IMPLEMENTED_END

Fixed answers instead of a model (listed so none is mistaken for a model): `FSAMount` answers
`FS_ERROR_MEDIA_NOT_READY` (no SD card), `OSSetThreadCleanupCallback` and `FSADelClient` return 0, `FSAAddClient`
returns client 1, the locks are no-ops (one guest thread so far), the spin-lock acquires return TRUE,
`OSGetThreadSpecific/Set` use one table (one thread). Outside coreinit: nn_ac and nsysnet are a console with no
network (sockets are made, sends succeed and go nowhere, nothing is received), `VPADRead` gives a GamePad lying still
with nothing pressed, ProcUI stays in the foreground until `RELIFT_WIIU_FRAMES` flips, `OSGetTitleID` answers a
plain application's id, and the FSA file calls read `/vol/content` from the folder `RELIFT_WIIU_CONTENT` names.

## 4. Other libraries (wut declares)

| Library | wut functions | Plan |
|---|---:|---|
| nn | 654 | per-game replacements (account, act, boss, friends, save...), never pass-through |
| padscore | 276 | Wii Remote / Pro Controller: input layer |
| gx2 | 199 | 42 in `gx2.c` (a register shadow by Latte offset, clear/copy/swap records run headless; draws recorded, not rasterized until `gpus/r700`); plan in `wiiu-gx2-plan.md` |
| nsysnet | 92 | 13 in `sysmods.c` as a console with no network; sockets over host sockets later |
| vpad | 77 | 2 in `sysmods.c` (a still GamePad); input layer + second surface later |
| sndcore2 | 68 | AX mixer in the runtime |
| whb | 60 | wut's helper layer: lifted from the title, calls proc_ui/coreinit |
| nsysccr | 53 | GamePad/CCR management |
| sysapp | 47 | launch/exit requests |
| avm | 37 | display modes: answers a fixed TV/GamePad mode |
| swkbd | 36 | on-screen keyboard: a relift UI (mock first) |
| nfc | 29 | amiibo: NFC input layer |
| gx2r | 27 | 6 in `gx2.c` (buffers through the title's allocator) |
| erreula | 23 | error viewer: relift UI |
| ntag | 23 | with nfc |
| gfd | 22 | later |
| h264 | 19 | host decoder |
| proc_ui | 19 | 6 in `sysmods.c` (always in the foreground); the HOME menu state machine later |
| nsysuhs | 18 | USB host stack |
| sys | 16 | wut's own |
| vpadbase | 15 | with vpad |
| nsyshid | 14 | USB HID |
| irc | 11 | GamePad IR |
| arpa | 10 | later |
| netdb | 10 | later |
| dmae | 9 | memcpy/fill engine: host memcpy |
| mic | 8 | later |
| tve | 8 | video encoder: no-op |
| camera | 7 | later |
| nsyskbd | 4 | USB keyboard |
| poll | 1 | later |

A title's own import table decides what it needs; `Program::imports()` lists it, and the run stops at the first import without a function.
