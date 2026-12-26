/**
 * @file mig_kexts.c
 * @brief The kexts the Mac's kernel lists to an ordinary process through kext_request (425), as recorded on
 * Mac14,3, macOS 26.4.1 (oracle kext4.c, Get Loaded Kext Info with OSBundleAllPrelinked and every info key, the
 * same for arm64 and x86_64 under Rosetta): each kext's identifier and its info keys in OSKext::copyInfo's order,
 * encoded for mig_priv.c's serializer. Generated from the recording, with the Mach-O headers left out and the
 * load addresses set to 0; counts are the recording's. Also the identifiers Get All Load Requests answers.
 */
#include "mig_kexts.h"

const char *const g_mac_kext_keys[MAC_KEXT_KEYS] = {
    "OSBundleCPUType",
    "OSBundleCPUSubtype",
    "CFBundleIdentifier",
    "CFBundleVersion",
    "OSBundleUUID",
    "OSBundleTextUUID",
    "_BundleCollectionType",
    "_AuxKCAvailability",
    "OSKernelResource",
    "OSBundleIsInterface",
    "OSBundlePrelinked",
    "OSBundleStarted",
    "OSBundleLoadTag",
    "OSBundleLoadAddress",
    "OSBundleExecLoadAddress",
    "OSBundleLoadSize",
    "OSBundleExecLoadSize",
    "OSBundleWiredSize",
    "OSBundleClasses",
    "OSBundleRetainCount",
    "OSBundlePath",
    "OSBundleExecutablePath",
    "CFBundlePackageType",
    "OSBundleCompatibleVersion",
    "_InfoPlistDigest",
    "OSBundleLibraries",
    "OSBundleDependencies",
    "OSBundleAllowUserLoad",
    "kOSBundleDextUniqueIdentifier",
};

const char *const g_mac_kext_objs[MAC_KEXT_OBJS] = {
    "dJrLvOv16OAiXSj4UTzTTTA==|",
    "dAEwzmaQ0MQGtEaNNr05KYQ==|",
    "dZ9ceTg1dPRi7rlOAOLar+g==|",
    "dFZy81Jw1N8Kn7hMjmrwpVg==|",
    "sDEXT|",
    "s1|",
    "d8SVxS/s1P8qw65Ha+fl+NQ==|",
    "di/Mh0SLbNM6my+DsZk0n5A==|",
    "s1.0|",
    "sKEXT|",
    "s8.0.0|",
    "dKBlQRSI0Pfaq48HEpr73UA==|",
};

const mac_kext g_mac_kexts[MAC_KEXTS] = {
    { "__kernel__", 0, 1,
      "^0i100000c|^1ic0000002|^2s__kernel__|^3s25.4.0|^4R0|^5R0|^6s??|^7t^8t^9f^:f^;t^<i0|^=l0|^>l0|^?i70ffddb|^@i9"
      "5c000|^Ai70ffddb|^B[MOSMetaClass||0|MOSObject||106|MOSArray|OSCollection|8abd|MOSBoolean|OSObject|2|MOSColle"
      "ction|OSObject|6|MOSCollectionIterator|OSIterator|45|MOSData|OSObject|1c7e|MOSDictionary|OSCollection|5ef8|M"
      "OSIterator|OSObject|2|MOSValueObject<OSKextRequestResourceCallback>|OSObject|0|MOSValueObject<void*>|OSObjec"
      "t|0|MOSKext|OSObject|190|MOSKextSavedMutableSegment|OSObject|11|MOSDextStatistics|OSObject|16|MOSDextCrash|O"
      "SObject|0|MOSNumber|OSObject|ecb3|MOSOrderedSet|OSCollection|20b|MOSSerialize|OSObject|0|MOSSerializer|OSObj"
      "ect|16b|MOSSet|OSCollection|126c|MOSString|OSObject|e00c|MOSSymbol|OSString|7271|MOSValueObject<int>|OSObjec"
      "t|0|MOSAction|OSObject|b4|MOSAction_IOUserClient_KernelCompletion|OSAction|5|MIODispatchSource|OSObject|2|MI"
      "ODispatchQueue|OSObject|6c|MIOInterruptDispatchSource|IODispatchSource|1|MIODataQueueDispatchSource|IODispat"
      "chSource|16|MIOServiceNotificationDispatchSource|IODispatchSource|0|MIOServiceStateNotificationDispatchSourc"
      "e|IODispatchSource|0|MIOEventLink|OSObject|0|MIOWorkGroup|OSObject|0|MIOConditionLock|OSObject|0|MIORegistry"
      "Entry|OSObject|3|MIORegistryPlane|OSObject|8|MIORegistryIterator|OSIterator|0|MIOService|IORegistryEntry|12f"
      "|M_IOServiceNotifier|IONotifier|3a2|M_IOServiceNullNotifier|IONotifier|1|M_IOServiceInterestNotifier|IONotif"
      "ier|16c|M_IOConfigThread|OSObject|0|M_IOServiceJob|OSObject|0|MIOResources|IOService|1|MIOUserResources|IOSe"
      "rvice|1|MIOExclaveProxy|IOService|0|M_IOOpenServiceIterator|OSIterator|0|M_IOServiceStateNotification|IOServ"
      "ice|0|MIONotifier|OSObject|3|MIOServiceCompatibility|IOService|4|MIOPMClientAck|OSObject|0|MIOPMRequest|IOCo"
      "mmand|0|MIOPMRequestQueue|IOEventSource|2|MIOPMWorkQueue|IOEventSource|1|MIOPMCompletionQueue|IOEventSource|"
      "1|MIOServicePM|OSObject|15f|MIOPMinformee|OSObject|b1|MIOPMinformeeList|OSObject|15f|MIOPMPowerStateQueue|IO"
      "EventSource|1|MIOCatalogue|OSObject|1|MIOPMPowerSource|IOService|1|MIOPMPowerSourceList|OSObject|0|MIOPMGR|I"
      "OService|1|MIOPolledInterface|OSObject|2|MIOPolledFilePollers|OSObject|0|MIOWorkLoop|OSObject|19b|MIOEventSo"
      "urce|OSObject|16|MIOInterruptEventSource|IOEventSource|ab|MIOCommandGate|IOEventSource|6ab|MIOCommand|OSObje"
      "ct|11c|MIOCommandPool|OSObject|38|MIODMAEventSource|IOEventSource|7|MIOFilterInterruptEventSource|IOInterrup"
      "tEventSource|5e|MIOTimerEventSource|IOEventSource|338|MIOBufferMemoryDescriptor|IOGeneralMemoryDescriptor|86"
      "5|MIODMACommand|IOCommand|ace|MIOInterleavedMemoryDescriptor|IOMemoryDescriptor|0|MIOMapper|IOService|3|MIOM"
      "emoryCursor|OSObject|0|MIONaturalMemoryCursor|IOMemoryCursor|0|MIOBigMemoryCursor|IOMemoryCursor|0|MIOLittle"
      "MemoryCursor|IOMemoryCursor|0|MIOMemoryDescriptor|OSObject|2|MIOGeneralMemoryDescriptor|IOMemoryDescriptor|6"
      "da|MIOMemoryMap|OSObject|1a5f|M_IOMemoryDescriptorMixedData|OSObject|1a35|MIOMultiMemoryDescriptor|IOMemoryD"
      "escriptor|0|MIORangeAllocator|OSObject|122|MIOSubMemoryDescriptor|IOMemoryDescriptor|166|MIOGuardPageMemoryD"
      "escriptor|IOGeneralMemoryDescriptor|0|MIOPlatformExpert|IOService|1|MIODTPlatformExpert|IOPlatformExpert|1|M"
      "IOPlatformExpertDevice|IOService|1|MIOPlatformDevice|IOService|1a|MIOPanicPlatform|IOPlatformExpert|0|MIOPla"
      "tformIO|IOService|1|MIOCPU|IOService|1|MIOCPUInterruptController|IOInterruptController|0|MIODTNVRAM|IOServic"
      "e|1|MIODTNVRAMPlatformNotifier|IOService|1|MIODTNVRAMDiags|IOService|1|MIODTNVRAMVariables|IOService|2|MIOEx"
      "tensiblePaniclog|OSObject|0|MIODMAController|IOService|2|MIOInterruptController|IOService|9|MIOSharedInterru"
      "ptController|IOInterruptController|6|MPassthruInterruptController|IOInterruptController|1|MIOMachPort|OSObje"
      "ct|e8d|MIOUserIterator|OSIterator|32|MIOUserNotification|IOUserIterator|2|MIOServiceUserNotification|IOUserN"
      "otification|2b6|MIOServiceMessageUserNotification|IOUserNotification|1af|MIOUserClient|IOService|1c|MIOUserC"
      "lient2022|IOUserClient|b|MIOKitDiagnostics|OSObject|1|MIOKitDiagnosticsClient|IOUserClient2022|0|MIODataQueu"
      "e|OSObject|1|MIOSharedDataQueue|IODataQueue|1b|MIOReporter|OSObject|3|MIOSimpleReporter|IOReporter|23e|MIOSt"
      "ateReporter|IOReporter|e7|MIOHistogramReporter|IOReporter|76|MIOReportLegend|OSObject|12|MIORTC|IOService|0|"
      "MOSUserMetaClass|OSObject|235|MIOUserService|IOService|5|MIOUserServerCheckInToken|OSObject|4|M_IOUserServer"
      "CheckInCancellationHandler|OSObject|0|MIOUserServer|IOUserClient2022|4|MIOUserUserClient|IOUserClient|c|MIOS"
      "erviceStateNotificationEventSource|IOEventSource|0|MIOSystemStateNotification|IOService|1|MIOStateNotificati"
      "onItem|OSObject|4|MIOStateNotificationListener|OSObject|0|MIOProviderPropertyMerger|IOService|0|MRootDomainU"
      "serClient|IOUserClient2022|71|MIOPowerConnection|IOService|142|MIOWatchDogTimer|IOService|0|MIOPerfControlCl"
      "ient|OSObject|7|MIOPerfControlWorkContext|OSObject|43|MIOSKRegionMapper|OSObject|107|MIOSKMapper|OSObject|44"
      "|MIOSKArena|OSObject|5a|MIOSKRegion|OSObject|165|MIOSKMemoryArray|IOMultiMemoryDescriptor|0|MIOSKMemoryBuffe"
      "r|IOBufferMemoryDescriptor|209|MIONVRAMController|IOService|1|MIOUnifiedAddressTranslator|OSObject|31|MSEPHi"
      "bernator|OSObject|1|MSEPHibernatorService|IOService|1|MOSValueObject<PMAssertStruct>|OSObject|12|MPMAssertio"
      "nsTracker|OSObject|1|MPMHaltWorker|OSObject|0|MIOPMrootDomain|IOService|1|MIOPMServiceInterestNotifier|_IOSe"
      "rviceInterestNotifier|9e|MPMTraceWorker|OSObject|1|MPMSettingHandle|OSObject|3|MPMSettingObject|OSObject|3|M"
      "IORootParent|IOService|1|]^Ci0|" },
    { "com.apple.sptm", 1, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.sptm|^3s25.4.0|^Ds/usr/appleinternal/standalone/platform|^Es/usr/applein"
      "ternal/standalone/platform/sptm.t8112.release|^4R1|^5R1|^6s??|^7t^8t^9f^:f^;t^<i1|^=l0|^>l0|^?i124000|^@i140"
      "00|^Ai124000|^Ci0|" },
    { "com.apple.txm", 2, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.txm|^3s25.4.0|^Ds/usr/appleinternal/standalone/platform|^Es/usr/appleint"
      "ernal/standalone/platform/txm.macosx.release|^4R2|^5R2|^6s??|^7t^8t^9f^:f^;t^<i2|^=l0|^>l0|^?i78000|^@i44000"
      "|^Ai78000|^Ci0|" },
    { "com.apple.AGXFirmwareKextG14GRTBuddy", 176, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.AGXFirmwareKextG14GRTBuddy|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Exte"
      "nsions/AGXFirmwareKextG14GRTBuddy.kext|^Es/System/Library/Extensions/AGXFirmwareKextG14GRTBuddy.kext/Content"
      "s/MacOS/AGXFirmwareKextG14GRTBuddy|^4dARhiC6QuM/+2oyGJlLtbBA==|^5dARhiC6QuM/+2oyGJlLtbBA==|^HdIXZ+Iag5hJIy0P"
      "k2C9drp7AxH/96xpecBzzsl3g4AMo=|^6sPrimary|^7t^I{=com.apple.AGXFirmwareKextRTBuddy64|s1.0|=com.apple.driver.R"
      "TBuddy|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.m"
      "ach|s8.0|}^8f^9f^:t^;t^<ib0|^=l0|^>l0|^?ida2|^@i2698|^Aida2|^J[i7|i6|i5|i3|i30|iaf|]^B[MAGXFirmwareKextG14RT"
      "Buddy|AGXFirmwareKextRTBuddy|1|MAGXFirmwareKextRTBuddy|IOService|1|]^Ci0|" },
    { "com.apple.AGXFirmwareKextRTBuddy64", 175, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.AGXFirmwareKextRTBuddy64|^FsKEXT|^3s350.38|^Gs1.0.0|^Ds/System/Library/E"
      "xtensions/AGXFirmwareKextRTBuddy64.kext|^Es/System/Library/Extensions/AGXFirmwareKextRTBuddy64.kext/Contents"
      "/MacOS/AGXFirmwareKextRTBuddy64|^4dS6NKLKdLO+i1NcmaaQ+HAQ==|^5dS6NKLKdLO+i1NcmaaQ+HAQ==|^HdkdlZ90VCFO7M4wMdw"
      "rScgZw5sJ8gRlcHc9CBbuCRjbw=|^6sPrimary|^7t^I{=com.apple.driver.RTBuddy|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.a"
      "pple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|}^8f^9f^:t^;t^<iaf|^=l0|^>l0|^?i400"
      "0|^@i48|^Ai4000|^J[i7|i6|i5|i3|i30|]^Ci1|" },
    { "com.apple.AGXG14G", 123, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.AGXG14G|^FsKEXT|^3s350.38|^Ds/System/Library/Extensions/AGXG14G.kext|^Es"
      "/System/Library/Extensions/AGXG14G.kext/Contents/MacOS/AGXG14G|^4d4YDqd0dMOcWXHinBMcIhpQ==|^5d4YDqd0dMOcWXHi"
      "nBMcIhpQ==|^HdcZhfRjWqY8FLWNRHhlvXYOKIHvM0WGsbeBShx+SBOx0=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatfo"
      "rm|s1.0.0|=com.apple.driver.AppleMobileFileIntegrity|s1.0.1|=com.apple.driver.RTBuddy|s1.0.0|=com.apple.ioki"
      "t.CoreAnalyticsFamily|s1.0|=com.apple.iokit.IOGPUFamily|s2.0.0|=com.apple.iokit.IOReportFamily|s1.0|=com.app"
      "le.iokit.IOSurface|s52.6.0|=com.apple.kec.Libm|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com"
      ".apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupported|s8.0"
      "|}^8f^9f^:t^;t^<i7b|^=l0|^>l0|^?i14788|^@ib9bd0|^Ai14788|^J[i9|i8|i7|i6|i5|i3|ie|i24|i1a|i7a|i13|i30|i14|i1c"
      "|]^B[MAGX3DChannel|AGXChannel|1|MAGX3DChannelSKU|AGX3DChannel|1|MAGX3DCommandDescriptor|AGXCommandDescriptor"
      "|1|MAGX3DChannelGen2|AGX3DChannelSKU|1|MAGXAccelerator|IOGPU|1|MAGXAllocation|IOGPUSysMemory|e3e|MAGXAllocat"
      "ionList2|IOGPUSegmentResourceList|12|MAGXBlockFence|IOGPUBlockFence|2|MAGXBlockedArray|OSObject|0|MAGXChanne"
      "l|IOGPUChannel|3|MAGXCLChannel|AGXChannel|1|MAGXCLChannelSKU|AGXCLChannel|1|MAGXCLCommandDescriptor|AGXComma"
      "ndDescriptor|0|MAGXCLChannelGen2|AGXCLChannelSKU|1|MAGXCommandDescriptor|IOGPUCommandDescriptor|1|MAGXComman"
      "dBuffer|OSObject|14|MAGXCommandQueue|IOGPUCommandQueue|14|MAGXUniqueResourceSet|IOGPUResourceSet|1|MAGXDashb"
      "oardSignalCommandDescriptor|AGXCommandDescriptor|0|MAGXDebugBufferShmem|IOGPUDeviceShmem|0|MAGXDeviceUserCli"
      "ent|IOGPUDeviceUserClient|26|MAGXDiagnosisReport|OSObject|0|MAGXAttributionIndexManager|OSObject|14|MAGXEner"
      "gyAttributor|OSObject|1|MAGXEventMachine|IOGPUEventMachine|1|MAGXFamilyAccelerator|AGXAccelerator|1|MAppleAG"
      "XFunctionMetrology|AppleARMFunction|0|MAGXFirmware|OSObject|1|MAGXArmFirmware|AGXFirmware|1|MAGXArmFirmwareA"
      "SC|AGXArmFirmware|1|MAGXArmFirmwareMapper|IOMapper|1|MAGXGFXDVAccessor|OSObject|0|MAGXGPUMemBlockPool|OSObje"
      "ct|32|MAGX3DChannelG14|AGX3DChannelGen2|11|MAGXAcceleratorG14|AGXFamilyAccelerator|1|MAGXCLChannelG14|AGXCLC"
      "hannelGen2|10|MAGXGartG14|AGXSecureGart|31|MAGXSharedGartTableBackingG14|AGXSecureSharedGartTableBacking|1|M"
      "AGXLegacyGartG14|AGXLegacyGart|0|MAGXLegacySharedGartTableBackingG14|AGXLegacySharedGartTableBacking|0|MAGXF"
      "astRenderTargetG14|AGXFastRenderTarget|14|MAGXRenderTargetMemoryG14|AGXRenderTargetMemory|11|MAGXSecureMonit"
      "orG14|AGXSecureMonitor|0|MAGXTAChannelG14|AGXTAChannelGen2|11|MAGXAcceleratorG14G|AGXAcceleratorG14|1|MAGXHa"
      "rdwareBufferBase|IOGPUObject|1|MAGXInternalResource|IOGPUObject|f6|MAGXInvalidChannel|IOGPUChannel|1|MAGXIOF"
      "enceData|OSObject|10|MAGXLateEvalEventFence|IOGPUEventFence|0|MAGXLateEvalWait|OSObject|0|MAGXLateEvalEvent|"
      "IOGPUMTLLateEvalEvent|0|MAGXLateEvalEventTable|IOGPUObject|1|MAGXLateEvalEventResourceManager|OSObject|1|MAG"
      "XLegacyMemoryMap|AGXMemoryMap|0|MAGXLegacyGart|AGXGart|0|MAGXLegacySharedGartTableBacking|AGXSharedGartTable"
      "Backing|0|MAGXMemoryMap|IOGPUMemoryMap|1|MAGXMeshShadersEmuMemory|OSObject|0|MAGXMeshShadersEmuMemoryBlock|O"
      "SObject|0|MAGXGart|IOGPUTask|1|MAGXSharedGartTableBacking|OSObject|1|MAGXMTLCounterSampler|OSObject|1|MAGXPa"
      "rameterManagement|IOGPUObject|1|MAGXParameterBufferBlock|OSObject|1|MAGXCommandQueuePMConfig|OSObject|14|MAG"
      "XHWParamBufferManager|AGXHardwareBufferBase|12|MAGXParameterManagementVirtual|AGXParameterManagement|11|MAGX"
      "ParameterBufferBlockVirtual|AGXParameterBufferBlock|cc|MAGXParameterMemoryVirtual|IOGPUMemory|3|MAGXPeakPowe"
      "rManager|OSObject|1|MAGXPerfCtrSampler|OSObject|1|MAGXPerfCtrSamplerGen11|AGXPerfCtrSampler|1|MAGXRemoteNode"
      "CommandDescriptor|AGXCommandDescriptor|0|MAGXFastRenderTarget|OSObject|1|MAGXRenderTargetMemory|OSObject|1|M"
      "AGXRepeatedMemoryDescriptor|IOMemoryDescriptor|0|MAGXResource|IOGPUResource|df6|MAGXRestartReport|OSObject|0"
      "|MAGXSecureMemoryMap|AGXMemoryMap|e37|MAGXSecureGart|AGXGart|1|MAGXSecureSharedGartTableBacking|AGXSharedGar"
      "tTableBacking|1|MAGXSecureMonitor|OSObject|0|MAGXShared|IOGPUDevice|26|MAGXIOSurfaceSharedEventCommandDescri"
      "ptor|AGXCommandDescriptor|0|MAGXSpillMetadataBlock|OSObject|0|MAGXSpillBufferManager|OSObject|32|MAGXStatist"
      "ics|IOGPUStatistics|1|MAGXTAChannel|AGXChannel|1|MAGXTAChannelSKU|AGXTAChannel|1|MAGXTACommandDescriptor|AGX"
      "3DCommandDescriptor|61|MAGXTAChannelGen2|AGXTAChannelSKU|1|MAGXTimeStampQueue|OSObject|14|MAGXUATMux|OSObjec"
      "t|31|MAGXVirtualMemory|IOGPUVirtualMemory|0|MAGXWorkQueue|IOGPUWorkQueue|3|MAGX3DWorkQueue|AGXWorkQueue|11|M"
      "AGXCLWorkQueue|AGXWorkQueue|10|MAGXScheduler|IOGPUScheduler|1|MAGXUnifiedAddressTranslator|OSObject|0|]^Ci0|" },
    { "com.apple.AUC", 37, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.AUC|^FsKEXT|^3s1.0|^Gs1.0|^Ds/System/Library/Extensions/AUC.kext|^Es/Sys"
      "tem/Library/Extensions/AUC.kext/Contents/MacOS/AUC|^4dRPwaPwAhO3Wkb4DgG1graQ==|^5dRPwaPwAhO3Wkb4DgG1graQ==|^"
      "Hdrylh2MQSdXtpEiQ3PyapdWaV376ppQdMcC13c2TyPf0=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=c"
      "om.apple.iokit.IOAVFamily|s1.0.0|=com.apple.iokit.IOSurface|s52.7.0|=com.apple.kpi.bsd|s8.4.1|=com.apple.kpi"
      ".iokit|s9.0.0d1|=com.apple.kpi.libkern|s9.0.0d1|=com.apple.kpi.mach|s9.0.0d1|=com.apple.kpi.private|s10.0.0d"
      "3|=com.apple.kpi.unsupported|s9.0.0d1|}^8f^9f^:t^;t^<i25|^=l0|^>l0|^?i1000|^@i58e8|^Ai1000|^J[i9|i8|i7|i6|i5"
      "|i3|i24|i23|i1c|]^B[MAUC|IOService|1|MAUCUserClient|IOUserClient|0|MAUCWorkloop|OSObject|1|MAUCAsynchronousS"
      "cheduler|OSObject|1|MConnectionWatchdog|OSObject|0|]^Ci1|" },
    { "com.apple.driver.AppleA7IOP-ASCWrap-v4", 112, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleA7IOP-ASCWrap-v4|^FsKEXT|^3s1.0.2|^Gs1.0.0|^Ds/System/Librar"
      "y/Extensions/AppleA7IOP-ASCWrap-v4.kext|^Es/System/Library/Extensions/AppleA7IOP-ASCWrap-v4.kext/Contents/Ma"
      "cOS/AppleA7IOP-ASCWrap-v4|^4dwpLJbMFhPhyFgFa9lBMJXA==|^5dwpLJbMFhPhyFgFa9lBMJXA==|^HdRYQ6KcLvLB9oHpsW8oqG7Sf"
      "KqjMvPuCi0GRL/eKnOaI=|^6sPrimary|^7t^I{=com.apple.driver.AppleA7IOP|s1.0.0|=com.apple.driver.AppleARMPlatfor"
      "m|s1.0.0|=com.apple.driver.IOSlaveProcessor|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.ap"
      "ple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|}^8f^9f^:t^;t^<i70|^=l0|^>l0|^?i912|^@i14a8|^Ai912|^J[i7|i6|i5"
      "|i3|i28|i1c|i29|]^B[MAppleASCWrapV4|AppleA7IOP|9|MAppleASCWrapV4SEP|AppleASCWrapV4|1|]^Ci0|" },
    { "com.apple.driver.AppleA7IOP-MXWrap-v1", 109, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleA7IOP-MXWrap-v1|^FsKEXT|^3s1.0.2|^Gs1.0.0|^Ds/System/Library"
      "/Extensions/AppleA7IOP-MXWrap-v1.kext|^Es/System/Library/Extensions/AppleA7IOP-MXWrap-v1.kext/Contents/MacOS"
      "/AppleA7IOP-MXWrap-v1|^4dZc4AdV1kP0iF8oijbpjcXw==|^5dZc4AdV1kP0iF8oijbpjcXw==|^Hd0n22IughyPqWVNNql5K1ZfoIWNi"
      "WOVARVJWgLskTQZ4=|^6sPrimary|^7t^I{=com.apple.driver.AppleA7IOP|s1.0.0|=com.apple.driver.AppleARMPlatform|s1"
      ".0.0|=com.apple.driver.IOSlaveProcessor|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple."
      "kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|}^8f^9f^:t^;t^<i6d|^=l0|^>l0|^?i995|^@i12ac|^Ai995|^J[i7|i6|i5|i3|"
      "i28|i1c|i29|]^B[MAppleMxWrap|AppleA7IOP|1|MAppleMxWrapACIO|AppleMxWrap|2|]^Ci0|" },
    { "com.apple.driver.AppleA7IOP", 41, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleA7IOP|^FsKEXT|^3s1.0.2|^Gs1.0.0|^Ds/System/Library/Extension"
      "s/AppleA7IOP.kext|^Es/System/Library/Extensions/AppleA7IOP.kext/Contents/MacOS/AppleA7IOP|^4dqjKIQKp6MAWagbB"
      "J9Kp3Qg==|^5dqjKIQKp6MAWagbBJ9Kp3Qg==|^HdkJ+yMGzXH3BgYpKSbBLMnFfcLkTZVNjOYiVq2buzDJg=|^6sPrimary|^7t^I{=com."
      "apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.IOSlaveProcessor|s1.0.0|=com.apple.kpi.bsd|s8.0|=com."
      "apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|}^8f^9f^:t^;t^<i29|^=l0|^>l0|^?i15"
      "bb|^@i64c8|^Ai15bb|^J[i7|i6|i5|i3|i28|i1c|]^B[MAppleA7IOP|AppleIOP|2|MAppleA7IOPNub|IOService|b|MAppleWrappe"
      "rMailbox|AppleIOP|0|MAppleIOP|IOSlaveCPU|1|]^Cib|" },
    { "com.apple.driver.AppleAHCIPort", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleAHCIPort|^FsKEXT|^3s389|^Ds/System/Library/Extensions/AppleA"
      "HCIPort.kext|^Es/System/Library/Extensions/AppleAHCIPort.kext/Contents/MacOS/AppleAHCIPort|^4dt4hMbwvDMN6bOS"
      "KjukxJjA==|^5dt4hMbwvDMN6bOSKjukxJjA==|^HdiS/o4w46fh5xjg+PjPy0NPxqBS8Iv4MPhKGIx4XLQCM=|^6sPrimary|^7t^I{=com"
      ".apple.iokit.IOAHCIFamily|s1.0.0|=com.apple.iokit.IOPCIFamily|s1.0.0|=com.apple.kpi.bsd|s8.0.0|=com.apple.kp"
      "i.iokit|s8.0.0|=com.apple.kpi.libkern|s8.0.0|=com.apple.kpi.mach|s8.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i3095|"
      "^@ie700|^Ai3095|^Ci0|" },
    { "com.apple.driver.AppleALSColorSensor", 248, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleALSColorSensor|^FsKEXT|^3s1.0.0d1|^Gs1.0.0d1|^Ds/System/Libr"
      "ary/Extensions/AppleALSColorSensor.kext|^Es/System/Library/Extensions/AppleALSColorSensor.kext/Contents/MacO"
      "S/AppleALSColorSensor|^4dEjx+6ECvPIeiCg69734w+A==|^5dEjx+6ECvPIeiCg69734w+A==|^HdUHGgWqOU+sNSOYKOg7x4r9+C9qQ"
      "NWXXvjKdt9SQ7yR0=|^6sPrimary|^7t^I{=com.apple.EXBrightCalibrationConsumer|s1.0.0|=com.apple.driver.AppleARMP"
      "latform|s1.0.0|=com.apple.driver.AppleSPU|s1.0.0|=com.apple.iokit.IOHIDFamily|s1.4|=com.apple.kpi.bsd|s14.0|"
      "=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8"
      ".0|}^8f^9f^:t^;t^<if8|^=l0|^>l0|^?i3fc0|^@i15254|^Ai3fc0|^J[i9|i7|i6|i5|i3|i26|ib5|i1c|if7|]^B[MAppleSPUCT72"
      "5|AppleSPUALSColorDriver|0|MAppleSPUCT720|AppleSPUALSColorDriver|0|MAppleSPUALSColorDriver|AppleSPUHIDDriver"
      "|0|MAppleSPUCT721|AppleSPUALSColorDriver|0|MAppleALSColorSensor|AppleEmbeddedHIDEventService|0|MAppleSPUCT72"
      "6|AppleSPUALSColorDriver|0|MAppleTCS3490|AppleALSColorSensor|0|MAppleSPUCT709|AppleSPUALSColorDriver|0|MAppl"
      "eCT711|AppleALSColorSensor|0|MAppleSPUCT724|AppleSPUALSColorDriver|0|MAppleSPUVD6287|AppleSPUALSColorDriver|"
      "0|MAppleSPUVD6286|AppleSPUALSColorDriver|0|]^Ci0|" },
    { "com.apple.driver.AppleAOPAudio", 232, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleAOPAudio|^FsKEXT|^3s540.1|^Gs1.1|^Ds/System/Library/Extensio"
      "ns/AppleAOPAudio.kext|^Es/System/Library/Extensions/AppleAOPAudio.kext/Contents/MacOS/AppleAOPAudio|^4d+mHlG"
      "wdROB6k+hVR/MdZ5w==|^5d+mHlGwdROB6k+hVR/MdZ5w==|^HdaDm5LwSAamAFoUXPmsTTeRtHhTK326jAvz2KFLe46Wc=|^6sPrimary|^"
      "7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleEmbeddedAudioLibs|s1.0|=com.apple.driv"
      "er.AppleSPU|s1.0.0|=com.apple.iokit.IOAudio2Family|s1.0|=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0."
      "0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|=com.apple.kpi.private|s9.0.0|=com.apple.kpi.unsu"
      "pported|s9.0.0|}^8f^9f^:t^;t^<ie8|^=l0|^>l0|^?icdf5|^@i2fdac|^Aicdf5|^J[i9|i8|i7|i6|i5|i3|i20|ib5|i78|i1c|]^"
      "B[MAppleAOPAudioSawDevice|AppleAOPAudioDevice|0|MAppleAOPAudioHallDevice|AppleAOPAudioDevice|0|MAppleAOPAudi"
      "oAssetManagerDevice|AppleAOPAudioDevice|0|MAppleAudioSequenceOperation|OSObject|0|MAppleAOPAudioPDM2Device|A"
      "ppleAOPAudioDevice|0|MAppleAOPAudioButtonHapticDevice|AppleAOPAudioDevice|0|MAppleAOPAudioHapticLEAP|AppleAO"
      "PAudioLEAP|0|MAppleAOPAudioClientManager|AppleAOPAudioDevice|0|MAppleAOPAudioPCMAssetManagerDevice|AppleAOPA"
      "udioAssetManagerDevice|0|MAppleAOPAudioService|AppleAOPAudioServiceBase|1|MAppleAOPAudioUserClient|IOUserCli"
      "ent|0|MAppleAOPAudioSpeakerClientManager|AppleAOPAudioLEAPClientManager|0|MAppleAOPAudioServiceBase|IOServic"
      "e|1|MAppleAOPAudioMCA2Device|AppleAOPAudioDevice|0|MAppleAOPAudioController|AppleBaseAudioController|1|MAppl"
      "eAOPAudioDevice|IOService|0|MAppleAOPAudioDeviceController|OSObject|0|MAppleAOPAudioDeviceControllerObject|A"
      "ppleAOPAudioDeviceController|0|MAppleAOPAudioLEAPClientManager|AppleAOPAudioClientManager|0|MAppleAOPAudioDe"
      "viceProvider|AppleAOPAudioDevice|0|MAppleAOPAudioLEAP|AppleAOPAudioDevice|0|MAppleAOPAudioAmpManagerDevice|A"
      "ppleAOPAudioDevice|0|MAppleAOPAudioAmpStateFunction|AppleARMFunction|0|MAppleAOPAudioFWdtAssetManagerDevice|"
      "AppleAOPAudioAssetManagerDevice|0|MAppleAOPButtonHapticsServiceUserClient|IOUserClient|0|MAppleAOPAudioButto"
      "nOutputDevice|AppleAOPAudioDevice|0|MAppleAOPAudioDeviceNode|IOService|0|MAppleBaseAudioController|IOService"
      "|1|MAppleAOPAudioLPMicInDevice|AppleAOPAudioDevice|0|MAppleAOPAudioCodecRequestCompletionFunction|AppleARMFu"
      "nction|0|MAppleAOPAudioPCMAssetManagerUserClient|IOUserClient|0|MAppleAudioSequenceList|OSObject|0|]^Ci0|" },
    { "com.apple.driver.AppleAOPVoiceTrigger", 231, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleAOPVoiceTrigger|^FsKEXT|^3s540.3|^Ds/System/Library/Extensio"
      "ns/AppleAOPVoiceTrigger.kext|^Es/System/Library/Extensions/AppleAOPVoiceTrigger.kext/Contents/MacOS/AppleAOP"
      "VoiceTrigger|^4dnGRs17mWMGO91tpGd2BwKQ==|^5dnGRs17mWMGO91tpGd2BwKQ==|^Hdw/yBCg54KsTsFX409UvMQmUQlWxN5fn1GI2i"
      "tRIQMfA=|^6sPrimary|^7t^I{=com.apple.driver.AppleEmbeddedAudio|s9.0.0|=com.apple.driver.AppleSPU|s1.0.0|=com"
      ".apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|="
      "com.apple.kpi.unsupported|s9.0.0|}^8f^9f^:t^;t^<ie7|^=l0|^>l0|^?i3c85|^@i634c|^Ai3c85|^J[i9|i7|i6|i5|i3|ib5|"
      "ia8|]^B[MAppleAOPVoiceTriggerController|IOService|1|MAppleAOPVoiceTriggerUserClient|IOUserClient|0|]^Ci0|" },
    { "com.apple.iokit.AppleARMIISAudio", 167, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.AppleARMIISAudio|^FsKEXT|^3s540.16|^Gs1.0|^Ds/System/Library/Exten"
      "sions/AppleARMIISAudio.kext|^Es/System/Library/Extensions/AppleARMIISAudio.kext/Contents/MacOS/AppleARMIISAu"
      "dio|^4dmK1QtLHFPV6wN+m1x2OOYA==|^5dmK1QtLHFPV6wN+m1x2OOYA==|^Hd6PkJReciZptlFA93r6h7GG0lwqdRZR0uup1uf5E/Kj8=|"
      "^6sPrimary|^7t^I{=com.apple.driver.AppleEmbeddedAudioLibs|s1.0|=com.apple.driver.IISAudioIsolatedStreamECPro"
      "xy|s1.0|=com.apple.iokit.IOAudio2Family|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kp"
      "i.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^"
      ":t^;t^<ia7|^=l0|^>l0|^?i62f8|^@i159e4|^Ai62f8|^J[i9|i8|i7|i6|i5|i3|i20|ia6|i78|]^B[MAppleARMIISAudioDevice|A"
      "ppleARMDMAAudioDevice|2|MAppleARMDMAAudioDevice|IOAudio2Device|1|]^Ci4|" },
    { "com.apple.driver.AppleARMPMU", 62, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleARMPMU|^FsKEXT|^3s1.0|^Gs1.0.0|^Ds/System/Library/Extensions"
      "/AppleARMPMU.kext|^Es/System/Library/Extensions/AppleARMPMU.kext/Contents/MacOS/AppleARMPMU|^4d0tc2YZqoP3Slf"
      "tJW82CyHQ==|^5d0tc2YZqoP3SlftJW82CyHQ==|^HdOu0/T3C+E5gKatWKwjHIjkFEbdqASh8WAqMCrkFFjwE=|^6sPrimary|^7t^I{=co"
      "m.apple.driver.AppleARMPlatform|s1.0|=com.apple.iokit.IOAccessoryManager|s1.0|=com.apple.iokit.IOReportFamil"
      "y|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8."
      "0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i3e|^=l0|^>l0|^?i347f|^@i15940|"
      "^Ai347f|^J[i9|i8|i7|i6|i5|i3|i1a|i3d|i1c|]^B[MAppleARMPMUCharger|AppleARMPMUPowerSource|0|MAppleARMFunctionC"
      "harger|AppleARMFunction|0|MAppleARMFunctionChargerMux|AppleARMFunctionCharger|0|MAppleARMPMUPowerSource|IOPM"
      "PowerSource|0|MAppleARMPassthroughPowerSource|AppleARMPMUPowerSource|0|MAppleARMPMUAccessoryPS|IOAccessoryPo"
      "werSource|0|]^Ci2|" },
    { "com.apple.driver.AppleARMPlatform", 28, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleARMPlatform|^FsKEXT|^3s1.0.2|^Gs1.0.0|^Ds/System/Library/Ext"
      "ensions/AppleARMPlatform.kext|^Es/System/Library/Extensions/AppleARMPlatform.kext/Contents/MacOS/AppleARMPla"
      "tform|^4dXaKQEwUrN96Dp7449rIkPw==|^5dXaKQEwUrN96Dp7449rIkPw==|^HdmUqxjter5wr1mO5cnoi4C0n+ekJcp6YGZCKqR39yags"
      "=|^6sPrimary|^7t^I{=com.apple.iokit.IOReportFamily|s1.0|=com.apple.iokit.IOSlowAdaptiveClockingFamily|s1.0|="
      "com.apple.iokit.IOStorageFamily|s1.5|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libker"
      "n|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s22.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<"
      "i1c|^=l0|^>l0|^?i102bb|^@i533c4|^Ai102bb|^J[i9|i8|i7|i6|i5|i3|i16|i1b|i1a|]^B[MAppleARMCFIFlashController|Ap"
      "pleARMNORFlashController|0|MAppleARMCPU|IOCPU|8|MAppleARMBootPerf|IOService|1|MAppleARMFunction|OSObject|31|"
      "MAppleARMFunctionAssertReset|AppleARMFunction|1|MAppleARMFunctionPerfAdvise|AppleARMFunction|0|MAppleARMFunc"
      "tionEventTimestamp|AppleARMFunction|1|MAppleARMIICController|IOService|1|MAppleARMIICDevice|IOService|5|MApp"
      "leARMIICUserClient|IOUserClient|0|MAppleARMBacklightFunction|AppleARMFunction|0|MVictimUserClient|IOUserClie"
      "nt|0|MAppleARMIO|IOPlatformIO|1|MAppleARMIODevice|IOService|72|MAppleMCCUserClient|IOUserClient|0|MAppleARMN"
      "MI|IOService|0|MAppleARMNORFlashController|IOService|1|MAppleARMNORFlashDevice|IOService|3|MAppleARMPE|IODTP"
      "latformExpert|1|MAppleARMFabricTrace|IOService|0|MAppleFabricTraceUserClient|IOUserClient|0|MAppleARMPerform"
      "anceController|IOService|0|MAppleARMPerformanceControllerFunctionClockGate|AppleARMFunction|0|MAppleARMPerfo"
      "rmanceControllerFunctionPowerGate|AppleARMFunction|0|MAppleARMPerformanceControllerFunctionCPUIdle|AppleARMF"
      "unction|0|MAppleARMPerformanceControllerFunctionCLPCEnabled|AppleARMFunction|0|MAppleARMPerformanceControlle"
      "rFunctionAssertReset|AppleARMFunctionAssertReset|0|MAppleARMPerformanceControllerFunctionPerfAdvise|AppleARM"
      "FunctionPerfAdvise|0|MAppleARMPerformanceControllerCLPCNub|IOService|0|MAppleARMRTC|IOService|1|MAggressorUs"
      "erClient|IOUserClient|0|MAppleARMSPMIController|IOInterruptController|1|MAppleARMSPMIDevice|IOService|5|MApp"
      "leARMSPMIDeviceUserClient|IOUserClient|0|MAppleARMSPMIControllerUserClient|IOUserClient|0|MAppleMemCacheEven"
      "t|IOCommand|0|MMCClient|OSObject|3|MAppleMemCacheController|IOService|1|MMCCommand|IOCommand|0|MMCCommandQue"
      "ue|IOEventSource|1|MAppleMemCacheDataSetsFunction|AppleARMFunction|5|MAppleARMSoftIICController|AppleARMIICC"
      "ontroller|0|MAppleARMSPIController|IOService|1|MAppleARMSPIDevice|IOService|1|MAppleARMSPICommand|IOCommand|"
      "10|MAppleARMSPIDeviceUserClient|IOUserClient2022|0|MAppleARMSPIFlashController|AppleARMNORFlashController|1|"
      "MAppleARMMIPIDSIController|IOService|0|MAppleARMMIPIDSIDevice|IOService|0|MAppleARMPWM|IOService|1|MAppleARM"
      "PWMDevice|IOService|0|MAppleARMPWMInOutPulseController|IOService|0|MAppleARMPWMCaptureTimestampFunction|Appl"
      "eARMFunctionEventTimestamp|0|MAppleARMI2CEEPROM|AppleARMNORFlashController|0|MAppleARMPWMBacklight|IOService"
      "|0|MAppleARMPWMBacklightControllerUpdateFunction|AppleARMFunction|0|MAppleARMLightEmUp|IOService|1|MMCDataSt"
      "reamInfoObject|OSObject|5|MAppleARMFunctionUSBDataMonitor|AppleARMFunction|0|MAppleARMBacklight|IOService|0|"
      "MAppleARMBacklightPCCUpdateFunction|AppleARMFunction|0|MAppleARMNORNVRAM|IONVRAMController|1|MAppleARMSlowAd"
      "aptiveClockingManager|IOSlowAdaptiveClockingManager|1|MAppleARMFunctionSlowAdaptiveClocking|AppleARMFunction"
      "|1|MAppleARMFunctionSlowAdaptiveClockingAggressor|AppleARMFunction|0|MAppleARMNORPanicLog|IOService|0|MApple"
      "ARMQuadSPIController|AppleARMSPIController|0|MAppleARMQuadSPIDevice|AppleARMSPIDevice|0|MAppleARMQuadSPIDevi"
      "ceUserClient|IOUserClient2022|0|MAppleARMTraceController|IOService|0|MAppleARMSFRManifest|IOService|1|MApple"
      "ARMCPUPerformanceServiceNub|IOService|0|MAppleARMCPUPerformanceArbiter|IOService|0|MAppleARMNORPanicLogDevic"
      "e|IOBlockStorageDevice|0|]^Ci63|" },
    { "com.apple.driver.AppleARMWatchdogTimer", 111, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleARMWatchdogTimer|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Ex"
      "tensions/AppleARMWatchdogTimer.kext|^Es/System/Library/Extensions/AppleARMWatchdogTimer.kext/Contents/MacOS/"
      "AppleARMWatchdogTimer|^4dvbsulQxoP8Cbfw2wUUQ3vA==|^5dvbsulQxoP8Cbfw2wUUQ3vA==|^HdkL8JC0+Qo/374Ye6/hDemFun8kN"
      "+Y1+6tamrCIz/tLw=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.ap"
      "ple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.app"
      "le.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i6f|^=l0|^>l0|^?i1c50|^@i5df4|^Ai1c50|^J[i9|i8|i7|i6|i5|i3|i1c|]^B[MA"
      "ppleARMWatchdogTimer|IOWatchdog|1|MAppleARMWatchdogTimerFunctionExpireWatchdog|AppleARMFunction|0|MIOWatchdo"
      "gUserClient|IOUserClient|1|MAppleARMWatchdogTimerHibernateHandler|IOPolledInterface|1|MIOWatchdog|IOService|"
      "1|]^Ci0|" },
    { "com.apple.driver.AppleAVD", 136, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleAVD|^FsKEXT|^3s960|^Ds/System/Library/Extensions/AppleAVD.ke"
      "xt|^Es/System/Library/Extensions/AppleAVD.kext/Contents/MacOS/AppleAVD|^4dBDjtqm3kNzKfKNH099tn9g==|^5dBDjtqm"
      "3kNzKfKNH099tn9g==|^HdoVW+BwQb784rbg5hzpZDSVtg/JQyFwt2FzOHrcdLmKg=|^6sPrimary|^7t^I{=com.apple.driver.AppleA"
      "RMPlatform|s1.0.0|=com.apple.driver.FairPlayIOKit|s3.3.0d1|=com.apple.iokit.CoreAnalyticsFamily|s1.0|=com.ap"
      "ple.iokit.IOSurface|s52.6.0|=com.apple.kpi.bsd|s9.0.0d1|=com.apple.kpi.iokit|s9.0.0d1|=com.apple.kpi.libkern"
      "|s9.0.0d1|=com.apple.kpi.mach|s9.0.0d1|=com.apple.kpi.private|s22.0|=com.apple.kpi.unsupported|s9.0.0d1|}^8f"
      "^9f^:t^;t^<i88|^=l0|^>l0|^?ibc299|^@i51034|^Aibc299|^J[i9|i8|i7|i6|i5|i3|i24|i13|i1d|i1c|]^B[MAppleAVD|IOSer"
      "vice|1|MAppleAVDUserClient|IOUserClient2022|0|]^Ci0|" },
    { "com.apple.driver.AppleAVE2", 115, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleAVE2|^FsKEXT|^3s905.36.1|^Ds/System/Library/Extensions/Apple"
      "AVE2.kext|^Es/System/Library/Extensions/AppleAVE2.kext/Contents/MacOS/AppleAVE2|^4dlAyeFYK4M2C6jcdw2qMRRw==|"
      "^5dlAyeFYK4M2C6jcdw2qMRRw==|^HdRKeTVtTfCCK2y9H+oZblrkhx0W8qpiSxhCaOrf0LIbU=|^6sPrimary|^7t^I{=com.apple.driv"
      "er.AppleARMPlatform|s1.0.0|=com.apple.driver.FairPlayIOKit|s3.3.0d1|=com.apple.iokit.CoreAnalyticsFamily|s1."
      "0|=com.apple.iokit.IOSurface|s52.6.0|=com.apple.kpi.bsd|s8.4.1|=com.apple.kpi.iokit|s8.4.1|=com.apple.kpi.li"
      "bkern|s8.4.1|=com.apple.kpi.mach|s8.4.1|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i73|^=l0|^>l0|^?id501"
      "4|^@i19be6c|^Aid5014|^J[i9|i7|i6|i5|i3|i24|i13|i1d|i1c|]^B[MAVE_WorkPool|AVE_Thread|1|MAVE_Drv|OSObject|1|MA"
      "VE_WorkThread|AVE_Thread|0|MAVE_HwC|OSObject|1|MAVE_Thread|OSObject|1|MAppleAVE2UserClient|IOUserClient|0|MA"
      "ppleAVE2Driver|IOService|1|]^Ci0|" },
    { "com.apple.driver.AppleActuatorDriver", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleActuatorDriver|^FsKEXT|^3s9440.9|^Gs193.8|^Ds/System/Library"
      "/Extensions/AppleActuatorDriver.kext|^Es/System/Library/Extensions/AppleActuatorDriver.kext/Contents/MacOS/A"
      "ppleActuatorDriver|^4dttgF3zyeMYilNX9wwHR8og==|^5dttgF3zyeMYilNX9wwHR8og==|^Hduk4MzEUfkHizVXiaTiCAYVJpJuAp+A"
      "0+kdM0zRVsDHs=|^6sPrimary|^7t^I{=com.apple.driver.AppleInputDeviceSupport|s1.0|=com.apple.driver.AppleMultit"
      "ouchDriver|s423|=com.apple.iokit.IOHIDFamily|s1.4|=com.apple.iokit.IOReportFamily|s1.0|=com.apple.kpi.bsd|s9"
      ".0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|=com.apple.kpi.pri"
      "vate|s12.0.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i1c75|^@ia1d4|^Ai1c75|^Ci0|" },
    { "com.apple.driver.AppleAudioClockLibs", 30, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleAudioClockLibs|^FsKEXT|^3s540.3|^Gs1.0|^Ds/System/Library/Ex"
      "tensions/AppleAudioClockLibs.kext|^Es/System/Library/Extensions/AppleAudioClockLibs.kext/Contents/MacOS/Appl"
      "eAudioClockLibs|^4dAMIPTQCnN6mIDsqEgHV2XA==|^5dAMIPTQCnN6mIDsqEgHV2XA==|^Hd5vhcqhbAosYwAkCZ1/cujACUEVpMGuJAl"
      "jiIu4BH3uk=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|="
      "com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i1e|^=l0|^>l0|^?i83b|^@i7cc|^Ai83b|^J"
      "[i9|i7|i6|i5|i3|]^Ci4|" },
    { "com.apple.driver.AppleAuthCP", 198, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleAuthCP|^FsKEXT|^3s1.0.0|^Gs1.0.0|^Ds/System/Library/Extensio"
      "ns/AppleAuthCP.kext|^Es/System/Library/Extensions/AppleAuthCP.kext/Contents/MacOS/AppleAuthCP|^4dKE+3hkJDOKK"
      "sgaVLYhQa3g==|^5dKE+3hkJDOKKsgaVLYhQa3g==|^Hd1tZdMWF1mohAvJCJukRdsZOqzC1W8NGA8mui5IJczKw=|^6sPrimary|^7t^I{="
      "com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleSMC|s1|=com.apple.iokit.IOAccessoryManager|s"
      "1.0.0|=com.apple.iokit.IOPortFamily|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.li"
      "bkern|s13.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s13.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t"
      "^;t^<ic6|^=l0|^>l0|^?i4360|^@i1888c|^Ai4360|^J[i9|i8|i7|i6|i5|i3|i43|i3d|i40|i1c|]^B[MIDBusTransportPrivate|"
      "IOService|0|MAppleAuthCPAID|AppleAuthCP|0|MAppleAuthCPMGAID|AppleAuthCPAID|0|MAppleAuthCPRelay|AppleAuthCP|0"
      "|MAppleAuthCP|IOService|1|MAppleAuthCPI2C|AppleAuthCP|0|MAppleAuthCPUserClient|IOUserClient|0|MRoswellAuthI2"
      "CRelayInterface|AppleAuthCPRelayInterface|0|MAppleAuthCPDock|AppleAuthCP|2|MMogulAuthI2CRelayInterface|Apple"
      "AuthCPRelayInterface|0|MAppleAuthCPRelayInterface|IOService|0|MMogulAuthSMCRelayInterface|AppleAuthCPRelayIn"
      "terface|0|MAppleAuthCPHSAID|AppleAuthCP|0|]^Ci1|" },
    { "com.apple.driver.AppleAvalancheErrorHandler", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleAvalancheErrorHandler|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library"
      "/Extensions/AppleAvalancheErrorHandler.kext|^Es/System/Library/Extensions/AppleAvalancheErrorHandler.kext/Co"
      "ntents/MacOS/AppleAvalancheErrorHandler|^4dKl0PR4Q7NjuDmeH+p758XQ==|^5dKl0PR4Q7NjuDmeH+p758XQ==|^Hd8cEam8mGf"
      "kHuLfCpIwsHYSWNW9kSrXY/bOwvJGs3uvk=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.io"
      "kit.IOReportFamily|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.a"
      "pple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^"
      "?i1343|^@ieec|^Ai1343|^Ci0|" },
    { "com.apple.driver.AppleBCMWLANBusInterfacePCIe", 100, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleBCMWLANBusInterfacePCIe|^FsKEXT|^3s1|^Ds/System/Library/Exte"
      "nsions/AppleBCMWLANBusInterfacePCIe.kext|^Es/System/Library/Extensions/AppleBCMWLANBusInterfacePCIe.kext/Con"
      "tents/MacOS/AppleBCMWLANBusInterfacePCIe|^4dwtJ1g+ygPVKKgqRxUpyTuA==|^5dwtJ1g+ygPVKKgqRxUpyTuA==|^HdUi4kDOb/"
      "baWNakFFAxkoFLp8MfcpwyZDCj+Bep9m7g0=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.d"
      "river.AppleBCMWLANCore|s1.0.0|=com.apple.driver.AppleBluetoothDebugService|s1.0.0|=com.apple.driver.AppleEmb"
      "eddedPCIE|s1.0.0|=com.apple.driver.AppleOLYHAL|s1.0|=com.apple.driver.AppleOnboardSerial|s1.0|=com.apple.dri"
      "ver.IOImageLoader|s1.0|=com.apple.driver.corecapture|s1.0.0|=com.apple.iokit.CoreAnalyticsFamily|s1.0|=com.a"
      "pple.iokit.IO80211Family|s1.5.0|=com.apple.iokit.IONetworkingFamily|s1.5.0|=com.apple.iokit.IOPCIFamily|s1.0"
      ".0|=com.apple.iokit.IOSkywalkFamily|s1.0|=com.apple.kpi.bsd|s8.0.0|=com.apple.kpi.iokit|s8.0.0|=com.apple.kp"
      "i.libkern|s8.0.0|=com.apple.kpi.mach|s8.0.0|=com.apple.kpi.private|s8.0.0|=com.apple.kpi.unsupported|s8.0.0|"
      "}^8f^9f^:t^;t^<i64|^=l0|^>l0|^?i17943|^@i60ecc|^Ai17943|^J[i9|i8|i7|i6|i5|i3|i34|i45|i32|i61|i13|i54|i60|i3c"
      "|i5f|i53|i63|i62|i1c|]^B[MAppleBCMWLANChipManagerPCIe4388|AppleBCMWLANChipManagerPCIe|0|MAppleBCMWLANDynamic"
      "RingOperationContext|OSObject|0|MAppleBCMWLANChipManagerPCIe4378|AppleBCMWLANChipManagerPCIe|0|MAppleBCMWLAN"
      "PCIeSkywalkTxSubmissionQueue|AppleBCMWLANSkywalkTxSubmissionQueue|0|MAppleBCMWLANChipManagerPCIe4357|AppleBC"
      "MWLANChipManagerPCIe|0|MAppleBCMWLANPCIeSkywalkTxCompletionQueue|AppleBCMWLANSkywalkTxCompletionQueue|0|MApp"
      "leBCMWLANPCIeSkywalkRxSubmissionQueue|AppleBCMWLANSkywalkRxSubmissionQueue|0|MAppleBCMWLANPCIeSkywalkRxCompl"
      "etionQueue|AppleBCMWLANSkywalkRxCompletionQueue|0|MAppleBCMWLANPCIeSkywalkPacketPool|AppleBCMWLANSkywalkPack"
      "etPool|0|MAppleBCMWLANPCIeSkywalkMemorySegment|IOSkywalkMemorySegment|0|MAppleBCMWLANPCIeSkywalkPacket|IO802"
      "11NetworkPacket|0|MAppleBCMWLANPCIeSkywalk|AppleBCMWLANBusSkywalk|0|MAppleBCMWLANChipManagerPCIe4355|AppleBC"
      "MWLANChipManagerPCIe|0|MAppleBCMWLANChipManagerPCIe|AppleBCMWLANChipManager|0|MAppleBCMWLANRxItemRing|AppleB"
      "CMWLANItemRing|0|MAppleBCMWLANChipManagerPCIe4377|AppleBCMWLANChipManagerPCIe|0|MAppleBCMWLANTxItemRing|Appl"
      "eBCMWLANItemRing|0|MAppleBCMWLANChipMemory|OSObject|0|MAppleBCMWLANChipManagerPCIe4364|AppleBCMWLANChipManag"
      "erPCIe|0|MAppleBCMWLANPCIeFlowQueue|IO80211FlowQueue|0|MAppleBCMWLANCallbackEventSource|IO80211WorkSource|0|"
      "MAppleBCMWLANChipManagerPCIe4387|AppleBCMWLANChipManagerPCIe|0|MAppleBCMWLANChipBackplane|OSObject|0|MAppleB"
      "CMWLANBusInterfacePCIe|AppleBCMWLANBusInterface|0|MAppleBCMWLANChipConfigSpace|OSObject|0|MAppleBCMWLANChipM"
      "anagerPCIe4350|AppleBCMWLANChipManagerPCIe|0|MAppleBCMWLANPCIeDoorbell|OSObject|0|MAppleBCMWLANDMASlab|OSObj"
      "ect|0|MAppleBCMWLANPCIeSubmissionRing|AppleBCMWLANTxItemRing|0|MAppleBCMWLANPCIeMMIOHistory|OSObject|0|MAppl"
      "eBCMWLANChipManagerPCIe0x4377b|AppleBCMWLANChipManagerPCIe|0|MAppleBCMWLANHashtable|OSCollection|0|MAppleBCM"
      "WLANPCIeIO|IOCommand|0|MAppleBCMWLANPCIeTransmitFlowRing|AppleBCMWLANPCIeSubmissionRing|0|MAppleBCMWLANPCIeC"
      "ompletionRing|AppleBCMWLANRxItemRing|0|MAppleBCMWLANChipManagerPCIe43452|AppleBCMWLANChipManagerPCIe|0|MAppl"
      "eBCMWLANPCIeLinkChangeEventSource|IO80211WorkSource|0|MAppleBCMWLANPCIeSkywalkMulticastQueue|AppleBCMWLANSky"
      "walkMulticastQueue|0|MAppleBCMWLANPCIeSkywalkFlowQueue|OSObject|0|]^Ci0|" },
    { "com.apple.driver.AppleBCMWLANCore", 98, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleBCMWLANCore|^FsKEXT|^3s1.0.0|^Gs1.0|^Ds/System/Library/Exten"
      "sions/AppleBCMWLANCore.kext|^Es/System/Library/Extensions/AppleBCMWLANCore.kext/Contents/MacOS/AppleBCMWLANC"
      "ore|^4dMIEXsUl6MtyjX/gdlUftFA==|^5dMIEXsUl6MtyjX/gdlUftFA==|^HdS8Ss7iXTzUZxQSzDD4/52QeKwZXveRsleegX+kFuwjA=|"
      "^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleMobileFileIntegrity|s1.0.1"
      "|=com.apple.driver.AppleOLYHAL|s1.0|=com.apple.driver.AppleOnboardSerial|s1.0|=com.apple.driver.IOImageLoade"
      "r|s1.0|=com.apple.driver.corecapture|s1.0.0|=com.apple.driver.mDNSOffloadUserClient|s1.0.0d7|=com.apple.ioki"
      "t.CoreAnalyticsFamily|s1.0|=com.apple.iokit.IO80211Family|s1.5.0|=com.apple.iokit.IONetworkingFamily|s1.5.0|"
      "=com.apple.iokit.IOPCIFamily|s2.7.3|=com.apple.iokit.IOSerialFamily|s11.0|=com.apple.iokit.IOSkywalkFamily|s"
      "1.0|=com.apple.iokit.IOTimeSyncFamily|s500.10|=com.apple.kec.corecrypto|s1.0|=com.apple.kpi.bsd|s8.0.0|=com."
      "apple.kpi.iokit|s8.0.0|=com.apple.kpi.libkern|s8.0.0|=com.apple.kpi.mach|s8.0.0|=com.apple.kpi.private|s8.0."
      "0|=com.apple.kpi.unsupported|s8.0.0|}^8f^9f^:t^;t^<i62|^=l0|^>l0|^?i77988|^@i204a70|^Ai77988|^J[i9|i8|i7|i6|"
      "i5|i3|ia|i4f|i34|i3b|i45|i32|i61|i13|i33|i54|i60|i3c|i5f|i14|i1c|]^B[MAppleBCMWLANGASAdapter|OSObject|0|MApp"
      "leBCMWLANLQM|OSObject|0|MAppleBCMWLANNetAdapter|OSObject|0|MAppleBCMWLANInfraProtocol|IO80211InfraProtocol|0"
      "|MAppleBCMWLANApFeatureConfig|IO80211ApFeatureConfig|0|MAppleBCMWLANRoamAdapter|OSObject|0|MAppleBCMWLANBssM"
      "anager|IO80211BssManager|0|MAppleBCMWLANWorkOrder|IOCommand|0|MAppleBCMWLANObjectQueue|OSObject|0|MAppleBCMW"
      "LANSkywalkTxSubmissionQueue|IOSkywalkTxSubmissionQueue|0|MAppleBCMWLANSkywalkTxCompletionQueue|IOSkywalkTxCo"
      "mpletionQueue|0|MAppleBCMWLANSkywalkRxSubmissionQueue|IOSkywalkRxSubmissionQueue|0|MAppleBCMWLANSkywalkRxCom"
      "pletionQueue|IOSkywalkRxCompletionQueue|0|MAppleBCMWLANSkywalkMulticastQueue|IO80211WorkSource|0|MAppleBCMWL"
      "ANSkywalkInterface|AppleBCMWLANInfraProtocol|0|MAppleBCMWLANBusSkywalk|OSObject|0|MAppleBCMWLANKeepAliveOffl"
      "oad|OSObject|0|MAppleBCMWLANSkywalkPacketPool|IOSkywalkPacketBufferPool|0|MAppleBCMWLANJoinAdapter|OSObject|"
      "0|MAppleBCMWLANWnmAdapter|OSObject|0|MAppleBCMWLANIOReportingPerSlice|AppleBCMWLANIOReporting|0|MAppleBCMWLA"
      "NItemRing|AppleBCMWLANByteRing|0|MAppleBCMWLANNANDataInterface|IO80211NANDataProtocol|0|MAppleBCMWLANStopwat"
      "ch|OSObject|0|MAppleBCMWLANTimeSyncClockInfo|IOService|0|MAppleBCMWLANTimeSyncEngine|IOService|0|MAppleBCMWL"
      "ANLeakyApParser|OSObject|0|MAppleBCMWLANCommandWithXTLV|OSObject|0|MAppleBCMWLANPowerManager|OSObject|0|MApp"
      "leBCMWLANCommand|IOCommand|0|MAppleBCMWLANTimeKeeper|OSObject|0|MAppleBCMWLANBusInterface|IOService|0|MApple"
      "BCMWLAN11axAdapter|OSObject|0|MAppleBCMWLANIOReportingCore|AppleBCMWLANIOReporting|0|MAppleBCMWLANChanSpec|O"
      "SObject|0|MAppleBCMWLANCore|IO80211Controller|0|MAppleBCMWLANCoreFirmwareLoader|IOService|0|MAppleBCMWLANLog"
      "ger|OSObject|0|MAppleBCMWLANTxBuffer|IOCommand|0|MAppleBCMWLANUserClient|IOUserClient|0|MAppleBCMWLAN11beAda"
      "pter|OSObject|0|MAppleBCMWLANBSSBeacon|IO80211BSSBeacon|0|MAppleBCMWLANGCRAdapter|OSObject|0|MAppleBCMWLANBG"
      "ScanAdapter|OSObject|0|MAppleBCMWLANRxByteRing|AppleBCMWLANByteRing|0|MAppleBCMWLANScanAdapter|OSObject|0|MA"
      "ppleBCMWLANProvisioningManager|OSObject|0|MAppleBCMWLANCommandMonitor|OSObject|0|MAppleBCMWLANConfigManager|"
      "OSObject|0|MAppleBCMWLANTxPowerManager|OSObject|0|MAppleBCMWLANHistogram|OSObject|0|MAppleBCMWLANPowerStateA"
      "dapter|OSObject|0|MAppleBCMWLANCommandQueue|OSObject|0|MAppleBCMWLANIOReporting|OSObject|0|MAppleBCMWLANCore"
      "Dbg|IO80211CoreDbg|0|MAppleBCMWLANChipManager|OSObject|0|MAppleBCMWLANSensingAdapter|OSObject|0|MAppleBCMWLA"
      "NIO80211APSTAInterface|IO80211SapProtocol|0|MAppleBCMWLANBonjourOffload|OSObject|0|MAppleBCMWLANTaskmaster|O"
      "SObject|0|MAppleBCMWLANProximityInterface|IO80211AWDLProtocol|0|MAppleBCMWLANLowLatencyInterface|AppleBCMWLA"
      "NSkywalkInterface|0|MAppleBCMWLANByteRing|IO80211WorkSource|0|MAppleBCMWLANChipImage|IOImageDescriptor|0|MAp"
      "pleBCMWLANTxCommandBuffer|AppleBCMWLANTxBuffer|0|MAppleBCMWLANTimeTrace|OSObject|0|MAppleBCMWLANCommander|IO"
      "80211WorkSource|0|MAppleBCMWLANNANInterface|IO80211NANProtocol|0|MAppleBCMWLANNearbyDeviceDiscoveryAdapter|O"
      "SObject|0|]^Ci1|" },
    { "com.apple.driver.AppleBSDKextStarter", 197, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleBSDKextStarter|^FsKEXT|^3s3|^Gs1.0|^Ds/System/Library/Extens"
      "ions/AppleBSDKextStarter.kext|^Es/System/Library/Extensions/AppleBSDKextStarter.kext/Contents/MacOS/AppleBSD"
      "KextStarter|^4dtwlRzBKzOauz4MbHHf5GFw==|^5dtwlRzBKzOauz4MbHHf5GFw==|^Hdteu76CO+Mhtb0RGLKzTm8kRdyDDAwI8r6rmGV"
      "U3eh4I=|^6sPrimary|^7t^I{=com.apple.kpi.iokit|s14.0.0|=com.apple.kpi.libkern|s14.0.0|}^8f^9f^:t^;t^<ic5|^=l0"
      "|^>l0|^?i68a|^@i5cc|^Ai68a|^J[i6|i5|]^B[MAppleBSDKextStarter|IOService|2|]^Ci0|" },
    { "com.apple.driver.AppleBTM", 211, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleBTM|^FsKEXT|^3s1.0.1|^Gs1.0.0|^Ds/System/Library/Extensions/"
      "AppleBTM.kext|^Es/System/Library/Extensions/AppleBTM.kext/Contents/MacOS/AppleBTM|^4dgfUq2CxKOqmqg6lxDMbKDg="
      "=|^5dgfUq2CxKOqmqg6lxDMbKDg==|^HdzzHKFEkFRgWgd34npLDfJw9zN6wkRm+v69WA2xb5qE8=|^6sPrimary|^7t^I{=com.apple.dr"
      "iver.AppleARMPlatform|s1.0.0|=com.apple.driver.ApplePMGR|s1.0|=com.apple.driver.AppleSMC|s1.0.0|=com.apple.d"
      "river.IOHIDPowerSource|s1.0.0|=com.apple.iokit.IOHIDFamily|s1.5|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit"
      "|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<id"
      "3|^=l0|^>l0|^?i54d4|^@i17704|^Ai54d4|^J[i9|i7|i6|i5|i3|i26|ibe|i40|i75|i1c|]^B[MAppleBTMDataClientSMC|AppleB"
      "TMDataClient|0|MAppleStonehengeBPIC|AppleBTMBPICAgent|0|MAppleStoweBTM|AppleSeraBTM|1|MAppleMaverickBTM|Appl"
      "eSeraBTM|0|MAppleBTM|IOHIDDevice|1|MAppleCplBTM|AppleSeraBTM|0|MApplePassThroughEstBTM|AppleSeraBTM|0|MApple"
      "BTMBPICAgent|OSObject|0|MAppleATVAintreeBTM|AppleSeraBTM|0|MAppleAvusBTM|AppleBTMPMUAgent|0|MApplePassThroug"
      "hBakuBTM|AppleSeraBTM|0|MAppleAintreeBTM|AppleCotaBTM|0|MAppleEstBTM|AppleCotaBTM|0|MAppleBTMBatteryDataAgen"
      "t|OSObject|0|MAppleBTMFunction|AppleARMFunction|3|MAppleBTMAONPMUAgent|AppleBTMPMUAgent|0|MAppleBakuBTM|Appl"
      "eCotaBTM|0|MAppleBakuBTM2|AppleBakuBTM|0|MAppleBPIC|IOHIDDevice|0|MAppleSeraBTMiPad|AppleSeraBTM|0|MAppleSto"
      "weBTMiPad|AppleSeraBTMiPad|0|MAppleCotaBTM|AppleBTMPMUAgent|0|MAppleFermiumBTM|AppleBTMPMUAgent|0|MAppleBTMP"
      "MUAgent|OSObject|1|MAppleBTMDataClient|OSObject|0|MAppleSeraBTM|AppleBTMPMUAgent|1|MAppleBTMDataClientPPM|Ap"
      "pleBTMDataClient|0|]^Ci0|" },
    { "com.apple.driver.AppleBiometricSensor", 39, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleBiometricSensor|^FsKEXT|^3s2|^Gs1.0.0|^Ds/System/Library/Ext"
      "ensions/AppleBiometricSensor.kext|^Es/System/Library/Extensions/AppleBiometricSensor.kext/Contents/MacOS/App"
      "leBiometricSensor|^4dQEFyKSCYNZqYeJbU/jbNPw==|^5dQEFyKSCYNZqYeJbU/jbNPw==|^Hdh7xwQF8LL4w6+G56DjSPHdnsavYLTHe"
      "6pHIEy8LH9cc=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.iokit.CoreAnalyticsFamil"
      "y|s1.0|=com.apple.iokit.IOHIDFamily|s1.4|=com.apple.iokit.IOReportFamily|s1.0|=com.apple.kpi.bsd|s8.0|=com.a"
      "pple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.ap"
      "ple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i27|^=l0|^>l0|^?ib84c|^@i1f124|^Aib84c|^J[i9|i8|i7|i6|i5|i3|i1a|i26|"
      "i13|i1c|]^B[MAppleMesaResources|IOService|1|MAppleSPIBiometricSensor|AppleBiometricSensor|0|MAppleMesaShim|A"
      "ppleEmbeddedHIDEventService|0|MAppleMesa|AppleSPIBiometricSensor|0|MAppleMesaCommand|IOCommand|0|MAppleMesaU"
      "serClientBase|IOUserClient|0|MAppleMesaARMFunction|AppleARMFunction|0|MAppleBiometricSensorEventSource|IOEve"
      "ntSource|0|MAppleBiometricSensorEmulatorBaseClass|IOService|0|MAppleSandDollar|AppleMesa|0|MAppleBiometricSe"
      "nsor|IOService|0|]^Ci1|" },
    { "com.apple.driver.AppleBiometricServices", 240, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleBiometricServices|^FsKEXT|^3s1|^Ds/System/Library/Extensions"
      "/AppleBiometricServices.kext|^Es/System/Library/Extensions/AppleBiometricServices.kext/Contents/MacOS/AppleB"
      "iometricServices|^4dxb2xIfJwOQKyKW8NTx3I5g==|^5dxb2xIfJwOQKyKW8NTx3I5g==|^HdxI9HkQJN3z2xc0HEyc7dSNY/FJ0VNrKG"
      "mO5ptRUrscg=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleMesaSEPDriver"
      "|s1.0.0|=com.apple.iokit.IOBiometricFamily|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.app"
      "le.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<if0|^=l0|^>l0|^?"
      "icfd|^@ife0|^Aicfd|^J[i9|i7|i6|i5|i3|iee|ief|i1c|]^B[MAppleBiometricServices|IOService|1|MAppleBiometricServ"
      "icesUserClient|IOUserClient|0|]^Ci0|" },
    { "com.apple.driver.AppleBluetoothDebug", 218, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleBluetoothDebug|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Exte"
      "nsions/AppleBluetoothDebug.kext|^Es/System/Library/Extensions/AppleBluetoothDebug.kext/Contents/MacOS/AppleB"
      "luetoothDebug|^4dk/XmqwomP2eMYlnL5XHb8A==|^5dk/XmqwomP2eMYlnL5XHb8A==|^HdFoq3i+HMbyLj0mHkJWJaFtmSRez21d8yiDR"
      "svs8t1Io=|^6sPrimary|^7t^I{=com.apple.driver.AppleBluetoothDebugService|s1.0.0|=com.apple.driver.corecapture"
      "|s1.0.0|=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.m"
      "ach|s9.0.0|=com.apple.kpi.private|s10.0.0d1|}^8f^9f^:t^;t^<ida|^=l0|^>l0|^?i1fd0|^@iabb4|^Ai1fd0|^J[i8|i7|i6"
      "|i5|i3|i54|i63|]^B[MBTDebugUserClient|IOUserClient|0|MBTDebugAdapter|OSObject|0|MBTDebugReporter|OSObject|1|"
      "MBTDebug|IOService|1|]^Ci0|" },
    { "com.apple.driver.AppleBluetoothDebugService", 99, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleBluetoothDebugService|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Libra"
      "ry/Extensions/AppleBluetoothDebugService.kext|^Es/System/Library/Extensions/AppleBluetoothDebugService.kext/"
      "Contents/MacOS/AppleBluetoothDebugService|^4dQJk6wyDCO0uo4g3pcjrdIQ==|^5dQJk6wyDCO0uo4g3pcjrdIQ==|^HdjFXkyTd"
      "GU36psWCWX3QwRsz55aBIz2UW1Z1vMoyBOUg=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0"
      "|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|}^8f^9f^:t^;t^<i63|^=l0|^>l0|^?i60d|^@i304|^Ai60d|"
      "^J[i7|i6|i5|i3|]^B[MBTDebugService|IOService|2|]^Ci3|" },
    { "com.apple.driver.AppleBluetoothModule", 101, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleBluetoothModule|^FsKEXT|^3s1|^Ds/System/Library/Extensions/A"
      "ppleBluetoothModule.kext|^Es/System/Library/Extensions/AppleBluetoothModule.kext/Contents/MacOS/AppleBluetoo"
      "thModule|^4dmLqsG31cPpyX644l3HC0lA==|^5dmLqsG31cPpyX644l3HC0lA==|^HdpXKPcKvopoiP36EeyzA+IWBIhfSFACN+R+fJ8Snv"
      "Bd8=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleMultiFunctionManager|"
      "s1.0.0|=com.apple.driver.corecapture|s1.0.0|=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple"
      ".kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|=com.apple.kpi.private|s10.0.0d1|=com.apple.kpi.unsupported|s"
      "9.0.0|}^8f^9f^:t^;t^<i65|^=l0|^>l0|^?i2c25|^@i7a14|^Ai2c25|^J[i9|i8|i7|i6|i5|i3|i54|i55|i1c|]^B[MAppleBlueto"
      "othModule|IOService|1|MAppleBluetoothModuleUserClient|IOUserClient|0|]^Ci0|" },
    { "com.apple.driver.AppleBluetoothMultitouch", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleBluetoothMultitouch|^FsKEXT|^3s106|^Ds/System/Library/Extens"
      "ions/AppleBluetoothMultitouch.kext|^Es/System/Library/Extensions/AppleBluetoothMultitouch.kext/Contents/MacO"
      "S/AppleBluetoothMultitouch|^4d1awctsKWOByK9vLbinSOUQ==|^5d1awctsKWOByK9vLbinSOUQ==|^Hd8Hpjcg+VofD67WGU1Z9ylb"
      "Cae+JtZ7LsfPjcukf9pJA=|^6sPrimary|^7t^I{=com.apple.driver.AppleMultitouchDriver|s194.5|=com.apple.driver.IOB"
      "luetoothHIDDriver|s2.1f11|=com.apple.iokit.IOBluetoothFamily|s2.1f11|=com.apple.iokit.IOHIDFamily|s1.5|=com."
      "apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|"
      "^?i2536|^@i774c|^Ai2536|^Ci0|" },
    { "com.apple.driver.AppleBluetoothRemote", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleBluetoothRemote|^FsKEXT|^3s7000.2|^Ds/System/Library/Extensi"
      "ons/AppleBluetoothRemote.kext|^Es/System/Library/Extensions/AppleBluetoothRemote.kext/Contents/MacOS/AppleBl"
      "uetoothRemote|^4d3txoVMIHMSauQIz5uOzSCA==|^5d3txoVMIHMSauQIz5uOzSCA==|^HdD10pFh7/upNkMU3SpqHnx2ULWl+4iIzJ8Rl"
      "YcsPrKLY=|^6sPrimary|^7t^I{=com.apple.driver.AppleMultitouchDriver|s206.13|=com.apple.iokit.IOHIDFamily|s1.7"
      "|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|}^8f^9f^:t^;f^<i0|^=l0"
      "|^>l0|^?i2110|^@i945c|^Ai2110|^Ci0|" },
    { "com.apple.driver.AppleCSEmbeddedAudio", 169, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleCSEmbeddedAudio|^FsKEXT|^3s940.17|^Gs1.1|^Ds/System/Library/"
      "Extensions/AppleCSEmbeddedAudio.kext|^Es/System/Library/Extensions/AppleCSEmbeddedAudio.kext/Contents/MacOS/"
      "AppleCSEmbeddedAudio|^4dttWZRa7sOV2T1z5UZ4an7Q==|^5dttWZRa7sOV2T1z5UZ4an7Q==|^Hd4u4P2pZjaYQS/jOnvLcNlDow8jKu"
      "WAcquKHJnQ+tPdM=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0|=com.apple.driver.AppleEmbeddedAud"
      "io|s1.1|=com.apple.driver.AppleIISController|s1.0.0|=com.apple.iokit.AppleARMIISAudio|s1.0|=com.apple.iokit."
      "IOAudio2Family|s1.0|=com.apple.iokit.IOHIDFamily|s1.5|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com"
      ".apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|}^8f^9f^:t^;t^<ia9|^=l0|^>l0|^?ie80|^@i9fe8|^Aie80|^J[i7|i6"
      "|i5|i3|i26|i20|ia7|i1f|ia8|i1c|]^B[MAppleEmbeddedAudioButtons|IOHIDDevice|1|MAppleEmbeddedButtonController|A"
      "ppleEmbeddedAudioButtons|1|MAppleMikeyReceiver|AppleEmbeddedButtonController|1|MAppleCSCodecMikey|AppleMikey"
      "Receiver|1|MAppleCSDS911CodecMikey|AppleCSCodecMikey|1|MAppleCSHTDCodecMikey|AppleCSDS911CodecMikey|1|MApple"
      "EmbeddedAudioHeadsetSwitch|IOService|0|]^Ci1|" },
    { "com.apple.driver.AppleCallbackPowerSource", 189, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleCallbackPowerSource|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library"
      "/Extensions/AppleCallbackPowerSource.kext|^Es/System/Library/Extensions/AppleCallbackPowerSource.kext/Conten"
      "ts/MacOS/AppleCallbackPowerSource|^4dnQs801doM6KJ1EsgSI7HAA==|^5dnQs801doM6KJ1EsgSI7HAA==|^HdaBbonD2veOewtwL"
      "gOzRo/RxdCuXvNvzat7neDW6++lI=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s22.0.0|=com.apple.kpi.iokit|s22.0.0|=com."
      "apple.kpi.libkern|s22.0.0|=com.apple.kpi.mach|s22.0.0|=com.apple.kpi.private|s22.0.0|}^8f^9f^:t^;t^<ibd|^=l0"
      "|^>l0|^?i16d3|^@i4a44|^Ai16d3|^J[i8|i7|i6|i5|i3|]^B[MAppleCallbackPowerSourceProvider|IOService|1|MAppleCall"
      "backPowerSource|IOPMPowerSource|0|]^Ci1|" },
    { "com.apple.driver.AppleConvergedIPCOLYBTControl", 220, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleConvergedIPCOLYBTControl|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Li"
      "brary/Extensions/AppleConvergedIPCOLYBTControl.kext|^Es/System/Library/Extensions/AppleConvergedIPCOLYBTCont"
      "rol.kext/Contents/MacOS/AppleConvergedIPCOLYBTControl|^4d2gFr4O6pO3+8+GQzulfXYg==|^5d2gFr4O6pO3+8+GQzulfXYg="
      "=|^Hdhs5m5gL/ctgwIuSsjgLOIWIlqnWEmxrh76BDC4t3/6I=|^6sPrimary|^7t^I{=com.apple.driver.AppleBluetoothDebugServ"
      "ice|s1.0.0|=com.apple.driver.AppleConvergedPCI|s1.0.0|=com.apple.iokit.IOSkywalkFamily|s1.0|=com.apple.kpi.b"
      "sd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|=com.apple.kp"
      "i.private|s10.0.0d1|}^8f^9f^:t^;t^<idc|^=l0|^>l0|^?i8a60|^@i447d0|^Ai8a60|^J[i8|i7|i6|i5|i3|i34|idb|i63|]^B["
      "MAppleConvergedIPCBTAdapter|OSObject|0|MAppleConvergedIPCOLYBTControlReporter|AppleConvergedIPCControlReport"
      "er|0|MAppleConvergedIPCRTIDevice|AppleConvergedIPCDevice|1|MAppleConvergedIPCDevice|IOService|1|MAppleConver"
      "gedIPCBTIInterface|AppleConvergedIPCInterface|0|MAppleConvergedIPCOLYBTControl|AppleConvergedIPCControl|1|MA"
      "ppleConvergedIPCSkywalkPacketPool|IOSkywalkPacketBufferPool|5|MAppleConvergedIPCSkywalkInterface|IOSkywalkIn"
      "terface|5|MAppleConvergedIPCBTIDevice|AppleConvergedIPCDevice|0|MAppleConvergedIPCOLYBTCoreDumpProvider|BTDe"
      "bugService|1|MAppleConvergedIPCRTIInterface|AppleConvergedIPCInterface|6|MAppleConvergedIPCOLYBTLogProvider|"
      "BTDebugService|1|]^Ci0|" },
    { "com.apple.driver.AppleConvergedPCI", 219, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleConvergedPCI|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Extens"
      "ions/AppleConvergedPCI.kext|^Es/System/Library/Extensions/AppleConvergedPCI.kext/Contents/MacOS/AppleConverg"
      "edPCI|^4dW8gzsH8HPCi6MIJkDwVLmw==|^5dW8gzsH8HPCi6MIJkDwVLmw==|^HdUxYWect0mvBTBlIyWqcHKzbTUX9om2opw6jsTi9bJYo"
      "=|^6sPrimary|^7t^I{=com.apple.driver.corecapture|s1.0.0|=com.apple.iokit.IOPCIFamily|s2.7.3|=com.apple.kpi.b"
      "sd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|=com.apple.kp"
      "i.private|s10.0.0d1|}^8f^9f^:t^;t^<idb|^=l0|^>l0|^?i7c8f|^@i3c2ac|^Ai7c8f|^J[i8|i7|i6|i5|i3|i45|i54|]^B[MApp"
      "leConvergedPCI|IOService|1|MAppleConvergedIPCPool|IOCommandPool|3|MAppleConvergedIPCControlReporter|AppleCon"
      "vergedIPCReporter|0|MAppleConvergedIPCRequestPool|AppleConvergedIPCPool|1|MAppleConvergedIPCRequest|IOComman"
      "d|30|MAppleConvergedIPCInterface|IOService|1|MAppleConvergedIPCMemoryCommandPool|AppleConvergedIPCPool|3|MAp"
      "pleConvergedIPCMemoryCommand|IOCommand|c|MAppleConvergedIPCLogger|IOService|0|MAppleConvergedIPCControl|IOSe"
      "rvice|1|MAppleConvergedIPCControlUserClient|IOUserClient|0|MAppleConvergedIPCReporter|OSObject|0|MAppleConve"
      "rgedIPCMemoryPolicyInfo|OSObject|1|MAppleConvergedIPCMemoryPolicy|OSObject|9|MAppleConvergedIPCUserClient|IO"
      "UserClient|0|MAppleConvergedIPCIOCommandPool|AppleConvergedIPCPool|1|MAppleConvergedIPCIOCommand|IOCommand|3"
      "0|]^Ci1|" },
    { "com.apple.driver.AppleCredentialManager", 44, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleCredentialManager|^FsKEXT|^3s1.0|^Gs1.0.0|^Ds/System/Library"
      "/Extensions/AppleCredentialManager.kext|^Es/System/Library/Extensions/AppleCredentialManager.kext/Contents/M"
      "acOS/AppleCredentialManager|^4dAuRC9rcAOzWrQnjqEskGlw==|^5dAuRC9rcAOzWrQnjqEskGlw==|^HdzslMBxyx1/pHc3LOiUet6"
      "DVSx3kqjKRtYYhdW9JXrmI=|^6sPrimary|^7t^I{=com.apple.driver.AppleSEPManager|s1.0.0|=com.apple.driver.IOSlaveP"
      "rocessor|s1.0.0|=com.apple.iokit.CoreAnalyticsFamily|s1.0|=com.apple.kec.corecrypto|s1.0|=com.apple.kpi.bsd|"
      "s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s"
      "8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i2c|^=l0|^>l0|^?i1ab28|^@i73bf4|^Ai1ab28|^J[i9|i8|i7|i6|i"
      "5|i3|ia|i13|i28|i2b|]^B[MACMBridgeKernelService|ACMKernelService|0|MACMRestrictedModeKernelService|ACMKernel"
      "Service|1|MACMFirstResponderKernelService|ACMKernelService|1|MACMPersistentStoreKernelService|ACMKernelServi"
      "ce|1|MACMKeybagKernelService|ACMKernelService|0|MACMAccessoryCacheKernelService|ACMKernelService|1|MACMLockd"
      "ownModeKernelService|ACMKernelService|1|MACMKernelService|OSObject|6|MAppleCredentialManagerUserClient|IOUse"
      "rClient|5|MAppleCredentialManager|IOService|1|MACMRestrictedModeAnalyticsKernelService|ACMKernelService|1|]^"
      "Ci2|" },
    { "com.apple.driver.AppleDAPF", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleDAPF|^FsKEXT|^3s1|^Ds/System/Library/Extensions/AppleDAPF.ke"
      "xt|^Es/System/Library/Extensions/AppleDAPF.kext/Contents/MacOS/AppleDAPF|^4dZv3ZcuTEPs6FfCRno4x7Tw==|^5dZv3Z"
      "cuTEPs6FfCRno4x7Tw==|^Hdek/d/6X1QtfaKr5yMZEcpI+nLFTuO+W1z4aXU6K168s=|^6sPrimary|^7t^I{=com.apple.driver.Appl"
      "eARMPlatform|s1.0.0|=com.apple.kpi.bsd|s8.4.1|=com.apple.kpi.iokit|s8.4.1|=com.apple.kpi.libkern|s8.4.1|=com"
      ".apple.kpi.mach|s8.4.1|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i995|^@ida8|^Ai995|^Ci0"
      "|" },
    { "com.apple.driver.AppleDCP", 127, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleDCP|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Extensions/Appl"
      "eDCP.kext|^Es/System/Library/Extensions/AppleDCP.kext/Contents/MacOS/AppleDCP|^4dtyLpuhpIPvS/emKIrj+EUw==|^5"
      "dtyLpuhpIPvS/emKIrj+EUw==|^HdpCnznUW5TyD6Z5RmMlFwiluk8HD/XPMFjQveuizxXNA=|^6sPrimary|^7t^I{=com.apple.driver"
      ".AppleARMPlatform|s1.0.0|=com.apple.driver.AppleFirmwareKit|s1.0.0|=com.apple.driver.RTBuddy|s1.0|=com.apple"
      ".kpi.iokit|s14.0|=com.apple.kpi.libkern|s14.0|}^8f^9f^:t^;t^<i7f|^=l0|^>l0|^?i21fd|^@i796c|^Ai21fd|^J[i6|i5|"
      "i30|i7e|i1c|]^B[MPMGRDispCtrl|IOService|0|MDCPPowerCallback|OSObject|2|MDCPEndpointV2|AFKEPKextV2|1c|MAppleD"
      "CPExpert|IOService|2|]^Ci2|" },
    { "com.apple.driver.AppleDCPDPTXProxy", 179, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleDCPDPTXProxy|^FsKEXT|^3s1.0.0|^Gs1.0.0|^Ds/System/Library/Ex"
      "tensions/AppleDCPDPTXProxy.kext|^Es/System/Library/Extensions/AppleDCPDPTXProxy.kext/Contents/MacOS/AppleDCP"
      "DPTXProxy|^4duItsLIz5MXuUztnfWAmrsA==|^5duItsLIz5MXuUztnfWAmrsA==|^HdBNPUKjCNNxOmXMrsSVrY0njYlB10V+8COsCtkgm"
      "hb7M=|^6sPrimary|^7t^I{=com.apple.driver.AppleDCP|s1.0|=com.apple.driver.AppleFirmwareKit|s1.0.0|=com.apple."
      "driver.DCPAVFamilyProxy|s1.0.0|=com.apple.driver.DCPDPFamilyProxy|s1.0.0|=com.apple.iokit.IOAVFamily|s1.0|=c"
      "om.apple.iokit.IOAccessoryManager|s1.0|=com.apple.iokit.IODisplayPortFamily|s1.0|=com.apple.iokit.IOHDCPFami"
      "ly|s1.0|=com.apple.iokit.IOPortFamily|s1.0|=com.apple.kpi.iokit|s19.0|=com.apple.kpi.libkern|s19.0|=com.appl"
      "e.kpi.mach|s19.0|}^8f^9f^:t^;t^<ib3|^=l0|^>l0|^?i20f2|^@i8524|^Ai20f2|^J[i7|i6|i5|i43|i22|i6b|i3d|i23|ib2|i8"
      "2|i7e|i7f|]^B[MAppleDCPDPTXRemotePortUFP|IODPSwitchUFP|4|MAppleDCPDPTXRemotePortProxy|DCPAVProxy|4|MAppleDCP"
      "DPTXRemoteHDCPInterfaceProxy|DCPAVProxy|4|MAppleDCPLPDPTXPortProxy|DCPAVProxy|0|MAppleDCPDPTXRemoteHDCPAuthS"
      "essionProxy|DCPAVProxy|0|]^Ci0|" },
    { "com.apple.driver.AppleDPDisplayTCON", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleDPDisplayTCON|^FsKEXT|^3s1|^Ds/System/Library/Extensions/App"
      "leDPDisplayTCON.kext|^Es/System/Library/Extensions/AppleDPDisplayTCON.kext/Contents/MacOS/AppleDPDisplayTCON"
      "|^4dp4g5gISeNfag8dsDM8hZDA==|^5dp4g5gISeNfag8dsDM8hZDA==|^Hdq7XifQ8jWh1WakJpIvVYG0PhyFGvak3DpW16xxiEbQA=|^6s"
      "Primary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleFirmwareKit|s1.0.0|=com.apple"
      ".iokit.IOAVFamily|s1.0|=com.apple.kpi.bsd|s8.0.0b2|=com.apple.kpi.iokit|s8.0.0b2|=com.apple.kpi.libkern|s8.0"
      ".0b2|=com.apple.kpi.mach|s8.0.0b2|=com.apple.kpi.private|s8.0.0|=com.apple.kpi.unsupported|s8.0.0b2|}^8f^9f^"
      ":t^;f^<i0|^=l0|^>l0|^?i18a8|^@id95c|^Ai18a8|^Ci0|" },
    { "com.apple.driver.AppleDPRepeater", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleDPRepeater|^FsKEXT|^3s1|^Ds/System/Library/Extensions/AppleD"
      "PRepeater.kext|^Es/System/Library/Extensions/AppleDPRepeater.kext/Contents/MacOS/AppleDPRepeater|^4d+hUeOzZC"
      "OdCT8/Ltd0xK8Q==|^5d+hUeOzZCOdCT8/Ltd0xK8Q==|^HdkUYEOIfKudxGowcD+XWTD0PwHgoda+SfH1rtk47UWrU=|^6sPrimary|^7t^"
      "I{=com.apple.iokit.IOAVFamily|s1.0|=com.apple.iokit.IODisplayPortFamily|s1.0|=com.apple.iokit.IOHDCPFamily|s"
      "1.0|=com.apple.kpi.iokit|s8.0.0b2|=com.apple.kpi.libkern|s8.0.0b2|=com.apple.kpi.mach|s8.0.0b2|}^8f^9f^:t^;f"
      "^<i0|^=l0|^>l0|^?i3c00|^@i11230|^Ai3c00|^Ci0|" },
    { "com.apple.driver.AppleDPTX", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleDPTX|^FsKEXT|^3s1.0.0|^Gs1.0.0|^Ds/System/Library/Extensions"
      "/AppleDPTX.kext|^Es/System/Library/Extensions/AppleDPTX.kext/Contents/MacOS/AppleDPTX|^4dgAMyuOCYP3uNYeeAb8R"
      "yrg==|^5dgAMyuOCYP3uNYeeAb8Ryrg==|^Hdta4bmWkwkkWWCH96PJo5m80Z7ex9p7cHe5+zJgeSUq0=|^6sPrimary|^7t^I{=com.appl"
      "e.driver.AppleARMPlatform|s1.0.0|=com.apple.iokit.IOAVFamily|s1.0|=com.apple.iokit.IODisplayPortFamily|s1.0|"
      "=com.apple.iokit.IOHDCPFamily|s1.0|=com.apple.kpi.iokit|s19.0|=com.apple.kpi.libkern|s19.0|=com.apple.kpi.ma"
      "ch|s19.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?ibfa0|^@i392ec|^Aibfa0|^Ci0|" },
    { "com.apple.driver.AppleDiagnosticDataAccessReadOnly", 173, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleDiagnosticDataAccessReadOnly|^FsKEXT|^3s1.0.0|^Gs1.0.0|^Ds/S"
      "ystem/Library/Extensions/AppleDiagnosticDataAccessReadOnly.kext|^Es/System/Library/Extensions/AppleDiagnosti"
      "cDataAccessReadOnly.kext/Contents/MacOS/AppleDiagnosticDataAccessReadOnly|^4dkNpVmhXPMS6iKAcNltFjmg==|^5dkNp"
      "VmhXPMS6iKAcNltFjmg==|^HdU4DlUbeTKsSteYh6jsTrEQVxXLnE7SKHVGAtSWkhi20=|^6sPrimary|^7t^I{=com.apple.driver.App"
      "leARMPlatform|s1.0.0|=com.apple.driver.AppleNANDConfigAccess|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.i"
      "okit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t"
      "^<iad|^=l0|^>l0|^?i808|^@ie58|^Ai808|^J[i9|i7|i6|i5|i3|i9d|i1c|]^B[MAppleDiagnosticDataAccessReadOnly|IOServ"
      "ice|1|]^Ci0|" },
    { "com.apple.driver.AppleDialogPMU", 134, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleDialogPMU|^FsKEXT|^3s1.0.1|^Gs1.0.0|^Ds/System/Library/Exten"
      "sions/AppleDialogPMU.kext|^Es/System/Library/Extensions/AppleDialogPMU.kext/Contents/MacOS/AppleDialogPMU|^4"
      "dtst5KApBMN6fJ4wQg9iiDQ==|^5dtst5KApBMN6fJ4wQg9iiDQ==|^Hde8XRwL3NBQNw5JIsHsCFhguBbVT9MSz2mMAjzyyZkJM=|^6sPri"
      "mary|^7t^I{=com.apple.driver.AppleARMPMU|s1.0.0|=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver."
      "AppleEmbeddedTempSensor|s1.0.0|=com.apple.iokit.IOHIDFamily|s1.4|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.ioki"
      "t|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i"
      "86|^=l0|^>l0|^?ic16|^@i2d78|^Aic16|^J[i9|i7|i6|i5|i3|i26|i3f|i1c|i3e|]^B[MAppleDialogPMU|IOInterruptControll"
      "er|0|MAppleDialogPMUUserClient|IOUserClient|0|]^Ci1|" },
    { "com.apple.driver.AppleDiskImages2", 45, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleDiskImages2|^FsKEXT|^3s524.100.22|^Ds/System/Library/Extensi"
      "ons/AppleDiskImages2.kext|^Es/System/Library/Extensions/AppleDiskImages2.kext/Contents/MacOS/AppleDiskImages"
      "2|^4dRGw8w1TRMxKtuasXP4bksg==|^5dRGw8w1TRMxKtuasXP4bksg==|^HdSw1cVM7Q69NytIogCEA345XEAl0WYyy5eGUNICJVRWM=|^6"
      "sPrimary|^7t^I{=com.apple.iokit.IOStorageFamily|s2.1|=com.apple.kpi.bsd|s17.0|=com.apple.kpi.iokit|s17.0|=co"
      "m.apple.kpi.libkern|s17.0|=com.apple.kpi.mach|s17.0|=com.apple.kpi.private|s17.0|}^8f^9f^:t^;t^<i2d|^=l0|^>l"
      "0|^?i3df0|^@ie048|^Ai3df0|^J[i8|i7|i6|i5|i3|i16|]^B[MDIDeviceCreatorUserClient|IOUserClient|0|MAppleDiskImag"
      "esController|IOService|1|MAppleDiskImageDevice|IOBlockStorageDevice|0|MDIFracturedMemoryMap|OSObject|0|MDIDe"
      "viceRequestPool|OSObject|0|MDIDeviceIOUserClient|IOUserClient|0|]^Ci0|" },
    { "com.apple.driver.AppleDisplayCrossbar", 108, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleDisplayCrossbar|^FsKEXT|^3s1.0.0|^Gs1.0.0|^Ds/System/Library"
      "/Extensions/AppleDisplayCrossbar.kext|^Es/System/Library/Extensions/AppleDisplayCrossbar.kext/Contents/MacOS"
      "/AppleDisplayCrossbar|^4dWgAInbekMoC+E10RGBNKAg==|^5dWgAInbekMoC+E10RGBNKAg==|^Hd6LN+dEgiXBQ6f6xpMWqPa/Lv1UH"
      "XindEWdPgHoS7F/k=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.2|=com.apple.driver.AppleTypeCPhy"
      "|s1.0|=com.apple.iokit.IOAVFamily|s1.0|=com.apple.iokit.IOAccessoryManager|s1.0|=com.apple.iokit.IODisplayPo"
      "rtFamily|s1.0|=com.apple.iokit.IOPortFamily|s1.0|=com.apple.iokit.IOThunderboltFamily|s1.0|=com.apple.kpi.io"
      "kit|s20.0|=com.apple.kpi.libkern|s20.0|}^8f^9f^:t^;t^<i6c|^=l0|^>l0|^?ibb95|^@i3ce1c|^Aibb95|^J[i6|i5|i5b|i4"
      "3|i6b|i3d|i23|i6a|i1c|]^B[MAppleT604XATCDPXBAR|AppleT602XATCDPXBAR|0|MAppleT8132DisplayCrossbar|AppleT603XDi"
      "splayCrossbar|0|MAppleATCDPHDMIPort|AppleATCDPNativePort|0|MAppleT600xDisplayCrossbar|AppleDisplayCrossbar|0"
      "|MAppleDisplayCrossbar|IODPSwitch|1|MAppleATCDPNativePort|AppleATCDPPort|1|MAppleT8112DPTXPort|AppleDPTXPort"
      "|1|MAppleDisplayConnection|IOAVDisplayConnection|0|MAppleDisplayConnectionManager|IOAVDisplayConnectionManag"
      "er|1|MAppleATCDPXBAR|IOService|1|MAppleT602XATCDPXBAR|AppleATCDPXBAR|0|MAppleATCDPAltModePort|AppleATCDPNati"
      "vePort|2|MAppleT8103ATCDPXBAR|AppleATCDPXBAR|1|MAppleT8112ATCDPXBAR|AppleT8103ATCDPXBAR|2|MAppleATCDPINAdapt"
      "erPortBase|AppleATCDPPort|1|MAppleT8122DPTXPort|AppleT8112DPTXPort|0|MAppleATCDPOUTAdapterPortBase|IODPRXPor"
      "t|0|MAppleT600XATCDPXBAR|AppleT8103ATCDPXBAR|0|MAppleT603XDisplayCrossbar|AppleT602XDisplayCrossbar|0|MApple"
      "T8112DisplayCrossbar|AppleDisplayCrossbar|1|MAppleT602XDisplayCrossbar|AppleDisplayCrossbar|0|MAppleT8142Dis"
      "playCrossbar|AppleT8132DisplayCrossbar|0|MAppleT6050DisplayCrossbar|AppleT8142DisplayCrossbar|0|MAppleATCDPI"
      "NAdapterPort|AppleATCDPINAdapterPortBase|4|MAppleT6050DPTXPort|AppleT8122DPTXPort|0|MAppleT8142ATCDPXBAR|App"
      "leT604XATCDPXBAR|0|MAppleATCDPOUTAdapterPort|AppleATCDPOUTAdapterPortBase|0|MAppleATCDPPort|IODPTXPort|2|MAp"
      "pleDPTXPort|IODPTXPort|1|MAppleT602XDPTXPort|AppleT8112DPTXPort|0|MAppleHDMIPortController|IODPHDMIPortContr"
      "oller|1|]^Ci0|" },
    { "com.apple.driver.AppleDockChannel", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleDockChannel|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Extensi"
      "ons/AppleDockChannel.kext|^Es/System/Library/Extensions/AppleDockChannel.kext/Contents/MacOS/AppleDockChanne"
      "l|^4d8BLkj2nPPOKsgS1wG+Lmhw==|^5d8BLkj2nPPOKsgS1wG+Lmhw==|^Hd1fYmwodRcIeJN2BP4fJU0MXNIEqXII4LWpkxK+BFffk=|^6"
      "sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|="
      "com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupported|s"
      "8.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i1b9b|^@i2d28|^Ai1b9b|^Ci0|" },
    { "com.apple.driver.AppleEffaceableBlockDevice", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleEffaceableBlockDevice|^FsKEXT|^3s1.0|^Gs1.0.0|^Ds/System/Lib"
      "rary/Extensions/AppleEffaceableBlockDevice.kext|^Es/System/Library/Extensions/AppleEffaceableBlockDevice.kex"
      "t/Contents/MacOS/AppleEffaceableBlockDevice|^4d386kdgy8Nr2oF3awKDHkmw==|^5d386kdgy8Nr2oF3awKDHkmw==|^HdfGsxy"
      "u18Rm8FW0byHubpOiMXoNCHgB1a7RJltAJic3w=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.appl"
      "e.driver.AppleEffaceableStorage|s1.0.0|=com.apple.iokit.IOStorageFamily|s1.0.0|=com.apple.kpi.bsd|s8.0|=com."
      "apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^"
      "8f^9f^:t^;f^<i0|^=l0|^>l0|^?i73e|^@if3c|^Ai73e|^Ci0|" },
    { "com.apple.driver.AppleEffaceableNOR", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleEffaceableNOR|^FsKEXT|^3s1.0|^Gs1.0.0|^Ds/System/Library/Ext"
      "ensions/AppleEffaceableNOR.kext|^Es/System/Library/Extensions/AppleEffaceableNOR.kext/Contents/MacOS/AppleEf"
      "faceableNOR|^4dSRW0Dja3Nqqb5Sp1abhPFw==|^5dSRW0Dja3Nqqb5Sp1abhPFw==|^HdvfimsJB3OCOmQlIJkbFPa5cW2fJXZUFWWhnzq"
      "xC9eM4=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleEffaceableStorage|"
      "s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8."
      "0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i744|^@idbc|^Ai744|^Ci0|" },
    { "com.apple.driver.AppleEffaceableStorage", 46, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleEffaceableStorage|^FsKEXT|^3s1.0|^Gs1.0.0|^Ds/System/Library"
      "/Extensions/AppleEffaceableStorage.kext|^Es/System/Library/Extensions/AppleEffaceableStorage.kext/Contents/M"
      "acOS/AppleEffaceableStorage|^4dE/ewTWIZPf6yLu5aTr2kyA==|^5dE/ewTWIZPf6yLu5aTr2kyA==|^Hdzorfwp1Kidm0q1Yl3sVee"
      "B7XonKsz7eOXQjKZg1fFP0=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.li"
      "bkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i2e|^=l0|^>l0|^?i1b04|^@i"
      "4df8|^Ai1b04|^J[i9|i7|i6|i5|i3|]^B[MAppleEffaceableStorage|IOService|0|MAppleEffaceableStorageUserClient|IOU"
      "serClient|0|]^Ci3|" },
    { "com.apple.driver.AppleEffaceableTDM", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleEffaceableTDM|^FsKEXT|^3s1.0|^Gs1.0.0|^Ds/System/Library/Ext"
      "ensions/AppleEffaceableTDM.kext|^Es/System/Library/Extensions/AppleEffaceableTDM.kext/Contents/MacOS/AppleEf"
      "faceableTDM|^4dw2m+AnPfOp6ocO5MULrTSA==|^5dw2m+AnPfOp6ocO5MULrTSA==|^HdC8zIxhp/w08rDUcjlLHtGFfdIFtRbYGhSz6ph"
      "c/Zrbg=|^6sPrimary|^7t^I{=com.apple.driver.AppleEffaceableNOR|s1.0.0|=com.apple.driver.AppleEffaceableStorag"
      "e|s1.0.0|=com.apple.driver.AppleUSBTDM|s1.0|=com.apple.iokit.IOBufferCopyEngineFamily|s1.0|=com.apple.kpi.bs"
      "d|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsuppo"
      "rted|s8.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i68a|^@i928|^Ai68a|^Ci0|" },
    { "com.apple.driver.AppleEmbeddedAudio", 168, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleEmbeddedAudio|^FsKEXT|^3s940.17|^Gs1.1|^Ds/System/Library/Ex"
      "tensions/AppleEmbeddedAudio.kext|^Es/System/Library/Extensions/AppleEmbeddedAudio.kext/Contents/MacOS/AppleE"
      "mbeddedAudio|^4dd6hRqmL7MVmfkxEmmU4zDA==|^5dd6hRqmL7MVmfkxEmmU4zDA==|^HdwbXNBUuY+vyCGn6+CMq74LrQbtfCwIQNIxqR"
      "3WDMfJI=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0|=com.apple.driver.AppleEmbeddedAudioLibs|s"
      "1.0|=com.apple.driver.AppleIISController|s1.0.0|=com.apple.iokit.AppleARMIISAudio|s1.0|=com.apple.iokit.IOAu"
      "dio2Family|s1.0|=com.apple.iokit.IOHIDFamily|s1.5|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.app"
      "le.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<ia8|^=l0|^>l0|^?"
      "i7dc4|^@i36f70|^Ai7dc4|^J[i9|i7|i6|i5|i3|i26|i20|ia7|i1f|i78|i1c|]^B[MAppleHapticsExternalSecondaryAudio|App"
      "leExternalSecondaryAudio|0|MAppleI2CAudio|AppleEmbeddedAudio|1|MAppleI2CMultipleAudio|AppleEmbeddedAudio|1|M"
      "AppleI2CPagedAudio|AppleI2CAudio|0|MAppleI2CRangedAudio|AppleI2CAudio|1|MAppleI2CRangedMultipleAudio|AppleI2"
      "CMultipleAudio|0|MiBootAudioVolumeManager|OSObject|1|MAppleEmbeddedExternalAudioObject|IOService|0|MAppleEmb"
      "eddedAudio|IOService|2|MAppleTII2CAudio|AppleI2CMultipleAudio|1|MAEARuntimeRegisterPatch|OSObject|1|MAEARunt"
      "imeRegisterPatchForI2C|AEARuntimeRegisterPatch|2|MAppleMCKAudio|IOService|0|MAppleMCKAudioFunction|AppleARMF"
      "unction|0|MAppleCSI2CAudio|AppleI2CAudio|0|MAppleCSI2CMultipleAudio|AppleI2CMultipleAudio|0|MAppleCSSPIAudio"
      "|AppleEmbeddedAudio|0|MAppleCSSPIv2Audio|AppleCSSPIAudio|0|MAppleEmbeddedAudioDevice|AppleARMIISAudioDevice|"
      "2|MAppleSecondaryAudio|AppleARMIISAudioDevice|2|MAppleSecondaryAudioFunction|AppleARMFunction|1|MAppleEmbedd"
      "edAudioGroup|OSArray|0|MAppleActuatorSecondaryAudio|AppleSecondaryAudio|0|MAppleMAXI2CAudio|AppleI2CAudio|0|"
      "MAppleExternalSecondaryAudio|AppleSecondaryAudio|0|]^Ci4|" },
    { "com.apple.driver.AppleCS42L84Audio", 170, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleCS42L84Audio|^FsKEXT|^3s940.17|^Ds/System/Library/Extensions"
      "/AppleEmbeddedAudio.kext/Contents/PlugIns/AppleCS42L84Audio.kext|^Es/System/Library/Extensions/AppleEmbedded"
      "Audio.kext/Contents/PlugIns/AppleCS42L84Audio.kext/Contents/MacOS/AppleCS42L84Audio|^4dMRafwmVAPQCphlrkg6G/7"
      "g==|^5dMRafwmVAPQCphlrkg6G/7g==|^HdzTQ/3n7rbJkg217hcgokuZ2wM7bOoxfWB7EY9NQPCyw=|^6sPrimary|^7t^I{=com.apple."
      "driver.AppleARMPlatform|s1.0|=com.apple.driver.AppleCSEmbeddedAudio|s1.1|=com.apple.driver.AppleEmbeddedAudi"
      "o|s1.1.0|=com.apple.driver.AppleIISController|s1.0|=com.apple.iokit.AppleARMIISAudio|s1.0|=com.apple.iokit.I"
      "OAudio2Family|s1.0|=com.apple.iokit.IOHIDFamily|s1.5|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com."
      "apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<iaa|^=l0|^>l0"
      "|^?i585f|^@ia410|^Ai585f|^J[i9|i7|i6|i5|i3|i26|i20|ia7|i1f|ia8|ia9|i1c|]^B[MAppleCS42L84Audio|AppleI2CRanged"
      "Audio|1|MAppleCS42L84Mikey|AppleCSHTDCodecMikey|1|]^Ci0|" },
    { "com.apple.driver.AppleSN012776Amp", 172, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSN012776Amp|^FsKEXT|^3s940.17|^Ds/System/Library/Extensions/"
      "AppleEmbeddedAudio.kext/Contents/PlugIns/AppleSN012776Amp.kext|^Es/System/Library/Extensions/AppleEmbeddedAu"
      "dio.kext/Contents/PlugIns/AppleSN012776Amp.kext/Contents/MacOS/AppleSN012776Amp|^4duKC3AxrYM8q9ON3tCKe/Eg==|"
      "^5duKC3AxrYM8q9ON3tCKe/Eg==|^HdJvlpaH9oh0yY/YaCzW/q/wzB1vgOY0qYgBFkB3NpBlY=|^6sPrimary|^7t^I{=com.apple.driv"
      "er.AppleARMPlatform|s1.0|=com.apple.driver.AppleEmbeddedAudio|s1.1.0|=com.apple.driver.AppleIISController|s1"
      ".0|=com.apple.iokit.AppleARMIISAudio|s1.0|=com.apple.iokit.IOAudio2Family|s1.0|=com.apple.iokit.IOHIDFamily|"
      "s1.5|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|"
      "=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<iac|^=l0|^>l0|^?ib00|^@i2d40|^Aib00|^J[i9|i7|i6|i5|i3|i26|i20"
      "|ia7|i1f|ia8|i1c|]^B[MAppleSN012776Amp|AppleTII2CAudio|1|]^Ci0|" },
    { "com.apple.driver.AppleEmbeddedAudioLibs", 120, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleEmbeddedAudioLibs|^FsKEXT|^3s540.3|^Gs1.0|^Ds/System/Library"
      "/Extensions/AppleEmbeddedAudioLibs.kext|^Es/System/Library/Extensions/AppleEmbeddedAudioLibs.kext/Contents/M"
      "acOS/AppleEmbeddedAudioLibs|^4d3CQXoq3OOBa4NGMeZ1Pu5A==|^5d3CQXoq3OOBa4NGMeZ1Pu5A==|^HdYxpRSgcF5sViLOPf0JdnI"
      "MZ3OMpW19zWMTMtNW37vr0=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleAu"
      "dioClockLibs|s1.0|=com.apple.driver.AppleFirmwareUpdateKext|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.ioki"
      "t|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsup"
      "ported|s8.0|}^8f^9f^:t^;t^<i78|^=l0|^>l0|^?i568f|^@id410|^Ai568f|^J[i9|i8|i7|i6|i5|i3|i77|i1e|i1c|]^B[MAudio"
      "DeviceCommandFunction|AppleARMFunction|0|MAudioKernelClientInterface|IOService|0|MAppleExternalPowerManager|"
      "OSObject|a|MAppleExternalPowerProvider|OSObject|b|MAppleAudioFirmwareDownloader|IOService|0|]^Ci5|" },
    { "com.apple.driver.AppleEmbeddedLightSensor", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleEmbeddedLightSensor|^FsKEXT|^3s1.0.0d1|^Ds/System/Library/Ex"
      "tensions/AppleEmbeddedLightSensor.kext|^Es/System/Library/Extensions/AppleEmbeddedLightSensor.kext/Contents/"
      "MacOS/AppleEmbeddedLightSensor|^4dtg2+NiTuM2OFDvGIqSUMhQ==|^5dtg2+NiTuM2OFDvGIqSUMhQ==|^Hded/ni0DMdmcjxjPkJt"
      "CHiCzGoFnyYoiwUtXKQpb6awk=|^6sPrimary|^7t^I{=com.apple.EXBrightCalibrationConsumer|s1.0.0|=com.apple.driver."
      "AppleARMPlatform|s1.0.0|=com.apple.driver.AppleSPU|s1.0.0|=com.apple.iokit.IOHIDFamily|s1.4|=com.apple.kpi.b"
      "sd|s14.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsup"
      "ported|s8.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i300c|^@ic898|^Ai300c|^Ci0|" },
    { "com.apple.driver.AppleEmbeddedPCIE", 83, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleEmbeddedPCIE|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Extens"
      "ions/AppleEmbeddedPCIE.kext|^Es/System/Library/Extensions/AppleEmbeddedPCIE.kext/Contents/MacOS/AppleEmbedde"
      "dPCIE|^4dNADNavorO+Gj3K/GbNBBpQ==|^5dNADNavorO+Gj3K/GbNBBpQ==|^Hdl79T2eQdSpbCxYKz5HLoFCiJHobu7Xl71O8893vvoN0"
      "=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.ApplePIODMA|s1.0|=com.apple.d"
      "river.IODARTFamily|s1.0|=com.apple.iokit.IOAccessoryManager|s1.0|=com.apple.iokit.IOPCIFamily|s2.7|=com.appl"
      "e.iokit.IOPortFamily|s1.0|=com.apple.iokit.IOReportFamily|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|"
      "s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsuppo"
      "rted|s8.0|}^8f^9f^:t^;t^<i53|^=l0|^>l0|^?ia1a8|^@i30cdc|^Aia1a8|^J[i9|i8|i7|i6|i5|i3|i1a|i43|i45|i3d|i2a|i52"
      "|i1c|]^B[MAppleEmbeddedPCIEPortControlFunction|AppleARMFunction|1|MApplePCIEMSIController|IOPCIMessagedInter"
      "ruptController|1|MAppleEmbeddedPCIEUserClient|IOUserClient|0|MAppleEmbeddedPCIE|IOPCIHostBridge|1|MAppleEmbe"
      "ddedPCIEPort|IOInterruptController|1|MAppleEmbeddedPCIEBarrier|OSObject|0|MApplePCIEHostBridge|IOPCI2PCIBrid"
      "ge|3|MAPCIEPortControl|AppleEmbeddedPCIEPortControlFunction|2|]^Ci8|" },
    { "com.apple.AppleEmbeddedSimpleSPINORFlasher", 162, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.AppleEmbeddedSimpleSPINORFlasher|^FsKEXT|^3s1|^Ds/System/Library/Extensi"
      "ons/AppleEmbeddedSimpleSPINORFlasherDriver.kext|^Es/System/Library/Extensions/AppleEmbeddedSimpleSPINORFlash"
      "erDriver.kext/Contents/MacOS/AppleEmbeddedSimpleSPINORFlasherDriver|^4d6HiUmFJkPgScSKGkYF+eQg==|^5d6HiUmFJkP"
      "gScSKGkYF+eQg==|^Hd+Y7zpB3psHK474ZdJCT7c0qGS5O/+s6oJzpzmkdl4wc=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMP"
      "latform|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi."
      "mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<ia2|^=l0|^>l0|^?i1bf6|^@i3768|^Ai1bf6|^J[i9|i7|i6|i"
      "5|i3|i1c|]^B[MAppleEmbeddedSimpleSPINORFlasherDriver|IOService|1|MAppleEmbeddedSimpleSPINORFlasherDriverUC|I"
      "OUserClient|0|]^Ci0|" },
    { "com.apple.driver.AppleEmbeddedTempSensor", 63, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleEmbeddedTempSensor|^FsKEXT|^3s1.0.0|^Gs1.0.0|^Ds/System/Libr"
      "ary/Extensions/AppleEmbeddedTempSensor.kext|^Es/System/Library/Extensions/AppleEmbeddedTempSensor.kext/Conte"
      "nts/MacOS/AppleEmbeddedTempSensor|^4dTfFGtmEiOwK+vwEccxySSQ==|^5dTfFGtmEiOwK+vwEccxySSQ==|^Hd9F/hFsm/Kj5aKmW"
      "F9p8yN1jrKJRrNejpBbGIdNb3lqc=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.iokit.IO"
      "HIDFamily|s1.4|=com.apple.iokit.IOReportFamily|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.a"
      "pple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i3f|^=l0|^>l0|"
      "^?i3360|^@i16a48|^Ai3360|^J[i9|i7|i6|i5|i3|i1a|i26|i1c|]^B[MAppleT700XTempSensorUserClient|AppleTempSensorUs"
      "erClient|0|MAppleT8020MTRTempSensor|AppleT8015TempSensor|0|MAppleT700XTempSensor|ApplePMGRTempSensor|0|MAppl"
      "eT700XTempSensorDisableSensorFunction|AppleARMFunction|0|MAppleVTempDispatcher|IOService|0|MAppleTempSensorU"
      "serClient|IOUserClient|0|MAppleARMPMUSensor|AppleEmbeddedHIDEventService|2|MAppleARMPMUTempSensor|AppleARMPM"
      "USensor|1f|MAppleARMPMUPowerSensor|AppleARMPMUSensor|50|MAppleT8015TempSensor|AppleT700XTempSensor|0|MAppleP"
      "MGRTempSensor|IOService|0|MAppleDieTempControllerUserClient|IOUserClient|0|MAppleMobsiTmpSADC|AppleEmbeddedH"
      "IDEventService|0|MAppleDieTempController|IOService|0|MAppleSetDroopUtilizationControlEffortFunction|AppleARM"
      "Function|0|MAppleSocHot|IOService|0|MAppleSCCTempSensor|AppleEmbeddedHIDEventService|0|MAMCTempSensor|AppleE"
      "mbeddedHIDEventService|0|MApplePMGRTempUserClient|AppleTempSensorUserClient|0|]^Ci3|" },
    { "com.apple.driver.AppleEmbeddedUSBHost", 139, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleEmbeddedUSBHost|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Ext"
      "ensions/AppleEmbeddedUSBHost.kext|^Es/System/Library/Extensions/AppleEmbeddedUSBHost.kext/Contents/MacOS/App"
      "leEmbeddedUSBHost|^4drirHzczbN2qwrsx+ADALxQ==|^5drirHzczbN2qwrsx+ADALxQ==|^HdYEX84HCts30kvTYtfw2CCLcw5TiSSf4"
      "QHE5DJpBCvuc=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleMobileFileIn"
      "tegrity|s1.0.2|=com.apple.driver.AppleUSBHostMergeProperties|s1.2|=com.apple.driver.usb.AppleUSBCommon|s1.0|"
      "=com.apple.driver.usb.AppleUSBHostCompositeDevice|s1.2|=com.apple.driver.usb.AppleUSBHub|s1.2|=com.apple.iok"
      "it.IOUSBHostFamily|s1.2|=com.apple.kpi.bsd|s8.0.0b1|=com.apple.kpi.iokit|s8.0.0b2|=com.apple.kpi.libkern|s8."
      "0.0b2|=com.apple.kpi.mach|s8.0.0b2|=com.apple.kpi.private|s16.5.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t"
      "^;t^<i8b|^=l0|^>l0|^?i17c0|^@i6bac|^Ai17c0|^J[i9|i8|i7|i6|i5|i3|i44|i8a|i89|i41|i42|i14|i1c|]^B[MAppleUSB20A"
      "ccessoryHub|AppleUSB20Hub|0|MAppleUSB20AccessoryHubPort|AppleUSB20HubPort|0|MAppleUSB30AccessoryHub|AppleUSB"
      "30Hub|0|MAppleUSB30AccessoryHubPort|AppleUSB30HubPort|0|MAppleUSBHubIICDevice|IOService|0|MAppleEmbeddedUSBD"
      "evice|IOUSBHostDevice|0|MAppleEmbeddedUSBDeviceSupport|IOService|0|MAppleTICD2E22|AppleUSB2RepeaterIICDevice"
      "|0|MAppleUSB2RepeaterIICDevice|IOService|0|MAppleUSB20Hub_32789|AppleUSB20Hub|0|]^Ci3|" },
    { "com.apple.kec.AppleEncryptedArchive", 11, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.kec.AppleEncryptedArchive|^FsKEXT|^3s1|^Ds/System/Library/Extensions/App"
      "leEncryptedArchive.kext|^Es/System/Library/Extensions/AppleEncryptedArchive.kext/Contents/MacOS/AppleEncrypt"
      "edArchive|^4d3NdoHPlnNbeGXi5c3rxqbA==|^5d3NdoHPlnNbeGXi5c3rxqbA==|^Hd10DKp6jSWCWzodS9OseboNMpK5HNUdWdxlJvWag"
      "neCM=|^6sPrimary|^7t^I{=com.apple.kec.corecrypto|s1.0|=com.apple.kpi.libkern|s21.0|=com.apple.kpi.mach|s21.0"
      "|=com.apple.kpi.private|s21.0|}^8f^9f^:t^;t^<ib|^=l0|^>l0|^?i51f|^@i1a44|^Ai51f|^J[i8|i7|i6|ia|]^Ci0|" },
    { "com.apple.driver.AppleEventLogHandler", 151, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleEventLogHandler|^FsKEXT|^3s1|^Ds/System/Library/Extensions/A"
      "ppleEventLogHandler.kext|^Es/System/Library/Extensions/AppleEventLogHandler.kext/Contents/MacOS/AppleEventLo"
      "gHandler|^4d4rSUm2b2Nv6dJAZKejbTRg==|^5d4rSUm2b2Nv6dJAZKejbTRg==|^Hdk6P0oiKebrtrp8jbcK8IHkXUiV6y+lUuW61SzOVt"
      "CFQ=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit"
      "|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupp"
      "orted|s8.0|}^8f^9f^:t^;t^<i97|^=l0|^>l0|^?icb3|^@i1520|^Aicb3|^J[i9|i8|i7|i6|i5|i3|i1c|]^B[MAppleEventLogHan"
      "dler|IOService|1|]^Ci0|" },
    { "com.apple.driver.AppleFDEKeyStore", 47, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleFDEKeyStore|^FsKEXT|^3s28.30|^Gs1.0|^Ds/System/Library/Exten"
      "sions/AppleFDEKeyStore.kext|^Es/System/Library/Extensions/AppleFDEKeyStore.kext/Contents/MacOS/AppleFDEKeySt"
      "ore|^4dh18kI6CPP1a3ZJpV//9rcg==|^5dh18kI6CPP1a3ZJpV//9rcg==|^HdPstFB+eQOMjpJ5kuwhAsxlNwLgVF2X9ygaC9deatAKc=|"
      "^6sPrimary|^7t^I{=com.apple.driver.AppleEffaceableStorage|s1.0.0|=com.apple.kec.corecrypto|s1.0|=com.apple.k"
      "pi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.pr"
      "ivate|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i2f|^=l0|^>l0|^?ia56|^@i5304|^Aia56|^J[i9|i8|i7|i6"
      "|i5|i3|ia|i2e|]^B[MAppleFDEKeyStore|IOService|1|MAppleFDEKeyStoreUserClient|IOUserClient|0|]^Ci0|" },
    { "com.apple.AppleFSCompression.AppleFSCompressionTypeDataless", 182, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.AppleFSCompression.AppleFSCompressionTypeDataless|^FsKEXT|^3s1.0.0d1|^Ds"
      "/System/Library/Extensions/AppleFSCompressionTypeDataless.kext|^Es/System/Library/Extensions/AppleFSCompress"
      "ionTypeDataless.kext/Contents/MacOS/AppleFSCompressionTypeDataless|^4d205MDQPBNzCOwnuV6cR51Q==|^5d205MDQPBNz"
      "COwnuV6cR51Q==|^Hdetvb3clyNFCYDeKTmHPOvLwzDLQ5B2+VjXP2RDAdk8Q=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s8.0.0b1|"
      "=com.apple.kpi.dsep|s8.0.0b1|=com.apple.kpi.iokit|s7.0|=com.apple.kpi.libkern|s8.0.0d0|=com.apple.kpi.privat"
      "e|s8.0.0b1|=com.apple.kpi.unsupported|s8.0.0b1|}^8f^9f^:t^;t^<ib6|^=l0|^>l0|^?ib37|^@i1188|^Aib37|^J[i9|i8|i"
      "6|i5|i4|i3|]^B[Mcom_apple_AppleFSCompression_AppleFSCompressionTypeDataless|IOService|1|]^Ci0|" },
    { "com.apple.AppleFSCompression.AppleFSCompressionTypeZlib", 183, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.AppleFSCompression.AppleFSCompressionTypeZlib|^FsKEXT|^3s1.0.0|^Ds/Syste"
      "m/Library/Extensions/AppleFSCompressionTypeZlib.kext|^Es/System/Library/Extensions/AppleFSCompressionTypeZli"
      "b.kext/Contents/MacOS/AppleFSCompressionTypeZlib|^4dwM9Vapa1Np2002uKsGKd0Q==|^5dwM9Vapa1Np2002uKsGKd0Q==|^Hd"
      "V0mAPuIzFrMXEsh3C2MvjwiDV39jvaFrz+FOEMQvKbI=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s8.0.0b1|=com.apple.kpi.dse"
      "p|s8.0.0b1|=com.apple.kpi.iokit|s7.0|=com.apple.kpi.libkern|s8.0.0d0|=com.apple.kpi.private|s8.0.0b1|}^8f^9f"
      "^:t^;t^<ib7|^=l0|^>l0|^?i3ff7|^@i7a50|^Ai3ff7|^J[i8|i6|i5|i4|i3|]^B[Mcom_apple_AppleFSCompression_AppleFSCom"
      "pressionTypeZlib|IOService|1|]^Ci0|" },
    { "com.apple.driver.AppleFileSystemDriver", 203, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleFileSystemDriver|^FsKEXT|^3s3.0.1|^Ds/System/Library/Extensi"
      "ons/AppleFileSystemDriver.kext|^Es/System/Library/Extensions/AppleFileSystemDriver.kext/Contents/MacOS/Apple"
      "FileSystemDriver|^4dj1b9Pe+/OMWnJlSFheyNBA==|^5dj1b9Pe+/OMWnJlSFheyNBA==|^HdgJcZVnM1M5NY8kvsh0t9dIY2uuMMSN26"
      "0OmD7DJCoyI=|^6sPrimary|^7t^I{=com.apple.iokit.IOStorageFamily|s1.6|=com.apple.kpi.iokit|s10.0.0d1|=com.appl"
      "e.kpi.libkern|s10.0.0d1|}^8f^9f^:t^;t^<icb|^=l0|^>l0|^?i895|^@i1924|^Ai895|^J[i6|i5|i16|]^B[MAppleFileSystem"
      "Driver|IOService|0|]^Ci0|" },
    { "com.apple.driver.AppleFireStormErrorHandler", 87, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleFireStormErrorHandler|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library"
      "/Extensions/AppleFireStormErrorHandler.kext|^Es/System/Library/Extensions/AppleFireStormErrorHandler.kext/Co"
      "ntents/MacOS/AppleFireStormErrorHandler|^4dU1441TEMPlWnJeHy7k9fUQ==|^5dU1441TEMPlWnJeHy7k9fUQ==|^HdQcbvMpy+D"
      "BEMbytuxj+D48SHcUtSPFVnv41W4kzsONU=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.io"
      "kit.IOReportFamily|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.a"
      "pple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i57|^=l0|^>l0|"
      "^?i1343|^@ieec|^Ai1343|^J[i9|i8|i7|i6|i5|i3|i1a|i1c|]^B[MAppleARM64ErrorHandler|AppleARMFunction|1|]^Ci1|" },
    { "com.apple.driver.AppleFirmwareKit", 126, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleFirmwareKit|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library/Extension"
      "s/AppleFirmwareKit.kext|^Es/System/Library/Extensions/AppleFirmwareKit.kext/Contents/MacOS/AppleFirmwareKit|"
      "^4dAAxxxfqNMu6qPKpLmJjV+A==|^5dAAxxxfqNMu6qPKpLmJjV+A==|^HdiKUrcPTsD5CkT5ii6PHEO0ZUoCbQ2eCAF2glEB2CKu4=|^6sP"
      "rimary|^7t^I{=com.apple.driver.AppleA7IOP|s1.0.0|=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver"
      ".AppleFirmwareUpdateKext|s1.0.0|=com.apple.driver.AppleSMC|s1.0|=com.apple.driver.IOSlaveProcessor|s1.0.0|=c"
      "om.apple.driver.RTBuddy|s1.0.0|=com.apple.iokit.IOReportFamily|s1.0|=com.apple.kpi.bsd|s14.0|=com.apple.kpi."
      "iokit|s14.0|=com.apple.kpi.libkern|s14.0|=com.apple.kpi.mach|s14.0|=com.apple.kpi.private|s22.0|=com.apple.k"
      "pi.unsupported|s8.0.0b2|}^8f^9f^:t^;t^<i7e|^=l0|^>l0|^?i4c73|^@i34e8c|^Ai4c73|^J[i9|i8|i7|i6|i5|i3|i1a|i30|i"
      "28|i40|i77|i1c|i29|]^B[MAFKEPInterfaceEventSourceV2|IOEventSource|14|MAFKACIPCMemoryDescriptorManager|AFKMem"
      "oryDescriptorManagerBase|0|MAFKEndpointInterfaceRelay|IOService|0|MAFKEndpointInterfaceUserClient|IOUserClie"
      "nt2022|1|MAFKSharedDataQueue|IOSharedDataQueue|1|MAFKOOBMsgDescriptor|IOBufferMemoryDescriptor|0|MAFKTightbe"
      "amEndpoint|IOService|0|MAFKEndpointInterface|IOService|1|MAFKEndpointInterface_DescriptorBase|AFKEndpointInt"
      "erface|1|MAFKEndpointInterfaceClient|OSObject|12|MAFKEndpointInterfaceClient_Descriptor|AFKEndpointInterface"
      "Client|3|MAFKEPInterfaceServiceKextV2|IOService|1c|MAFKMemoryDescriptor|OSObject|0|MAFKBufferMemoryDescripto"
      "r|AFKMemoryDescriptor|0|MAFKLocalMemoryDescriptorManager|AFKMemoryDescriptorManagerBase|2|MAFKMemoryDescript"
      "orManager|IOService|1|MAFKAction|OSObject|0|MAFKAsyncRequestV2|OSObject|0|MAFKEPInterfaceKextV2|AFKEndpointI"
      "nterface_DescriptorBase|1b|MAFKEPKextV2|AFKEPKextBaseV2|1|MAFKACIPCEndpoint|AFKEPKextV2|0|MAFKIOServiceClien"
      "tBase|IOService|0|MAFKWorkloop|OSObject|37|MAFKMemoryDescriptorManagerUserClient|IOUserClient2022|0|MAFKRemo"
      "teSMCClient|AFKIOServiceClientBase|0|MAFKFirmwareService|RTBuddyFirmwareService|2|MAFKEPKextBaseV2|IOService"
      "|1|MSMEvent|OSObject|a8|MSMState|OSObject|a8|MSMTransition|OSObject|118|MSMMachine|OSObject|1c|MAFKIOService"
      "Client|AFKIOServiceClientBase|0|MAFKMemoryDescriptorManagerBase|AFKMemoryDescriptorManager|1|MAFKRTBuddyHelp"
      "er|OSObject|1c|]^Ci4|" },
    { "com.apple.driver.AppleFirmwareUpdateKext", 119, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleFirmwareUpdateKext|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/"
      "Extensions/AppleFirmwareUpdateKext.kext|^Es/System/Library/Extensions/AppleFirmwareUpdateKext.kext/Contents/"
      "MacOS/AppleFirmwareUpdateKext|^4dPaBag2VsNuWpfeTuGGB4MA==|^5dPaBag2VsNuWpfeTuGGB4MA==|^HdovKSpD54hRQsS2pG43z"
      "BTrlUzp/GjIfQaCNfI7WEGg0=|^6sPrimary|^7t^I{=com.apple.kec.corecrypto|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple"
      ".kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple."
      "kpi.unsupported|s8.0|=com.apple.security.AppleImage4|s3.0.0|}^8f^9f^:t^;t^<i77|^=l0|^>l0|^?if32|^@i27c4|^Aif"
      "32|^J[i12|i9|i8|i7|i6|i5|i3|ia|]^B[MAppleFirmwareUpdateKext|IOService|0|MAppleFirmwareUpdateUserClient|IOUse"
      "rClient|0|]^Ci3|" },
    { "com.apple.driver.AppleGPIOICController", 90, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleGPIOICController|^FsKEXT|^3s1.0.2|^Gs1.0.0|^Ds/System/Librar"
      "y/Extensions/AppleGPIOICController.kext|^Es/System/Library/Extensions/AppleGPIOICController.kext/Contents/Ma"
      "cOS/AppleGPIOICController|^4d/Oj4Di6FOxmUXgB+siIerw==|^5d/Oj4Di6FOxmUXgB+siIerw==|^HdZvumeBPtKN1fhQ4EeyrCh4+"
      "etwKGWtedS55aMLspy8E=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.iokit.IOReportFa"
      "mily|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|"
      "s8.0|=com.apple.kpi.private|s11.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i5a|^=l0|^>l0|^?i18b4|^@ibc"
      "74|^Ai18b4|^J[i9|i8|i7|i6|i5|i3|i1a|i1c|]^B[MAppleT8006GPIOIC|AppleGPIOICController|0|MAppleT8101GPIOIC|Appl"
      "eGPIOICController|4|MAppleGPIODevice|OSObject|8|MAppleGPIOICController|IOInterruptController|1|MAppleARMGPIO"
      "Function|AppleARMFunction|c|MAppleARMGPICFunction|AppleARMFunction|0|MAppleGPIOUserClient|IOUserClient2022|0"
      "|MAppleS5L8960XGPIOIC|AppleGPIOICController|0|]^Ci2|" },
    { "com.apple.driver.AppleGameControllerPersonality", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleGameControllerPersonality|^FsKEXT|^3s13.4.9|^Gs1.0.0|^Ds/Sys"
      "tem/Library/Extensions/AppleGameControllerPersonality.kext|^Es/System/Library/Extensions/AppleGameController"
      "Personality.kext/Contents/MacOS/AppleGameControllerPersonality|^4dcabU6nXDOkyLDeij1mOeqQ==|^5dcabU6nXDOkyLDe"
      "ij1mOeqQ==|^Hdk96iPUbXFWZV3RmdrnJQ35TBHZaK31ON4xHWPQI5PNg=|^6sPrimary|^7t^I{=com.apple.iokit.IOHIDFamily|s2."
      "0|=com.apple.kpi.iokit|s23.0|=com.apple.kpi.libkern|s23.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i7b6|^@i700|^Ai7b6|^"
      "Ci0|" },
    { "com.apple.driver.AppleH11ANEInterface", 49, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleH11ANEInterface|^FsKEXT|^3s9.511.3|^Gs1.0.0|^Ds/System/Libra"
      "ry/Extensions/AppleH11ANEInterface.kext|^Es/System/Library/Extensions/AppleH11ANEInterface.kext/Contents/Mac"
      "OS/AppleH11ANEInterface|^4dMgO8cvbcPHS808Ki09tRWA==|^5dMgO8cvbcPHS808Ki09tRWA==|^Hd6hqxRaqnDwzIryDwgGgEEboCg"
      "cSKrbDlMKHeifpHwJo=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.IODARTFamil"
      "y|s1.0.0|=com.apple.driver.RTBuddy|s1.0.0|=com.apple.iokit.IOReportFamily|s1.0.0|=com.apple.iokit.IOSurface|"
      "s52.6.0|=com.apple.kec.corecrypto|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libk"
      "ern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s22.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t"
      "^<i31|^=l0|^>l0|^?i44298|^@if1b60|^Ai44298|^J[i9|i8|i7|i6|i5|i3|ia|i24|i1a|i30|i2a|i1c|]^B[MANERequest|OSObj"
      "ect|0|MOSValueObject<ANEDriverClientContext>|OSObject|0|MOSValueObject<ANEProgramToANEMapping>|OSObject|0|MO"
      "SValueObject<ANEDriverRequestParams>|OSObject|0|MANEDriver|ANECoreInterface|1|MANEDriverEventSource|IOEventS"
      "ource|1|MH1xANELoadBalancer|ANEDriver|1|MANEProcess|OSObject|0|MOSValueObject<ANEClientResource*>|OSObject|0"
      "|MOSValueObject<ANEGroupResource*>|OSObject|0|MOSValueObject<ANEClientMappedSurfacePR>|OSObject|0|MANEProgra"
      "mLegacyResource|ANEProgramResource|0|MANEProgramResource|OSObject|0|MANEProgramRTResource|ANEProgramResource"
      "|0|MOSValueObject<ANEResource*>|OSObject|0|MOSValueObject<ANEUnionResource*>|OSObject|0|MANEScheduler|OSObje"
      "ct|1|MANECoreInterface|IOService|2|MANEClientHints|IOService|1|MANEClientHintsUserClient|IOUserClient|0|MANE"
      "HWDevice|ANECoreInterface|1|MRequestTimeOutInfo|OSObject|0|MANEInVMAllocator|IODARTVMAllocatorGeneric|0|MANE"
      "ClientDevice|OSObject|0|MANEClientInterface|IOUserClient2022|0|MH11ANEInUserClient|ANEClientInterface|0|MH11"
      "ANEInDirectPathClient|ANEClientInterface|0|MH1xANELoadBalancerClient|H11ANEInUserClient|0|MH1xANELoadBalance"
      "rDirectPathClient|H11ANEInDirectPathClient|0|MANEMessage|OSObject|0|MANEPowerOnMsg|ANEMessage|0|MANENotifica"
      "tionMsg|ANEMessage|0|MANERequestCompletionMsg|ANEMessage|0|MOSValueObject<ANECoredumpSection>|OSObject|0|MAN"
      "ECoredump|OSObject|0|MANEDartAllocationInfo|OSObject|0|MOSValueObject<ANEInDebugWorkProcessorParams>|OSObjec"
      "t|0|MOSValueObject<ANEInDebugWorkProcessorRPCRequest>|OSObject|0|MOSValueObject<ANEClientMappedSurface>|OSOb"
      "ject|0|MANEExclaveProxy|IOService|0|MOSValueObject<client_log_buffer_t>|OSObject|0|MOSValueObject<FWPendingR"
      "equest>|OSObject|0|MOSValueObject<ANEFirmwareCommandState>|OSObject|0|MOSValueObject<ANESharedMemorySurfaceP"
      "arams>|OSObject|2|MH11ANEIn|ANEHWDevice|1|MAppleANEPowerOnOffFunction|AppleARMFunction|0|MAppleANEMPMMapMemo"
      "ryFunction|AppleARMFunction|0|MAppleANEMPMUnmapMemoryFunction|AppleARMFunction|0|MOSValueObject<ANEClientCon"
      "text>|OSObject|0|MOSValueObject<ANEIOReporter*>|OSObject|0|MAppleANEEPFunction|AppleARMFunction|0|MOSValueOb"
      "ject<ANEMPMMemoryParams>|OSObject|0|MANEPerfRequest|OSObject|0|MAppleANEPerfCounterReadFunction|AppleARMFunc"
      "tion|0|MANEWorkLoop|IOWorkLoop|2|MANEPrivilegedVMAccess|IOService|0|MANEPrivilegedVMAccessUserClient|IOUserC"
      "lient|0|MOSValueObject<ANEMutableProcessParams>|OSObject|0|MANEPatchedWeightInfo|OSObject|0|]^Ci0|" },
    { "com.apple.driver.AppleH13CameraInterface", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleH13CameraInterface|^FsKEXT|^3s10.300.0|^Gs1.0.0|^Ds/System/L"
      "ibrary/Extensions/AppleH13CameraInterface.kext|^Es/System/Library/Extensions/AppleH13CameraInterface.kext/Co"
      "ntents/MacOS/AppleH13CameraInterface|^4dbDImjSoiOw2T5u/Zb9RQWA==|^5dbDImjSoiOw2T5u/Zb9RQWA==|^Hd4Tffvy14Mllj"
      "rhehJoYTSs8MNpkPNgfihR2y8yS8394=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.iokit"
      ".IOReportFamily|s1.0.0|=com.apple.iokit.IOSurface|s52.6.0|=com.apple.kec.corecrypto|s1.0|=com.apple.kpi.bsd|"
      "s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s"
      "8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i15b12|^@i558e4|^Ai15b12|^Ci0|" },
    { "com.apple.driver.AppleHIDALSService", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleHIDALSService|^FsKEXT|^3s1|^Ds/System/Library/Extensions/App"
      "leHIDALSService.kext|^Es/System/Library/Extensions/AppleHIDALSService.kext/Contents/MacOS/AppleHIDALSService"
      "|^4dkGvOM7SmNyyXsHp+FuBfXg==|^5dkGvOM7SmNyyXsHp+FuBfXg==|^HdPx0lXBPQjQk1UgCSDssuuZiQ9iZFu38nI5xj1MBVyJM=|^6s"
      "Primary|^7t^I{=com.apple.iokit.IOHIDFamily|s1.5|=com.apple.iokit.IOUSBHostFamily|s1.0.1|=com.apple.kpi.iokit"
      "|s16.0|=com.apple.kpi.libkern|s16.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i79a|^@i9a4|^Ai79a|^Ci0|" },
    { "com.apple.driver.AppleHIDKeyboard", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleHIDKeyboard|^FsKEXT|^3s9410.2|^Gs1.0.0|^Ds/System/Library/Ex"
      "tensions/AppleHIDKeyboard.kext|^Es/System/Library/Extensions/AppleHIDKeyboard.kext/Contents/MacOS/AppleHIDKe"
      "yboard|^4dTJgnnCgdOVyUt4Yq/4KcHQ==|^5dTJgnnCgdOVyUt4Yq/4KcHQ==|^Hddnov7FHF+OIkmMC85euShWCISoOAUx8hdfoiI0Uv5k"
      "8=|^6sPrimary|^7t^I{=com.apple.iokit.IOHIDFamily|s1.4|=com.apple.kpi.iokit|s10.0.0d2|=com.apple.kpi.libkern|"
      "s10.0.0d2|=com.apple.kpi.mach|s9.0.0|=com.apple.kpi.private|s11.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i16ac|^@i5bc"
      "8|^Ai16ac|^Ci0|" },
    { "com.apple.driver.AppleBluetoothHIDKeyboard", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleBluetoothHIDKeyboard|^FsKEXT|^3s9410.2|^Gs1.0.0|^Ds/System/L"
      "ibrary/Extensions/AppleHIDKeyboard.kext/Contents/PlugIns/AppleBluetoothHIDKeyboard.kext|^Es/System/Library/E"
      "xtensions/AppleHIDKeyboard.kext/Contents/PlugIns/AppleBluetoothHIDKeyboard.kext/Contents/MacOS/AppleBluetoot"
      "hHIDKeyboard|^4dSJWvAVEJNzatC4GVczl+wQ==|^5dSJWvAVEJNzatC4GVczl+wQ==|^HdHZF9QmLOgRdCs1DiUwm7I3FBoHAxAlrG1zh/"
      "9TH9+90=|^6sPrimary|^7t^I{=com.apple.driver.AppleHIDKeyboard|s1.1.9|=com.apple.driver.IOBluetoothHIDDriver|s"
      "1.7.3|=com.apple.iokit.IOHIDFamily|s1.6.0|=com.apple.kpi.iokit|s10.0.0d2|=com.apple.kpi.libkern|s10.0.0d2|}^"
      "8f^9f^:t^;f^<i0|^=l0|^>l0|^?i6ec|^@i730|^Ai6ec|^Ci0|" },
    { "com.apple.driver.AppleHIDMouse", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleHIDMouse|^FsKEXT|^3s199|^Gs1.0.0|^Ds/System/Library/Extensio"
      "ns/AppleHIDMouse.kext|^Es/System/Library/Extensions/AppleHIDMouse.kext/Contents/MacOS/AppleHIDMouse|^4dKhfNP"
      "TRRO4+6T0icXCWGng==|^5dKhfNPTRRO4+6T0icXCWGng==|^Hd6ua6I2d3PWeDavbn2WIcs99Y9CnqRAvrovPmQzngRhg=|^6sPrimary|^"
      "7t^I{=com.apple.iokit.IOHIDSystem|s1.1|=com.apple.kpi.iokit|s10.0.0d2|=com.apple.kpi.libkern|s10.0.0d2|=com."
      "apple.kpi.mach|s10.0.0d2|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?id34|^@i21e8|^Aid34|^Ci0|" },
    { "com.apple.driver.AppleBluetoothHIDMouse", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleBluetoothHIDMouse|^FsKEXT|^3s199|^Gs1.0.0|^Ds/System/Library"
      "/Extensions/AppleHIDMouse.kext/Contents/PlugIns/AppleBluetoothHIDMouse.kext|^Es/System/Library/Extensions/Ap"
      "pleHIDMouse.kext/Contents/PlugIns/AppleBluetoothHIDMouse.kext/Contents/MacOS/AppleBluetoothHIDMouse|^4dy0FUg"
      "rAyNrObSW4wlfuY3w==|^5dy0FUgrAyNrObSW4wlfuY3w==|^HdlIPoj2FIUGo1/m/D5pFAwb3f5r+uj6Y8kLG++Ls0KoU=|^6sPrimary|^"
      "7t^I{=com.apple.driver.AppleHIDMouse|s1.1.9|=com.apple.driver.IOBluetoothHIDDriver|s1.7.3|=com.apple.iokit.I"
      "OHIDFamily|s1.6.0|=com.apple.kpi.iokit|s10.0.0d2|=com.apple.kpi.libkern|s10.0.0d2|=com.apple.kpi.mach|s10.0."
      "0d2|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?ib44|^@i1ac0|^Aib44|^Ci0|" },
    { "com.apple.driver.AppleUSBHIDMouse", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleUSBHIDMouse|^FsKEXT|^3s199|^Gs1.0.0|^Ds/System/Library/Exten"
      "sions/AppleHIDMouse.kext/Contents/PlugIns/AppleUSBHIDMouse.kext|^Es/System/Library/Extensions/AppleHIDMouse."
      "kext/Contents/PlugIns/AppleUSBHIDMouse.kext/Contents/MacOS/AppleUSBHIDMouse|^4d1wUEHE6XN0GPSyB9qPqZXw==|^5d1"
      "wUEHE6XN0GPSyB9qPqZXw==|^HdgkTA7VdyD3AeJFIosvlY4hNYgj3UD3rBztpYBCuCtXo=|^6sPrimary|^7t^I{=com.apple.driver.A"
      "ppleHIDMouse|s1.1.9|=com.apple.driver.usb.IOUSBHostHIDDevice|s1.0|=com.apple.iokit.IOHIDFamily|s1.6.0|=com.a"
      "pple.iokit.IOUSBHostFamily|s1.0.1|=com.apple.kpi.iokit|s10.0.0d2|=com.apple.kpi.libkern|s10.0.0d2|=com.apple"
      ".kpi.mach|s10.0.0d2|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?ib31|^@i18f0|^Aib31|^Ci0|" },
    { "com.apple.driver.AppleHIDTransport", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleHIDTransport|^FsKEXT|^3s9420.5|^Gs1.0|^Ds/System/Library/Ext"
      "ensions/AppleHIDTransport.kext|^Es/System/Library/Extensions/AppleHIDTransport.kext/Contents/MacOS/AppleHIDT"
      "ransport|^4dewJaugC6NeiOy0pPaY+jGw==|^5dewJaugC6NeiOy0pPaY+jGw==|^Hdcp2GiQ0N1VYsaEllhtI+tFkOF6aO+HdIcE9Uv+pe"
      "R20=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleInputDeviceSupport|s1"
      ".0|=com.apple.driver.AppleSMC|s1.0|=com.apple.driver.AppleSPU|s1.0|=com.apple.iokit.IOHIDFamily|s1.4|=com.ap"
      "ple.kpi.bsd|s11.0|=com.apple.kpi.iokit|s11.0|=com.apple.kpi.libkern|s11.0|=com.apple.kpi.mach|s11.0|=com.app"
      "le.kpi.private|s11.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?id428|^@i7d02c|^Aid428|^Ci0|" },
    { "com.apple.driver.AppleHIDTransportFIFO", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleHIDTransportFIFO|^FsKEXT|^3s9420.5|^Gs1.0|^Ds/System/Library"
      "/Extensions/AppleHIDTransport.kext/Contents/PlugIns/AppleHIDTransportFIFO.kext|^Es/System/Library/Extensions"
      "/AppleHIDTransport.kext/Contents/PlugIns/AppleHIDTransportFIFO.kext/Contents/MacOS/AppleHIDTransportFIFO|^4d"
      "m8oidB2mOYO3X2xyhS33LA==|^5dm8oidB2mOYO3X2xyhS33LA==|^HdDLA4SEZ+reFKSqC3RSe29cHNzdZ3o08dJ6T654BhCqY=|^6sPrim"
      "ary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleDockChannel|s1.0|=com.apple.drive"
      "r.AppleHIDTransport|s1.0|=com.apple.driver.AppleHIDTransportSCMCommon|s1.0|=com.apple.driver.AppleInputDevic"
      "eSupport|s1.0|=com.apple.driver.IOSlaveProcessor|s1.0.0|=com.apple.driver.RTBuddy|s1.0.0|=com.apple.kpi.bsd|"
      "s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s"
      "8.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i321b|^@i14804|^Ai321b|^Ci0|" },
    { "com.apple.driver.AppleHIDTransportSCMCommon", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleHIDTransportSCMCommon|^FsKEXT|^3s9420.5|^Gs1.0|^Ds/System/Li"
      "brary/Extensions/AppleHIDTransport.kext/Contents/PlugIns/AppleHIDTransportSCMCommon.kext|^Es/System/Library/"
      "Extensions/AppleHIDTransport.kext/Contents/PlugIns/AppleHIDTransportSCMCommon.kext/Contents/MacOS/AppleHIDTr"
      "ansportSCMCommon|^4dsBNXv+rPPnKSQfCVI0JVCg==|^5dsBNXv+rPPnKSQfCVI0JVCg==|^HdGEd91VMY4fHO/B6kV1Q4Xjbxy0QbdEyh"
      "yRae5YW72nc=|^6sPrimary|^7t^I{=com.apple.driver.AppleA7IOP|s1.0.0|=com.apple.driver.AppleARMPlatform|s1.0.0|"
      "=com.apple.driver.AppleHIDTransport|s1.0|=com.apple.driver.AppleInputDeviceSupport|s1.0|=com.apple.driver.IO"
      "SlaveProcessor|s1.0.0|=com.apple.driver.RTBuddy|s1.0.0|=com.apple.kpi.bsd|s14.0|=com.apple.kpi.iokit|s14.0|="
      "com.apple.kpi.libkern|s14.0|=com.apple.kpi.mach|s14.0|=com.apple.kpi.private|s22.0|}^8f^9f^:t^;f^<i0|^=l0|^>"
      "l0|^?id33|^@i49d4|^Aid33|^Ci0|" },
    { "com.apple.driver.AppleHIDTransportSPI", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleHIDTransportSPI|^FsKEXT|^3s9420.5|^Gs1.0|^Ds/System/Library/"
      "Extensions/AppleHIDTransport.kext/Contents/PlugIns/AppleHIDTransportSPI.kext|^Es/System/Library/Extensions/A"
      "ppleHIDTransport.kext/Contents/PlugIns/AppleHIDTransportSPI.kext/Contents/MacOS/AppleHIDTransportSPI|^4dR3GO"
      "grpCNNSFNS9Xn/AKpA==|^5dR3GOgrpCNNSFNS9Xn/AKpA==|^HdgJ2a/43Jt+Yo3H6EmnfRIhvcF4iTliY/15umYjRCtEA=|^6sPrimary|"
      "^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleHIDTransport|s1.0|=com.apple.driver.A"
      "ppleInputDeviceSupport|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=c"
      "om.apple.kpi.mach|s8.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i87eb|^@i3fa7c|^Ai87eb|^Ci0|" },
    { "com.apple.driver.AppleHPM", 171, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleHPM|^FsKEXT|^3s3.4.4|^Gs1.0.8|^Ds/System/Library/Extensions/"
      "AppleHPM.kext|^Es/System/Library/Extensions/AppleHPM.kext/Contents/MacOS/AppleHPM|^4dq4Upy2CGNpa7Ptd637sEHg="
      "=|^5dq4Upy2CGNpa7Ptd637sEHg==|^Hdqopo2TlgT+ecg/HZKQBFEcyv40+Z5e2Oy91D96uuT4I=|^6sPrimary|^7t^I{=com.apple.dr"
      "iver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleSMC|s1|=com.apple.iokit.IOAVFamily|s1.0.0|=com.apple.iok"
      "it.IOAccessoryManager|s1.0.0|=com.apple.iokit.IODisplayPortFamily|s1.0.0|=com.apple.iokit.IOPortFamily|s1.0|"
      "=com.apple.iokit.IOThunderboltFamily|s1.0.0|=com.apple.kpi.bsd|s9.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.k"
      "pi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|=com.apple.kpi.private|s8.0.0b1|=com.apple.kpi.unsupported|s8.0"
      "|}^8f^9f^:t^;t^<iab|^=l0|^>l0|^?i140d0|^@i581fc|^Ai140d0|^J[i9|i8|i7|i6|i5|i3|i5b|i43|i6b|i3d|i23|i40|i1c|]^"
      "B[MAppleHPMIECS|AppleHPM|0|MAppleHPMInterfaceType1|AppleHPMInterface|0|MAppleHPMInterfaceType17|AppleHPMInte"
      "rfaceType10|0|MAppleHPMARMI2C|AppleHPMARM|2|MAppleHPMBusController|IOService|1|MAppleHPMCommandGate|IOComman"
      "dGate|3|MAppleHPMDeviceHALType4|AppleHPMDeviceHAL|0|MAppleHPMDevice|IOService|2|MAppleHPMAIDType1|IOPortAIDC"
      "ontroller|0|MAppleHPMBusDevice|IOService|2|MAppleHPMInterfaceType10|AppleHPMInterface|0|MAppleHPMInterfaceTy"
      "pe16|AppleHPMInterfaceType10|0|MAppleHPMUserClient|IOUserClient|2|MAppleTCControllerSingleTransport|AppleTCC"
      "ontroller|0|MAppleTCControllerType15|AppleTCControllerType11|0|MAppleHPMLDCMType2|AppleHPMLDCM|0|MAppleHPMDe"
      "viceHALType5|AppleHPMDeviceHALType3|0|MAppleHPMDeviceHALType2|AppleHPMDeviceHAL|0|MAppleHPMLDCMType3|AppleHP"
      "MLDCM|0|MAppleHPMLDCM|IOPortFeatureLDCM|0|MAppleHPMInterface|AppleTCController|0|MAppleHPMInterfaceType14|Ap"
      "pleHPMInterfaceType10|0|MAppleTCControllerType12|AppleTCControllerType10|0|MAppleHPMARMSPMI|AppleHPMARM|0|MA"
      "ppleTCControllerType10|AppleTCController|2|MAppleHCPM|AppleHPM|0|MAppleTCControllerType14|AppleTCControllerT"
      "ype10|0|MAppleHPMInterfaceType18|AppleHPMInterfaceType10|0|MAppleTCControllerType2|AppleTCControllerType1|0|"
      "MAppleHPMInterfaceType15|AppleHPMInterfaceType10|0|MAppleHPMInterfaceType3|AppleHPMInterfaceType1|0|MAppleTC"
      "Controller|IOAccessoryManagerUSBC|1|MAppleHPMARM|AppleHPMEmbedded|1|MAppleTCControllerType11|AppleTCControll"
      "er|0|MAppleHPMInterfaceType11|AppleHPMInterface|0|MAppleHPMDeviceHALType3|AppleHPMDeviceHAL|0|MAppleTCContro"
      "llerType1|AppleTCController|0|MAppleHPMDeviceHAL|AppleHPMDevice|0|MAppleHPM|IOService|1|MAppleHPMEmbedded|Ap"
      "pleHPM|1|MAppleTCControllerAssignableTransport|AppleTCController|0|]^Ci1|" },
    { "com.apple.driver.AppleIISController", 31, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleIISController|^FsKEXT|^3s540.4|^Gs1.0.0|^Ds/System/Library/E"
      "xtensions/AppleIISController.kext|^Es/System/Library/Extensions/AppleIISController.kext/Contents/MacOS/Apple"
      "IISController|^4ds6A6VGLgPySSs2UlY/msoA==|^5ds6A6VGLgPySSs2UlY/msoA==|^Hd/x9oUyxk0YvohtGuq7ygIfvzlHYEQ91ecCg"
      "Or3QlkKY=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi."
      "iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.u"
      "nsupported|s8.0|}^8f^9f^:t^;t^<i1f|^=l0|^>l0|^?i106c|^@i6fc0|^Ai106c|^J[i9|i8|i7|i6|i5|i3|i1c|]^B[MAppleARMI"
      "ISController|IOService|1|MAppleARMIISDevice|IOService|4|MAppleARMIISCommand|IODMACommand|40|MAppleARMFunctio"
      "nIISRoute|AppleARMFunction|5|MAppleARMFunctionIISActive|AppleARMFunction|0|MAppleARMIISSwitch|IOService|1|]^"
      "Ci6|" },
    { "com.apple.driver.AppleIPAppender", 53, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleIPAppender|^FsKEXT|^3s1.0|^Gs1.0|^Ds/System/Library/Extensio"
      "ns/AppleIPAppender.kext|^Es/System/Library/Extensions/AppleIPAppender.kext/Contents/MacOS/AppleIPAppender|^4"
      "ddweRkuyAP+6EQ+pnMlY/FQ==|^5ddweRkuyAP+6EQ+pnMlY/FQ==|^HdjRjDxMombzUMbENu8Un/5ocT5AXtHoDuZUdH+OKzk4U=|^6sPri"
      "mary|^7t^I{=com.apple.iokit.IONetworkingFamily|s1.4.3|=com.apple.iokit.IOSkywalkFamily|s1.0|=com.apple.kpi.b"
      "sd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.privat"
      "e|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i35|^=l0|^>l0|^?id30|^@i567c|^Aid30|^J[i9|i8|i7|i6|i5|"
      "i3|i34|i32|]^B[MAppleIPDormancyHandler|OSObject|1|MAppleIPAppenderUserClient|IOUserClient|0|MAppleIPAppender"
      "|IOService|1|]^Ci0|" },
    { "com.apple.security.AppleImage4", 18, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.security.AppleImage4|^FsKEXT|^3s7.0.0|^Gs3.0.0|^Ds/System/Library/Extens"
      "ions/AppleImage4.kext|^Es/System/Library/Extensions/AppleImage4.kext/Contents/MacOS/AppleImage4|^4dCLOmgCnXN"
      "8aBqsYaO0nIHw==|^5dCLOmgCnXN8aBqsYaO0nIHw==|^Hdg8Th6kOe5rzoTO0ngw20fQJfAJy7hBLu3eq9Zhk/8xU=|^6sPrimary|^7t^I"
      "{=com.apple.iokit.IOCryptoAcceleratorFamily|s1.0.0|=com.apple.kec.corecrypto|s1.0.0|=com.apple.kext.CoreTrus"
      "t|s1.0.0|=com.apple.kpi.bsd|s18.0.0|=com.apple.kpi.dsep|s21.0.0|=com.apple.kpi.iokit|s18.0.0|=com.apple.kpi."
      "libkern|s18.0.0|=com.apple.kpi.mach|s18.0.0|=com.apple.kpi.private|s18.0.0|=com.apple.kpi.unsupported|s18.0."
      "0|}^8f^9f^:t^;t^<i12|^=l0|^>l0|^?i1110b|^@i240a0|^Ai1110b|^J[i9|i8|i7|i6|i5|i4|i3|i11|ia|i10|]^B[MAppleImage"
      "4|IOService|1|MAppleImage4UserClient|IOUserClient|2|]^Ci3|" },
    { "com.apple.driver.AppleInputDeviceSupport", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleInputDeviceSupport|^FsKEXT|^3s9420.5|^Gs1.0|^Ds/System/Libra"
      "ry/Extensions/AppleInputDeviceSupport.kext|^Es/System/Library/Extensions/AppleInputDeviceSupport.kext/Conten"
      "ts/MacOS/AppleInputDeviceSupport|^4d58akyfAjNjS3xoDfsBDzyQ==|^5d58akyfAjNjS3xoDfsBDzyQ==|^HdB69Eia7Q9uGpFI+y"
      "zaBe6jjM242OiQgLT7EhGg2GOWg=|^6sPrimary|^7t^I{=com.apple.driver.AppleFirmwareUpdateKext|s1.0.0|=com.apple.dr"
      "iver.IOSlaveProcessor|s1.0.0|=com.apple.iokit.CoreAnalyticsFamily|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple.kp"
      "i.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|}^8f^9f^:t^;f^"
      "<i0|^=l0|^>l0|^?i2d0a|^@i185c4|^Ai2d0a|^Ci0|" },
    { "com.apple.driver.AppleInterruptControllerV2", 131, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleInterruptControllerV2|^FsKEXT|^3s1.0.0d1|^Ds/System/Library/"
      "Extensions/AppleInterruptControllerV2.kext|^Es/System/Library/Extensions/AppleInterruptControllerV2.kext/Con"
      "tents/MacOS/AppleInterruptControllerV2|^4dkyomGd1oNaufzMU7tbP3Hg==|^5dkyomGd1oNaufzMU7tbP3Hg==|^HdMhCwjmUnYx"
      "VNy/Xd0A/j+mbYt1z9QMVeTyISMSlUTSE=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.kpi"
      ".bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.priv"
      "ate|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i83|^=l0|^>l0|^?ic8c|^@i27c0|^Aic8c|^J[i9|i8|i7|i6|i"
      "5|i3|i1c|]^B[MAppleInterruptControllerV2|IOInterruptController|1|MAICInterruptTimestampFunction|AppleARMFunc"
      "tionEventTimestamp|1|]^Ci0|" },
    { "com.apple.driver.AppleJPEGDriver", 116, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleJPEGDriver|^FsKEXT|^3s7.7.9|^Ds/System/Library/Extensions/Ap"
      "pleJPEGDriver.kext|^Es/System/Library/Extensions/AppleJPEGDriver.kext/Contents/MacOS/AppleJPEGDriver|^4dRFMC"
      "E2FgPbSZh7x2vL5CPQ==|^5dRFMCE2FgPbSZh7x2vL5CPQ==|^Hd1HTW+ZIns+oa0Zyo/bHkMWSdpMMxDM82fhhXLUko9f0=|^6sPrimary|"
      "^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.iokit.CoreAnalyticsFamily|s1.0.0|=com.apple.iokit"
      ".IOSurface|s52.6.0|=com.apple.kpi.bsd|s8.2.2|=com.apple.kpi.iokit|s8.2.2|=com.apple.kpi.libkern|s8.2.2|=com."
      "apple.kpi.mach|s8.2.2|=com.apple.kpi.private|s22.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i74|^=l0|^"
      ">l0|^?iee0c|^@i277ec|^Aiee0c|^J[i9|i8|i7|i6|i5|i3|i24|i13|i1c|]^B[MAppleJPEGWrapperControlV14|OSObject|0|MRa"
      "dishFunctions|OSObject|0|MAppleJPEGDriver|IOService|1|MTulipaFunctions|OSObject|0|MDaisyFunctions|OSObject|0"
      "|MBellisFunctions|OSObject|0|MIxoraFunctions|OSObject|0|MBorageFunctions|OSObject|0|MDandelionFunctions|OSOb"
      "ject|0|MAppleJPEGDriverUserClient|IOUserClient2022|0|MDahliaFunctions|OSObject|2|MAppleJPEGHal|OSObject|2|MK"
      "opsiaFunctions|OSObject|0|MPhloxFunctions|OSObject|0|MAppleJPEGWrapperControlV11|OSObject|2|MAppleJPEGWrappe"
      "rControlV8|OSObject|0|MSalviaFunctions|OSObject|0|MStockFunctions|OSObject|0|MHibiscusFunctions|OSObject|0|M"
      "AppleJPEGWrapperControlLegacy|OSObject|0|MLegacyFunctions|OSObject|0|]^Ci0|" },
    { "com.apple.driver.AppleLMBacklight", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleLMBacklight|^FsKEXT|^3s1|^Ds/System/Library/Extensions/Apple"
      "LMBacklight.kext|^Es/System/Library/Extensions/AppleLMBacklight.kext/Contents/MacOS/AppleLMBacklight|^4dFBAS"
      "zxAYMiikmTiVR5R/PA==|^5dFBASzxAYMiikmTiVR5R/PA==|^HdsSXXUG5brpH7TpWgIQnf6uX1OhDUg5gq1gi+ZUBmDLk=|^6sPrimary|"
      "^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple"
      ".kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^"
      "9f^:t^;f^<i0|^=l0|^>l0|^?iaef|^@i2af8|^Aiaef|^Ci0|" },
    { "com.apple.driver.AppleLSIFusionMPT", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleLSIFusionMPT|^FsKEXT|^3s3.8.0|^Ds/System/Library/Extensions/"
      "AppleLSIFusionMPT.kext|^Es/System/Library/Extensions/AppleLSIFusionMPT.kext/Contents/MacOS/AppleLSIFusionMPT"
      "|^4drPnCBRRGOy+QfM/X6yVwvQ==|^5drPnCBRRGOy+QfM/X6yVwvQ==|^Hdp298CuxrTvpSxvnqpb3JjrQ67TWU258+kAp5xXVH0Is=|^6s"
      "Primary|^7t^I{=com.apple.iokit.IOPCIFamily|s1.0.0|=com.apple.iokit.IOSCSIParallelFamily|s1.3.7|=com.apple.kp"
      "i.bsd|s8.0.0|=com.apple.kpi.iokit|s8.0.0|=com.apple.kpi.libkern|s8.0.0|=com.apple.kpi.mach|s8.0.0|}^8f^9f^:t"
      "^;f^<i0|^=l0|^>l0|^?i3cf0|^@i14c78|^Ai3cf0|^Ci0|" },
    { "com.apple.driver.AppleLockdownMode", 54, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleLockdownMode|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Extens"
      "ions/AppleLockdownMode.kext|^Es/System/Library/Extensions/AppleLockdownMode.kext/Contents/MacOS/AppleLockdow"
      "nMode|^4djgCLY0exN/iIiE68AOrpWw==|^5djgCLY0exN/iIiE68AOrpWw==|^HdLzM8MfakGXl93P+mO04+J1lEKyzahvef1tOPKMkDnW4"
      "=|^6sPrimary|^7t^I{=com.apple.driver.AppleCredentialManager|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.ioki"
      "t|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsup"
      "ported|s8.0|}^8f^9f^:t^;t^<i36|^=l0|^>l0|^?i519e|^@i15010|^Ai519e|^J[i9|i8|i7|i6|i5|i3|i2c|]^B[MAppleLockdow"
      "nMode|IOService|1|]^Ci0|" },
    { "com.apple.driver.AppleM2ScalerCSCDriver", 124, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleM2ScalerCSCDriver|^FsKEXT|^3s265.0.0|^Gs1.0|^Ds/System/Libra"
      "ry/Extensions/AppleM2ScalerCSC.kext|^Es/System/Library/Extensions/AppleM2ScalerCSC.kext/Contents/MacOS/Apple"
      "M2ScalerCSC|^4d/2yDptvAPfOvWiP4KmfIaw==|^5d/2yDptvAPfOvWiP4KmfIaw==|^HdMd1ENSa+XBHkRPqnZkPLEVrNZQM/a/zQB6cVF"
      "8UCuqY=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.IODARTFamily|s1.0|=com."
      "apple.iokit.CoreAnalyticsFamily|s1.0|=com.apple.iokit.IOSurface|s52.7.0|=com.apple.kpi.bsd|s8.4.1|=com.apple"
      ".kpi.iokit|s8.4.1|=com.apple.kpi.libkern|s8.4.1|=com.apple.kpi.mach|s8.4.1|=com.apple.kpi.private|s8.0.0b1|="
      "com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i7c|^=l0|^>l0|^?ib1775|^@i105154|^Aib1775|^J[i9|i8|i7|i6|i5|i3"
      "|i24|i13|i2a|i1c|]^B[MMSR23ChromaDownsampleFilter|AppleM2ScalerCSCDriverFilters|0|MIosaInternalPipeMSR23|Ios"
      "aInternalPipeMSR15|0|MIosaFilmGrainControl|IosaPipeControl|0|MIosaFirmwareControlMSR23Dv|IosaFirmwareControl"
      "MSR23|0|MIosaPowerManagerMSR26|IosaPowerManagerMSR23|0|MIosaFilmGrainControlMSR16|IosaFilmGrainControl|0|MIo"
      "saFilmGrainPipeUnitMSR16|IosaPipeUnit|0|MMailBoxMSR23|MailBox|0|MIosaDPEControlMSR22|IosaDPEControlMSR21|0|M"
      "IosaDPEControl|AppleM2ScalerCSCHalControl|1|MIosaDPEControlMSR8|IosaDPEControl|1|MIosaTunableControlMSR25|Io"
      "saTunableControlMSR23|0|MIosaDPEControlMSR11|IosaDPEControlMSR10|1|MIosaPrescalerControlMSR8|IosaPrescalerCo"
      "ntrol|1|MAppleM2ScalerCSCHalMSR21|AppleM2ScalerCSCHalMSR20|0|MM2ScalerSrcDestCfgControlMSR23|M2ScalerSrcDest"
      "CfgControlMSR20|0|MM2ScalerSrcDestCfgControlMSR9|M2ScalerSrcDestCfgControlMSR8|0|MIosaWdmaControl|IosaPipeCo"
      "ntrol|1|MIosaWdmaPipeUnit|IosaPipeUnit|0|MIosaPixelAveragingPipeUnitMSR6|IosaPipeUnit|0|MM2ScalerScalingASEC"
      "ontrolMSR20|M2ScalerScalingASEControlMSR10|0|MAppleM2ScalerCSCHalMSR9|AppleM2ScalerCSCHalMSR8|0|MStatusDescr"
      "iptorRingMSR23|StatusDescriptorRing|0|MAppleM2ScalerCSCHalMSR10j|AppleM2ScalerCSCHalMSR10|0|MDitherControlMS"
      "R8|DitherControlMSR7|1|MIosaRdmaControlMSR6|IosaRdmaControl|1|MIosaTunableControlMSR24|IosaTunableControlMSR"
      "23|0|MIosaFirmwareControlMSR26Rtk|IosaFirmwareControlMSR23Rtk|0|MIosaInternalPipeMSR8|IosaInternalPipeMSR7|1"
      "|MIosaDPEControlMSR26|IosaDPEControlMSR22|0|MIORegFlex|OSObject|1|MApiodmaRegStream|RegStream|1|MM2ScalerSrc"
      "DestCfgControlMSR10j|M2ScalerSrcDestCfgControlMSR10|1|MMSR23BackwardsCompatibleFilter|MSR23DefaultFilter|0|M"
      "M2ScalerCSCColorConversionControlMSR23|M2ScalerCSCColorConversionControlMSR15|0|MIosaChromaDownsamplePipeUni"
      "tMSR23|IosaChromaDownsamplePipeUnit|0|MM2ScalerSrcDestCfgControlMSR13|M2ScalerSrcDestCfgControlMSR10j|1|MIos"
      "aChannelConfig|OSObject|0|MIosaPowerManagerMSR27|IosaPowerManagerMSR23|0|MIosaDPEControlMSR20|IosaDPEControl"
      "MSR16|0|MIosaColorManagerMSR10|IosaColorManagerMSR8|1|MIosaRdmaControlMSR8|IosaRdmaControlMSR6|1|MAppleM2Sca"
      "lerCSCHalMSR27|AppleM2ScalerCSCHalMSR25|0|MIosaInternalPipeMSR|IosaInternalPipe|1|MIosaInternalPipeMSR6|Iosa"
      "InternalPipeMSR|1|MDitherControlMSR23|DitherControlMSR8|0|MM2ScalerCSCColorConversionControlMSR10|M2ScalerCS"
      "CColorConversionControlMSR8|1|MIosaInternalPipeMSR15|IosaInternalPipeMSR10|0|MIosaRdmaControlMSR10|IosaRdmaC"
      "ontrolMSR8|1|MIosaColorManagerMSR8|IosaColorManagerMSR7|1|MMSR23CurvatureLUT|OSObject|0|MIosaTunableControlM"
      "SR26|IosaTunableControlMSR23|0|MM2ScalerCSCColorConversionControlMSR8|M2ScalerCSCColorConversionControlMSR7|"
      "1|MIosaRdmaControlMSR15|IosaRdmaControlMSR11|0|MIosaPrescalerControl|IosaPipeControl|1|MIosaChromaUpsamplePi"
      "peUnit|IosaPipeUnit|0|MIosaPrescaler3x3PipeUnit|IosaPipeUnit|0|MIosaPowerManagerMSR20|IosaPowerManagerMSR|0|"
      "MModularDefaultFilter|AppleM2ScalerCSCDriverFilters|2|MM2ScalerSrcDestCfgControlMSR22|M2ScalerSrcDestCfgCont"
      "rolMSR20|0|MIosaFirmwareControl|AppleM2ScalerCSCHalControl|0|MIosaFirmwareControlMSR23|IosaFirmwareControl|0"
      "|MAppleM2ScalerCSCHalMSR11|AppleM2ScalerCSCHalMSR10|1|MAppleM2ScalerCSCHalMSR8|AppleM2ScalerCSCHalMSR7|1|MIo"
      "saRdmaControl|IosaPipeControl|1|MIosaRdmaPipeUnit|IosaPipeUnit|0|MIosaReshapePipeUnit|IosaPipeUnit|0|MIosaTi"
      "ledCompressedMemMSR8|IosaTiledCompressedMemMSR7|1|MAppleM2ScalerCSCHalMSR13|AppleM2ScalerCSCHalMSR11|1|MM2Sc"
      "alerSrcDestCfgControlMSR8|M2ScalerSrcDestCfgControlMSR7|1|MMailBoxMSR26|MailBox|0|MIosaWdmaControlMSR25|Iosa"
      "WdmaControlMSR23|0|MBlockDescriptorRegStream|RegStream|0|MAppleM2ScalerCSCHalControl|OSObject|7|MM2ScalerSrc"
      "DestCfgControlMSR17|M2ScalerSrcDestCfgControlMSR15|0|MSpillBuffer|OSObject|0|MFrameDescriptorRingMSR23|Frame"
      "DescriptorRing|0|MIosaColorManager|AppleM2ScalerCSCHalControl|1|MIosaColorManagerMSR4|IosaColorManagerMSR2|1"
      "|MAppleM2ScalerCSCHalMSR2|AppleM2ScalerCSCHalMSR|1|MAppleM2ScalerCSCHalMSR10|AppleM2ScalerCSCHalMSR8|1|MIOSu"
      "rfaceAcceleratorClient|IOUserClient|0|MIosaColorManagerMSR23|IosaColorManagerMSR20|0|MIosaTiledCompressedMem"
      "MSR13|IosaTiledCompressedMemMSR8|1|MIosaInternalPipeMSR7|IosaInternalPipeMSR6|1|MM2ScalerScalingControlMSR10"
      "|M2ScalerScalingControlMSR8|1|MAppleM2ScalerCSCHalMSR7|AppleM2ScalerCSCHalMSR6|1|MIosaDPEControlMSR17|IosaDP"
      "EControlMSR16|0|MIosaTiledCompressedMem|AppleM2ScalerCSCHalControl|1|MIosaFirmwareControlMSR24Rtk|IosaFirmwa"
      "reControlMSR23Rtk|0|MM2ScalerSrcDestCfgControlMSR6|M2ScalerSrcDestCfgControlMSR5|1|MAppleM2ScalerCSCHalMSR23"
      "|AppleM2ScalerCSCHalMSR20|0|MIosaPrescalerControlMSR9|IosaPrescalerControl|0|MIosaChromaUpsamplePipeUnitMSR9"
      "|IosaPipeUnit|0|MIosaPrescaler3x3PipeUnitMSR9|IosaPrescaler3x3PipeUnit|0|MBlockDescriptorRegStreamMSR23|Bloc"
      "kDescriptorRegStream|0|MIosaDPEControlMSR27|IosaDPEControlMSR23|0|MIosaFirmwareControlMSR25Rtk|IosaFirmwareC"
      "ontrolMSR23Rtk|0|MRegStream|OSObject|1|MAppleM2ScalerCSCHalMSR24|AppleM2ScalerCSCHalMSR23|0|MIosaTunableCont"
      "rol|AppleM2ScalerCSCHalControl|0|MIosaTunableControlMSR22|IosaTunableControl|0|MAppleM2ScalerCSCHalMSR25|App"
      "leM2ScalerCSCHalMSR23|0|MIosaWdmaControlMSR10|IosaWdmaControl|1|MDitherControlMSR7|DitherControlMSR|1|MApple"
      "M2ScalerCSCHal|OSObject|1|MIosaColorManagerMSR2|IosaColorManager|1|MAppleM2ScalerCSCHalMSR20|AppleM2ScalerCS"
      "CHalMSR16|0|MM2ScalerCSCColorConversionControlMSR7|M2ScalerCSCColorConversionControlMSR4|1|MIosaFirmwareCont"
      "rolMSR23Rtk|IosaFirmwareControlMSR23|0|MDisplayScalerFilter|AppleM2ScalerCSCDriverFilters|0|MIosaDPEControlM"
      "SR23|IosaDPEControlMSR22|0|MPerfControlClient|OSObject|1|MRingBuffer|OSObject|0|MIosaColorManagerMSR9|IosaCo"
      "lorManagerMSR8|0|MAppleM2ScalerCSCDriver|IOService|1|MM2ScalerScalingASEControl|IosaPipeControl|1|MIosaDirec"
      "tionalScalingPipeUnit|IosaPipeUnit|0|MIosaEnhancementPipeUnit|IosaPipeUnit|0|MIosaEnhancementPipeUnitMSR9|Io"
      "saPipeUnit|0|MM2ScalerScalingControl|IosaPipeControl|1|MIosaDegammaPipeUnit|IosaPipeUnit|0|MIosaRegammaPipeU"
      "nit|IosaPipeUnit|0|MIosaPolyphaseScalingPipeUnit|IosaPipeUnit|0|MIosaDPEControlMSR16|IosaDPEControlMSR11|0|M"
      "IosaWdmaControlMSR23|IosaWdmaControlMSR11|0|MIosaWdmaPipeUnitMSR23|IosaWdmaPipeUnit|0|MIosaColorManagerMSR10"
      "j|IosaColorManagerMSR10|0|MAppleM2ScalerCSCHalMSR|AppleM2ScalerCSCHal|1|MM2ScalerSrcDestCfgControlMSR24|M2Sc"
      "alerSrcDestCfgControlMSR23|0|MIosaRdmaControlMSR23|IosaRdmaControlMSR20|0|MIosaRdmaPipeUnitMSR23|IosaRdmaPip"
      "eUnit|0|MIosaRdmaControlMSR18|IosaRdmaControlMSR15|0|MIosaRdmaControlMSR20|IosaRdmaControlMSR15|0|MFrameDesc"
      "riptorRing|RingBuffer|0|MAppleM2ScalerCSCHalMSR4|AppleM2ScalerCSCHalMSR2|1|MM2ScalerScalingControlMSR23|M2Sc"
      "alerScalingControlMSR15|0|MIosaPolyphaseScalingPipeUnitMSR23|IosaPolyphaseScalingPipeUnit|0|MIosaDegammaPipe"
      "UnitMSR23|IosaDegammaPipeUnit|0|MMSR23DefaultFilter|AppleM2ScalerCSCDriverFilters|0|MIosaPipe|OSObject|0|MIo"
      "saPipeUnit|OSObject|0|MIosaPipeControl|AppleM2ScalerCSCHalControl|7|MAppleM2ScalerCSCHalMSR6|AppleM2ScalerCS"
      "CHalMSR4|1|MDitherControl|AppleM2ScalerCSCHalControl|1|MDitherControlMSR|DitherControl|1|MIosaConvertPipeUni"
      "t|IosaPipeUnit|0|MIosaRevertPipeUnit|IosaPipeUnit|0|MIosaInternalPipe|IosaPipeControl|1|MIosaPowerManagerMSR"
      "|IosaPowerManager|1|MM2ScalerCSCColorConversionControlMSR4|M2ScalerCSCColorConversionControlMSR|1|MIosaColor"
      "ManagerMSR18|IosaColorManagerMSR15|0|MM2ScalerSrcDestCfgControlMSR20|M2ScalerSrcDestCfgControlMSR19|0|MM2Sca"
      "lerScalingASEControlMSR23|M2ScalerScalingASEControlMSR20|0|MIosaDirectionalScalingPipeUnitMSR23|IosaDirectio"
      "nalScalingPipeUnit|0|MIosaEnhancementPipeUnitMSR23|IosaEnhancementPipeUnit|0|MM2ScalerScalingControlMSR7|M2S"
      "calerScalingControlMSR6|1|MIosaInternalPipeMSR10|IosaInternalPipeMSR8|1|MIosaFilmGrainControlMSR23|IosaFilmG"
      "rainControlMSR16|0|MM2ScalerScalingControlMSR|M2ScalerScalingControl|1|MAppleM2ScalerCSCHalMSR15|AppleM2Scal"
      "erCSCHalMSR13|0|MM2ScalerScalingControlMSR4|M2ScalerScalingControlMSR|1|MIosaPowerManager|AppleM2ScalerCSCHa"
      "lControl|1|MIosaColorManagerMSR13|IosaColorManagerMSR11|1|MIosaDPEControlMSR19|IosaDPEControlMSR16|0|MDither"
      "ControlMSR4|DitherControlMSR|0|MMailBox|OSObject|0|MM2ScalerCSCColorConversionControlMSR10j|M2ScalerCSCColor"
      "ConversionControlMSR10|1|MM2ScalerSrcDestCfgControlMSR10|M2ScalerSrcDestCfgControlMSR8|1|MIosaFirmwareContro"
      "lMSR27Rtk|IosaFirmwareControlMSR23Rtk|0|MIosaTunableControlMSR27|IosaTunableControlMSR23|0|MM2ScalerScalingC"
      "ontrolMSR6|M2ScalerScalingControlMSR4|1|MIosaTunableControlMSR23|IosaTunableControl|0|MApiodmaRegStreamMSR19"
      "|ApiodmaRegStreamMSR15|0|MStatusDescriptorRing|RingBuffer|0|MIosaTunableControlMSR24d|IosaTunableControlMSR2"
      "3|0|MIosaPrescalerControlMSR23|IosaPrescalerControlMSR8|0|MIosaPrescaler3x3PipeUnitMSR23|IosaPrescaler3x3Pip"
      "eUnit|0|MM2ScalerCSCColorConversionControl|IosaPipeControl|1|MIosaChromaDownsamplePipeUnit|IosaPipeUnit|0|MI"
      "osaCSCPipeUnit|IosaPipeUnit|0|MIosaTiledCompressedMemMSR7|IosaTiledCompressedMem|1|MIosaDPEControlMSR21|Iosa"
      "DPEControlMSR20|0|MAppleM2ScalerCSCHalMSR26|AppleM2ScalerCSCHalMSR25|0|MM2ScalerCSCColorConversionControlMSR"
      "|M2ScalerCSCColorConversionControl|1|MM2ScalerSrcDestCfgControlMSR19|M2ScalerSrcDestCfgControlMSR17|0|MIosaC"
      "olorManagerMSR15|IosaColorManagerMSR13|0|MApiodmaRegStreamMSR11|ApiodmaRegStream|1|MIosaColorManagerMSR5|Ios"
      "aColorManagerMSR4|0|MAppleM2ScalerCSCHalMSR16|AppleM2ScalerCSCHalMSR15|0|MSpillBufferMSR23|SpillBuffer|0|MM2"
      "ScalerSrcDestCfgControl|AppleM2ScalerCSCHalControl|1|MIosaDPEControlMSR10|IosaDPEControlMSR8|1|MIosaAxi2AfCo"
      "ntrol|AppleM2ScalerCSCHalControl|0|MM2ScalerSrcDestCfgControlMSR5|M2ScalerSrcDestCfgControlMSR4|1|MIosaRdmaC"
      "ontrolMSR27|IosaRdmaControlMSR25|0|MM2ScalerCSCRequest|OSObject|0|MIosaRequestPipeUnit|IosaPipeUnit|0|MIosaR"
      "equestPipeUnitMSR23|IosaRequestPipeUnit|0|MIosaColorManagerMSR7|IosaColorManagerMSR4|1|MIosaColorManagerMSR1"
      "6|IosaColorManagerMSR15|0|MIosaWdmaControlMSR11|IosaWdmaControlMSR10|1|MM2ScalerCSCColorConversionControlMSR"
      "15|M2ScalerCSCColorConversionControlMSR10j|0|MIosaRdmaControlMSR11|IosaRdmaControlMSR10|1|MM2ScalerSrcDestCf"
      "gControlMSR15|M2ScalerSrcDestCfgControlMSR13|0|MM2ScalerScalingControlMSR15|M2ScalerScalingControlMSR10|0|MI"
      "osaPremultiplyAlphaMultiplyPipeUnit|IosaPipeUnit|0|MIosaColorManagerMSR20|IosaColorManagerMSR16|0|MM2ScalerS"
      "rcDestCfgControlMSR|M2ScalerSrcDestCfgControl|1|MAppleM2ScalerCSCDriverFilters|OSObject|1|MM2ScalerSrcDestCf"
      "gControlMSR4|M2ScalerSrcDestCfgControlMSR|1|MIosaColorManagerMSR11|IosaColorManagerMSR10|1|MIOAsynchronousSc"
      "heduler|OSObject|0|MM2ScalerScalingControlMSR8|M2ScalerScalingControlMSR7|1|MIosaPowerManagerMSR23|IosaPower"
      "ManagerMSR20|0|MFilmGrainSynthesizer|OSObject|0|MAppleM2ScalerCSCHalMSR22|AppleM2ScalerCSCHalMSR20|0|MAppleM"
      "2ScalerCSCHalMSR18|AppleM2ScalerCSCHalMSR15|0|MM2ScalerScalingControlMSR2|M2ScalerScalingControlMSR|0|MApiod"
      "maRegStreamMSR15|ApiodmaRegStreamMSR11|0|MM2ScalerSrcDestCfgControlMSR2|M2ScalerSrcDestCfgControlMSR|0|MIosa"
      "RdmaControlMSR25|IosaRdmaControlMSR23|0|MM2ScalerSrcDestCfgControlMSR14|M2ScalerSrcDestCfgControlMSR13|0|MM2"
      "ScalerScalingASEControlMSR10|M2ScalerScalingASEControl|1|MIosaDPEControlMSR10j|IosaDPEControlMSR10|0|MM2Scal"
      "erSrcDestCfgControlMSR7|M2ScalerSrcDestCfgControlMSR6|1|]^Ci3|" },
    { "com.apple.driver.AppleM68Buttons", 110, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleM68Buttons|^FsKEXT|^3s1.0.0d1|^Ds/System/Library/Extensions/"
      "AppleM68Buttons.kext|^Es/System/Library/Extensions/AppleM68Buttons.kext/Contents/MacOS/AppleM68Buttons|^4dVa"
      "UYUD3APMmwiyOpN9J6cg==|^5dVaUYUD3APMmwiyOpN9J6cg==|^HdnsCbItzdOcJI744NiUln7BgsGMj3Z/yMqCNGVQzbVzE=|^6sPrimar"
      "y|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.iokit.IOHIDFamily|s1.5|=com.apple.kpi.bsd|s8.0|"
      "=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|="
      "com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i6e|^=l0|^>l0|^?i5eef|^@i1d534|^Ai5eef|^J[i9|i8|i7|i6|i5|i3|i2"
      "6|i1c|]^B[MAppleTimerQueueEventSource|IOTimerEventSource|2|MAppleM68Buttons|AppleEmbeddedHIDEventService|1|M"
      "AppleButtonsDispatchFunction|AppleARMFunction|1|]^Ci0|" },
    { "com.apple.driver.AppleMCA2-T8112", 121, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleMCA2-T8112|^FsKEXT|^3s1040.2|^Gs1.0.0|^Ds/System/Library/Ext"
      "ensions/AppleMCA2_T8112.kext|^Es/System/Library/Extensions/AppleMCA2_T8112.kext/Contents/MacOS/AppleMCA2_T81"
      "12|^4dxg+nbRMLPFqjHpxm7sKu3Q==|^5dxg+nbRMLPFqjHpxm7sKu3Q==|^HdM1sM05tMQu0fzelsHmHopfJXoT82Ze+3smrGI7HQ3/w=|^"
      "6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleAudioClockLibs|s1.0|=com.ap"
      "ple.driver.AppleEmbeddedAudioLibs|s1.0|=com.apple.driver.AppleIISController|s1.0.0|=com.apple.kpi.bsd|s8.0|="
      "com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8."
      "0|}^8f^9f^:t^;t^<i79|^=l0|^>l0|^?i672e|^@i2c31c|^Ai672e|^J[i9|i7|i6|i5|i3|i1f|i78|i1e|i1c|]^B[MAppleLEAPCont"
      "roller|AppleMCA|0|MAppleLEAPController_T8112|AppleLEAPController|0|MAppleMCA|AppleARMIISController|1|MAppleM"
      "CA2Cluster|IOService|1|MAppleMCA2Controller|AppleMCA|1|MAppleMCA2Cluster_T8112|AppleMCA2Cluster|3|MAppleMCA2"
      "Controller_T8112|AppleMCA2Controller|4|MAppleMCA2Fifo|OSObject|4|MAppleMCA2SerDes|OSObject|2|MAppleMCA2Tx|Ap"
      "pleMCA2SerDes|4|MAppleMCA2Rx|AppleMCA2SerDes|4|MAppleMCA2Regs|OSObject|11|MAppleMCA2Switch_Reginfo|OSObject|"
      "3|MAppleMCA2Switch_Selector|AppleMCA2Switch_Reginfo|5|MAppleMCA2Switch_ClockGenSel|AppleMCA2Switch_Selector|"
      "1|MAppleMCA2Switch_SyncGenSel|AppleMCA2Switch_Selector|1|MAppleMCA2Switch_RxSel|AppleMCA2Switch_Selector|1|M"
      "AppleMCA2Switch_TxSel|AppleMCA2Switch_Selector|1|MAppleMCA2Switch_i2sSel|AppleMCA2Switch_Selector|1|MAppleMC"
      "A2Switch_Configurator|AppleMCA2Switch_Reginfo|4|MAppleMCA2Switch_ClockGenCfg|AppleMCA2Switch_Configurator|6|"
      "MAppleMCA2Switch_SyncGenCfg|AppleMCA2Switch_Configurator|6|MAppleMCA2Switch_SerDesCfg|AppleMCA2Switch_Config"
      "urator|2|MAppleMCA2Switch_TxCfg|AppleMCA2Switch_SerDesCfg|c|MAppleMCA2Switch_RxCfg|AppleMCA2Switch_SerDesCfg"
      "|c|MAppleMCA2Switch_i2sCfg|AppleMCA2Switch_Configurator|6|MAppleMCA2Switch_Control|AppleMCA2Switch_Reginfo|4"
      "|MAppleMCA2Switch_ClockGenCtl|AppleMCA2Switch_Control|6|MAppleMCA2Switch_SyncGenCtl|AppleMCA2Switch_Control|"
      "6|MAppleMCA2Switch_TxCtl|AppleMCA2Switch_Control|c|MAppleMCA2Switch_RxCtl|AppleMCA2Switch_Control|c|MAppleAR"
      "MFunctionMCA2Config|AppleARMFunction|3|MAppleMCA2Switch_MCAConfig|OSObject|1|MAppleMCA2SwitchRegs|OSObject|3"
      "|MAppleMCA2DeviceClock|OSObject|6|MAppleMCA2MCLK|OSObject|6|MAppleMCA2MCLKPin|OSObject|6|MAppleMCA2NCO|OSObj"
      "ect|1|MAppleMCA2Switch|AppleARMIISSwitch|1|]^Ci0|" },
    { "com.apple.kext.AppleMatch", 21, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.kext.AppleMatch|^FsKEXT|^3s1.0.0d1|^Gs1.0.0d1|^Ds/System/Library/Extensi"
      "ons/AppleMatch.kext|^Es/System/Library/Extensions/AppleMatch.kext/Contents/MacOS/AppleMatch|^4dPdLAyTZxNyuEn"
      "Cm8SIdptQ==|^5dPdLAyTZxNyuEnCm8SIdptQ==|^HddUiHMYvn25/2mNhpUSkia4ShWMxgMcgVKPO1tVg0wzw=|^6sPrimary|^7t^I{=co"
      "m.apple.kpi.bsd|s8.0.0|=com.apple.kpi.iokit|s7.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.private|s10.0."
      "0d3|}^8f^9f^:t^;t^<i15|^=l0|^>l0|^?i547|^@i23d4|^Ai547|^J[i8|i6|i5|i3|]^Ci2|" },
    { "com.apple.driver.AppleMesaSEPDriver", 239, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleMesaSEPDriver|^FsKEXT|^3s100.99|^Gs1.0.0|^Ds/System/Library/"
      "Extensions/AppleMesaSEPDriver.kext|^Es/System/Library/Extensions/AppleMesaSEPDriver.kext/Contents/MacOS/Appl"
      "eMesaSEPDriver|^4d4BFu6PUCOimitCr+RwNU+g==|^5d4BFu6PUCOimitCr+RwNU+g==|^HdkG7cQFAV8CCx7t+aQtVJbYGhSTbHENvID0"
      "ksTUXWw6U=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleBiometricSensor"
      "|s1.0.0|=com.apple.driver.AppleSEPManager|s1.0.0|=com.apple.driver.AppleSMC|s1.0|=com.apple.driver.AppleTrus"
      "tedAccessory|s1.0.0|=com.apple.driver.IOSlaveProcessor|s1.0.0|=com.apple.iokit.AppleSEPGenericTransfer|s1.0."
      "0|=com.apple.iokit.IOBiometricFamily|s1.0.0|=com.apple.iokit.IOHIDFamily|s1.4|=com.apple.kpi.bsd|s8.0|=com.a"
      "pple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.ap"
      "ple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<ief|^=l0|^>l0|^?i9122|^@i2d4f8|^Ai9122|^J[i9|i8|i7|i6|i5|i3|i26|iee|"
      "id6|i28|id7|i40|i2b|i27|i1c|]^B[MIOMesaCaptureData|OSObject|0|MIOMesaCaptureDataLocal|IOMesaCaptureData|0|MI"
      "OMesaCaptureDataAccessory|IOMesaCaptureData|0|MIOMesaCaptureDataQueue|IOBioArrayQueue|1|MMesaCachedSystemCon"
      "fig|CachedSystemConfig|1|MAppleMesaSEPDriver|AppleMesaSEPDriverInterface|1|MAppleMesaSEPDriverInterface|IOBi"
      "ometricSensorInterface|1|MAppleMesaAccessory|IOService|0|MMesaAccessoryIntReport|OSObject|0|MMesaAccessoryIn"
      "tReportError|MesaAccessoryIntReport|0|MMesaAccessoryIntReportFingerState|MesaAccessoryIntReport|0|MMesaAcces"
      "soryIntReportImage|MesaAccessoryIntReport|0|MMesaAccessoryIntReportImageInfo|MesaAccessoryIntReport|0|MMesaA"
      "ccessoryManager|OSObject|1|]^Ci1|" },
    { "com.apple.driver.AppleMobileApNonce", 86, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleMobileApNonce|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library/Extensi"
      "ons/AppleMobileApNonce.kext|^Es/System/Library/Extensions/AppleMobileApNonce.kext/Contents/MacOS/AppleMobile"
      "ApNonce|^4dadA4yAIsOy+HWAP+wZJmBg==|^5dadA4yAIsOy+HWAP+wZJmBg==|^Hd9PtgfqJrNgKLZPIGIDDElZzeolMPXE3eDMiibZR/X"
      "Cw=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleSEPManager|s1.0.0|=com"
      ".apple.iokit.IOCryptoAcceleratorFamily|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.k"
      "pi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f"
      "^:t^;t^<i56|^=l0|^>l0|^?i2042|^@i3d4c|^Ai2042|^J[i9|i8|i7|i6|i5|i3|i10|i2b|i1c|]^B[MAppleMobileApNonceUserCl"
      "ient|IOUserClient|0|MAppleMobileApNonce|IOService|1|]^Ci0|" },
    { "com.apple.driver.AppleMobileDispH14G-DCP", 129, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleMobileDispH14G-DCP|^FsKEXT|^3s140.0|^Ds/System/Library/Exten"
      "sions/AppleMobileDispH14G-DCP.kext|^Es/System/Library/Extensions/AppleMobileDispH14G-DCP.kext/Contents/MacOS"
      "/AppleMobileDispH14G-DCP|^4d1LjsdfchM1SQnRdL/i4IHA==|^5d1LjsdfchM1SQnRdL/i4IHA==|^HdLoNV1CVqq7WF35Pz4FFxYHMu"
      "9K4mIEzK2DLFZIbbmQQ=|^6sPrimary|^7t^I{=com.apple.AUC|s1.0|=com.apple.driver.AppleARMPlatform|s1.0.0|=com.app"
      "le.driver.AppleM2ScalerCSCDriver|s1.0.0|=com.apple.driver.AppleSEPManager|s1.0.0|=com.apple.driver.IOSlavePr"
      "ocessor|s1.0.0|=com.apple.driver.RTBuddy|s1.0.0|=com.apple.iokit.IOAVFamily|s1.0.0|=com.apple.iokit.IOMobile"
      "GraphicsFamily|s1.0|=com.apple.iokit.IOMobileGraphicsFamily-DCP|s1.0|=com.apple.iokit.IOSurface|s52.0|=com.a"
      "pple.kpi.bsd|s8.4.1|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.appl"
      "e.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i81|^=l0|^>l0|^?i7d20|^@i21e1c|^Ai7d20|^J[i9|i7|i6|i5|i3|i24|i80|i7d|i"
      "23|i30|i28|i2b|i7c|i1c|i25|]^B[MAppleDCPLinkServiceSoC|AppleDCPLinkService|2|MUnifiedPipeline2|IOMobileFrame"
      "bufferAP|1|MAppleCLCD2|UnifiedPipeline2|2|MIOMobileFramebufferShim|UnifiedPipeline2|0|MIOMobileFramebufferTi"
      "lingMgr|OSObject|1|]^Ci0|" },
    { "com.apple.driver.AppleMobileDispH14G-DFR", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleMobileDispH14G-DFR|^FsKEXT|^3s140.0|^Gs1.0|^Ds/System/Librar"
      "y/Extensions/AppleMobileDispH14G-DFR.kext|^Es/System/Library/Extensions/AppleMobileDispH14G-DFR.kext/Content"
      "s/MacOS/AppleMobileDispH14G-DFR|^4ddGKbcK7IPBuJ23Qk3fzS+A==|^5ddGKbcK7IPBuJ23Qk3fzS+A==|^HdAMjMgOmtcHPzGA3rM"
      "O9J0qfUoFBRuiSFW2PVwoDIfsM=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.App"
      "leM2ScalerCSCDriver|s1.0.0|=com.apple.iokit.IOAVFamily|s1.0.0|=com.apple.iokit.IOMobileGraphicsFamily|s1.0|="
      "com.apple.iokit.IOSurface|s52.0|=com.apple.kpi.bsd|s8.4.1|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s"
      "8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i12568|^@i4c51c|^"
      "Ai12568|^Ci0|" },
    { "com.apple.driver.AppleMobileFileIntegrity", 20, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleMobileFileIntegrity|^FsKEXT|^3s1.0.5|^Gs1.0.1|^Ds/System/Lib"
      "rary/Extensions/AppleMobileFileIntegrity.kext|^Es/System/Library/Extensions/AppleMobileFileIntegrity.kext/Co"
      "ntents/MacOS/AppleMobileFileIntegrity|^4dQZS9opa3MiSV2Np5bMEp0A==|^5dQZS9opa3MiSV2Np5bMEp0A==|^HdMok0IDbYX5O"
      "9FKEdWH2qWZ+RcbYrFR/Pj1DVFLo8ZiA=|^6sPrimary|^7t^I{=com.apple.iokit.CoreAnalyticsFamily|s1.0|=com.apple.kec."
      "corecrypto|s1.0.0|=com.apple.kext.CoreTrust|s1.0.0|=com.apple.kpi.bsd|s15.0.0|=com.apple.kpi.dsep|s9.0.0d8|="
      "com.apple.kpi.iokit|s15.0|=com.apple.kpi.libkern|s8.0.0|=com.apple.kpi.mach|s8.0.0|=com.apple.kpi.private|s8"
      ".0.0|=com.apple.kpi.unsupported|s8.0.0|=com.apple.security.AppleImage4|s3.0.0|}^8f^9f^:t^;t^<i14|^=l0|^>l0|^"
      "?i1e1a2|^@i34748|^Ai1e1a2|^J[i12|i9|i8|i7|i6|i5|i4|i3|i11|ia|i13|]^B[MAppleMobileFileIntegrityUserClient|IOU"
      "serClient|0|MAppleMobileFileIntegrity|IOService|1|MOSEntitlements|OSObject|50c|]^Cif|" },
    { "com.apple.driver.AppleMultiFunctionManager", 85, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleMultiFunctionManager|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library/"
      "Extensions/AppleMultiFunctionManager.kext|^Es/System/Library/Extensions/AppleMultiFunctionManager.kext/Conte"
      "nts/MacOS/AppleMultiFunctionManager|^4d/oVngHBnPDeKpuV/3d3yaA==|^5d/oVngHBnPDeKpuV/3d3yaA==|^HdOIyTCZLrfwXpc"
      "EkL6x0pzQUqr6sDWjMYvnezMhbFZd0=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver"
      ".AppleEmbeddedPCIE|s1.0.0|=com.apple.driver.AppleOnboardSerial|s1.0|=com.apple.driver.corecapture|s1.0.0|=co"
      "m.apple.iokit.IOPCIFamily|s1.0.0|=com.apple.iokit.IOUSBHostFamily|s1.0.1|=com.apple.kpi.bsd|s8.0|=com.apple."
      "kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.k"
      "pi.unsupported|s8.0|}^8f^9f^:t^;t^<i55|^=l0|^>l0|^?i2c1f|^@iaf14|^Ai2c1f|^J[i9|i8|i7|i6|i5|i3|i44|i45|i54|i3"
      "c|i53|i1c|]^B[MAppleMultiFunctionManagerLogger|OSObject|0|M_FlexWorkLoop|IOWorkLoop|1|MAppleMultiFunctionMan"
      "ager|IOService|1|MAppleMultiFunctionPlatformExternal|AppleMultiFunctionPlatform|0|MAppleMultiFunctionPlatfor"
      "mEmbedded|AppleMultiFunctionPlatform|1|MAppleMultiFunctionPlatform|OSObject|1|]^Ci1|" },
    { "com.apple.driver.AppleMultitouchDriver", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleMultitouchDriver|^FsKEXT|^3s9440.9|^Gs193.8|^Ds/System/Libra"
      "ry/Extensions/AppleMultitouchDriver.kext|^Es/System/Library/Extensions/AppleMultitouchDriver.kext/Contents/M"
      "acOS/AppleMultitouchDriver|^4dgSLVbcBjOliYbsbLFDUC7g==|^5dgSLVbcBjOliYbsbLFDUC7g==|^HdqYNJzs/pV8KYnjXXR1gY+9"
      "GA7jzMv7NLwK+mLUDKvM8=|^6sPrimary|^7t^I{=com.apple.driver.AppleInputDeviceSupport|s1.0|=com.apple.iokit.IOHI"
      "DFamily|s1.4|=com.apple.iokit.IOReportFamily|s1.0|=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com"
      ".apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|=com.apple.kpi.private|s12.0.0|=com.apple.kpi.unsupport"
      "ed|s8.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i5a97|^@i1a36c|^Ai5a97|^Ci0|" },
    { "com.apple.driver.AppleNANDConfigAccess", 157, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleNANDConfigAccess|^FsKEXT|^3s1.0.0|^Gs1.0.0|^Ds/System/Librar"
      "y/Extensions/AppleNANDConfigAccess.kext|^Es/System/Library/Extensions/AppleNANDConfigAccess.kext/Contents/Ma"
      "cOS/AppleNANDConfigAccess|^4dhRJfjc87NpKorZBtlZncpw==|^5dhRJfjc87NpKorZBtlZncpw==|^Hd1NsIUXWJpU3x28ZwPUgbbTh"
      "MRNaCF/G7ssf1Ufo4iho=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.kpi.bsd|s8.0|=co"
      "m.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|"
      "}^8f^9f^:t^;t^<i9d|^=l0|^>l0|^?i61b|^@i3cc|^Ai61b|^J[i9|i7|i6|i5|i3|i1c|]^B[MAppleNANDConfigAccess|IOService"
      "|0|]^Ci2|" },
    { "com.apple.driver.AppleOLYHAL", 95, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleOLYHAL|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library/Extensions/App"
      "leOLYHAL.kext|^Es/System/Library/Extensions/AppleOLYHAL.kext/Contents/MacOS/AppleOLYHAL|^4dRZ4Z2/umOCaCDhkWM"
      "RvNFw==|^5dRZ4Z2/umOCaCDhkWMRvNFw==|^Hdvpw1pM2lk4gnm2xDD8D3MJdHl0ZRFTL8rnl+he/GT1Q=|^6sPrimary|^7t^I{=com.ap"
      "ple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleEmbeddedPCIE|s1.0.0|=com.apple.driver.AppleOnboard"
      "Serial|s1.0|=com.apple.driver.corecapture|s1.0.0|=com.apple.iokit.CoreAnalyticsFamily|s1.0|=com.apple.iokit."
      "IOPCIFamily|s2.7.3|=com.apple.iokit.IOSerialFamily|s11.0|=com.apple.kpi.bsd|s8.0.0|=com.apple.kpi.iokit|s8.0"
      "|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupported"
      "|s8.0|}^8f^9f^:t^;t^<i5f|^=l0|^>l0|^?i6f43|^@i1cffc|^Ai6f43|^J[i9|i8|i7|i6|i5|i3|i3b|i45|i13|i54|i3c|i53|i1c"
      "|]^B[MAppleOLYHALPortInterfacePCIeAMFM|AppleOLYHALPortInterfacePCIe|1|MAppleOLYHALUART|OSObject|1|MAppleOLYH"
      "ALPlatformFunction|OSObject|1|MAppleOLYHAL|IOService|1|MAppleOLYHALPortInterfacePCIe|OSObject|1|MAppleOLYHAL"
      "PlatformFunctionEmbedded|AppleOLYHALPlatformFunction|0|MAppleOLYHALPlatformFunctionEventTimestamp|OSObject|0"
      "|MAppleOLYHALPlatformFunctionEmbeddedAMFM|AppleOLYHALPlatformFunction|1|]^Ci2|" },
    { "com.apple.driver.AppleOnboardSerial", 60, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleOnboardSerial|^FsKEXT|^3s1.0|^Gs1.0|^Ds/System/Library/Exten"
      "sions/AppleOnboardSerial.kext|^Es/System/Library/Extensions/AppleOnboardSerial.kext/Contents/MacOS/AppleOnbo"
      "ardSerial|^4d6gzEvTQANuaWsa96UNiaNQ==|^5d6gzEvTQANuaWsa96UNiaNQ==|^Hd2kJnuyjaojswuwdEPcK8M6NtUcogCl61Zy/d4US"
      "XRUc=|^6sPrimary|^7t^I{=com.apple.iokit.IOSerialFamily|s1.0.4|=com.apple.iokit.IOSkywalkFamily|s1.0|=com.app"
      "le.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kp"
      "i.unsupported|s8.0|}^8f^9f^:t^;t^<i3c|^=l0|^>l0|^?i20d8|^@i12400|^Ai20d8|^J[i9|i7|i6|i5|i3|i34|i3b|]^B[MAppl"
      "eOnboardSerialBusInterface|IOService|1|MAppleMMIOSerial|AppleOnboardSerialBusInterface|1|MAppleOnboardSerial"
      "BSDClient|IOService|1|MAppleOnboardSerialSync|IOSerialStreamSync|1|MAppleSimpleUARTSync|AppleOnboardSerialSy"
      "nc|1|MAppleSimpleUARTCommand|IODMACommand|10|MIOConditionGate|IOEventSource|1|MOSLiveNumber|OSObject|6|MAppl"
      "eOnboardSerialPool|IOCommandPool|1|MAppleOnboardSerialSkywalkPacketPool|IOSkywalkPacketBufferPool|0|MAppleOn"
      "boardSerialSkywalkInterface|IOSkywalkInterface|0|MIOSimpleMbufMemoryDescriptor|IOMemoryDescriptor|0|M_HACK_R"
      "ingBuffer|OSObject|0|MAppleOnboardSerialDebugDevice|OSObject|0|]^Ci7|" },
    { "com.apple.driver.ApplePIODMA", 82, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.ApplePIODMA|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library/Extensions/App"
      "lePIODMA.kext|^Es/System/Library/Extensions/ApplePIODMA.kext/Contents/MacOS/ApplePIODMA|^4dI109jTxpOia6XJLdN"
      "soAzg==|^5dI109jTxpOia6XJLdNsoAzg==|^Hd/YEemEEK/6O8dv0Sa7ttpxW9n0+SZ7jVyz2dnDf1uV0=|^6sPrimary|^7t^I{=com.ap"
      "ple.kpi.bsd|s15.0|=com.apple.kpi.iokit|s15.0|=com.apple.kpi.libkern|s15.0|=com.apple.kpi.mach|s15.0|}^8f^9f^"
      ":t^;t^<i52|^=l0|^>l0|^?i1022|^@i4514|^Ai1022|^J[i7|i6|i5|i3|]^B[MApplePIODMA|IOService|1|MApplePIODMARequest"
      "Pool|IOCommandPool|2|MApplePIODMARequest|IOCommand|20|]^Ci3|" },
    { "com.apple.driver.ApplePMGR", 117, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.ApplePMGR|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library/Extensions/Apple"
      "PMGR.kext|^Es/System/Library/Extensions/ApplePMGR.kext/Contents/MacOS/ApplePMGR|^4dKMGrnHzLOHqJnUmmILsgUg==|"
      "^5dKMGrnHzLOHqJnUmmILsgUg==|^HdVton6Lmt1cqJd8t0DdLJHd08ejnc2sV5by12pC+U/GI=|^6sPrimary|^7t^I{=com.apple.driv"
      "er.AppleARMPlatform|s1.0.0|=com.apple.iokit.IOReportFamily|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit"
      "|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupp"
      "orted|s8.0|}^8f^9f^:t^;t^<i75|^=l0|^>l0|^?iff50|^@i60768|^Aiff50|^J[i9|i8|i7|i6|i5|i3|i1a|i1c|]^B[MAbstractP"
      "MGR|IOService|0|MApplePMGR|ApplePMGRBase|1|MAppleBringUpPMGR|ApplePMGR|0|MApplePMGRv2|ApplePMGRBase|0|MApple"
      "PMGRFunctionClockGate|AppleARMFunction|1|MApplePMGRFunctionPowerGate|AppleARMFunction|1|MApplePMGRFunctionAs"
      "sertReset|AppleARMFunctionAssertReset|5|MApplePMGRFunctionCPUIdle|AppleARMFunction|0|MApplePMGRFunctionCLPCE"
      "nabled|AppleARMFunction|0|MApplePMGRFunctionEnableCPUCore|AppleARMFunction|0|MApplePMGRFunctionEnableTouchCl"
      "ock|AppleARMFunction|0|MApplePMGRFunctionSetTouchClockSource|AppleARMFunction|0|MApplePMGRFunctionISPRefCloc"
      "k|AppleARMFunction|0|MApplePMGRFunctionVideoClock|AppleARMFunction|0|MApplePMGRFunctionStartS2RTimer|AppleAR"
      "MFunction|2|MApplePMGRFunctionSEPSleepPrep|AppleARMFunction|0|MApplePMGRFunctionPLLOffMode|AppleARMFunction|"
      "0|MApplePMGRFunctionPDMClockBypass|AppleARMFunction|0|MApplePMGRFunctionUSBClock|AppleARMFunction|0|MApplePM"
      "GRFunctionPMPInterrupt|AppleARMFunction|1|MApplePMGRFunctionStub|AppleARMFunction|0|MApplePMGRFunctionROSC|A"
      "ppleARMFunction|0|MApplePMGRFunctionWaitForDeviceEvent|AppleARMFunction|1|MApplePMGRFunctionPerfCycleCount|A"
      "ppleARMFunction|2|MApplePMGRFunctionEnableAutoClockGate|AppleARMFunction|0|MApplePMGRFunctionReconfigTrigger"
      "|AppleARMFunction|0|MApplePMGRFunctionSetATCDpClockSource|AppleARMFunction|0|MApplePMGRFunctionGetValidPerfS"
      "tate|AppleARMFunction|0|MApplePMGRFunctionSetPerfState|AppleARMFunction|0|MApplePMGRFunctionAvoidPerfState|A"
      "ppleARMFunction|0|MApplePMGRFunctionEnablePSDService|AppleARMFunction|0|MApplePMGRFunctionResetPSDService|Ap"
      "pleARMFunction|0|MApplePMGRFunctionGetServiceState|AppleARMFunction|0|MApplePMGRFunctionVoteCriticalLltMode|"
      "AppleARMFunction|0|MApplePMGRBase|IOPMGR|1|MApplePMGRNub|IOService|3|MApplePMGRUserClient|IOUserClient2022|0"
      "|]^Ci5|" },
    { "com.apple.driver.ApplePMP", 180, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.ApplePMP|^FsKEXT|^3s1|^Ds/System/Library/Extensions/ApplePMP.kext"
      "|^Es/System/Library/Extensions/ApplePMP.kext/Contents/MacOS/ApplePMP|^4d6SQu8WBCM6OmLLa8tr7sMQ==|^5d6SQu8WBC"
      "M6OmLLa8tr7sMQ==|^HdCQ/RcuV9NoTpm4jFJ8BUMydmnMBGJ3YOluOTRMaJ/u0=|^6sPrimary|^7t^I{=com.apple.driver.AppleA7I"
      "OP|s1.0|=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.IOSlaveProcessor|s1.0.0|=com.apple.drive"
      "r.RTBuddy|s1.0.0|=com.apple.iokit.IOHIDFamily|s1.4|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.ap"
      "ple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|}^8f^9f^:t^;t^<ib4|^=l0|^>l0|^?i1b"
      "7c|^@id564|^Ai1b7c|^J[i8|i7|i6|i5|i3|i26|i30|i28|i1c|i29|]^B[MApplePMPv2|IOService|1|MApplePMPv2RegistryEntr"
      "y|OSObject|fb|MApplePMPThermalUserClient|IOUserClient|0|MApplePMP|IOService|0|MApplePMPControlFunction|Apple"
      "ARMFunction|0|MApplePMPv2UserClient|IOUserClient|0|MApplePMPUserClient|IOUserClient|0|MApplePMPThermal|IOSer"
      "vice|0|MApplePMPEvent|AppleEmbeddedHIDEventService|0|]^Ci0|" },
    { "com.apple.driver.ApplePMPFirmware", 177, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.ApplePMPFirmware|^FsKEXT|^3s1|^Ds/System/Library/Extensions/Apple"
      "PMPFirmware.kext|^Es/System/Library/Extensions/ApplePMPFirmware.kext/Contents/MacOS/ApplePMPFirmware|^4d9nMT"
      "ldEfMnSLFpq65NrlKw==|^5d9nMTldEfMnSLFpq65NrlKw==|^HdgBI3Jfg9za1gQXpJdprMahmZsfhUtRyqyfQNXNa/AL8=|^6sPrimary|"
      "^7t^I{=com.apple.driver.AppleA7IOP|s1.0|=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.IOSlaveP"
      "rocessor|s1.0.0|=com.apple.driver.RTBuddy|s1.0.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com."
      "apple.kpi.private|s24.3.0|}^8f^9f^:t^;t^<ib1|^=l0|^>l0|^?i9f0|^@i1460|^Ai9f0|^J[i8|i6|i5|i30|i28|i1c|i29|]^B"
      "[MApplePMPFirmware|RTBuddyFirmwareService|1|]^Ci0|" },
    { "com.apple.driver.ApplePassthroughPPM", 160, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.ApplePassthroughPPM|^FsKEXT|^3s3.0|^Gs1.0|^Ds/System/Library/Exte"
      "nsions/ApplePassthroughPPM.kext|^Es/System/Library/Extensions/ApplePassthroughPPM.kext/Contents/MacOS/AppleP"
      "assthroughPPM|^4dQNolTZPJN6acoSrTQZ6TxQ==|^5dQNolTZPJN6acoSrTQZ6TxQ==|^HduJIONfHT8z8BR+j8UDGJX1wdn/vKzk1uFuU"
      "fiaN10Ew=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.ApplePMGR|s1.0|=com.a"
      "pple.iokit.IOReportFamily|s1.0|=com.apple.kec.Libm|s1.0.0|=com.apple.kpi.bsd|s11.0|=com.apple.kpi.iokit|s9.0"
      ".0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i"
      "a0|^=l0|^>l0|^?i1153f|^@i4b23c|^Ai1153f|^J[i9|i7|i6|i5|i3|ie|i1a|i75|i1c|]^B[MApplePPMCPMSPowerInputHelper|O"
      "SObject|0|MApplePPMCPMSPowerInputHelperBatteryFirmware|ApplePPMCPMSPowerInputHelper|0|MApplePPMPolicyCPMSPow"
      "erServo|ApplePPMPolicyCPMS|1|MApplePPMPolicyCPMS|OSObject|1|MApplePPMPolicyCPMSPowerServoLowerLayerCEs|Apple"
      "PPMPolicyCPMSPowerServo|1|MApplePassthroughPPMSystemCapabilityMonitor|ApplePPMCPMSSystemCapabilityMonitor|1|"
      "MApplePPM|IOService|1|MApplePPMCPMS|ApplePPM|1|MApplePPMEntity|OSObject|5|MApplePPMEntityBaseband|ApplePPMEn"
      "tity|0|MApplePassthroughPPM|ApplePPMCPMS|1|MApplePPMEntityCLPC|ApplePPMEntity|2|MApplePPMUserClient|IOUserCl"
      "ient|0|MApplePPMKernelClient|OSObject|3|MApplePPMCPMSSystemCapabilityMonitor|ApplePPMSystemCapabilityMonitor"
      "|1|MApplePPMPredictivePmax|OSObject|2c|MApplePPMDroopController|OSObject|1|MApplePPMSMCInterface|OSObject|0|"
      "MApplePPMDaemonIPC|OSObject|0|MApplePPMSystemCapabilityMonitor|OSObject|1|MApplePPMPolicy|OSObject|1|MAppleP"
      "PMNormalizedResidencyReporter|IOStateReporter|4|MApplePPMARMFunction|AppleARMFunction|0|MApplePPMPTDManager|"
      "OSObject|1|]^Ci0|" },
    { "com.apple.driver.AppleProResHW", 114, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleProResHW|^FsKEXT|^3s575|^Ds/System/Library/Extensions/AppleP"
      "roResHW.kext|^Es/System/Library/Extensions/AppleProResHW.kext/Contents/MacOS/AppleProResHW|^4dxh0uVDKGOUud0h"
      "ktG1Gdog==|^5dxh0uVDKGOUud0hktG1Gdog==|^HdM/qw7lszaHPD5TZUQ6wU0pYUAYbN30pYO2whsOqnJbo=|^6sPrimary|^7t^I{=com"
      ".apple.driver.AppleARMPlatform|s1.0.0|=com.apple.iokit.IOSurface|s52.6.0|=com.apple.kpi.bsd|s8.4.1|=com.appl"
      "e.kpi.iokit|s8.4.1|=com.apple.kpi.libkern|s8.4.1|=com.apple.kpi.mach|s8.4.1|=com.apple.kpi.private|s22.0|=co"
      "m.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i72|^=l0|^>l0|^?id25a|^@i3e1cc|^Aid25a|^J[i9|i8|i7|i6|i5|i3|i24|"
      "i1c|]^B[MAppleProResHW|IOService|1|MAppleProResUserClient|IOUserClient2022|0|]^Ci0|" },
    { "com.apple.driver.AppleRAID", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleRAID|^FsKEXT|^3s5.1.0|^Ds/System/Library/Extensions/AppleRAI"
      "D.kext|^Es/System/Library/Extensions/AppleRAID.kext/Contents/MacOS/AppleRAID|^4dGHD0xQ7sNyyood2iObu4Uw==|^5d"
      "GHD0xQ7sNyyood2iObu4Uw==|^HdMWkVaNBJCIHzFHsI/t/Kfe8n8jAk4qZELzNhMLEko7U=|^6sPrimary|^7t^I{=com.apple.iokit.I"
      "OStorageFamily|s1.6|=com.apple.kpi.iokit|s10.0.0d1|=com.apple.kpi.libkern|s10.0.0d1|=com.apple.kpi.mach|s10."
      "0.0d1|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i27e4|^@i1d014|^Ai27e4|^Ci0|" },
    { "com.apple.driver.AppleRSMChannel", 56, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleRSMChannel|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Extensio"
      "ns/AppleRSMChannel.kext|^Es/System/Library/Extensions/AppleRSMChannel.kext/Contents/MacOS/AppleRSMChannel|^4"
      "d2ybksGhCMsuPMOqZSn6F7g==|^5d2ybksGhCMsuPMOqZSn6F7g==|^HdZGHmlB2ETTT5qIMUtR7fUOc4ytIs6FDEzU83Fk3x5NU=|^6sPri"
      "mary|^7t^I{=com.apple.iokit.IORSMFamily|s1.0|=com.apple.kpi.bsd|s22.0|=com.apple.kpi.iokit|s22.0|=com.apple."
      "kpi.libkern|s22.0|=com.apple.kpi.mach|s22.0|=com.apple.kpi.private|s22.0|}^8f^9f^:t^;t^<i38|^=l0|^>l0|^?ic92"
      "|^@ie7b8|^Aic92|^J[i8|i7|i6|i5|i3|i37|]^B[MAppleRSMChannelTestClient|IOUserClient2022|0|MAppleRSMChannel|IOR"
      "SMChannel|0|MAppleRSMChannelControllerClient|IOUserClient2022|0|MAppleRSMChannelServerClient|IOUserClient202"
      "2|0|MAppleRSMChannelController|IOService|1|MAppleRSMCommand|IORSMCommand|0|]^Ci0|" },
    { "com.apple.driver.AppleS5L8920XPWM", 150, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleS5L8920XPWM|^FsKEXT|^3s1.0.0d1|^Ds/System/Library/Extensions"
      "/AppleS5L8920XPWM.kext|^Es/System/Library/Extensions/AppleS5L8920XPWM.kext/Contents/MacOS/AppleS5L8920XPWM|^"
      "4d8vHUgLX5Pua+HgwQLkmgsg==|^5d8vHUgLX5Pua+HgwQLkmgsg==|^HdLM4vJLHaJCK+t7Ui6lO3kh1vUXL+hf5Yph1kkOH5zsQ=|^6sPr"
      "imary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|"
      "=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i96|^=l0|^>l0|^?ib45|^@i3564|^Aib45|"
      "^J[i9|i7|i6|i5|i1c|]^B[MAppleS5L8920XPWM|AppleARMPWM|1|MAppleS5L8920XFPWM|AppleARMPWM|0|]^Ci0|" },
    { "com.apple.driver.AppleS5L8940XI2C", 105, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleS5L8940XI2C|^FsKEXT|^3s1.0.0d2|^Ds/System/Library/Extensions"
      "/AppleS5L8940XI2C.kext|^Es/System/Library/Extensions/AppleS5L8940XI2C.kext/Contents/MacOS/AppleS5L8940XI2C|^"
      "4dbJ02usNrMYyTTAnqlV8sqQ==|^5dbJ02usNrMYyTTAnqlV8sqQ==|^Hd04XsSWtb2wdvwU8AEUV1UaCtrWYHlESIL9GpTiEuc5M=|^6sPr"
      "imary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleGPIOICController|s1.0.0|=com.ap"
      "ple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.k"
      "pi.unsupported|s8.0|}^8f^9f^:t^;t^<i69|^=l0|^>l0|^?if5a|^@i3320|^Aif5a|^J[i9|i7|i6|i5|i3|i5a|i1c|]^B[MAppleS"
      "5L8940XI2CController|AppleARMIICController|3|]^Ci0|" },
    { "com.apple.driver.AppleS5L8960XNCO", 113, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleS5L8960XNCO|^FsKEXT|^3s1|^Ds/System/Library/Extensions/Apple"
      "S5L8960XNCO.kext|^Es/System/Library/Extensions/AppleS5L8960XNCO.kext/Contents/MacOS/AppleS5L8960XNCO|^4d5DVu"
      "W7w8OCaqPSHULSZWKg==|^5d5DVuW7w8OCaqPSHULSZWKg==|^Hdy0nLeedINPyPs2tOL6Bho/ap5NhIuN5pIQK7Kc18TcU=|^6sPrimary|"
      "^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.iokit.IOReportFamily|s1.0|=com.apple.kpi.bsd|s8.0"
      "|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s"
      "8.0|}^8f^9f^:t^;t^<i71|^=l0|^>l0|^?i6d8|^@i1084|^Ai6d8|^J[i9|i7|i6|i5|i3|i1a|i1c|]^B[MAppleS5L8960XNCO|IOSer"
      "vice|1|MAppleS5L8960XNCOFrequencyFunction|AppleARMFunction|1|]^Ci0|" },
    { "com.apple.driver.AppleS8000AES", 148, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleS8000AES|^FsKEXT|^3s1|^Ds/System/Library/Extensions/AppleS80"
      "00AES.kext|^Es/System/Library/Extensions/AppleS8000AES.kext/Contents/MacOS/AppleS8000AES|^4dExnmQF0UPtG+wMVE"
      "he1BLg==|^5dExnmQF0UPtG+wMVEhe1BLg==|^Hdtp6aGurNF+3UPLUpD/q/+Ji5VKSwPZk4GJZVTWCOe5c=|^6sPrimary|^7t^I{=com.a"
      "pple.driver.AppleARMPlatform|s1.0.0|=com.apple.iokit.IOCryptoAcceleratorFamily|s1.0.0|=com.apple.kpi.bsd|s8."
      "0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0"
      "|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i94|^=l0|^>l0|^?i1a51|^@i4440|^Ai1a51|^J[i9|i8|i7|i6|i5|i3|i"
      "10|i1c|]^B[MAppleS8000AESAccelerator|IOAESAccelerator|1|MIOAppleS8000AESAcceleratorCommand|IOCommand|20|]^Ci"
      "0|" },
    { "com.apple.driver.AppleS8000DWI", 149, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleS8000DWI|^FsKEXT|^3s1.0.0d1|^Ds/System/Library/Extensions/Ap"
      "pleS8000DWI.kext|^Es/System/Library/Extensions/AppleS8000DWI.kext/Contents/MacOS/AppleS8000DWI|^4dRAyuOzYPP+"
      "mENNL1xB2zlA==|^5dRAyuOzYPP+mENNL1xB2zlA==|^Hdw2Kdy4nlEM7skIDiNuTDWTR1aUUAeN557xXXrCmPakI=|^6sPrimary|^7t^I{"
      "=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.l"
      "ibkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i95|^=l0|^>l0|^?i83f|^@i"
      "18a4|^Ai83f|^J[i9|i7|i6|i5|i3|i1c|]^B[MAppleS8000DWI|IOService|1|MAppleS8000DWIVoltageFunction|AppleARMFunct"
      "ion|0|MAppleS8000DWIBacklightFunction|AppleARMFunction|0|]^Ci0|" },
    { "com.apple.driver.AppleSART", 154, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSART|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library/Extensions/Apple"
      "SART.kext|^Es/System/Library/Extensions/AppleSART.kext/Contents/MacOS/AppleSART|^4dCSnONWSjM5awU8Ubt6CTOg==|"
      "^5dCSnONWSjM5awU8Ubt6CTOg==|^HdqFtCHikSo1G3uJFky7brqY738b92VeZuv7nWmR/1QpU=|^6sPrimary|^7t^I{=com.apple.driv"
      "er.AppleARMPlatform|s1.0.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=c"
      "om.apple.kpi.private|s8.0|}^8f^9f^:t^;t^<i9a|^=l0|^>l0|^?i13ba|^@i2828|^Ai13ba|^J[i8|i7|i6|i5|i1c|]^B[MIOCoa"
      "stGuardSARTMapper|IOMapper|1|MAppleSARTMarconi|IOService|0|MIOSARTMapper|IOMapper|0|]^Ci0|" },
    { "com.apple.driver.AppleSCDriver", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSCDriver|^FsKEXT|^3s30.27|^Ds/System/Library/Extensions/Appl"
      "eSCDriver.kext|^Es/System/Library/Extensions/AppleSCDriver.kext/Contents/MacOS/AppleSCDriver|^4dZeb3sJ00P9am"
      "ZNwFhiEI3Q==|^5dZeb3sJ00P9amZNwFhiEI3Q==|^Hd1Ld8aeyzK8ujJn3X483TCKiUrhRxxzh0KHrogzRKqSI=|^6sPrimary|^7t^I{=c"
      "om.apple.driver.AppleA7IOP|s1.0.0|=com.apple.driver.AppleFirmwareKit|s1.0.0|=com.apple.driver.IOSlaveProcess"
      "or|s1.0.0|=com.apple.driver.RTBuddy|s1.0.0|=com.apple.iokit.CoreAnalyticsFamily|s1.0|=com.apple.iokit.IOSurf"
      "ace|s300|=com.apple.kpi.iokit|s14|=com.apple.kpi.libkern|s14|=com.apple.kpi.private|s22.0|}^8f^9f^:t^;f^<i0|"
      "^=l0|^>l0|^?ib0c0|^@i20aa8|^Aib0c0|^Ci0|" },
    { "com.apple.driver.AppleSDXC", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSDXC|^FsKEXT|^3s3.5.4|^Ds/System/Library/Extensions/AppleSDX"
      "C.kext|^Es/System/Library/Extensions/AppleSDXC.kext/Contents/MacOS/AppleSDXC|^4dTIxZ0mcCMwyUNngcQZWcVw==|^5d"
      "TIxZ0mcCMwyUNngcQZWcVw==|^HdEdlKpfEUPNyfFqOu68f9dLvKMcYlWy/II/ZuCAXfW1E=|^6sPrimary|^7t^I{=com.apple.driver."
      "AppleARMPlatform|s1.0|=com.apple.driver.AppleEmbeddedPCIE|s1.0.0|=com.apple.iokit.IOAccessoryManager|s1.0.0|"
      "=com.apple.iokit.IOPCIFamily|s2.0.0|=com.apple.iokit.IOReportFamily|s1.0|=com.apple.iokit.IOStorageFamily|s1"
      ".2.7|=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach"
      "|s9.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i4cc0|^@i24198|^Ai4cc0|^Ci0|" },
    { "com.apple.iokit.AppleSEPGenericTransfer", 214, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.AppleSEPGenericTransfer|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/E"
      "xtensions/AppleSEPGenericTransfer.kext|^Es/System/Library/Extensions/AppleSEPGenericTransfer.kext/Contents/M"
      "acOS/AppleSEPGenericTransfer|^4dEl2WbRavP9uGcFMo7XuvEg==|^5dEl2WbRavP9uGcFMo7XuvEg==|^HdG7tXU9fgbQ3gfvOFWqe5"
      "QCS8jsMokSlJhddUFnTbeOw=|^6sPrimary|^7t^I{=com.apple.driver.AppleSEPManager|s1.0.0|=com.apple.driver.IOSlave"
      "Processor|s1.0.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.k"
      "pi.private|s8.0|}^8f^9f^:t^;t^<id6|^=l0|^>l0|^?i13b3|^@i4780|^Ai13b3|^J[i8|i7|i6|i5|i28|i2b|]^B[MAppleSEPGen"
      "ericTransfer|OSObject|3|MGTGateLock|OSObject|3|MGTCondition|OSObject|3|]^Ci4|" },
    { "com.apple.driver.AppleSEPHDCPManager", 216, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSEPHDCPManager|^FsKEXT|^3s1.0.1|^Gs1.0.0|^Ds/System/Library/"
      "Extensions/AppleSEPHDCPManager.kext|^Es/System/Library/Extensions/AppleSEPHDCPManager.kext/Contents/MacOS/Ap"
      "pleSEPHDCPManager|^4dwemGne4FOh662y1hXw2WEQ==|^5dwemGne4FOh662y1hXw2WEQ==|^Hddy1ryVEFnq7Fy6IVeKfWksoCiiKwCNw"
      "N3RvQl4Y87oo=|^6sPrimary|^7t^I{=com.apple.driver.AppleSEPManager|s1.0.1|=com.apple.driver.IOSlaveProcessor|s"
      "1.0.0|=com.apple.iokit.IOHDCPFamily|s1.0.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple."
      "kpi.mach|s8.0|}^8f^9f^:t^;t^<id8|^=l0|^>l0|^?i1425|^@i486c|^Ai1425|^J[i7|i6|i5|i22|i28|i2b|]^B[MAppleHDCPMan"
      "ager|IOService|1|MAppleHDCPInterface|IOHDCPInterface|9|MAppleSEPHDCPManager|AppleHDCPManager|1|MAppleSEPHDCP"
      "Endpoint|AppleSEPEndpoint|1|]^Ci0|" },
    { "com.apple.driver.AppleSEPKeyStore", 72, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSEPKeyStore|^FsKEXT|^3s2|^Gs1.0|^Ds/System/Library/Extension"
      "s/AppleSEPKeyStore.kext|^Es/System/Library/Extensions/AppleSEPKeyStore.kext/Contents/MacOS/AppleSEPKeyStore|"
      "^4djtU3vjlANyaRF0Fdj9T0rA==|^5djtU3vjlANyaRF0Fdj9T0rA==|^HdODxw2JkoUWs9DJO39IaeDjRYpXnTC2nP5xGE0aWS/bs=|^6sP"
      "rimary|^7t^I{=com.apple.driver.AppleCredentialManager|s1.0|=com.apple.driver.AppleEffaceableStorage|s1.0.0|="
      "com.apple.driver.AppleMobileFileIntegrity|s1.0.2|=com.apple.driver.AppleSEPManager|s1.0.0|=com.apple.driver."
      "AppleUSBTDM|s1.0.0|=com.apple.driver.IOSlaveProcessor|s1.0.0|=com.apple.iokit.IOCryptoAcceleratorFamily|s1.0"
      ".0|=com.apple.kec.corecrypto|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s"
      "8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i48|"
      "^=l0|^>l0|^?i588c|^@i3db5c|^Ai588c|^J[i9|i8|i7|i6|i5|i3|ia|i10|i28|i47|i2b|i14|i2e|i2c|]^B[MAppleKeyStoreTes"
      "t|IOService|1|MAppleKeyStoreTestUserClient|IOUserClient|0|MAppleKeyStoreCommand|IOCommand|2|MAppleKeyStore|I"
      "OService|1|MAppleKeyStoreUserClient|IOUserClient|45|]^Ci0|" },
    { "com.apple.driver.AppleSEPManager", 43, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSEPManager|^FsKEXT|^3s1.0.1|^Gs1.0.0|^Ds/System/Library/Exte"
      "nsions/AppleSEPManager.kext|^Es/System/Library/Extensions/AppleSEPManager.kext/Contents/MacOS/AppleSEPManage"
      "r|^4d8zGtbs3RPkiBY+42vA6R6w==|^5d8zGtbs3RPkiBY+42vA6R6w==|^HdGdbp5AnU3gsiOQagUivpI9UGuPvmm4PVy1mrcNZD0GE=|^6"
      "sPrimary|^7t^I{=com.apple.driver.AppleA7IOP|s1.0.1|=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driv"
      "er.IODARTFamily|s1.0.0|=com.apple.driver.IOSlaveProcessor|s1.0.0|=com.apple.kec.corecrypto|s1.0|=com.apple.k"
      "pi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.pr"
      "ivate|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i2b|^=l0|^>l0|^?idd2c|^@i2df4c|^Aidd2c|^J[i9|i8|i7"
      "|i6|i5|i3|ia|i28|i2a|i1c|i29|]^B[MSEPEpoch|OSObject|0|MSEPApNonce|OSObject|0|MIODARTVMAllocatorMPM|IODARTVMA"
      "llocatorGeneric|0|MAppleSEPCoreBuffer|IOSlaveMemoryBuffer|0|MAppleSEPDiscovery|AppleSEPEndpoint|1|MAppleSEPS"
      "haredMemoryBuffer|IOSlaveMemoryBuffer|1|MAppleSEPSharedMemoryChannel|OSObject|1|MAppleSEPPanicBuffer|AppleSE"
      "PSharedMemoryChannel|1|MAppleSEPManager|IOSlaveProcessor|1|MAppleSEPBooter|AppleSEPEndpoint|1|MAppleSEPLogge"
      "r|AppleSEPEndpoint|0|MAppleSEPLoggerService|AppleSEPEndpointService|0|MAppleSEPPairing|IOService|0|MAppleSEP"
      "Firmware|IOSlaveFirmware|0|MAppleSEPDebugArgs|AppleSEPSharedMemoryChannel|0|MAppleSEPDebug|AppleSEPEndpoint|"
      "0|MAppleSEPDebugService|AppleSEPEndpointService|0|MAppleSEPTraceBuffer|AppleSEPSharedMemoryChannel|0|MAppleS"
      "EPDeviceService|IOService|c|MAppleSEPTesting|AppleSEPEndpoint|0|MAppleSEPTestingService|AppleSEPEndpointServ"
      "ice|0|MAppleSEPXART|AppleSEPEndpoint|2|MAppleSEPXARTService|AppleSEPEndpointService|2|MAppleSEPEndpoint|IOSl"
      "aveEndpoint|d|MAppleSEPEndpointService|IOService|1|MAppleSEPUserClient|IOUserClient|1|MAppleSEPControl|Apple"
      "SEPEndpoint|1|MAppleSEPCommand|IOCommand|14|MAppleSEPCommandPool|IOCommandPool|3|]^Cib|" },
    { "com.apple.driver.AppleSMC", 64, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSMC|^FsKEXT|^3s3.1.9|^Gs1.0|^Ds/System/Library/Extensions/Ap"
      "pleSMC.kext|^Es/System/Library/Extensions/AppleSMC.kext/Contents/MacOS/AppleSMC|^4dHNfZkKZjOZO3jVhvZTuCmQ==|"
      "^5dHNfZkKZjOZO3jVhvZTuCmQ==|^HdvRMOgFb9GJdeP/+wpUROh7+hdlBfwWDD7s05Wxk0kss=|^6sPrimary|^7t^I{=com.apple.driv"
      "er.AppleA7IOP|s1.0.0|=com.apple.driver.AppleARMPMU|s1.0.0|=com.apple.driver.AppleARMPlatform|s1.0.0|=com.app"
      "le.driver.AppleEmbeddedTempSensor|s1.0.0|=com.apple.driver.IOSlaveProcessor|s1.0.0|=com.apple.driver.RTBuddy"
      "|s1.0.0|=com.apple.iokit.IOAccessoryManager|s1.0.0|=com.apple.iokit.IOHIDFamily|s2.0|=com.apple.kpi.bsd|s13."
      "0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s14."
      "0.0|}^8f^9f^:t^;t^<i40|^=l0|^>l0|^?i9a97|^@i271c4|^Ai9a97|^J[i8|i7|i6|i5|i3|i26|i3d|i30|i28|i3f|i1c|i3e|i29|"
      "]^B[MAppleSMCChargerUtil|IOService|0|MAppleSMCClient|IOUserClient|3|MAppleSMCEmbeddedFunction|AppleARMFuncti"
      "on|8|MAppleSMCPowerOut|IOService|0|MAppleSMCInterface|IOService|1|MAppleSMCSensorDispatcher|IOService|1|MApp"
      "leSMCBinaryLogDriver|IOService|0|MAppleSMCPMU|IOInterruptController|1|MAppleSOCDInterface|IOService|0|MApple"
      "SMCEventBuffer|RTBuddyBinaryLogEntryHandler|1|MAppleSMCKeysEndpoint|AppleSMC|1|MAppleSMCDockUSB_UFP|IOAccess"
      "oryDockUSB_UFP|0|MAppleSMCSensorDispatcherUserClient|IOUserClient|1|MAppleSMC|AppleSMCFamily|1|MAppleSMCKDeb"
      "ug|RTBuddyBinaryLogEntryHandler|1|MAppleSMCACAMDriver|AppleSMCBinaryLogDriver|0|MAppleSMCAcamLogHandler|RTBu"
      "ddyBinaryLogEntryHandler|0|MAppleAOPSMC|IOService|0|MAppleSMCCharger|IOService|0|Mcache|OSObject|0|MAppleSMC"
      "ChargerPS|IOAccessoryPowerSource|0|MAppleSMCChargerFunction|AppleARMFunctionCharger|0|MOSValueObject<SMCNoti"
      "fication>|OSObject|4|MAppleSMCFamily|IOService|1|MAppleSMCACAMUserClient|IOUserClient2022|0|MAppleSOCD|IOSer"
      "vice|0|]^Cib|" },
    { "com.apple.driver.AppleSPIMC", 155, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSPIMC|^FsKEXT|^3s1|^Ds/System/Library/Extensions/AppleSPIMC."
      "kext|^Es/System/Library/Extensions/AppleSPIMC.kext/Contents/MacOS/AppleSPIMC|^4d7pXkxhPrNhmkoZG4PdjmCA==|^5d"
      "7pXkxhPrNhmkoZG4PdjmCA==|^Hd8o8VZmdw53l+Hx4wTtn6tUDXoB0ZvxOCxQVVn4+sFWQ=|^6sPrimary|^7t^I{=com.apple.driver."
      "AppleARMPlatform|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.a"
      "pple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i9b|^=l0|^>l0|^?i1e0d|^@i70a4|^Ai1e0d|^J[i"
      "9|i7|i6|i5|i3|i1c|]^B[MAppleSPIMCController|AppleARMSPIController|1|MAppleSPIMCControllerStats|OSObject|1|]^"
      "Ci0|" },
    { "com.apple.driver.AppleSPMI", 132, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSPMI|^FsKEXT|^3s1.0.1|^Gs1.0.0|^Ds/System/Library/Extensions"
      "/AppleSPMI.kext|^Es/System/Library/Extensions/AppleSPMI.kext/Contents/MacOS/AppleSPMI|^4dPWlbCOgTMx+N4OjjRP3"
      "EBw==|^5dPWlbCOgTMx+N4OjjRP3EBw==|^Hd0ZpBpKq5xlcWVQ0yzZUN6ucP3rtruNhgkpD7uOiBu2w=|^6sPrimary|^7t^I{=com.appl"
      "e.driver.AppleARMPlatform|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8"
      ".0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i84|^=l0|^>l0|^?i2f78|^@ia0a0|^Ai"
      "2f78|^J[i9|i7|i6|i5|i3|i1c|]^B[MAppleSPMIController|AppleARMSPMIController|4|]^Ci0|" },
    { "com.apple.driver.AppleSPMIPMU", 135, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSPMIPMU|^FsKEXT|^3s1.0.1|^Gs1.0.1|^Ds/System/Library/Extensi"
      "ons/AppleSPMIPMU.kext|^Es/System/Library/Extensions/AppleSPMIPMU.kext/Contents/MacOS/AppleSPMIPMU|^4dIljW12z"
      "xNtW+wZhMteW38g==|^5dIljW12zxNtW+wZhMteW38g==|^HdApE3v7VqgbxkaBbj6zlZXJBD+Luy8fCLyJgHe2bP5x8=|^6sPrimary|^7t"
      "^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleDialogPMU|s1.0.0|=com.apple.driver.Apple"
      "EmbeddedTempSensor|s1.0.0|=com.apple.driver.AppleSMC|s1.0|=com.apple.iokit.IOHIDFamily|s1.4|=com.apple.kpi.b"
      "sd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.privat"
      "e|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i87|^=l0|^>l0|^?i2f36|^@ic8e0|^Ai2f36|^J[i9|i8|i7|i6|i"
      "5|i3|i26|i40|i3f|i86|i1c|]^B[MAppleDialogSPMIPMU|IOService|2|MAppleDialogSPMIPMUFunction|AppleARMFunction|0|"
      "MAppleDialogSPMIPMURTC|AppleARMRTC|1|]^Ci0|" },
    { "com.apple.driver.AppleSPU", 181, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSPU|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Extensions/Appl"
      "eSPU.kext|^Es/System/Library/Extensions/AppleSPU.kext/Contents/MacOS/AppleSPU|^4dT0FrS4fjNcGpVU5va5LGqA==|^5"
      "dT0FrS4fjNcGpVU5va5LGqA==|^Hd8/5XwRSqiaVwoMvVkimv0MkCqdr6BoJ16KfSFMmw+Ws=|^6sPrimary|^7t^I{=com.apple.driver"
      ".AppleA7IOP|s1.0.0|=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleFirmwareUpdateKext|s1.0."
      "0|=com.apple.driver.IOSlaveProcessor|s1.0.0|=com.apple.driver.RTBuddy|s1.0.0|=com.apple.iokit.CoreAnalyticsF"
      "amily|s1.0|=com.apple.iokit.IOHIDFamily|s2.0|=com.apple.iokit.IOReportFamily|s1.0|=com.apple.kpi.bsd|s14.0|="
      "com.apple.kpi.iokit|s14.0|=com.apple.kpi.libkern|s14.0|=com.apple.kpi.mach|s14.0|=com.apple.kpi.private|s22."
      "0|}^8f^9f^:t^;t^<ib5|^=l0|^>l0|^?i5f48|^@i403a4|^Ai5f48|^J[i8|i7|i6|i5|i3|i1a|i26|i13|i30|i28|i77|i1c|i29|]^"
      "B[MAppleSPUGrimaldiDriver|IOService|0|MAppleSPUDispADCDriver|IOService|0|MAppleAOPSMCDriver|IOService|0|MApp"
      "leAOPSMCFunction|AppleARMFunction|0|MAppleSPUProfileDriver|IOService|1|MAppleSPUFirmwareService|RTBuddyFirmw"
      "areService|1|MAppleSPUALSSealionDriver|AppleSPUALSDriver|0|MAppleSPUHapticsManagerDriver|IOService|0|MAppleS"
      "PUGNSSDriverUserClient|IOUserClient2022|0|MAppleSPUHIDDevice|IOHIDDevice|3|MAppleSPUGpioUnplugDriver|IOServi"
      "ce|0|MAppleSPUHapticsManagerUserClient|IOUserClient|0|MAppleSPUMarconiControl|IOService|0|MAppleSPUMarconiFu"
      "nction|AppleARMFunction|0|MAppleSPUFastpathDriverUserClient|IOUserClient2022|0|MAppleSPUALSSealionAccessoryD"
      "river|AppleSPUALSDriver|0|MAppleSPURemoteCrashdump|OSObject|0|MAppleSPUUserClient|IOUserClient|0|MAppleSPUDC"
      "PDriver|IOService|0|MAppleSPUALSDriver|AppleSPUHIDDriver|0|MAppleSPUAONPTDDriver|IOService|0|MAppleSPUProfil"
      "eDriverUserClient|IOUserClient|0|MAppleSPUDispADCUserClient|IOUserClient|0|MAppleSPUFastpathDriver|IOService"
      "|0|MAppleSPUGNSSDriver|IOService|0|MAppleSPUSingleShotReporter|IOService|0|MClientObject|OSObject|0|MAppleSP"
      "UCoexParams|OSObject|0|MAppleSPUHIDDriver|AppleEmbeddedHIDEventService|3|MAppleSPUFastpathClientObject|OSObj"
      "ect|0|MAppleSPUAppDriverUserClient|IOUserClient|0|MAppleSPUHIDDriverUserClient|IOUserClient|1|MAppleSPUFastp"
      "athInterface|IOService|0|MAppleSPUALSSunfishDriver|AppleSPUALSDriver|0|MAppleSPUAppDriver|IOService|1|MApple"
      "SPUSpkAmpStateFunction|AppleARMFunction|0|MAppleSPUPDMCLKDriver|IOService|0|MAppleSPUBoraUartDriver|IOServic"
      "e|0|MAppleLVBOOST|IOService|0|MAppleSPUControl|IOService|0|MAppleSPUBattChannelUserClient|IOUserClient|0|MAp"
      "pleSPU|IOService|b|MAppleSPUSimpleAsyncEventSource|IOEventSource|d|MAppleSPUProfileFirmwareDriver|IOService|"
      "0|MSPUCommand|IOCommand|6|MAppleSPUInterface|IOService|2|MAppleSPUAppInterface|AppleSPUInterface|3|MAppleSPU"
      "HIDInterface|AppleSPUInterface|3|MAppleSPUTimesync|IOService|1|MAppleSPUTimesyncV1|AppleSPUTimesync|0|MApple"
      "SPUTimesyncV2|AppleSPUTimesync|1|MAppleSPUHIDDeviceUserClient|IOUserClient|1|MAppleSPUMesaDriver|AppleSPUHID"
      "Driver|0|MAppleSPUBattChannelDriver|IOService|0|MAppleSPUFastpathCaptureObject|OSObject|0|]^Ci3|" },
    { "com.apple.security.SecureRemotePassword", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.security.SecureRemotePassword|^FsKEXT|^3s1.0|^Gs1.0|^Ds/System/Library/E"
      "xtensions/AppleSRP.kext|^Es/System/Library/Extensions/AppleSRP.kext/Contents/MacOS/AppleSRP|^4dFVKlaJk2O86RM"
      "e9b7icVxg==|^5dFVKlaJk2O86RMe9b7icVxg==|^HdSzMz8vkOnLPY84lqYV6aItMAwBydvodZShjV6P7TLj0=|^6sPrimary|^7t^I{=co"
      "m.apple.kpi.bsd|s11.0.0|=com.apple.kpi.libkern|s11.0.0|=com.apple.kpi.mach|s13.0.0|=com.apple.kpi.private|s1"
      "1.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i2a10|^@ia4cc|^Ai2a10|^Ci0|" },
    { "com.apple.driver.AppleSSE", 174, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSSE|^FsKEXT|^3s1.0|^Gs1.0.0|^Ds/System/Library/Extensions/Ap"
      "pleSSE.kext|^Es/System/Library/Extensions/AppleSSE.kext/Contents/MacOS/AppleSSE|^4dokQvA5RgPsOWpDhIpFlDGw==|"
      "^5dokQvA5RgPsOWpDhIpFlDGw==|^HdMw9ueW9Ys0opUHadsKJOpiNCR/bqse84F3bHGgtHgSQ=|^6sPrimary|^7t^I{=com.apple.driv"
      "er.AppleSEPManager|s1.0.0|=com.apple.driver.IOSlaveProcessor|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.i"
      "okit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.un"
      "supported|s8.0|}^8f^9f^:t^;t^<iae|^=l0|^>l0|^?i1ee8|^@i8754|^Ai1ee8|^J[i9|i8|i7|i6|i5|i3|i28|i2b|]^B[MAppleS"
      "SEUserClient|IOUserClient|2|MAppleSSEInterface|IOService|1|MAppleSSE|AppleSSEInterface|1|]^Ci0|" },
    { "com.apple.driver.AppleSamsungSerial", 156, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSamsungSerial|^FsKEXT|^3s1.0.0d1|^Ds/System/Library/Extensio"
      "ns/AppleSamsungSerial.kext|^Es/System/Library/Extensions/AppleSamsungSerial.kext/Contents/MacOS/AppleSamsung"
      "Serial|^4dN5ia0hUDMFaJ0ZHsK8OORQ==|^5dN5ia0hUDMFaJ0ZHsK8OORQ==|^Hd034pndZQAs2J03iCBC/kUdBe9IjhB0/TgrKyo2NAUf"
      "k=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleOnboardSerial|s1.0|=com"
      ".apple.iokit.IOSerialFamily|s1.0.4|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|"
      "s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i9c|^=l0|^>l0|^?i793|^@i1e30|^A"
      "i793|^J[i9|i7|i6|i5|i3|i3b|i3c|i1c|]^B[MAppleSamsungSerial|AppleMMIOSerial|1|]^Ci0|" },
    { "com.apple.driver.AppleSerialShim", 153, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSerialShim|^FsKEXT|^3s1|^Ds/System/Library/Extensions/AppleS"
      "erialShim.kext|^Es/System/Library/Extensions/AppleSerialShim.kext/Contents/MacOS/AppleSerialShim|^4dPcloHbd1"
      "Ma6pXnLa+Pyt0A==|^5dPcloHbd1Ma6pXnLa+Pyt0A==|^HdRSB6/cu9Cae1q4iPVR8/a5IjAQU/y2qBjbWi64XyXDA=|^6sPrimary|^7t^"
      "I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi"
      ".libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:"
      "t^;t^<i99|^=l0|^>l0|^?i7ca|^@ibf8|^Ai7ca|^J[i9|i8|i7|i6|i5|i3|i1c|]^B[MAppleSerialShim|IOService|1|]^Ci0|" },
    { "com.apple.driver.AppleSmartBatteryManager", 210, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSmartBatteryManager|^FsKEXT|^3s161.0.0|^Ds/System/Library/Ex"
      "tensions/AppleSmartBatteryManager.kext|^Es/System/Library/Extensions/AppleSmartBatteryManager.kext/Contents/"
      "MacOS/AppleSmartBatteryManager|^4dw/uY5C4wOSq7JgzwWP1BFw==|^5dw/uY5C4wOSq7JgzwWP1BFw==|^HdJkOFUHJACOQVyBHHBY"
      "qVPGSVjcbd2MrXQtiC2LtZHho=|^6sPrimary|^7t^I{=com.apple.driver.AppleAuthCP|s1.0.0|=com.apple.driver.AppleSMC|"
      "s1.0.0|=com.apple.kpi.bsd|s8.3.1|=com.apple.kpi.iokit|s8.3.1|=com.apple.kpi.libkern|s8.3.1|=com.apple.kpi.ma"
      "ch|s8.3.1|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupported|s8.3.1|}^8f^9f^:t^;t^<id2|^=l0|^>l0|^?i8a5e"
      "|^@i200c8|^Ai8a5e|^J[i9|i8|i7|i6|i5|i3|i40|ic6|]^B[MAppleSmartBatteryHFDataClient|OSObject|0|MAppleGasGaugeU"
      "pdate|IOService|0|MAppleGasGaugeUpdateUserClient|IOUserClient2022|0|MAppleBatteryAuth|AppleAuthCPRelayInterf"
      "ace|0|MAppleSmartBattery|IOPMPowerSource|1|MAppleSmartBatteryUserClient|IOUserClient2022|0|MAppleSmartBatter"
      "yManager|IOService|1|MAppleSmartBatteryManagerUserClient|IOUserClient|0|]^Ci0|" },
    { "com.apple.driver.AppleSmartIO2", 163, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSmartIO2|^FsKEXT|^3s1|^Ds/System/Library/Extensions/AppleSma"
      "rtIO2.kext|^Es/System/Library/Extensions/AppleSmartIO2.kext/Contents/MacOS/AppleSmartIO2|^4dfBrDj6vvPkiWvZOF"
      "j8p15A==|^5dfBrDj6vvPkiWvZOFj8p15A==|^HdKbz4htsRXDxXkFzX48PgEUuc4VFKOP+ZVR99ybFIrOY=|^6sPrimary|^7t^I{=com.a"
      "pple.driver.AppleA7IOP|s1.0.0|=com.apple.driver.IOSlaveProcessor|s1.0.0|=com.apple.driver.RTBuddy|s1.0.0|=co"
      "m.apple.iokit.IOCryptoAcceleratorFamily|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple."
      "kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|}^8f^9f^:t^;t^<ia3|^=l0|^>l0|^?i4f20|^"
      "@iba64|^Ai4f20|^J[i8|i7|i6|i5|i3|i10|i30|i28|i29|]^B[MAppleSmartIO|IOService|1|MAppleSmartIOUserClient|IOUse"
      "rClient2022|0|MAppleSmartIOCommand|IOCommand|50|MAppleSmartIOCommandPool|IOCommandPool|4|MAppleSmartIOEndpoi"
      "nt|OSObject|3|MAppleSmartIOControl|AppleSmartIOEndpoint|1|MAppleSmartIOPerf|AppleSmartIOEndpoint|1|MAppleSma"
      "rtIODMAController|IODMAController|1|MAppleSmartIODMA|AppleSmartIOEndpoint|2|MAppleSmartIODMANub|IOService|1|"
      "]^Ci0|" },
    { "com.apple.driver.AppleStockholmControl", 133, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleStockholmControl|^FsKEXT|^3s1.0.0|^Gs1.0.0|^Ds/System/Librar"
      "y/Extensions/AppleStockholmControl.kext|^Es/System/Library/Extensions/AppleStockholmControl.kext/Contents/Ma"
      "cOS/AppleStockholmControl|^4dVdh8Xcg9OI+8ndOAMNHYnw==|^5dVdh8Xcg9OI+8ndOAMNHYnw==|^Hd5SfM5sZ56V8KAg3BPsGqURx"
      "Xf+xfxOjsgnhM4jEd6+U=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleOnbo"
      "ardSerial|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi."
      "mach|s8.0|=com.apple.kpi.private|s22.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i85|^=l0|^>l0|^?i4680|"
      "^@i12898|^Ai4680|^J[i9|i8|i7|i6|i5|i3|i3c|i1c|]^B[MAppleStockholmControlConfig|IOService|1|MAppleStockholmCo"
      "ntrolUserClient|IOUserClient2022|0|MAppleStockholmRingBuffer|OSObject|0|MAppleStockholmSPMI|IOService|1|MApp"
      "leStockholmControl|IOService|1|MAppleStockholmDebugDevice|OSObject|0|]^Ci0|" },
    { "com.apple.driver.AppleUSBCardReader", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleUSBCardReader|^FsKEXT|^3s562|^Ds/System/Library/Extensions/A"
      "ppleStorageDrivers.kext/Contents/PlugIns/AppleUSBCardReader.kext|^Es/System/Library/Extensions/AppleStorageD"
      "rivers.kext/Contents/PlugIns/AppleUSBCardReader.kext/Contents/MacOS/AppleUSBCardReader|^4dmZRZZgAJOP+nB0o7GT"
      "wC3w==|^5dmZRZZgAJOP+nB0o7GTwC3w==|^HdO2XTYSQKvSmHx+1c1xWzLCxrnzXprc6+dlTZ1uuVqfg=|^6sPrimary|^7t^I{=com.app"
      "le.iokit.IOPCIFamily|s1.0.1|=com.apple.iokit.IOSCSIArchitectureModelFamily|s2.1.0|=com.apple.iokit.IOSCSIBlo"
      "ckCommandsDevice|s2.1.0|=com.apple.iokit.IOStorageFamily|s1.5.6|=com.apple.iokit.IOUSBHostFamily|s1.0.1|=com"
      ".apple.iokit.IOUSBMassStorageDriver|s1.0.0|=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple."
      "kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i19a0|^@ia40c|^Ai19a0|^Ci0|" },
    { "com.apple.driver.AppleUSBMassStorageInterfaceNub", 245, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleUSBMassStorageInterfaceNub|^FsKEXT|^3s562|^Ds/System/Library"
      "/Extensions/AppleStorageDrivers.kext/Contents/PlugIns/AppleUSBMassStorageInterfaceNub.kext|^Es/System/Librar"
      "y/Extensions/AppleStorageDrivers.kext/Contents/PlugIns/AppleUSBMassStorageInterfaceNub.kext/Contents/MacOS/A"
      "ppleUSBMassStorageInterfaceNub|^4dp2B0XCJYMGOoj8GBPRNGjQ==|^5dp2B0XCJYMGOoj8GBPRNGjQ==|^HdPqgNjGb3VvxlXEP3+K"
      "0ltvjkkaHocS7RoFRfIzKESRw=|^6sPrimary|^7t^I{=com.apple.iokit.IOPCIFamily|s1.0.1|=com.apple.iokit.IOSCSIArchi"
      "tectureModelFamily|s2.5.0|=com.apple.iokit.IOSCSIBlockCommandsDevice|s2.5.0|=com.apple.iokit.IOStorageFamily"
      "|s1.5.6|=com.apple.iokit.IOUSBHostFamily|s1.0.1|=com.apple.iokit.IOUSBMassStorageDriver|s1.0.0|=com.apple.kp"
      "i.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|}^8f^9f^:t"
      "^;t^<if5|^=l0|^>l0|^?i883|^@i1e18|^Ai883|^J[i7|i6|i5|i3|i46|i44|i16|i3a|i39|i45|]^B[Mcom_apple_driver_AppleU"
      "SBMassStorageInterfaceNub|IOUSBMassStorageInterfaceNub|0|]^Ci0|" },
    { "com.apple.driver.AppleUSBODD", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleUSBODD|^FsKEXT|^3s562|^Ds/System/Library/Extensions/AppleSto"
      "rageDrivers.kext/Contents/PlugIns/AppleUSBODD.kext|^Es/System/Library/Extensions/AppleStorageDrivers.kext/Co"
      "ntents/PlugIns/AppleUSBODD.kext/Contents/MacOS/AppleUSBODD|^4dSXKtHczzNlabH5+riw9iaQ==|^5dSXKtHczzNlabH5+riw"
      "9iaQ==|^HdsRorq3fE/90noiKT6bBhEkQwAdA98SpRowH1f85gbQs=|^6sPrimary|^7t^I{=com.apple.iokit.IOSCSIArchitectureM"
      "odelFamily|s1.0.0|=com.apple.iokit.IOSCSIMultimediaCommandsDevice|s1.0.0|=com.apple.iokit.IOStorageFamily|s1"
      ".0.0|=com.apple.iokit.IOUSBHostFamily|s1.0.1|=com.apple.iokit.IOUSBMassStorageDriver|s1.0.0|=com.apple.kpi.b"
      "sd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|}^8f^9f^:t^;f"
      "^<i0|^=l0|^>l0|^?i7a6|^@i15f4|^Ai7a6|^Ci0|" },
    { "com.apple.driver.AppleUSBTDM", 71, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleUSBTDM|^FsKEXT|^3s562|^Gs1.0.0|^Ds/System/Library/Extensions"
      "/AppleStorageDrivers.kext/Contents/PlugIns/AppleUSBTDM.kext|^Es/System/Library/Extensions/AppleStorageDriver"
      "s.kext/Contents/PlugIns/AppleUSBTDM.kext/Contents/MacOS/AppleUSBTDM|^4dz0PiI95QNlCz2y0yV4/LTg==|^5dz0PiI95QN"
      "lCz2y0yV4/LTg==|^Hdn0A0ZEtmFKqMIJ5deLVM2ch0dmkPx03XxxZuwO7uecA=|^6sPrimary|^7t^I{=com.apple.driver.AppleMobi"
      "leFileIntegrity|s1.0.1|=com.apple.iokit.IOSCSIArchitectureModelFamily|s2.1.0|=com.apple.iokit.IOSCSIBlockCom"
      "mandsDevice|s2.1.0|=com.apple.iokit.IOStorageFamily|s1.5.6|=com.apple.iokit.IOUSBHostFamily|s1.0.1|=com.appl"
      "e.iokit.IOUSBMassStorageDriver|s1.0.0|=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.l"
      "ibkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|=com.apple.kpi.private|s9.0.0|=com.apple.kpi.unsupported|s9.0.0|}^8"
      "f^9f^:t^;t^<i47|^=l0|^>l0|^?ie1d|^@iab4c|^Aie1d|^J[i9|i8|i7|i6|i5|i3|i46|i44|i16|i3a|i39|i14|]^B[MAppleTDMEf"
      "faceableNORDriver|IOSCSIPeripheralDeviceType00|0|MAppleTDMControlLUN|IOSCSIPeripheralDeviceType00|0|MAppleTD"
      "MAKSCommand|IOCommand|0|MAppleTDMType00|IOSCSIPeripheralDeviceType00|0|MAppleUSBTDMMassStorageClass|IOUSBMas"
      "sStorageDriver|0|MAppleTDMAKSServices|IOService|0|MAppleTDMBlockStorageServices|IOBlockStorageServices|0|MAp"
      "pleTDMAKSDriver|IOSCSIPeripheralDeviceType00|0|]^Ci1|" },
    { "com.apple.driver.AppleSummitLCD", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSummitLCD|^FsKEXT|^3s1.0.0|^Ds/System/Library/Extensions/App"
      "leSummitLCD.kext|^Es/System/Library/Extensions/AppleSummitLCD.kext/Contents/MacOS/AppleSummitLCD|^4dx29T7xg0"
      "N6ulbSev8ZmIRg==|^5dx29T7xg0N6ulbSev8ZmIRg==|^HdcOtz09MarzJ0hbsBSgszWUCFfnNW5Hsc5tS9deUFy20=|^6sPrimary|^7t^"
      "I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.iokit.IOAVFamily|s1.0|=com.apple.kpi.bsd|s8.0|=com.ap"
      "ple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f"
      "^9f^:t^;f^<i0|^=l0|^>l0|^?i152e|^@i69b8|^Ai152e|^Ci0|" },
    { "com.apple.driver.AppleSynopsysMIPIDSI", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSynopsysMIPIDSI|^FsKEXT|^3s1.0.0|^Ds/System/Library/Extensio"
      "ns/AppleSynopsysMIPIDSI.kext|^Es/System/Library/Extensions/AppleSynopsysMIPIDSI.kext/Contents/MacOS/AppleSyn"
      "opsysMIPIDSI|^4dkvQiCrekP3aXt6tIpuvLIw==|^5dkvQiCrekP3aXt6tIpuvLIw==|^HdMDONUQYE9b8lLR1O/cVzZ6QeSSxmC2f/ovWO"
      "USMj2kU=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.i"
      "okit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;f"
      "^<i0|^=l0|^>l0|^?i2d72|^@i8e70|^Ai2d72|^Ci0|" },
    { "com.apple.driver.AppleSyntheticGameController", 184, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSyntheticGameController|^FsKEXT|^3s13.4.9|^Gs1.0.0|^Ds/Syste"
      "m/Library/Extensions/AppleSyntheticGameController.kext|^Es/System/Library/Extensions/AppleSyntheticGameContr"
      "oller.kext/Contents/MacOS/AppleSyntheticGameController|^4dRIXF98bYOouaIOHwynLjYw==|^5dRIXF98bYOouaIOHwynLjYw"
      "==|^HdTx0zLFzdcRSDg8JyY4nwS79gcpF0Ytam+0oJAwgec4c=|^6sPrimary|^7t^I{=com.apple.iokit.IOHIDFamily|s2.0|=com.a"
      "pple.kpi.iokit|s22.0|=com.apple.kpi.libkern|s22.0|=com.apple.kpi.private|s22.0|}^8f^9f^:t^;t^<ib8|^=l0|^>l0|"
      "^?i1183|^@i50a8|^Ai1183|^J[i8|i6|i5|i26|]^B[MAppleGCResourceDeviceUserClient|IOUserClient2022|1|MAppleGCSynt"
      "heticDevice|IOHIDDevice|0|MAppleGCSyntheticDeviceUserClient|IOUserClient2022|0|MAppleGCResource|IOService|1|"
      "]^Ci0|" },
    { "com.apple.AppleSystemPolicy", 25, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.AppleSystemPolicy|^FsKEXT|^3s2.0.0|^Ds/System/Library/Extensions/AppleSy"
      "stemPolicy.kext|^Es/System/Library/Extensions/AppleSystemPolicy.kext/Contents/MacOS/AppleSystemPolicy|^4dq//"
      "Xe0V6P1a7EGrIylJX9A==|^5dq//Xe0V6P1a7EGrIylJX9A==|^HdGAypxkYHuOftW+zBz6RJFJ46YJ/u+d0AYYzO0sNwq+Q=|^6sPrimary"
      "|^7t^I{=com.apple.driver.AppleMobileFileIntegrity|s1.0.1|=com.apple.kpi.bsd|s16.0|=com.apple.kpi.dsep|s16.0|"
      "=com.apple.kpi.iokit|s16.0|=com.apple.kpi.libkern|s16.0|=com.apple.kpi.mach|s16.0|=com.apple.kpi.private|s16"
      ".0|=com.apple.kpi.unsupported|s16.0|=com.apple.security.quarantine|s3|=com.apple.security.sandbox|s300.0|}^8"
      "f^9f^:t^;t^<i19|^=l0|^>l0|^?i3242|^@ic28c|^Ai3242|^J[i17|i18|i9|i8|i7|i6|i5|i4|i3|i14|]^B[MAppleSystemPolicy"
      "UserClient|IOUserClient|2|MAppleSystemPolicy|IOService|1|]^Ci0|" },
    { "com.apple.driver.AppleT8020SOCTuner", 159, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleT8020SOCTuner|^FsKEXT|^3s1|^Ds/System/Library/Extensions/App"
      "leT8020SOCTuner.kext|^Es/System/Library/Extensions/AppleT8020SOCTuner.kext/Contents/MacOS/AppleT8020SOCTuner"
      "|^4dn1BBYVtZMySItRNVDUwLIg==|^5dn1BBYVtZMySItRNVDUwLIg==|^Hd4L/JrxZQoxt4BGMAwCfxEIbkADpLu1Y1WtQiJMVZ6hQ=|^6s"
      "Primary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.ApplePMGR|s1.0|=com.apple.iokit.IO"
      "ReportFamily|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.k"
      "pi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i9f|^=l0|^>l0|^?iae0"
      "|^@i1868|^Aiae0|^J[i9|i8|i7|i6|i5|i3|i1a|i75|i1c|]^B[MAppleSOCTuner|IOService|1|MAppleT8020SOCTuner|AppleSOC"
      "Tuner|1|]^Ci0|" },
    { "com.apple.driver.AppleT8103PCIeC", 103, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleT8103PCIeC|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Extensio"
      "ns/AppleT8103PCIeC.kext|^Es/System/Library/Extensions/AppleT8103PCIeC.kext/Contents/MacOS/AppleT8103PCIeC|^4"
      "dameS4RNBMUmbt+G9QC3ArQ==|^5dameS4RNBMUmbt+G9QC3ArQ==|^Hd4K0uLAPOrr5l1tz642w3lgfak6JRMv1iIzsd9JpJqgM=|^6sPri"
      "mary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleEmbeddedPCIE|s1.0.0|=com.apple.d"
      "river.ApplePIODMA|s1.0|=com.apple.driver.IODARTFamily|s1.0|=com.apple.iokit.IOPCIFamily|s2.7|=com.apple.ioki"
      "t.IOReportFamily|s1.0|=com.apple.iokit.IOThunderboltFamily|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iok"
      "it|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsu"
      "pported|s8.0|}^8f^9f^:t^;t^<i67|^=l0|^>l0|^?ib00c|^@i31ef0|^Aib00c|^J[i9|i8|i7|i6|i5|i3|i5b|i1a|i45|i2a|i52|"
      "i53|i1c|]^B[MAppleTunneledPCIE|IOPCIHostBridge|1|MAppleT8103PCIeC|AppleTunneledPCIE|2|MAppleTunneledPCIEUser"
      "Client|IOUserClient|0|MAPCIECPortControlFunction|AppleEmbeddedPCIEPortControlFunction|0|MApplePCIECHostBridg"
      "e|IOPCI2PCIBridge|2|MAPCIECMSIController|IOPCIMessagedInterruptController|2|MAppleT8103PCIeCPort|APCIECPort|"
      "2|MAPCIECPort|IOService|1|MApplePCIECLegacyIntController|IOInterruptController|2|]^Ci0|" },
    { "com.apple.driver.AppleT8103PCIeCPIODMA", 104, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleT8103PCIeCPIODMA|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Ex"
      "tensions/AppleT8103PCIeCPIODMA.kext|^Es/System/Library/Extensions/AppleT8103PCIeCPIODMA.kext/Contents/MacOS/"
      "AppleT8103PCIeCPIODMA|^4dlynxqB84NF2X6yVF/2EBKw==|^5dlynxqB84NF2X6yVF/2EBKw==|^Hde26+ASXv7tH2IWCq+ljbE85jA58"
      "Z6w+OMBiAx2FJk+Y=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.ApplePIODMA|s"
      "1.0|=com.apple.driver.IODARTFamily|s1.0|=com.apple.iokit.IOPCIFamily|s2.7|=com.apple.iokit.IOReportFamily|s1"
      ".0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=c"
      "om.apple.kpi.private|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i68|^=l0|^>l0|^?i103f|^@i7720|^Ai10"
      "3f|^J[i9|i8|i7|i6|i5|i3|i1a|i45|i2a|i52|i1c|]^B[MApplePCIeCPIODMA|ApplePIODMA|2|]^Ci0|" },
    { "com.apple.driver.AppleT8110", 88, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleT8110|^FsKEXT|^3s1|^Ds/System/Library/Extensions/AppleT8110."
      "kext|^Es/System/Library/Extensions/AppleT8110.kext/Contents/MacOS/AppleT8110|^4doCFiGT4MPLqd3a1Jvuvt0Q==|^5d"
      "oCFiGT4MPLqd3a1Jvuvt0Q==|^Hdqf0a3VqMZ1nv7rFEV9lDxa3QX+P52HOeTXNXlKOuAYg=|^6sPrimary|^7t^I{=com.apple.driver."
      "AppleARMPlatform|s1.0.0|=com.apple.driver.AppleFireStormErrorHandler|s1.0|=com.apple.iokit.IOReportFamily|s1"
      ".0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=c"
      "om.apple.kpi.private|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i58|^=l0|^>l0|^?i9003|^@i14654|^Ai9"
      "003|^J[i9|i8|i7|i6|i5|i3|i1a|i57|i1c|]^B[MAppleT8112MemCacheController|AppleMemCacheController|1|MAppleT8112"
      "MemCacheModeFunction|AppleARMFunction|2|MAppleT8112MemCachePanicFunction|AppleARMFunction|1|MAppleT8112MemCa"
      "cheFlushFunction|AppleARMFunction|1|MAppleT8112AMCPerfFunction|AppleARMFunction|0|MAppleT811xIO|AppleARMIO|1"
      "|MAppleT8112PlatformErrorHandler|IOService|1|MAppleT8110PlatformErrorHandler|IOService|0|MAppleT8110MemCache"
      "Controller|AppleMemCacheController|0|MAppleT8110MemCacheModeFunction|AppleARMFunction|0|MAppleT8110MemCacheP"
      "anicFunction|AppleARMFunction|0|MAppleT8110MemCacheFlushFunction|AppleARMFunction|0|MAppleT8110AMCPerfFuncti"
      "on|AppleARMFunction|0|]^Ci0|" },
    { "com.apple.driver.AppleT8110DART", 89, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleT8110DART|^FsKEXT|^3s1|^Ds/System/Library/Extensions/AppleT8"
      "110DART.kext|^Es/System/Library/Extensions/AppleT8110DART.kext/Contents/MacOS/AppleT8110DART|^4dTGweXATjO2yY"
      "rFpkJVuCBw==|^5dTGweXATjO2yYrFpkJVuCBw==|^HdnIBbCf8cPp4l1ZKGh1w6jU+ZKONjvZfqgDwtEKI9xkM=|^6sPrimary|^7t^I{=c"
      "om.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.IODARTFamily|s1.0.0|=com.apple.kpi.bsd|s8.4.1|=com"
      ".apple.kpi.iokit|s8.4.1|=com.apple.kpi.libkern|s8.4.1|=com.apple.kpi.mach|s8.4.1|=com.apple.kpi.private|s8.0"
      "|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i59|^=l0|^>l0|^?i307f|^@if470|^Ai307f|^J[i9|i8|i7|i6|i5|i3|i"
      "2a|i1c|]^B[MAppleT8110DART|IODART|19|]^Ci0|" },
    { "com.apple.driver.AppleT8112CLPC", 161, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleT8112CLPC|^FsKEXT|^3s1|^Ds/System/Library/Extensions/AppleT8"
      "112CLPC.kext|^Es/System/Library/Extensions/AppleT8112CLPC.kext/Contents/MacOS/AppleT8112CLPC|^4dskqegk33OmW5"
      "PcevTkINww==|^5dskqegk33OmW5PcevTkINww==|^HdgdRa2xtO+9YBEtlXd4LdNZFLe3z0WTaTwTiJvoGDVyk=|^6sPrimary|^7t^I{=c"
      "om.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.ApplePMGR|s1.0|=com.apple.iokit.IOReportFamily|s1."
      "0|=com.apple.iokit.IOSurface|s52.6.0|=com.apple.kec.Libm|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit"
      "|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupp"
      "orted|s8.0|}^8f^9f^:t^;t^<ia1|^=l0|^>l0|^?i4838|^@i56864|^Ai4838|^J[i9|i8|i7|i6|i5|i3|ie|i24|i1a|i75|i1c|]^B"
      "[MAppleCLPC|IOService|1|MAppleCLPCUserClient|IOUserClient|2|MAppleCLPCWorkLoop|IOWorkLoop|1|]^Ci0|" },
    { "com.apple.driver.AppleT8112PCIe", 102, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleT8112PCIe|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Extension"
      "s/AppleT8112PCIe.kext|^Es/System/Library/Extensions/AppleT8112PCIe.kext/Contents/MacOS/AppleT8112PCIe|^4dUX9"
      "l6vuHMlKH9zYfJGMdbA==|^5dUX9l6vuHMlKH9zYfJGMdbA==|^HdeS2aOphdCb9zg1/JV0/szkn/sYWDWkrYq082f9TXNzw=|^6sPrimary"
      "|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleEmbeddedPCIE|s1.0.0|=com.apple.iokit"
      ".IOPCIFamily|s2.7|=com.apple.iokit.IOReportFamily|s1.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=co"
      "m.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupported|s8."
      "0|}^8f^9f^:t^;t^<i66|^=l0|^>l0|^?i2830|^@ice54|^Ai2830|^J[i9|i8|i7|i6|i5|i3|i1a|i45|i53|i1c|]^B[MAppleT8110P"
      "CIePort|AppleT811xPCIePort|0|MAppleT811xPCIePort|AppleEmbeddedPCIEPort|1|MAppleT8110PCIe|AppleT811xPCIe|0|MA"
      "ppleT8112PCIePort|AppleT811xPCIePort|3|MAppleT811xPCIe|AppleEmbeddedPCIE|1|MAppleT8112PCIe|AppleT811xPCIe|1|"
      "]^Ci0|" },
    { "com.apple.driver.AppleT8112PMGR", 118, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleT8112PMGR|^FsKEXT|^3s1|^Ds/System/Library/Extensions/AppleT8"
      "112PMGR.kext|^Es/System/Library/Extensions/AppleT8112PMGR.kext/Contents/MacOS/AppleT8112PMGR|^4di9u0uLaXMQaY"
      "aejP06hHAQ==|^5di9u0uLaXMQaYaejP06hHAQ==|^HdiCGWeBh2kF5nkzLbFEFxP2ieVCfMUX6aMQFU1r61SfQ=|^6sPrimary|^7t^I{=c"
      "om.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.ApplePMGR|s1.0|=com.apple.kec.Libm|s1.0.0|=com.app"
      "le.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kp"
      "i.private|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i76|^=l0|^>l0|^?i4ffe|^@i25334|^Ai4ffe|^J[i9|i"
      "8|i7|i6|i5|i3|ie|i75|i1c|]^B[MAppleT8110PMGR|ApplePMGR|1|MAppleT8112PMGR|AppleT8110PMGR|1|]^Ci0|" },
    { "com.apple.driver.AppleTCA7408GPIOIC", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleTCA7408GPIOIC|^FsKEXT|^3s1.0.0|^Ds/System/Library/Extensions"
      "/AppleTCA7408GPIOIC.kext|^Es/System/Library/Extensions/AppleTCA7408GPIOIC.kext/Contents/MacOS/AppleTCA7408GP"
      "IOIC|^4dWgGbuoz6MXW4YoE9phltUw==|^5dWgGbuoz6MXW4YoE9phltUw==|^Hduf+Z4qM8BoysYxzU9d06HeoD4XeMqIFZ/fIshpBPrtc="
      "|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8."
      "0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;f^<i0|^=l"
      "0|^>l0|^?i91a|^@i2000|^Ai91a|^Ci0|" },
    { "com.apple.driver.AppleThunderboltDPAdapterFamily", 206, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleThunderboltDPAdapterFamily|^FsKEXT|^3s8.5.1|^Gs1.0.0|^Ds/Sys"
      "tem/Library/Extensions/AppleThunderboltDPAdapters.kext/Contents/PlugIns/AppleThunderboltDPAdapterFamily.kext"
      "|^Es/System/Library/Extensions/AppleThunderboltDPAdapters.kext/Contents/PlugIns/AppleThunderboltDPAdapterFam"
      "ily.kext/Contents/MacOS/AppleThunderboltDPAdapterFamily|^4dCJwO3fniMuKzrfUEDTgB8w==|^5dCJwO3fniMuKzrfUEDTgB8"
      "w==|^HdX97EMlkT0spF5bfozyKgCiQJ6PBizPGWDIY9Eav32Ik=|^6sPrimary|^7t^I{=com.apple.iokit.IOThunderboltFamily|s1"
      ".0.0|=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach"
      "|s9.0.0|}^8f^9f^:t^;t^<ice|^=l0|^>l0|^?iddf0|^@i3b794|^Aiddf0|^J[i7|i6|i5|i3|i5b|]^B[MAppleThunderboltDPAdap"
      "terFamily|IOThunderboltTunnelDriver|0|MAppleThunderboltDPAdapterFamilyBase|IOThunderboltTunnelDriver|1|MAppl"
      "eThunderboltDPPathManager|OSObject|0|MAppleThunderboltDPPathManagerOS|OSObject|4|MAppleThunderboltDPConnecti"
      "onManager|IOService|2|]^Ci1|" },
    { "com.apple.driver.AppleThunderboltDPInAdapter", 207, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleThunderboltDPInAdapter|^FsKEXT|^3s8.5.1|^Gs1.0.0|^Ds/System/"
      "Library/Extensions/AppleThunderboltDPAdapters.kext/Contents/PlugIns/AppleThunderboltDPInAdapter.kext|^Es/Sys"
      "tem/Library/Extensions/AppleThunderboltDPAdapters.kext/Contents/PlugIns/AppleThunderboltDPInAdapter.kext/Con"
      "tents/MacOS/AppleThunderboltDPInAdapter|^4d7gMhkd4SPDinxfwu/itNSw==|^5d7gMhkd4SPDinxfwu/itNSw==|^Hdul/lOod04"
      "qpqmCVeYmGt1hKhhbQBVR5RjtGCtlSpymA=|^6sPrimary|^7t^I{=com.apple.driver.AppleThunderboltDPAdapterFamily|s1.0."
      "0|=com.apple.iokit.IOThunderboltFamily|s1.0.0|=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.app"
      "le.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|}^8f^9f^:t^;t^<icf|^=l0|^>l0|^?i282b|^@i7d88|^Ai282b|^J[i7|"
      "i6|i5|i3|i5b|ice|]^B[MAppleThunderboltDPInAdapter|AppleThunderboltDPAdapterFamily|0|MAppleThunderboltDPInAda"
      "pterBase|AppleThunderboltDPAdapterFamilyBase|1|MAppleThunderboltDPInAdapterOS|AppleThunderboltDPInAdapterCM|"
      "4|MAppleThunderboltDPInAdapterOS2|AppleThunderboltDPInAdapterOS|0|MAppleThunderboltDPInAdapterCM|AppleThunde"
      "rboltDPInAdapterBase|1|]^Ci0|" },
    { "com.apple.driver.AppleThunderboltDPOutAdapter", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleThunderboltDPOutAdapter|^FsKEXT|^3s8.5.1|^Gs1.0.0|^Ds/System"
      "/Library/Extensions/AppleThunderboltDPAdapters.kext/Contents/PlugIns/AppleThunderboltDPOutAdapter.kext|^Es/S"
      "ystem/Library/Extensions/AppleThunderboltDPAdapters.kext/Contents/PlugIns/AppleThunderboltDPOutAdapter.kext/"
      "Contents/MacOS/AppleThunderboltDPOutAdapter|^4dUi4KtchuOBuWWS6eCBqnJg==|^5dUi4KtchuOBuWWS6eCBqnJg==|^HdrYBB6"
      "vpEPu5viHZiXmsQyjTMdVDB4hObsXE57hGvtg4=|^6sPrimary|^7t^I{=com.apple.driver.AppleThunderboltDPAdapterFamily|s"
      "1.0.0|=com.apple.iokit.IOThunderboltFamily|s1.0.0|=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com"
      ".apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i1cea8|^@i4692c|^Ai1cea8|"
      "^Ci0|" },
    { "com.apple.driver.AppleThunderboltEDMSource", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleThunderboltEDMSource|^FsKEXT|^3s5.0.3|^Gs1.0.0|^Ds/System/Li"
      "brary/Extensions/AppleThunderboltEDMService.kext/Contents/PlugIns/AppleThunderboltEDMSource.kext|^Es/System/"
      "Library/Extensions/AppleThunderboltEDMService.kext/Contents/PlugIns/AppleThunderboltEDMSource.kext/Contents/"
      "MacOS/AppleThunderboltEDMSource|^4dM/ngz1GWOa2rIV/JicB+kg==|^5dM/ngz1GWOa2rIV/JicB+kg==|^HdCmQ0vTVlyHH1wHw5R"
      "bwHHkn8xYwxmaGphxfNgjun7NE=|^6sPrimary|^7t^I{=com.apple.driver.AppleThunderboltDPAdapterFamily|s1.0.0|=com.a"
      "pple.driver.AppleThunderboltDPInAdapter|s1.0.0|=com.apple.iokit.IOThunderboltFamily|s1.0.0|=com.apple.kpi.bs"
      "d|s9.0.0|=com.apple.kpi.iokit|s9.0|=com.apple.kpi.libkern|s9.0|=com.apple.kpi.mach|s9.0.0|}^8f^9f^:t^;f^<i0|"
      "^=l0|^>l0|^?i1c2c|^@i89d0|^Ai1c2c|^Ci0|" },
    { "com.apple.driver.AppleThunderboltIP", 212, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleThunderboltIP|^FsKEXT|^3s4.0.3|^Ds/System/Library/Extensions"
      "/AppleThunderboltIP.kext|^Es/System/Library/Extensions/AppleThunderboltIP.kext/Contents/MacOS/AppleThunderbo"
      "ltIP|^4dz3N4gsPgP4CoXSVWeTdcwA==|^5dz3N4gsPgP4CoXSVWeTdcwA==|^HdoPhX00AKgoGmzEGSBGy6PM0DlWl3tTTMvrr/cXfdYPc="
      "|^6sPrimary|^7t^I{=com.apple.iokit.IONetworkingFamily|s2.0|=com.apple.iokit.IOPCIFamily|s2.0|=com.apple.ioki"
      "t.IOThunderboltFamily|s2.2.5|=com.apple.kpi.bsd|s11.0|=com.apple.kpi.iokit|s11.0|=com.apple.kpi.libkern|s11."
      "0|=com.apple.kpi.mach|s11.0|}^8f^9f^:t^;t^<id4|^=l0|^>l0|^?i2c9b2|^@i3779c|^Ai2c9b2|^J[i7|i6|i5|i3|i5b|i45|i"
      "32|]^B[MAppleThunderboltIPService|IOService|2|MAppleThunderboltIPMSMInterface|IOEthernetInterface|0|MAppleTh"
      "underboltIPTransmitter|IOService|0|MAppleThunderboltIPTransmitCommand|IOThunderboltTransmitCommand|0|MAppleT"
      "hunderboltIPReceiveCommand|IOThunderboltReceiveCommand|0|MAppleThunderboltIPControlCommand|IOThunderboltConf"
      "igXDomainResponseCommand|0|MAppleThunderboltIPPort|IOEthernetController|2|MAppleThunderboltIPConnection|IOSe"
      "rvice|0|]^Ci0|" },
    { "com.apple.driver.AppleThunderboltNHI", 92, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleThunderboltNHI|^FsKEXT|^3s7.2.81|^Gs1.0.0|^Ds/System/Library"
      "/Extensions/AppleThunderboltNHI.kext|^Es/System/Library/Extensions/AppleThunderboltNHI.kext/Contents/MacOS/A"
      "ppleThunderboltNHI|^4dPEEwrxekO7SKCERonsURnw==|^5dPEEwrxekO7SKCERonsURnw==|^Hdxinz1AbEZj4bMVc4QWxhEsnSpQh6va"
      "A14eis5HoeiRU=|^6sPrimary|^7t^I{=com.apple.driver.AppleGPIOICController|s1.0.0|=com.apple.driver.IODARTFamil"
      "y|s1.0.0|=com.apple.iokit.IOAccessoryManager|s1.0.0|=com.apple.iokit.IOPCIFamily|s1.0.0b1|=com.apple.iokit.I"
      "OPortFamily|s1.0|=com.apple.iokit.IOThunderboltFamily|s1.0.0|=com.apple.kpi.bsd|s9.0|=com.apple.kpi.iokit|s9"
      ".0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|=com.apple.kpi.private|s16.5.0|}^8f^9f^:t^;t^<"
      "i5c|^=l0|^>l0|^?i3c63b|^@i3ac18|^Ai3c63b|^J[i8|i7|i6|i5|i3|i5b|i43|i45|i3d|i2a|i5a|]^B[MAppleThunderboltGene"
      "ricHAL|IOService|1|MAppleThunderboltNHI|IOThunderboltNHI|1|MAppleThunderboltNHITransmitRing|IOThunderboltNHI"
      "TransmitRing|0|MAppleThunderboltNHIReceiveRingType7|AppleThunderboltNHIReceiveRingGenericACIO|0|MAppleThunde"
      "rboltNHITransmitRingManager|OSObject|0|MAppleThunderboltNHIMemoryBlock|OSObject|0|MAppleThunderboltHALType5|"
      "AppleThunderboltHALGenericACIO|2|MAppleThunderboltNHITransmitRingManagerType7|AppleThunderboltNHITransmitRin"
      "gManagerGenericACIO|0|MAppleThunderboltNHITransmitRingManagerType5|AppleThunderboltNHITransmitRingManagerGen"
      "ericACIO|0|MAppleThunderboltNHIReceiveRingManager|OSObject|0|MAppleThunderboltNHITransmitRingType5|AppleThun"
      "derboltNHITransmitRingGenericACIO|0|MAppleThunderboltNHIReceiveRing|IOThunderboltNHIReceiveRing|0|MAppleThun"
      "derboltNHIReceiveRingManagerType5|AppleThunderboltNHIReceiveRingManagerGenericACIO|0|MAppleThunderboltNHITra"
      "nsmitRingType7|AppleThunderboltNHITransmitRingGenericACIO|0|MAppleThunderboltNHIType5|AppleThunderboltNHIGen"
      "ericACIO|2|MAppleThunderboltNHIDARTVMAllocator|IODARTVMAllocatorGeneric|0|MAppleThunderboltNHIReceiveRingTyp"
      "e5|AppleThunderboltNHIReceiveRingGenericACIO|0|MAppleThunderboltHALGenericACIO|AppleThunderboltGenericHAL|1|"
      "MAppleThunderboltNHIReceiveRingManagerType7|AppleThunderboltNHIReceiveRingManagerGenericACIO|0|MAppleThunder"
      "boltNHIGenericACIO|AppleThunderboltNHI|1|MAppleThunderboltHALType7|AppleThunderboltHALGenericACIO|0|MAppleTh"
      "underboltNHIType7|AppleThunderboltNHIGenericACIO|0|MAppleThunderboltNHITransmitRingManagerGenericACIO|AppleT"
      "hunderboltNHITransmitRingManager|0|MAppleThunderboltNHIBufferMemoryBlock|AppleThunderboltNHIMemoryBlock|0|MA"
      "ppleThunderboltNHITransmitRingGenericACIO|AppleThunderboltNHITransmitRing|0|MAppleThunderboltNHIReceiveRingM"
      "anagerGenericACIO|AppleThunderboltNHIReceiveRingManager|0|MAppleThunderboltNHISubMemoryBlock|AppleThunderbol"
      "tNHIMemoryBlock|0|MAppleThunderboltNHIReceiveRingGenericACIO|AppleThunderboltNHIReceiveRing|0|]^Ci0|" },
    { "com.apple.driver.AppleThunderboltPCIDownAdapter", 204, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleThunderboltPCIDownAdapter|^FsKEXT|^3s4.1.1|^Gs1.0.0|^Ds/Syst"
      "em/Library/Extensions/AppleThunderboltPCIAdapters.kext/Contents/PlugIns/AppleThunderboltPCIDownAdapter.kext|"
      "^Es/System/Library/Extensions/AppleThunderboltPCIAdapters.kext/Contents/PlugIns/AppleThunderboltPCIDownAdapt"
      "er.kext/Contents/MacOS/AppleThunderboltPCIDownAdapter|^4d1vYN4f5oPmCbTRAXBjHG2Q==|^5d1vYN4f5oPmCbTRAXBjHG2Q="
      "=|^Hd7TvgWnpNBqrocTxhnPwt3rfMCggiFa8OvORHeKx7olo=|^6sPrimary|^7t^I{=com.apple.driver.AppleEmbeddedPCIE|s1.0."
      "0|=com.apple.iokit.IOPCIFamily|s1.0.0b1|=com.apple.iokit.IOThunderboltFamily|s1.0.0|=com.apple.kpi.bsd|s9.0."
      "0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|}^8f^9f^:t^;t^<icc|^="
      "l0|^>l0|^?i18cd|^@i51d8|^Ai18cd|^J[i7|i6|i5|i3|i5b|i45|i53|]^B[MAppleThunderboltPCIDownAdapter|IOThunderbolt"
      "TunnelDriver|1|MAppleThunderboltPCIDownAdapterType5|AppleThunderboltPCIDownAdapter|2|]^Ci0|" },
    { "com.apple.driver.AppleThunderboltPCIUpAdapter", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleThunderboltPCIUpAdapter|^FsKEXT|^3s4.1.1|^Gs1.0.0|^Ds/System"
      "/Library/Extensions/AppleThunderboltPCIAdapters.kext/Contents/PlugIns/AppleThunderboltPCIUpAdapter.kext|^Es/"
      "System/Library/Extensions/AppleThunderboltPCIAdapters.kext/Contents/PlugIns/AppleThunderboltPCIUpAdapter.kex"
      "t/Contents/MacOS/AppleThunderboltPCIUpAdapter|^4dpqpZFsq7NeOhkWukHLlnrg==|^5dpqpZFsq7NeOhkWukHLlnrg==|^Hd4uj"
      "zzRyv4LHMdorqyzZNO3P//+Ep3nPZRuDSrU1hklw=|^6sPrimary|^7t^I{=com.apple.driver.AppleThunderboltPCIDownAdapter|"
      "s1.0.0|=com.apple.iokit.IOPCIFamily|s1.0.0b1|=com.apple.iokit.IOThunderboltFamily|s1.0.0|=com.apple.kpi.bsd|"
      "s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|}^8f^9f^:t^;f^<i"
      "0|^=l0|^>l0|^?i487e|^@i18cd8|^Ai487e|^Ci0|" },
    { "com.apple.driver.AppleThunderboltUSBDownAdapter", 205, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleThunderboltUSBDownAdapter|^FsKEXT|^3s1.0.4|^Gs1.0.0|^Ds/Syst"
      "em/Library/Extensions/AppleThunderboltUSBAdapters.kext/Contents/PlugIns/AppleThunderboltUSBDownAdapter.kext|"
      "^Es/System/Library/Extensions/AppleThunderboltUSBAdapters.kext/Contents/PlugIns/AppleThunderboltUSBDownAdapt"
      "er.kext/Contents/MacOS/AppleThunderboltUSBDownAdapter|^4dyVjwRhk9Pjq8ybEa3tk0Bg==|^5dyVjwRhk9Pjq8ybEa3tk0Bg="
      "=|^HdMOidnqbBd1SIKKjOrcUn95cI9aUGdWj0R6sK1jbIJ7U=|^6sPrimary|^7t^I{=com.apple.iokit.IOThunderboltFamily|s1.0"
      ".0|=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s"
      "9.0.0|}^8f^9f^:t^;t^<icd|^=l0|^>l0|^?ib91|^@i1304|^Aib91|^J[i7|i6|i5|i3|i5b|]^B[MAppleThunderboltUSBDownAdap"
      "ter|IOThunderboltTunnelDriver|2|]^Ci0|" },
    { "com.apple.driver.AppleThunderboltUSBType2DownAdapter", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleThunderboltUSBType2DownAdapter|^FsKEXT|^3s1.0.4|^Gs1.0.0|^Ds"
      "/System/Library/Extensions/AppleThunderboltUSBAdapters.kext/Contents/PlugIns/AppleThunderboltUSBType2DownAda"
      "pter.kext|^Es/System/Library/Extensions/AppleThunderboltUSBAdapters.kext/Contents/PlugIns/AppleThunderboltUS"
      "BType2DownAdapter.kext/Contents/MacOS/AppleThunderboltUSBType2DownAdapter|^4dHbGaDwCFOzeZBuHQxRU8Sw==|^5dHbG"
      "aDwCFOzeZBuHQxRU8Sw==|^Hd2qic1TSC9UQzpYenOY6oATtBteCBpyFTBt9j9hpWxMQ=|^6sPrimary|^7t^I{=com.apple.iokit.IOTh"
      "underboltFamily|s1.0.0|=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|="
      "com.apple.kpi.mach|s9.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i1124|^@i1f98|^Ai1124|^Ci0|" },
    { "com.apple.driver.AppleThunderboltUSBType2UpAdapter", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleThunderboltUSBType2UpAdapter|^FsKEXT|^3s1.0.4|^Gs1.0.0|^Ds/S"
      "ystem/Library/Extensions/AppleThunderboltUSBAdapters.kext/Contents/PlugIns/AppleThunderboltUSBType2UpAdapter"
      ".kext|^Es/System/Library/Extensions/AppleThunderboltUSBAdapters.kext/Contents/PlugIns/AppleThunderboltUSBTyp"
      "e2UpAdapter.kext/Contents/MacOS/AppleThunderboltUSBType2UpAdapter|^4du1fhpdCVNYK128+VmNC5hQ==|^5du1fhpdCVNYK"
      "128+VmNC5hQ==|^HdGhuGU+DeMb060L+9csYxkU3LWq1zIkgQdRzYZTBH7j4=|^6sPrimary|^7t^I{=com.apple.driver.AppleThunde"
      "rboltUSBType2DownAdapter|s1.0.0|=com.apple.iokit.IOThunderboltFamily|s1.0.0|=com.apple.kpi.bsd|s9.0.0|=com.a"
      "pple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^"
      "?i442e|^@iae20|^Ai442e|^Ci0|" },
    { "com.apple.driver.AppleThunderboltUSBUpAdapter", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleThunderboltUSBUpAdapter|^FsKEXT|^3s1.0.4|^Gs1.0.0|^Ds/System"
      "/Library/Extensions/AppleThunderboltUSBAdapters.kext/Contents/PlugIns/AppleThunderboltUSBUpAdapter.kext|^Es/"
      "System/Library/Extensions/AppleThunderboltUSBAdapters.kext/Contents/PlugIns/AppleThunderboltUSBUpAdapter.kex"
      "t/Contents/MacOS/AppleThunderboltUSBUpAdapter|^4djecz3DmQMCewyRkP8YudGw==|^5djecz3DmQMCewyRkP8YudGw==|^Hd67+"
      "awfxst7RgFmIWsHACZCefM6tSSJ9/hZP/b/4Kkrs=|^6sPrimary|^7t^I{=com.apple.driver.AppleThunderboltUSBDownAdapter|"
      "s1.0.0|=com.apple.iokit.IOThunderboltFamily|s1.0.0|=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=co"
      "m.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i352d|^@i99f4|^Ai352d|^C"
      "i0|" },
    { "com.apple.driver.AppleThunderboltUTDM", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleThunderboltUTDM|^FsKEXT|^3s3.0.7|^Ds/System/Library/Extensio"
      "ns/AppleThunderboltUTDM.kext|^Es/System/Library/Extensions/AppleThunderboltUTDM.kext/Contents/MacOS/AppleThu"
      "nderboltUTDM|^4dlj/gm8wwPaCQPQWjnaBdrA==|^5dlj/gm8wwPaCQPQWjnaBdrA==|^HdtfbiaiW5EKvjVI1VB4oGXBm+FecikdSCFO43"
      "NXoh0TQ=|^6sPrimary|^7t^I{=com.apple.iokit.IOSCSIArchitectureModelFamily|s1.0.0|=com.apple.iokit.IOThunderbo"
      "ltFamily|s1.3.2|=com.apple.kpi.bsd|s9.0|=com.apple.kpi.iokit|s9.0|=com.apple.kpi.libkern|s9.0|=com.apple.kpi"
      ".mach|s9.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i13e0|^@i11470|^Ai13e0|^Ci0|" },
    { "com.apple.driver.AppleTopCaseHIDEventDriver", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleTopCaseHIDEventDriver|^FsKEXT|^3s9440.6|^Ds/System/Library/E"
      "xtensions/AppleTopCase.kext/Contents/PlugIns/AppleTopCaseHIDEventDriver.kext|^Es/System/Library/Extensions/A"
      "ppleTopCase.kext/Contents/PlugIns/AppleTopCaseHIDEventDriver.kext/Contents/MacOS/AppleTopCaseHIDEventDriver|"
      "^4dHgsopcc+MvqAHLbqWYKOnA==|^5dHgsopcc+MvqAHLbqWYKOnA==|^HdOuiUlTX3Rmw2SH6nXB7Z45RR9l0gVKFvXeMdjTNT2uk=|^6sP"
      "rimary|^7t^I{=com.apple.driver.AppleInputDeviceSupport|s7000.28|=com.apple.driver.AppleMultitouchDriver|s237"
      ".1|=com.apple.iokit.IOHIDFamily|s1.4|=com.apple.kpi.bsd|s9.6.0|=com.apple.kpi.iokit|s9.6.0|=com.apple.kpi.li"
      "bkern|s9.6.0|=com.apple.kpi.mach|s9.6.0|=com.apple.kpi.private|s9.6.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i2744|^@"
      "ib484|^Ai2744|^Ci0|" },
    { "com.apple.driver.AppleUSBTopCaseDriver", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleUSBTopCaseDriver|^FsKEXT|^3s9440.6|^Ds/System/Library/Extens"
      "ions/AppleTopCase.kext/Contents/PlugIns/AppleUSBTopCaseDriver.kext|^Es/System/Library/Extensions/AppleTopCas"
      "e.kext/Contents/PlugIns/AppleUSBTopCaseDriver.kext/Contents/MacOS/AppleUSBTopCaseDriver|^4dQGA86eeAPNS/P5AGY"
      "crTVA==|^5dQGA86eeAPNS/P5AGYcrTVA==|^HdwO2ry/DQbx5w/YkhV4XgE8zzig3cgteGeKZfiADLozA=|^6sPrimary|^7t^I{=com.ap"
      "ple.driver.AppleHIDKeyboard|s170.10|=com.apple.driver.AppleMultitouchDriver|s230.1|=com.apple.driver.usb.IOU"
      "SBHostHIDDevice|s1.0|=com.apple.iokit.IOHIDFamily|s1.5|=com.apple.iokit.IOUSBHostFamily|s1.0.1|=com.apple.kp"
      "i.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|=com.apple"
      ".kpi.private|s8.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i7d2|^@i5f8|^Ai7d2|^Ci0|" },
    { "com.apple.driver.AppleTrustedAccessory", 215, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleTrustedAccessory|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Ex"
      "tensions/AppleTrustedAccessory.kext|^Es/System/Library/Extensions/AppleTrustedAccessory.kext/Contents/MacOS/"
      "AppleTrustedAccessory|^4drY016bydNLOG9cKQs/g5wg==|^5drY016bydNLOG9cKQs/g5wg==|^Hd1adv4t4MWUix+gOij5sr6Y+QFeA"
      "oAdxZTqsFzt4cbrg=|^6sPrimary|^7t^I{=com.apple.driver.AppleSMC|s1.0|=com.apple.iokit.AppleSEPGenericTransfer|"
      "s1.0.0|=com.apple.iokit.CoreAnalyticsFamily|s1.0|=com.apple.iokit.IOHIDFamily|s1.4|=com.apple.kpi.bsd|s8.0|="
      "com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=c"
      "om.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<id7|^=l0|^>l0|^?i7eb3|^@i21ccc|^Ai7eb3|^J[i9|i8|i7|i6|i5|i3|i26"
      "|i13|id6|i40|]^B[MAppleTrustedAccessoryInterface|IOService|0|MTAAsyncReport|OSObject|0|MAppleTrustedAccessor"
      "y|AppleTrustedAccessoryInterface|0|MAppleTrustedAccessoryManagerInterface|IOService|1|MTADetachedAccessory|O"
      "SObject|0|MTAAccessoryEvent|OSObject|0|MTAGateLock|OSObject|2|MAppleTrustedAccessoryManager|AppleTrustedAcce"
      "ssoryManagerInterface|1|MAppleTrustedAccessoryManagerUserClient|IOUserClient|0|MAppleTrustedAccessoryAnalyti"
      "cs|OSObject|1|]^Ci1|" },
    { "com.apple.driver.AppleTypeCPhy", 106, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleTypeCPhy|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library/Extensions/A"
      "ppleTypeCPhy.kext|^Es/System/Library/Extensions/AppleTypeCPhy.kext/Contents/MacOS/AppleTypeCPhy|^4dQfmSwkUEM"
      "hCzTX39GhT8PA==|^5dQfmSwkUEMhCzTX39GhT8PA==|^Hd637NNq2zvKdIR9Ix5ICNpWkY08L4b0ZCfktyCfUKRRo=|^6sPrimary|^7t^I"
      "{=com.apple.driver.AppleARMPlatform|s1.0.2|=com.apple.driver.usb.AppleUSBCommon|s1.0|=com.apple.iokit.IOAcce"
      "ssoryManager|s1.0|=com.apple.iokit.IOPortFamily|s1.0|=com.apple.kpi.bsd|s19.0|=com.apple.kpi.iokit|s19.0|=co"
      "m.apple.kpi.libkern|s19.0|=com.apple.kpi.mach|s19.0|=com.apple.kpi.private|s19.0|}^8f^9f^:t^;t^<i6a|^=l0|^>l"
      "0|^?i309b|^@i12330|^Ai309b|^J[i8|i7|i6|i5|i3|i43|i3d|i41|i1c|]^B[MAppleTypeCPhyUSBInterface|AppleTypeCPhyInt"
      "erface|8|MAppleTypeCPhy|IOService|1|MAppleTypeCPhyCIOInterface|AppleTypeCPhyInterface|2|MAppleTypeCPhyDispla"
      "yPortInterface|AppleTypeCPhyInterface|6|MAppleTypeCPhyInterface|OSObject|3|]^Ci5|" },
    { "com.apple.driver.AppleT8103TypeCPhy", 146, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleT8103TypeCPhy|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library/Extensi"
      "ons/AppleTypeCPhy.kext/Contents/PlugIns/AppleT8103TypeCPhy.kext|^Es/System/Library/Extensions/AppleTypeCPhy."
      "kext/Contents/PlugIns/AppleT8103TypeCPhy.kext/Contents/MacOS/AppleT8103TypeCPhy|^4dA5crzpKYNYia+d9D7OY2Cw==|"
      "^5dA5crzpKYNYia+d9D7OY2Cw==|^HdwvGbLMuh+eWqX9sJLXWKN6VJdn2+lVBSvCrucKCfmYo=|^6sPrimary|^7t^I{=com.apple.driv"
      "er.AppleTypeCPhy|s1.0|=com.apple.iokit.IOAccessoryManager|s1.0|=com.apple.iokit.IOPortFamily|s1.0|=com.apple"
      ".kpi.bsd|s19.0|=com.apple.kpi.iokit|s19.0|=com.apple.kpi.libkern|s19.0|=com.apple.kpi.mach|s19.0|}^8f^9f^:t^"
      ";t^<i92|^=l0|^>l0|^?i19383|^@i43cb8|^Ai19383|^J[i7|i6|i5|i3|i43|i3d|i6a|]^B[MAppleT8103TypeCPhy|AppleTypeCPh"
      "y|1|]^Ci1|" },
    { "com.apple.driver.AppleT8112TypeCPhy", 147, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleT8112TypeCPhy|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library/Extensi"
      "ons/AppleTypeCPhy.kext/Contents/PlugIns/AppleT8112TypeCPhy.kext|^Es/System/Library/Extensions/AppleTypeCPhy."
      "kext/Contents/PlugIns/AppleT8112TypeCPhy.kext/Contents/MacOS/AppleT8112TypeCPhy|^4duu8Wz7ZSMhSjxht+0W1Z3A==|"
      "^5duu8Wz7ZSMhSjxht+0W1Z3A==|^Hdie1nnW8BL2hyNKyZUmvGVIKqEYT6yUnyPte0WxNXmto=|^6sPrimary|^7t^I{=com.apple.driv"
      "er.AppleT8103TypeCPhy|s1.0|=com.apple.driver.AppleTypeCPhy|s1.0|=com.apple.iokit.IOAccessoryManager|s1.0|=co"
      "m.apple.iokit.IOPortFamily|s1.0|=com.apple.kpi.bsd|s19.0|=com.apple.kpi.iokit|s19.0|=com.apple.kpi.libkern|s"
      "19.0|=com.apple.kpi.mach|s19.0|}^8f^9f^:t^;t^<i93|^=l0|^>l0|^?i550e|^@ib59c|^Ai550e|^J[i7|i6|i5|i3|i43|i3d|i"
      "6a|i92|]^B[MAppleT8112TypeCPhy|AppleT8103TypeCPhy|2|]^Ci0|" },
    { "com.apple.driver.AppleTypeCRetimer", 164, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleTypeCRetimer|^FsKEXT|^3s1.0.0|^Ds/System/Library/Extensions/"
      "AppleTypeCRetimer.kext|^Es/System/Library/Extensions/AppleTypeCRetimer.kext/Contents/MacOS/AppleTypeCRetimer"
      "|^4d/a1GJORqPemxC/sSGp52TA==|^5d/a1GJORqPemxC/sSGp52TA==|^HdUkZKDdeknVscarKVzpyQ0/DqqDPXkCAPugJKPMcmTfs=|^6s"
      "Primary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.kpi.bsd|s9.0|=com.apple.kpi.iokit|s9.0.0|"
      "=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|=com.apple.kpi.private|s22.0|=com.apple.kpi.unsuppo"
      "rted|s8.0|}^8f^9f^:t^;t^<ia4|^=l0|^>l0|^?i260b|^@i8c0c|^Ai260b|^J[i9|i8|i7|i6|i5|i3|i1c|]^B[MAppleTypeCRetim"
      "er|IOService|2|MAppleTypeCRetimerCrashReportSection|OSObject|0|MAppleTypeCRetimerCrashReport|OSObject|0|MApp"
      "leTypeCRetimerReporter|IOService|0|MAppleTypeCRetimerUserClient|IOUserClient2022|0|]^Ci0|" },
    { "com.apple.driver.AppleUIO", 73, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleUIO|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library/Extensions/AppleU"
      "IO.kext|^Es/System/Library/Extensions/AppleUIO.kext/Contents/MacOS/AppleUIO|^4dSwsu+4oyMhS3yMxsJeHGdw==|^5dS"
      "wsu+4oyMhS3yMxsJeHGdw==|^HdswlgHZDse+ZfkVW1rl+eue3g6nnEZfa0J+59MQ42rWo=|^6sPrimary|^7t^I{=com.apple.driver.I"
      "ODARTFamily|s1.0.0|=com.apple.iokit.IOPCIFamily|s1.6|=com.apple.kpi.bsd|s8.0.0b2|=com.apple.kpi.iokit|s8.0.0"
      "b2|=com.apple.kpi.libkern|s8.0.0b2|=com.apple.kpi.mach|s8.0.0b2|=com.apple.kpi.private|s8.0.0b2|}^8f^9f^:t^;"
      "t^<i49|^=l0|^>l0|^?i1480|^@i3364|^Ai1480|^J[i8|i7|i6|i5|i3|i45|i2a|]^B[MAppleUIOPCIDARTVMAllocator|IODARTVMA"
      "llocatorGeneric|0|MAppleUIOPCIUserClient|IOUserClient2022|0|MAppleUIOMem|IOService|1|MAppleUIOMemUserClient|"
      "IOUserClient2022|0|MAppleUIOPCI|IOService|0|]^Ci0|" },
    { "com.apple.driver.usb.cdc.acm", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.cdc.acm|^FsKEXT|^3s5.0.0|^Gs5.0|^Ds/System/Library/Extensions"
      "/AppleUSBACM.kext|^Es/System/Library/Extensions/AppleUSBACM.kext/Contents/MacOS/AppleUSBACM|^4dNZjPY9m6Pqasw"
      "EF5FgvGFA==|^5dNZjPY9m6PqaswEF5FgvGFA==|^Hdv4EPmC9VPfKk5HSoGHBw/qO93ywXEJA+dVEVCZtWp70=|^6sPrimary|^7t^I{=co"
      "m.apple.driver.usb.AppleUSBHostCompositeDevice|s1.0|=com.apple.driver.usb.cdc|s5.0|=com.apple.driver.usb.net"
      "working|s5.0|=com.apple.driver.usb.serial|s5.0|=com.apple.iokit.IOSerialFamily|s11.0|=com.apple.iokit.IOUSBH"
      "ostFamily|s1.0.1|=com.apple.kpi.bsd|s14.0.0|=com.apple.kpi.iokit|s14.0.0|=com.apple.kpi.libkern|s14.0.0|=com"
      ".apple.kpi.mach|s14.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i850|^@i2b88|^Ai850|^Ci0|" },
    { "com.apple.driver.AppleUSBAudio", 234, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleUSBAudio|^FsKEXT|^3s841.2|^Gs1.8.8|^Ds/System/Library/Extens"
      "ions/AppleUSBAudio.kext|^Es/System/Library/Extensions/AppleUSBAudio.kext/Contents/MacOS/AppleUSBAudio|^4d83i"
      "C6Nw/PJaGWtU/oAd7YQ==|^5d83iC6Nw/PJaGWtU/oAd7YQ==|^Hd5d07xjnszZQETQZ3rojjdmW+e/Nl8BObiEwUlDMHzUc=|^6sPrimary"
      "|^7t^I{=com.apple.driver.AppleAudioClockLibs|s1.0|=com.apple.driver.AppleUSBHostMergeProperties|s1.0|=com.ap"
      "ple.driver.usb.AppleUSBHostCompositeDevice|s1.1|=com.apple.iokit.IOAudioFamily|s203.1|=com.apple.iokit.IOPCI"
      "Family|s2.9|=com.apple.iokit.IOUSBHostFamily|s1.1|=com.apple.kpi.bsd|s14.1.0|=com.apple.kpi.iokit|s14.1.0|=c"
      "om.apple.kpi.libkern|s14.1.0|=com.apple.kpi.mach|s14.1.0|=com.apple.kpi.private|s20.4.0|}^8f^9f^:t^;t^<iea|^"
      "=l0|^>l0|^?i3900|^@i6496c|^Ai3900|^J[i8|i7|i6|i5|i3|i44|i45|ie9|i89|i42|i1e|]^B[MAppleUSBAudioControlInterfa"
      "ce|OSObject|0|MAppleUSBAudioDevice|IOAudioDevice|0|MAppleUSBAudioIsocFrameList|OSObject|0|MAppleUSBAudioEngi"
      "ne|IOAudioEngine|0|MAppleUSBAudioPlugin|IOService|0|MAUAADC3ClassSpecificDescriptorFetcher|OSObject|0|MApple"
      "USBAudioDictionary|OSDictionary|0|MAUAConfigurationDictionary|AppleUSBAudioDictionary|0|MAUAControlDictionar"
      "y|AppleUSBAudioDictionary|0|MAUAStreamDictionary|AppleUSBAudioDictionary|0|MAUAEndpointDictionary|AppleUSBAu"
      "dioDictionary|0|MAUAASEndpointDictionary|AUAEndpointDictionary|0|MAUAInputTerminalDictionary|AUAUnitDictiona"
      "ry|0|MAUAOutputTerminalDictionary|AUAUnitDictionary|0|MAUAMixerUnitDictionary|AUAUnitDictionary|0|MAUASelect"
      "orUnitDictionary|AUAUnitDictionary|0|MAUAEffectUnitDictionary|AUAUnitDictionary|0|MAUAProcessingUnitDictiona"
      "ry|AUAUnitDictionary|0|MAUAFeatureUnitDictionary|AUAUnitDictionary|0|MAUAExtensionUnitDictionary|AUAUnitDict"
      "ionary|0|MAUAClockSourceDictionary|AUAUnitDictionary|0|MAUAClockSelectorDictionary|AUAUnitDictionary|0|MAUAC"
      "lockMultiplierDictionary|AUAUnitDictionary|0|MAUAUnitDictionary|AppleUSBAudioDictionary|0|MAppleUSBAudioStre"
      "am|IOAudioStream|0|MAppleUSBAudioStreamNode|IOService|0|MAppleUSBAudioControlNub|IOService|2|MAppleUSBAudioC"
      "omposite|AppleUSBHostCompositeDevice|0|MAppleUSBAudioIsocPipe|OSObject|0|MAppleUSBAudioInterruptPipe|OSObjec"
      "t|0|]^Ci0|" },
    { "com.apple.driver.usb.cdc", 235, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.cdc|^FsKEXT|^3s5.0.0|^Gs5.0|^Ds/System/Library/Extensions/App"
      "leUSBCDC.kext|^Es/System/Library/Extensions/AppleUSBCDC.kext/Contents/MacOS/AppleUSBCDC|^4dYwoR5nz4PS6ZYRugt"
      "t4npg==|^5dYwoR5nz4PS6ZYRugtt4npg==|^HdXLhvmqA/rsl9GmK5a+YUrrataCaWhrSGzcdHGqBSYBA=|^6sPrimary|^7t^I{=com.ap"
      "ple.driver.usb.AppleUSBHostCompositeDevice|s1.0|=com.apple.driver.usb.networking|s5.0|=com.apple.iokit.IOUSB"
      "HostFamily|s1.0.1|=com.apple.kpi.bsd|s14.0.0|=com.apple.kpi.iokit|s14.0.0|=com.apple.kpi.libkern|s14.0.0|=co"
      "m.apple.kpi.mach|s14.0.0|}^8f^9f^:t^;t^<ieb|^=l0|^>l0|^?i828|^@i2258|^Ai828|^J[i7|i6|i5|i3|i44|id0|i89|]^B[M"
      "AppleUSBCDCCompositeDevice|AppleUSBHostCompositeDevice|0|MAppleUSBCDCControl|IOService|0|]^Ci0|" },
    { "com.apple.driver.usb.AppleUSBCommon", 65, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleUSBCommon|^FsKEXT|^3s1.0|^Gs1.0|^Ds/System/Library/Exten"
      "sions/AppleUSBCommon.kext|^Es/System/Library/Extensions/AppleUSBCommon.kext/Contents/MacOS/AppleUSBCommon|^4"
      "dXyLSE5xWM4qjAYHKekPP9g==|^5dXyLSE5xWM4qjAYHKekPP9g==|^Hd99cEF7/Qm9pV285PH5poioTK2M0qzRute8VuzVIlMA0=|^6sPri"
      "mary|^7t^I{=com.apple.kpi.bsd|s23.0.0|=com.apple.kpi.iokit|s23.0.0|=com.apple.kpi.libkern|s23.0.0|=com.apple"
      ".kpi.mach|s23.0.0|}^8f^9f^:t^;t^<i41|^=l0|^>l0|^?ia8f|^@i5474|^Aia8f|^J[i7|i6|i5|i3|]^B[MAppleUSBSparseArray"
      "|OSCollection|5|MAppleUSBRequestPool|IOCommandPool|2|MAppleUSBRequest|IOCommand|1|MAppleUSBRequestCompleter|"
      "IOEventSource|1|MAppleUSBDescriptor|OSObject|6d|MAppleUSBDescriptorCache|OSObject|12|]^Ci10|" },
    { "com.apple.driver.usb.AppleUSBVHCICommon", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleUSBVHCICommon|^FsKEXT|^3s1.0|^Gs1.0|^Ds/System/Library/E"
      "xtensions/AppleUSBCommon.kext/Contents/PlugIns/AppleUSBVHCICommon.kext|^Es/System/Library/Extensions/AppleUS"
      "BCommon.kext/Contents/PlugIns/AppleUSBVHCICommon.kext/Contents/MacOS/AppleUSBVHCICommon|^4dWehS3jbJOLuO7SFA/"
      "Mq3+A==|^5dWehS3jbJOLuO7SFA/Mq3+A==|^HdKTuhTw+ZS7vVML+9FGTp4WBEd1Zu0FoQsERas1H2uLs=|^6sPrimary|^7t^I{=com.ap"
      "ple.driver.usb.AppleUSBCommon|s1.0|=com.apple.iokit.IOUSBHostFamily|s1.2|=com.apple.kpi.bsd|s23.0.0|=com.app"
      "le.kpi.iokit|s23.0.0|=com.apple.kpi.libkern|s23.0.0|=com.apple.kpi.mach|s23.0.0|=com.apple.kpi.unsupported|s"
      "23.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i13cc|^@i4064|^Ai13cc|^Ci0|" },
    { "com.apple.driver.usb.AppleUSBVHCICommonRSM", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleUSBVHCICommonRSM|^FsKEXT|^3s1.0|^Gs1.0|^Ds/System/Librar"
      "y/Extensions/AppleUSBCommon.kext/Contents/PlugIns/AppleUSBVHCICommonRSM.kext|^Es/System/Library/Extensions/A"
      "ppleUSBCommon.kext/Contents/PlugIns/AppleUSBVHCICommonRSM.kext/Contents/MacOS/AppleUSBVHCICommonRSM|^4dvO1Th"
      "7tCOGSMagGjILKGpA==|^5dvO1Th7tCOGSMagGjILKGpA==|^Hdac3vbQx5QB1ce8J1eSbQOGFnecmCaqJNCprklupwb5k=|^6sPrimary|^"
      "7t^I{=com.apple.driver.usb.AppleUSBCommon|s1.0|=com.apple.driver.usb.AppleUSBVHCICommon|s1.0|=com.apple.ioki"
      "t.IORSMFamily|s1.0|=com.apple.kpi.bsd|s23.0.0|=com.apple.kpi.iokit|s23.0.0|=com.apple.kpi.libkern|s23.0.0|=c"
      "om.apple.kpi.mach|s23.0.0|=com.apple.kpi.unsupported|s23.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i2214|^@i5340|^Ai"
      "2214|^Ci0|" },
    { "com.apple.driver.AppleUSBDeviceMux", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleUSBDeviceMux|^FsKEXT|^3s1.0.0d1|^Ds/System/Library/Extension"
      "s/AppleUSBDeviceMux.kext|^Es/System/Library/Extensions/AppleUSBDeviceMux.kext/Contents/MacOS/AppleUSBDeviceM"
      "ux|^4dd3lUYwrzN/6AV4zt86FMdw==|^5dd3lUYwrzN/6AV4zt86FMdw==|^HdSgnblcVk9XmDHUzUDy6hkEuWUXkynsdOT+73tIRkpJg=|^"
      "6sPrimary|^7t^I{=com.apple.iokit.IOUSBDeviceFamily|s2.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=c"
      "om.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupported|s8"
      ".0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i19d6|^@i59ac|^Ai19d6|^Ci0|" },
    { "com.apple.driver.AppleUSBDeviceNCM", 209, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleUSBDeviceNCM|^FsKEXT|^3s5.0.0|^Ds/System/Library/Extensions/"
      "AppleUSBDeviceNCM.kext|^Es/System/Library/Extensions/AppleUSBDeviceNCM.kext/Contents/MacOS/AppleUSBDeviceNCM"
      "|^4duK/CTscMPzGiKEGLqd3K4A==|^5duK/CTscMPzGiKEGLqd3K4A==|^Hd1f075HURM0OtGwjTxDzJ+hPRkjMcPuVabM3u3F6BA2A=|^6s"
      "Primary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.usb.networking|s5.0|=com.apple.iok"
      "it.IONetworkingFamily|s3.3|=com.apple.iokit.IOUSBDeviceFamily|s2.0.0|=com.apple.kpi.bsd|s14.0.0|=com.apple.k"
      "pi.iokit|s14.0.0|=com.apple.kpi.libkern|s14.0.0|=com.apple.kpi.mach|s14.0.0|=com.apple.kpi.private|s14.0.0|}"
      "^8f^9f^:t^;t^<id1|^=l0|^>l0|^?i118b|^@i7360|^Ai118b|^J[i8|i7|i6|i5|i3|i8f|i32|id0|i1c|]^B[MAppleUSBDeviceNCM"
      "PrivateEthernetInterface|IOEthernetInterface|2|MAppleUSBDeviceNCMData|IOEthernetController|4|MAppleUSBDevice"
      "NCMControl|IOService|4|]^Ci0|" },
    { "com.apple.driver.usb.cdc.ecm", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.cdc.ecm|^FsKEXT|^3s5.0.0|^Gs5.0|^Ds/System/Library/Extensions"
      "/AppleUSBECM.kext|^Es/System/Library/Extensions/AppleUSBECM.kext/Contents/MacOS/AppleUSBECM|^4dxGjhJ3/zNVqyu"
      "msK0g5NAQ==|^5dxGjhJ3/zNVqyumsK0g5NAQ==|^HdaLJ1jS8i0qBf1ejQ9dXsAEa5L8il6+oCIdjgv75hi/g=|^6sPrimary|^7t^I{=co"
      "m.apple.driver.AppleUSBHostMergeProperties|s1.0|=com.apple.driver.usb.cdc|s5.0|=com.apple.driver.usb.network"
      "ing|s5.0|=com.apple.iokit.IONetworkingFamily|s3.2|=com.apple.iokit.IOUSBHostFamily|s1.0.1|=com.apple.kpi.bsd"
      "|s14.0.0|=com.apple.kpi.iokit|s14.0.0|=com.apple.kpi.libkern|s14.0.0|=com.apple.kpi.mach|s14.0.0|}^8f^9f^:t^"
      ";f^<i0|^=l0|^>l0|^?i9cc|^@i3e70|^Ai9cc|^Ci0|" },
    { "com.apple.driver.usb.ethernet.asix", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.ethernet.asix|^FsKEXT|^3s5.0.0|^Gs5.0|^Ds/System/Library/Exte"
      "nsions/AppleUSBEthernet.kext|^Es/System/Library/Extensions/AppleUSBEthernet.kext/Contents/MacOS/AppleUSBEthe"
      "rnet|^4dRxngGenyPbCDT3ggaLxfPA==|^5dRxngGenyPbCDT3ggaLxfPA==|^HdleVPXtgEFDQAo1X9m353H8QurpDtDq/tj2eIqzYnq0k="
      "|^6sPrimary|^7t^I{=com.apple.driver.usb.AppleUSBHostCompositeDevice|s1.0|=com.apple.driver.usb.networking|s5"
      ".0|=com.apple.iokit.IONetworkingFamily|s3.2|=com.apple.iokit.IOUSBHostFamily|s1.0.1|=com.apple.kpi.bsd|s14.0"
      ".0|=com.apple.kpi.iokit|s14.0.0|=com.apple.kpi.libkern|s14.0.0|=com.apple.kpi.mach|s14.0.0|}^8f^9f^:t^;f^<i0"
      "|^=l0|^>l0|^?i16d0|^@i1029c|^Ai16d0|^Ci0|" },
    { "com.apple.macos.driver.AppleUSBEthernetHost", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.macos.driver.AppleUSBEthernetHost|^FsKEXT|^3s8.1.1|^Ds/System/Library/Ex"
      "tensions/AppleUSBEthernetHost.kext|^Es/System/Library/Extensions/AppleUSBEthernetHost.kext/Contents/MacOS/Ap"
      "pleUSBEthernetHost|^4dNBdcZ4xIPs6eeDvuwJ90nQ==|^5dNBdcZ4xIPs6eeDvuwJ90nQ==|^HdalDOeLgCGkcnofcqmSWmA21fRpNUeq"
      "/Ntvf4tqmvC7s=|^6sPrimary|^7t^I{=com.apple.iokit.IONetworkingFamily|s3.0|=com.apple.iokit.IOUSBHostFamily|s1"
      ".0.1|=com.apple.kpi.bsd|s8.0.0|=com.apple.kpi.iokit|s8.0.0|=com.apple.kpi.libkern|s8.0.0|=com.apple.kpi.mach"
      "|s8.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i11ec|^@i3de0|^Ai11ec|^Ci0|" },
    { "com.apple.driver.AppleUSBLightningAdapter", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleUSBLightningAdapter|^FsKEXT|^3s1|^Ds/System/Library/Extensio"
      "ns/AppleUSBLightningAdapter.kext|^Es/System/Library/Extensions/AppleUSBLightningAdapter.kext/Contents/MacOS/"
      "AppleUSBLightningAdapter|^4dyye0/vPZNVm7A9Vygs6dmQ==|^5dyye0/vPZNVm7A9Vygs6dmQ==|^HdxBiffyagqOrk2cQES93AX4E/"
      "d4Bnuf90qFK007zA7Jg=|^6sPrimary|^7t^I{=com.apple.driver.AppleUVDM|s1.0.0|=com.apple.iokit.IOAccessoryManager"
      "|s1.0.0|=com.apple.iokit.IOUSBHostFamily|s1.2|=com.apple.kpi.iokit|s21.5|=com.apple.kpi.libkern|s21.5|}^8f^9"
      "f^:t^;f^<i0|^=l0|^>l0|^?i27a4|^@i609c|^Ai27a4|^Ci0|" },
    { "com.apple.driver.usb.cdc.ncm", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.cdc.ncm|^FsKEXT|^3s5.0.0|^Gs5.0|^Ds/System/Library/Extensions"
      "/AppleUSBNCM.kext|^Es/System/Library/Extensions/AppleUSBNCM.kext/Contents/MacOS/AppleUSBNCM|^4dhmHYoSi5Nwibn"
      "gHInkY21w==|^5dhmHYoSi5NwibngHInkY21w==|^Hd2G5jFn+ZQ/X/Vrm/KTk0oJo4XqmklD8oWtLZOLyhw2w=|^6sPrimary|^7t^I{=co"
      "m.apple.driver.usb.AppleUSBHostCompositeDevice|s1.0|=com.apple.driver.usb.cdc|s5.0|=com.apple.driver.usb.net"
      "working|s5.0|=com.apple.iokit.IONetworkingFamily|s3.3|=com.apple.iokit.IOReportFamily|s1.0|=com.apple.iokit."
      "IOUSBHostFamily|s1.0.1|=com.apple.kpi.bsd|s14.0.0|=com.apple.kpi.iokit|s14.0.0|=com.apple.kpi.libkern|s14.0."
      "0|=com.apple.kpi.mach|s14.0.0|=com.apple.kpi.private|s14.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i14cc|^@i82a4|^Ai"
      "14cc|^Ci0|" },
    { "com.apple.driver.usb.networking", 208, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.networking|^FsKEXT|^3s5.0.0|^Gs5.0|^Ds/System/Library/Extensi"
      "ons/AppleUSBNetworking.kext|^Es/System/Library/Extensions/AppleUSBNetworking.kext/Contents/MacOS/AppleUSBNet"
      "working|^4dz3WYqtRKMBSSqgSFnqvkiw==|^5dz3WYqtRKMBSSqgSFnqvkiw==|^Hdq/VhiRU1b5n4pC9yGmx9F4hZAoviBJtT89TKU7GfU"
      "rM=|^6sPrimary|^7t^I{=com.apple.iokit.IONetworkingFamily|s3.3|=com.apple.iokit.IOUSBHostFamily|s1.0.1|=com.a"
      "pple.kpi.bsd|s14.0.0|=com.apple.kpi.iokit|s14.0.0|=com.apple.kpi.libkern|s14.0.0|=com.apple.kpi.mach|s14.0.0"
      "|=com.apple.kpi.private|s14.0.0|}^8f^9f^:t^;t^<id0|^=l0|^>l0|^?i848|^@i2fe4|^Ai848|^J[i8|i7|i6|i5|i3|i44|i32"
      "|]^B[MAppleUSBNetworkingCommandPool|IOCommandPool|8|MAppleUSBNetworkingHostCommandPool|AppleUSBNetworkingCom"
      "mandPool|0|MAppleUSBNetworkingCommand|IOCommand|10|]^Ci2|" },
    { "com.apple.driver.usb.realtek8153patcher", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.realtek8153patcher|^FsKEXT|^3s5.0.0|^Ds/System/Library/Extens"
      "ions/AppleUSBRealtek8153Patcher.kext|^Es/System/Library/Extensions/AppleUSBRealtek8153Patcher.kext/Contents/"
      "MacOS/AppleUSBRealtek8153Patcher|^4d/M/SswOMMAms9pU1bX9jCg==|^5d/M/SswOMMAms9pU1bX9jCg==|^HddtoQ0EujyqGNSJXW"
      "SEkZikSBhSbjDxkc8XA26bebfSo=|^6sPrimary|^7t^I{=com.apple.iokit.IOUSBHostFamily|s1.0.1|=com.apple.kpi.bsd|s14"
      ".0.0|=com.apple.kpi.iokit|s14.0.0|=com.apple.kpi.libkern|s14.0.0|=com.apple.kpi.mach|s14.0.0|}^8f^9f^:t^;f^<"
      "i0|^=l0|^>l0|^?i28f4|^@i51b4|^Ai28f4|^Ci0|" },
    { "com.apple.driver.usb.serial", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.serial|^FsKEXT|^3s6.0.0|^Gs5.0|^Ds/System/Library/Extensions/"
      "AppleUSBSerial.kext|^Es/System/Library/Extensions/AppleUSBSerial.kext/Contents/MacOS/AppleUSBSerial|^4dvGwGV"
      "2Z4O+yRAqxvNlslqg==|^5dvGwGV2Z4O+yRAqxvNlslqg==|^Hd+LwxKIQeyrjhyJ3nXPD6L1z39KulBaT91N5VQDfB56o=|^6sPrimary|^"
      "7t^I{=com.apple.iokit.IOSerialFamily|s11.0|=com.apple.iokit.IOUSBHostFamily|s1.0.1|=com.apple.kpi.bsd|s14.0."
      "0|=com.apple.kpi.iokit|s14.0.0|=com.apple.kpi.libkern|s14.0.0|=com.apple.kpi.mach|s14.0.0|}^8f^9f^:t^;f^<i0|"
      "^=l0|^>l0|^?i8df|^@i557c|^Ai8df|^Ci0|" },
    { "com.apple.driver.AppleUVDM", 229, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleUVDM|^FsKEXT|^3s1.0.0|^Gs1.0.0|^Ds/System/Library/Extensions"
      "/AppleUVDM.kext|^Es/System/Library/Extensions/AppleUVDM.kext/Contents/MacOS/AppleUVDM|^4dWqUe+Q0fMcyxqAptHUB"
      "rbQ==|^5dWqUe+Q0fMcyxqAptHUBrbQ==|^HdrHuEdIt+Ir/m2FC2AZHjPQiat10XM4iju2Gx+fLxiJU=|^6sPrimary|^7t^I{=com.appl"
      "e.kpi.bsd|s9.0|=com.apple.kpi.iokit|s9.0|=com.apple.kpi.libkern|s9.0|=com.apple.kpi.mach|s9.0|=com.apple.kpi"
      ".private|s22.0|}^8f^9f^:t^;t^<ie5|^=l0|^>l0|^?ia2a|^@i1fa4|^Aia2a|^J[i8|i7|i6|i5|i3|]^B[MAppleUVDMUserClient"
      "|IOUserClient2022|0|MAppleUVDMEndpointInterface|IOService|0|]^Ci1|" },
    { "com.apple.driver.AppleUVDMDriver", 230, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleUVDMDriver|^FsKEXT|^3s1.0.0|^Gs1.0.0|^Ds/System/Library/Exte"
      "nsions/AppleUVDMDriver.kext|^Es/System/Library/Extensions/AppleUVDMDriver.kext/Contents/MacOS/AppleUVDMDrive"
      "r|^4d54ixbEF6OLWOhPtcOpIVPw==|^5d54ixbEF6OLWOhPtcOpIVPw==|^HdKaxIqbIulgIX+1XldeJ7+yB5Cp/Tjr/7OGotyfyN+gY=|^6"
      "sPrimary|^7t^I{=com.apple.driver.AppleHPM|s3.4.4|=com.apple.driver.AppleUVDM|s1.0.0|=com.apple.iokit.IOAcces"
      "soryManager|s1.0.0|=com.apple.iokit.IOPortFamily|s1.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9."
      "0|=com.apple.kpi.mach|s9.0|=com.apple.kpi.private|s22.0|}^8f^9f^:t^;t^<ie6|^=l0|^>l0|^?i19f8|^@i6edc|^Ai19f8"
      "|^J[i8|i7|i6|i5|i43|i3d|ie5|iab|]^B[MAppleUVDMEndpoint|AppleUVDMEndpointInterface|0|MAppleUVDMAceInterface|A"
      "ppleUVDMPDControllerInterface|0|MIOPortTransportProtocolAppleUVDM|IOPortTransportProtocol|0|MAppleUVDMPDCont"
      "rollerInterface|OSObject|0|]^Ci0|" },
    { "com.apple.driver.AppleXsanScheme", 223, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleXsanScheme|^FsKEXT|^3s3|^Gs1.0|^Ds/System/Library/Extensions"
      "/AppleXsanScheme.kext|^Es/System/Library/Extensions/AppleXsanScheme.kext/Contents/MacOS/AppleXsanScheme|^4d9"
      "pRsD7DSMn2HZi4VyIMYQg==|^5d9pRsD7DSMn2HZi4VyIMYQg==|^HdRfZ4iSVQCT+/W3YxOkRr/NcWGFLkU7W1VQSQXyDOS8A=|^6sPrima"
      "ry|^7t^I{=com.apple.iokit.IOStorageFamily|s2.0|=com.apple.kpi.bsd|s14.0.0|=com.apple.kpi.iokit|s14.0.0|=com."
      "apple.kpi.libkern|s14.0.0|=com.apple.kpi.mach|s14.0.0|}^8f^9f^:t^;t^<idf|^=l0|^>l0|^?ia00|^@i3798|^Aia00|^J["
      "i7|i6|i5|i3|i16|]^B[MAppleXsanDriver|IOService|0|MAppleXsanScheme|IOStorage|0|MAppleXsanDevice|IOBlockStorag"
      "eDevice|0|]^Ci0|" },
    { "com.apple.driver.AudioDMAController-T8112", 152, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AudioDMAController-T8112|^FsKEXT|^3s540.26|^Ds/System/Library/Ext"
      "ensions/AudioDMAController_T8112.kext|^Es/System/Library/Extensions/AudioDMAController_T8112.kext/Contents/M"
      "acOS/AudioDMAController_T8112|^4dWIpTow0uNoeIEYB91TQdTw==|^5dWIpTow0uNoeIEYB91TQdTw==|^HdLNoe5aoiq/SQBAx/SIf"
      "g6HNncnNg+ksxjouvYP8d9IY=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.kpi.bsd|s8.0"
      "|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|"
      "}^8f^9f^:t^;t^<i98|^=l0|^>l0|^?i3d65|^@i16280|^Ai3d65|^J[i8|i7|i6|i5|i3|i1c|]^B[MAudioDMAChannelStateMachine"
      "|IOService|1|MAudioDMAChannel|AudioDMAChannelStateMachine|38|MAudioDMAController|IODMAController|2|MAudioDMA"
      "TransferCommand|IOCommand|28|MInterruptCommand|IOCommand|28|MIOInterruptQueueEventSource|IOInterruptEventSou"
      "rce|5|]^Ci0|" },
    { "com.apple.driver.BCMWLANFirmware4378.Hashstore", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.BCMWLANFirmware4378.Hashstore|^FsKEXT|^3s1|^Ds/System/Library/Ext"
      "ensions/BCMWLANFirmware4378_Hashstore.kext|^Es/System/Library/Extensions/BCMWLANFirmware4378_Hashstore.kext/"
      "Contents/MacOS/BCMWLANFirmware4378_Hashstore|^4dqBLUp/sGPpatfpzlxyEf9A==|^5dqBLUp/sGPpatfpzlxyEf9A==|^Hda0AA"
      "/mUKK/NQaFVo3AwdnwIv5X4y59TNh+rd1gxVhD8=|^6sPrimary|^7t^I{=com.apple.driver.IOImageLoader|s1.0|=com.apple.dr"
      "iver.corecapture|s1.0.0|=com.apple.kpi.bsd|s13.0.0|=com.apple.kpi.iokit|s13.0|=com.apple.kpi.libkern|s13.0|="
      "com.apple.kpi.mach|s13.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i3f25|^@i44c|^Ai3f25|^Ci0|" },
    { "com.apple.driver.BCMWLANFirmware4387.Hashstore", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.BCMWLANFirmware4387.Hashstore|^FsKEXT|^3s1|^Ds/System/Library/Ext"
      "ensions/BCMWLANFirmware4387_Hashstore.kext|^Es/System/Library/Extensions/BCMWLANFirmware4387_Hashstore.kext/"
      "Contents/MacOS/BCMWLANFirmware4387_Hashstore|^4dvy4v3eaBPCyBGCM7UKZb9A==|^5dvy4v3eaBPCyBGCM7UKZb9A==|^HdM7+E"
      "jKOnJx40R9dK5f75Ajxbc1n20FTHH3AV7tefT9I=|^6sPrimary|^7t^I{=com.apple.driver.IOImageLoader|s1.0|=com.apple.dr"
      "iver.corecapture|s1.0.0|=com.apple.kpi.bsd|s13.0.0|=com.apple.kpi.iokit|s13.0|=com.apple.kpi.libkern|s13.0|="
      "com.apple.kpi.mach|s13.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i602c|^@i44c|^Ai602c|^Ci0|" },
    { "com.apple.driver.BCMWLANFirmware4388.Hashstore", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.BCMWLANFirmware4388.Hashstore|^FsKEXT|^3s1|^Ds/System/Library/Ext"
      "ensions/BCMWLANFirmware4388_Hashstore.kext|^Es/System/Library/Extensions/BCMWLANFirmware4388_Hashstore.kext/"
      "Contents/MacOS/BCMWLANFirmware4388_Hashstore|^4dfRXPdiCeMwedhhRLivKhug==|^5dfRXPdiCeMwedhhRLivKhug==|^HdSUrY"
      "D8/w4iUF6QRqt/i1o8e/kYCojDiYffA/POznEr0=|^6sPrimary|^7t^I{=com.apple.driver.IOImageLoader|s1.0|=com.apple.dr"
      "iver.corecapture|s1.0.0|=com.apple.kpi.bsd|s13.0.0|=com.apple.kpi.iokit|s13.0|=com.apple.kpi.libkern|s13.0|="
      "com.apple.kpi.mach|s13.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i1473c|^@i44c|^Ai1473c|^Ci0|" },
    { "com.apple.BootCache", 185, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.BootCache|^FsKEXT|^3s40|^Ds/System/Library/Extensions/BootCache.kext|^Es"
      "/System/Library/Extensions/BootCache.kext/Contents/MacOS/BootCache|^4dhZz+h0v0PyaiWTIYRh7UyQ==|^5dhZz+h0v0Py"
      "aiWTIYRh7UyQ==|^HdoJuzLGU7LF/RyLgGno8KfEuAHQe+pODbpZTi5C6oVCk=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s10.0.0d1"
      "|=com.apple.kpi.iokit|s10.0.0d1|=com.apple.kpi.libkern|s10.0.0d1|=com.apple.kpi.mach|s10.0.0d1|=com.apple.kp"
      "i.private|s10.0.0d1|=com.apple.kpi.unsupported|s10.0.0d1|}^8f^9f^:t^;t^<ib9|^=l0|^>l0|^?i1ede|^@ib174|^Ai1ed"
      "e|^J[i9|i8|i7|i6|i5|i3|]^B[Mcom_apple_BootCache|IOService|1|]^Ci0|" },
    { "com.apple.security.BootPolicy", 186, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.security.BootPolicy|^FsKEXT|^3s1|^Ds/System/Library/Extensions/BootPolic"
      "y.kext|^Es/System/Library/Extensions/BootPolicy.kext/Contents/MacOS/BootPolicy|^4dLUZXInTKMRqfStwWvai8kA==|^"
      "5dLUZXInTKMRqfStwWvai8kA==|^HdcEwonajuu1EMDSXc51CxI6XZikR7G/jbsaY2rr1L7Vc=|^6sPrimary|^7t^I{=com.apple.drive"
      "r.AppleSEPManager|s1.0.0|=com.apple.driver.IOSlaveProcessor|s1.0.0|=com.apple.kpi.iokit|s18.0.0|=com.apple.k"
      "pi.libkern|s18.0.0|=com.apple.kpi.mach|s18.0.0|=com.apple.kpi.private|s22.0|}^8f^9f^:t^;t^<iba|^=l0|^>l0|^?i"
      "1ea2|^@i23b8|^Ai1ea2|^J[i8|i7|i6|i5|i28|i2b|]^B[MBootPolicyUserClient|IOUserClient2022|9|MBootPolicy|IOServi"
      "ce|1|]^Ci0|" },
    { "com.apple.kec.Compression", 12, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.kec.Compression|^FsKEXT|^3s1.0|^Gs1.0.0|^Ds/System/Library/Extensions/Co"
      "mpression.kext|^Es/System/Library/Extensions/Compression.kext/Contents/MacOS/Compression|^4dJsY4l5I8P32/1ZXs"
      "cldAoA==|^5dJsY4l5I8P32/1ZXscldAoA==|^HdMrxI2Yf4kqOuKI6uCSHWedrjVHSnxPL9liEs3twn/LA=|^6sPrimary|^7t^I{=com.a"
      "pple.kec.corecrypto|s1.0|=com.apple.kpi.libkern|s21.0|=com.apple.kpi.mach|s21.0|=com.apple.kpi.private|s21.0"
      "|}^8f^9f^:t^;t^<ic|^=l0|^>l0|^?i4a0|^@i3c44|^Ai4a0|^J[i8|i7|i6|ia|]^Ci0|" },
    { "com.apple.iokit.CoreAnalyticsFamily", 19, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.CoreAnalyticsFamily|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library/Extensi"
      "ons/CoreAnalyticsFamily.kext|^Es/System/Library/Extensions/CoreAnalyticsFamily.kext/Contents/MacOS/CoreAnaly"
      "ticsFamily|^4dLbevvUrYMqmcSb6InZWfKw==|^5dLbevvUrYMqmcSb6InZWfKw==|^Hd4EFQhAuFrzN9wjCmGpr1ZHbwaYyhc8VxEVMF/f"
      "w4g/0=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s15.0.0|=com.apple.kpi.iokit|s15.0.0|=com.apple.kpi.libkern|s15.0"
      ".0|=com.apple.kpi.mach|s15.0.0|=com.apple.kpi.private|s15.0.0|=com.apple.kpi.unsupported|s15.0.0|}^8f^9f^:t^"
      ";t^<i13|^=l0|^>l0|^?i3e67|^@i89d8|^Ai3e67|^J[i9|i8|i7|i6|i5|i3|]^B[MCoreAnalyticsUserClient|IOUserClient|1|M"
      "CoreAnalyticsTestUserClient|IOUserClient|0|MCoreAnalyticsPipe|IOEventSource|1|MCoreAnalyticsMessenger|IOServ"
      "ice|1|MCoreAnalyticsEventRatePolicy|OSObject|1|MCoreAnalyticsHub|IOService|1|]^Ci11|" },
    { "com.apple.driver.CoreKDL", 237, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.CoreKDL|^FsKEXT|^3s1|^Ds/System/Library/Extensions/CoreKDL.kext|^"
      "Es/System/Library/Extensions/CoreKDL.kext/Contents/MacOS/CoreKDL|^4dKXRfqRJFO7u063icKrq8vA==|^5dKXRfqRJFO7u0"
      "63icKrq8vA==|^HdoRrugMJPN5hrRrePDyeJkmo9ePb/ZvBkOcvc2Rd5Dw4=|^6sPrimary|^7t^I{=com.apple.iokit.AppleSEPGener"
      "icTransfer|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.k"
      "pi.mach|s8.0|}^8f^9f^:t^;t^<ied|^=l0|^>l0|^?i1fbb|^@i3a54|^Ai1fbb|^J[i7|i6|i5|i3|id6|]^B[MCoreKDLDriver|IOSe"
      "rvice|1|MCoreKDLUserClient|IOUserClient|0|]^Ci0|" },
    { "com.apple.driver.CoreStorage", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.CoreStorage|^FsKEXT|^3s559|^Gs559|^Ds/System/Library/Extensions/C"
      "oreStorage.kext|^Es/System/Library/Extensions/CoreStorage.kext/Contents/MacOS/CoreStorage|^4d9L9IksSSPsu4Por"
      "die4Rvw==|^5d9L9IksSSPsu4Pordie4Rvw==|^Hd8Yhf3Na2HC7q38IHsneTYmOrakd4mDPnf/Q/Y9dHhYY=|^6sPrimary|^7t^I{=com."
      "apple.iokit.IOStorageFamily|s1.7|=com.apple.kpi.bsd|s11.0.0|=com.apple.kpi.iokit|s11.0.0|=com.apple.kpi.libk"
      "ern|s11.0.0|=com.apple.kpi.mach|s11.0.0|=com.apple.kpi.private|s11.0.0|=com.apple.kpi.unsupported|s11.0.0|}^"
      "8f^9f^:t^;f^<i0|^=l0|^>l0|^?i99dd|^@i97b1c|^Ai99dd|^Ci0|" },
    { "com.apple.driver.CoreStorageFsck", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.CoreStorageFsck|^FsKEXT|^3s559|^Ds/System/Library/Extensions/Core"
      "Storage.kext/Contents/PlugIns/CoreStorageFsck.kext|^Es/System/Library/Extensions/CoreStorage.kext/Contents/P"
      "lugIns/CoreStorageFsck.kext/Contents/MacOS/CoreStorageFsck|^4dsV5EDEXMONegOyuWN4F58A==|^5dsV5EDEXMONegOyuWN4"
      "F58A==|^HdzRf1uGkVm2Cm0ujvaRQ8JBdAw4kx35aRJn/VOqOWxeY=|^6sPrimary|^7t^I{=com.apple.driver.CoreStorage|s559|="
      "com.apple.iokit.IOStorageFamily|s1.7|=com.apple.kpi.bsd|s11.0.0|=com.apple.kpi.iokit|s11.0.0|=com.apple.kpi."
      "libkern|s11.0.0|=com.apple.kpi.mach|s11.0.0|=com.apple.kpi.private|s11.0.0|=com.apple.kpi.unsupported|s11.0."
      "0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i1990|^@i127b4|^Ai1990|^Ci0|" },
    { "com.apple.kext.CoreTrust", 17, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.kext.CoreTrust|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Extensions/CoreT"
      "rust.kext|^Es/System/Library/Extensions/CoreTrust.kext/Contents/MacOS/CoreTrust|^4dV+FZUpJZNN+vLyxRkJIymg==|"
      "^5dV+FZUpJZNN+vLyxRkJIymg==|^HdufBHt0Up8BhRP8PCKnq0LdT8w0a7JRSMHVIS9x6jn/g=|^6sPrimary|^7t^I{=com.apple.kec."
      "corecrypto|s1.0.0|=com.apple.kpi.libkern|s17.5|=com.apple.kpi.private|s8.0.0|}^8f^9f^:t^;t^<i11|^=l0|^>l0|^?"
      "i4120|^@ia100|^Ai4120|^J[i8|i6|ia|]^Ci2|" },
    { "com.apple.driver.DCPAVFamilyProxy", 130, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.DCPAVFamilyProxy|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Extensi"
      "ons/DCPAVFamilyProxy.kext|^Es/System/Library/Extensions/DCPAVFamilyProxy.kext/Contents/MacOS/DCPAVFamilyProx"
      "y|^4dnKC7ppilPKuNep6y15ydCA==|^5dnKC7ppilPKuNep6y15ydCA==|^HdBZBscjeKLQ5f5DlMEUwFiea9kJ/lDb0PPsHiiec7UJY=|^6"
      "sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleFirmwareKit|s1.0.0|=com.appl"
      "e.iokit.IOAVFamily|s1.0|=com.apple.kpi.iokit|s14.0|}^8f^9f^:t^;t^<i82|^=l0|^>l0|^?i3fd5|^@i162a8|^Ai3fd5|^J["
      "i5|i23|i7e|i1c|]^B[MDCPAVProxy|IOService|5|MDCPAVControllerProxy|DCPAVProxy|4|MDCPAVControllerProxyUserClien"
      "t|IOAVControllerUserClient|0|MDCPAVAudioDMADelegate|IOAVAudioDMADelegate|2|MDCPAVSACController|IOService|1|M"
      "DCPAVRemoteSACControllerProxy|DCPAVProxy|1|MDCPAVDeviceProxy|DCPAVProxy|0|MDCPAVDeviceProxyUserClient|IOAVDe"
      "viceUserClient|0|MDCPAVServiceProxy|DCPAVProxy|0|MDCPAVCECController|IOService|0|MDCPAVServiceProxyUserClien"
      "t|IOAVServiceUserClient|0|MDCPAVVideoInterfaceProxy|DCPAVProxy|0|MDCPAVCECInterfaceProxy|DCPAVProxy|0|MDCPAV"
      "VideoInterfaceProxyUserClient|IOAVVideoInterfaceUserClient|0|MDCPAVAudioDriver|IOAVAudioDriver|0|MDCPAVAudio"
      "InterfaceProxy|DCPAVProxy|0|MDCPAVAudioInterfaceProxyUserClient|IOAVAudioInterfaceUserClient|0|MDCPAVPowerCo"
      "ntrollerProxy|DCPAVProxy|0|MDCPAVRemotePowerController|IOService|0|]^Ci2|" },
    { "com.apple.driver.DCPDPFamilyProxy", 178, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.DCPDPFamilyProxy|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Extensi"
      "ons/DCPDPFamilyProxy.kext|^Es/System/Library/Extensions/DCPDPFamilyProxy.kext/Contents/MacOS/DCPDPFamilyProx"
      "y|^4ddzKglhZsMS+K678N7SjFww==|^5ddzKglhZsMS+K678N7SjFww==|^HdMq3nWjOCiwHcgFuH6OcfEiDjZKk1zq+wziln+U9aufs=|^6"
      "sPrimary|^7t^I{=com.apple.driver.AppleFirmwareKit|s1.0.0|=com.apple.driver.DCPAVFamilyProxy|s1.0.0|=com.appl"
      "e.iokit.IOAVFamily|s1.0|=com.apple.iokit.IODisplayPortFamily|s1.0.0|=com.apple.kpi.iokit|s14.0|}^8f^9f^:t^;t"
      "^<ib2|^=l0|^>l0|^?ibd8|^@i4014|^Aibd8|^J[i5|i6b|i23|i82|i7e|]^B[MDCPDPControllerProxy|DCPAVProxy|4|MDCPDPDev"
      "iceProxy|DCPAVProxy|0|MDCPDPServiceProxyUserClient|IODPServiceUserClient|0|MDCPDPDeviceProxyUserClient|IODPD"
      "eviceUserClient|0|MDCPDPControllerProxyUserClient|IODPControllerUserClient|0|MDCPDPServiceProxy|DCPAVProxy|0"
      "|]^Ci1|" },
    { "com.apple.EXBrightCalibrationConsumer", 247, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.EXBrightCalibrationConsumer|^FsKEXT|^3s1.0.0|^Gs1.0.0|^Ds/System/Library"
      "/Extensions/EXBrightCalibrationConsumer.kext|^Es/System/Library/Extensions/EXBrightCalibrationConsumer.kext/"
      "Contents/MacOS/EXBrightCalibrationConsumer|^4dOqf1oH4yNOmC72s4QOLWLQ==|^5dOqf1oH4yNOmC72s4QOLWLQ==|^Hd1hENxf"
      "Jb6O3Fmf53UHqc281t30gjt9jee/aPO+vrLsI=|^6sPrimary|^7t^I{=com.apple.iokit.IOHIDFamily|s1.4|=com.apple.kpi.iok"
      "it|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsu"
      "pported|s8.0|}^8f^9f^:t^;t^<if7|^=l0|^>l0|^?ie46|^@idd0|^Aie46|^J[i9|i8|i7|i6|i5|i26|]^B[MEXBrightCalibratio"
      "nConsumer|OSObject|0|]^Ci1|" },
    { "com.apple.iokit.EndpointSecurity", 74, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.EndpointSecurity|^FsKEXT|^3s1|^Ds/System/Library/Extensions/Endpoi"
      "ntSecurity.kext|^Es/System/Library/Extensions/EndpointSecurity.kext/Contents/MacOS/EndpointSecurity|^4deEGEq"
      "4PcO8m76/2/J2MJ1Q==|^5deEGEq4PcO8m76/2/J2MJ1Q==|^Hd0C9DwYVYPByL1WBcvRVhssRWlTOxngZu4eiOU6IP5Xc=|^6sPrimary|^"
      "7t^I{=com.apple.driver.AppleMobileFileIntegrity|s1.0.5|=com.apple.kpi.bsd|s18.0|=com.apple.kpi.dsep|s18.0|=c"
      "om.apple.kpi.iokit|s18.0|=com.apple.kpi.libkern|s18.0|=com.apple.kpi.mach|s18.0|=com.apple.kpi.private|s18.0"
      "|=com.apple.kpi.unsupported|s18.0|=com.apple.security.quarantine|s3|}^8f^9f^:t^;t^<i4a|^=l0|^>l0|^?ie36d|^@i"
      "90ef0|^Aie36d|^J[i18|i9|i8|i7|i6|i5|i4|i3|i14|]^B[MEndpointSecurityNoAuthClient|IOUserClient|0|MEndpointSecu"
      "rityExternalClient|IOUserClient|3|MEndpointSecurityDriverClient|IOUserClient|0|MEndpointSecurityDriver|IOSer"
      "vice|1|]^Ci0|" },
    { "com.apple.driver.ExclavesAudioKext", 165, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.ExclavesAudioKext|^FsKEXT|^3s340.22|^Gs1.0|^Ds/System/Library/Ext"
      "ensions/ExclavesAudioKext.kext|^Es/System/Library/Extensions/ExclavesAudioKext.kext/Contents/MacOS/ExclavesA"
      "udioKext|^4dHWNNS0EDO/GnXaWf75/WCw==|^5dHWNNS0EDO/GnXaWf75/WCw==|^HdTicgpVUMOKUrfzd2ctuQRIq6a2w/2DW6JWmV1xa8"
      "dOg=|^6sPrimary|^7t^I{=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.ap"
      "ple.kpi.private|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<ia5|^=l0|^>l0|^?i4a28|^@i113bc|^Ai4a28|^"
      "J[i9|i8|i7|i6|i5|]^B[MExclavesAudioProxyDebugTightbeam|ExclavesAudioProxyDebugInterface|0|MExclavesAudioProx"
      "yInputStreamDriverInterface|OSObject|0|MExclavesAudioProxyDebugInterface|OSObject|0|MExclavesAudioProxyEndpo"
      "int|OSObject|0|MExclavesAudioProxyInputStreamDriverTightbeam|ExclavesAudioProxyInputStreamDriverInterface|0|"
      "MExclavesAudioProxyOutputStreamDriverInterface|OSObject|0|]^Ci1|" },
    { "com.apple.driver.FairPlayIOKit", 29, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.FairPlayIOKit|^FsKEXT|^3s72.14.0|^Gs3.3.0d1|^Ds/System/Library/Ex"
      "tensions/FairPlayIOKit.kext|^Es/System/Library/Extensions/FairPlayIOKit.kext/Contents/MacOS/FairPlayIOKit|^4"
      "delTV1iy7Nd+nSDB7c7oWTw==|^5delTV1iy7Nd+nSDB7c7oWTw==|^HdkA+jF/qH6chzyXP2TS5nd+Xt8DZNE070Tpew+dw4kk4=|^6sPri"
      "mary|^7t^I{=com.apple.kpi.bsd|s8.0.0|=com.apple.kpi.iokit|s8.0.0|=com.apple.kpi.libkern|s8.0.0|=com.apple.kp"
      "i.mach|s8.0.0|=com.apple.kpi.private|s8.0.0|=com.apple.kpi.unsupported|s9.3.1|}^8f^9f^:t^;t^<i1d|^=l0|^>l0|^"
      "?i3f700|^@i185808|^Ai3f700|^J[i9|i8|i7|i6|i5|i3|]^B[MFPMemoryDescriptor|OSObject|0|Mcom_apple_driver_FairPla"
      "yIOKitUserClient|IOUserClient|2|Mcom_apple_driver_FairPlayIOKit|IOService|1|]^Ci3|" },
    { "com.apple.filesystems.hfs.kext", 188, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.filesystems.hfs.kext|^FsKEXT|^3s715.100.10|^Ds/System/Library/Extensions"
      "/HFS.kext|^Es/System/Library/Extensions/HFS.kext/Contents/MacOS/HFS|^4ddmf/IBVyNbu06PtEDgWMqQ==|^5ddmf/IBVyN"
      "bu06PtEDgWMqQ==|^HdKSlITljxG0LeBeQsEEdMpIcX6G8TttoUkZxNL6Rqr4k=|^6sPrimary|^7t^I{=com.apple.filesystems.hfs."
      "encodings.kext|s1.0|=com.apple.kpi.bsd|s14.1|=com.apple.kpi.iokit|s14.1|=com.apple.kpi.libkern|s14.1|=com.ap"
      "ple.kpi.mach|s14.1|=com.apple.kpi.private|s14.1|=com.apple.kpi.unsupported|s14.1|}^8f^9f^:t^;t^<ibc|^=l0|^>l"
      "0|^?ic986|^@i4e574|^Aic986|^J[i9|i8|i7|i6|i5|i3|ibb|]^B[Mcom_apple_filesystems_hfs|IOService|1|]^Ci0|" },
    { "com.apple.filesystems.hfs.encodings.kext", 187, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.filesystems.hfs.encodings.kext|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library/Ex"
      "tensions/HFSEncodings.kext|^Es/System/Library/Extensions/HFSEncodings.kext/Contents/MacOS/HFSEncodings|^4dP/"
      "BzRy0+MwKNsRCJctoZJw==|^5dP/BzRy0+MwKNsRCJctoZJw==|^HdPzTPgDvbNM7HhHj2OORPWdsS1wGVAARthKZeQnjVtTM=|^6sPrimar"
      "y|^7t^I{=com.apple.kpi.bsd|s14.1|=com.apple.kpi.iokit|s14.1|=com.apple.kpi.libkern|s14.1|=com.apple.kpi.mach"
      "|s14.1|=com.apple.kpi.private|s14.1|=com.apple.kpi.unsupported|s14.1|}^8f^9f^:t^;t^<ibb|^=l0|^>l0|^?ib5f|^@i"
      "dbc|^Aib5f|^J[i9|i8|i7|i6|i5|i3|]^B[Mcom_apple_filesystems_hfs_encodings|IOService|1|]^Ci1|" },
    { "com.apple.driver.IISAudioIsolatedStreamECProxy", 166, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.IISAudioIsolatedStreamECProxy|^FsKEXT|^3s540.16|^Gs1.0|^Ds/System"
      "/Library/Extensions/IISAudioIsolatedStreamECProxy.kext|^Es/System/Library/Extensions/IISAudioIsolatedStreamE"
      "CProxy.kext/Contents/MacOS/IISAudioIsolatedStreamECProxy|^4dkyI/5kFiNxSVwntSCXWuVQ==|^5dkyI/5kFiNxSVwntSCXWu"
      "VQ==|^HdIeYtA8U8wFRdbk8pmdmRH738ztVg8v/yLQdD6IOTcJU=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1."
      "0.0|=com.apple.driver.AppleEmbeddedAudioLibs|s1.0|=com.apple.driver.ExclavesAudioKext|s1.0|=com.apple.kpi.io"
      "kit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.uns"
      "upported|s8.0|}^8f^9f^:t^;t^<ia6|^=l0|^>l0|^?ie2f|^@i1dc8|^Aie2f|^J[i9|i8|i7|i6|i5|ia5|i78|i1c|]^B[MIISAudio"
      "IsolatedStreamECProxy|IOService|0|MIISAudioIsolatedOutputStreamECProxy|IOService|0|]^Ci1|" },
    { "com.apple.iokit.IO80211Family", 97, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IO80211Family|^FsKEXT|^3s1200.13.1|^Gs1.0|^Ds/System/Library/Exten"
      "sions/IO80211Family.kext|^Es/System/Library/Extensions/IO80211Family.kext/Contents/MacOS/IO80211Family|^4dan"
      "aGccBsPX6M77bgtk7hZg==|^5danaGccBsPX6M77bgtk7hZg==|^HdHO45/cNgQTk3OuEMkrFjqoVBN0IKCu5sFmNBwXU9sGA=|^6sPrimar"
      "y|^7t^I{=com.apple.driver.AppleMobileFileIntegrity|s1.0.1|=com.apple.driver.corecapture|s1.0.0|=com.apple.io"
      "kit.CoreAnalyticsFamily|s1.0|=com.apple.iokit.IONetworkingFamily|s3.0|=com.apple.iokit.IOSkywalkFamily|s1.0|"
      "=com.apple.kec.corecrypto|s1.0|=com.apple.kpi.bsd|s15.0.0|=com.apple.kpi.iokit|s15.0.0|=com.apple.kpi.libker"
      "n|s15.0.0|=com.apple.kpi.mach|s15.0.0|=com.apple.kpi.private|s15.0.0|=com.apple.kpi.unsupported|s15.0.0|}^8f"
      "^9f^:t^;t^<i61|^=l0|^>l0|^?ib00c0|^@i261b78|^Aib00c0|^J[i9|i8|i7|i6|i5|i3|ia|i34|i32|i13|i54|i14|]^B[MIO8021"
      "1TimeSyncPeer|OSObject|0|MIO80211TimeSyncPeersDatabase|OSObject|0|MWCLGASFsm|IO80211GASFsm|0|MWCLGASManager|"
      "WCLFsmManager|0|MIO80211NoneProtocol|OSObject|0|MCommonTimerFactory|OSObject|0|MCommonFsmManager|OSObject|0|"
      "MCommonGlue|OSObject|0|MWCL11axActionFrameQueue|OSObject|0|MWCLBSSBeacon|IO80211BSSBeacon|0|MWCLBssManager|I"
      "O80211BssManager|0|MWCLBulletinBoard|OSObject|0|MIO80211StaticBufferPool|IO80211BufferPool|0|MWCLController|"
      "OSObject|0|MWCLDebugManager|WCLFsmManager|0|MWCLFsmManager|CommonFsmManager|0|MWCLGlue|CommonGlue|0|MWCLNetM"
      "anager|WCLFsmManager|0|MIO80211Glue|CommonGlue|0|MIO80211IORecursiveLock|OSObject|0|MWCLJoinCandidateSelecto"
      "r|OSObject|0|MIO80211AWDLProtocol|IO80211VirtualInterface|0|MWCLScanManager|WCLFsmManager|0|MWCLConfigManage"
      "r|WCLFsmManager|0|MIO80211InfraPeersDatabase|OSObject|0|MIO80211Queue|OSObject|0|MIO80211ThroughputCache|OSO"
      "bject|0|MIO80211HistogramReporter|IOHistogramReporter|0|MIO80211SimpleReporter|IOSimpleReporter|0|MIO80211St"
      "opwatch|OSObject|0|MWCLRoamManager|WCLFsmManager|0|MIO80211TimerSource|IOTimerEventSource|0|MIO80211ActionFr"
      "ameDescriptor|IO80211QueueDescriptor|0|MIO80211NANPowerManager|OSObject|0|MIO80211AWDLMulticastPeer|IO80211P"
      "eer|0|MIO80211CommandGate|OSObject|0|MIO80211AWDLPeer|IO80211Peer|0|MIO80211TrafficNotification|IO80211WorkS"
      "ource|0|MIO80211TrafficMonitor|OSObject|0|MIO80211AWDLPeerManager|IO80211PeerManager|0|MIO80211CommandQueue|"
      "OSObject|0|MWCLNeighborCacheManager|IO80211NeighborCacheManager|0|MIO80211DriverCommandDescriptor|IO80211Que"
      "ueDescriptor|0|MWCLBeaconDuplicator|OSObject|0|MIO80211PacketDescriptor|IO80211QueueDescriptor|0|MIO80211Inf"
      "raPeer|OSObject|0|MIO80211CagedBuffer|OSObject|0|MIO80211Peer|IO80211QueueDescriptor|0|MIO80211PeerExtendedS"
      "tats|OSObject|0|MIO80211PeerManager|IO80211QueueDescriptor|0|MWCLDeauthDisassoc|OSObject|0|MWCLTimerSource|I"
      "O80211TimerSource|0|MIO80211PoolMgr|OSObject|0|MIO80211QueueDescriptor|OSObject|0|MIO80211ServiceRequestDesc"
      "riptor|IO80211QueueDescriptor|0|MWCLDeviceConfiguration|OSObject|0|MIO80211NANDataPeer|IO80211Peer|0|MWCLJoi"
      "nManager|WCLFsmManager|0|MIO80211Controller|IOEthernetController|0|MIO80211BufferSlab|OSObject|0|MWCLDisconn"
      "ectSuppression|OSObject|0|MIO80211P2PDataPathManager|OSObject|0|MIO80211NANLocaleManager|OSObject|0|MWCLJoin"
      "Request|OSObject|0|MIO80211LQMCrashTracer|OSObject|0|MWCLMngFrameRouter|WCLFsmManager|0|MIO80211IOUCEventPip"
      "e|OSObject|0|MIO80211NANDataInterfacePeerManager|IO80211PeerManager|0|MIO80211NANPeerManager|IO80211PeerMana"
      "ger|0|MIO80211NANPeer|IO80211Peer|0|MIO80211FaultReporter|CommonFaultReporter|0|MIO80211PeerBssSteeringManag"
      "er|OSObject|0|MIO80211MallocBufferPool|IO80211BufferPool|0|MIO80211WorkSource|IOEventSource|0|MIO80211NANAtt"
      "ributeTx|OSObject|0|MIO80211NANSyncEngine|OSObject|0|MIO80211InfraProtocol|IO80211InfraInterface|0|MIO80211R"
      "oamProfile|OSObject|0|MIO80211ScanCacheStore|OSObject|0|MIO80211ColocatedGroup|OSObject|0|MIO80211NeighborCa"
      "che|OSObject|0|MIO80211NeighborCacheManager|OSObject|0|MIO80211GASDefragFsm|CommonFsmManager|0|MIO80211BSSBe"
      "acon|OSObject|0|MIO80211ScanSanitizer|OSObject|0|MIO80211GASFsm|CommonFsmManager|0|MIO80211RNGAgent|OSObject"
      "|0|MIO80211MacAddressAgent|OSObject|0|MIO80211ScanManager|OSObject|0|MIO80211BGScanManager|OSObject|0|MIO802"
      "11BssManager|OSObject|0|MIO80211ApFeatureConfig|OSObject|0|MIO80211ScanRequest|OSObject|0|MIO80211AVCAdvisor"
      "y|OSObject|0|MIO80211ColocatedGroupManager|OSObject|0|MIO80211WorkQueue|IOWorkLoop|0|MIO80211AsyncEventUserC"
      "lient|IOUserClient|0|MIO80211P2PSteeringManager|OSObject|0|MWCLNetPowerStateAgent|OSObject|0|MIO80211Skywalk"
      "Interface|IOSkywalkEthernetInterface|0|MIO80211DataPathInformAgent|OSObject|0|MIO80211BonjourOffloadAgent|OS"
      "Object|0|MWCLScanRequest|IO80211ScanRequest|0|MIO80211NANRadioResourceManager|OSObject|0|MIO80211DynamicBuff"
      "erPool|IO80211BufferPool|0|MIO80211NANDiscoveryEngine|OSObject|0|MWCLSystemStateManager|WCLFsmManager|0|MIO8"
      "0211NANDataPathManager|OSObject|0|MIO80211NANDataPathSession|IO80211QueueDescriptor|0|MWCL11axManager|WCLFsm"
      "Manager|0|MIO80211BufferPool|OSObject|0|MIO80211NANDataPathInitiator|IO80211NANDataPathSession|0|MIO80211NAN"
      "DataPathResponder|IO80211NANDataPathSession|0|MIO80211NANServiceManager|OSObject|0|MWCLBCNMuteMitigation|OSO"
      "bject|0|MIO80211SapProtocol|IO80211VirtualInterface|0|MIO80211NANServiceDescriptor|IO80211QueueDescriptor|0|"
      "MWCLEPNOFsm|WCLBGCommonFsm|0|MIO80211P2PDFSProxyManager|OSObject|0|MIO80211NANSubscribeServiceDescriptor|IO8"
      "0211NANServiceDescriptor|0|MWCLPNOFsm|WCLBGCommonFsm|0|MWCLBGScanManager|WCLFsmManager|0|MWCLCoreDbg|IO80211"
      "CoreDbg|0|MIO80211NANPublishServiceDescriptor|IO80211NANServiceDescriptor|0|MIO80211NANRangingManager|OSObje"
      "ct|0|MIO80211NANRangingSession|IO80211QueueDescriptor|0|MIO80211NANInfraManager|OSObject|0|MIO80211FlowQueue"
      "|OSObject|0|MWCLNearbyDeviceDiscoveryManager|WCLFsmManager|0|MIO80211FlowQueueLegacy|IO80211FlowQueue|0|MIO8"
      "0211VirtualInterface|IO80211SkywalkInterface|0|MIO80211RangingManager|OSObject|0|MIO80211Buffer|OSObject|0|M"
      "WCLApFeatureConfig|IO80211ApFeatureConfig|0|MIO80211LQMData|CommonFsmManager|0|MIOCharacterDevice|OSObject|0"
      "|MIO80211PostOffice|OSObject|0|MLogManager|OSObject|0|MIO80211AsyncUserClientParameters|OSObject|0|MCommonFa"
      "ultReporter|OSObject|0|MLogManagerDevice|LogManager|0|MIO80211AssociationJoinSnapshot|OSObject|0|MWCLWnmAgen"
      "t|OSObject|0|MIO80211RangingManagerExt|OSObject|0|MIO80211RealTimePeerManager|IO80211PeerManager|0|MIO80211E"
      "ventSource|IO80211WorkSource|0|MWCLBGCommonFsm|CommonFsmManager|0|MWCLScanCacheStore|IO80211ScanCacheStore|0"
      "|MWCLRoamProfile|IO80211RoamProfile|0|MWCLTimerFactory|CommonTimerFactory|0|MIO80211FlowQueueDatabase|OSObje"
      "ct|0|MIO80211NANDataProtocol|IO80211VirtualInterface|0|MIO80211NetworkPacket|IOSkywalkNetworkPacket|0|MIO802"
      "11APIUserClient|IOUserClient|0|MIO80211NANProtocol|IO80211VirtualInterface|0|MIO80211LinkRecovery|OSObject|0"
      "|MIO80211InfraInterface|IO80211SkywalkInterface|0|MIO80211QueueCall|OSObject|0|MWCLAdaptiveRoam|OSObject|0|M"
      "WCLBGScanCore|IO80211BGScanManager|0|MWCLTrafficPatternAgent|OSObject|0|MIO80211TimerFactory|CommonTimerFact"
      "ory|0|MIO80211InterfaceMonitor|OSObject|0|MIO80211PeerMonitor|OSObject|0|MIO80211CoreDbg|OSObject|0|MIO80211"
      "LinkQualityMonitor|OSObject|0|MWCLJoinCandidate|OSObject|0|MIO80211MallocBuffer|IO80211Buffer|0|MWCLLinkDebo"
      "unce|OSObject|0|MIO80211P2PSupervisor|OSObject|0|MIO80211ControllerMonitor|OSObject|0|]^Ci2|" },
    { "com.apple.iokit.IOAHCIFamily", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOAHCIFamily|^FsKEXT|^3s310|^Gs1.0.0|^Ds/System/Library/Extensions"
      "/IOAHCIFamily.kext|^Es/System/Library/Extensions/IOAHCIFamily.kext/Contents/MacOS/IOAHCIFamily|^4dsbSGYeTWOr"
      "aiOr4VvsGC+w==|^5dsbSGYeTWOraiOr4VvsGC+w==|^HdaJvx8zynSxWT8rksuRJ6qMwazYXJelRM9ANkBTrj/Qo=|^6sPrimary|^7t^I{"
      "=com.apple.kpi.bsd|s8.0.0|=com.apple.kpi.iokit|s8.0.0|=com.apple.kpi.libkern|s8.0.0|=com.apple.kpi.mach|s8.0"
      ".0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i5080|^@iec3c|^Ai5080|^Ci0|" },
    { "com.apple.iokit.IOAHCIBlockStorage", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOAHCIBlockStorage|^FsKEXT|^3s368|^Gs1.0.0|^Ds/System/Library/Exte"
      "nsions/IOAHCIFamily.kext/Contents/PlugIns/IOAHCIBlockStorage.kext|^Es/System/Library/Extensions/IOAHCIFamily"
      ".kext/Contents/PlugIns/IOAHCIBlockStorage.kext/Contents/MacOS/IOAHCIBlockStorage|^4dASQaOTv9OOuMlHdh1OF+0w=="
      "|^5dASQaOTv9OOuMlHdh1OF+0w==|^HdBoY7rusJVyDs6O7kmwmNZIsfubMPpmKue4zQqPeiezA=|^6sPrimary|^7t^I{=com.apple.dri"
      "ver.AppleSMC|s1.0.0|=com.apple.iokit.IOAHCIFamily|s1.0.0|=com.apple.iokit.IOStorageFamily|s1.0.0|=com.apple."
      "kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|=com.app"
      "le.kpi.private|s9.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i6588|^@i15894|^Ai6588|^Ci0|" },
    { "com.apple.iokit.IOAVBFamily", 94, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOAVBFamily|^FsKEXT|^3s1440.7|^Gs500.6|^Ds/System/Library/Extensio"
      "ns/IOAVBFamily.kext|^Es/System/Library/Extensions/IOAVBFamily.kext/Contents/MacOS/IOAVBFamily|^4dOajoZkBdMEi"
      "aZrUyfPwGEQ==|^5dOajoZkBdMEiaZrUyfPwGEQ==|^Hd2YwxAyWnuLmX0Gx00I/f2V63cA0pU3FxLSxNvELDGrs=|^6sPrimary|^7t^I{="
      "com.apple.iokit.IONetworkingFamily|s2.0|=com.apple.iokit.IOTimeSyncFamily|s500.10|=com.apple.kpi.bsd|s10.0.0"
      "d1|=com.apple.kpi.iokit|s10.0.0d1|=com.apple.kpi.libkern|s10.0.0d1|=com.apple.kpi.mach|s10.0.0d1|=com.apple."
      "kpi.private|s16.0|=com.apple.plugin.IOgPTPPlugin|s625.1|}^8f^9f^:t^;t^<i5e|^=l0|^>l0|^?ic9d0|^@i1e308|^Aic9d"
      "0|^J[i5d|i8|i7|i6|i5|i3|i4f|i32|]^B[MIOAVBStreamCapture|IOService|0|MIOAVBStreamCaptureUserClient|IOUserClie"
      "nt|0|MIOAVBTimeSyncSyncUserClient|IOTimeSyncSyncUserClient|0|MIOAVBTimeSyncCaptureUserClient|IOUserClient|0|"
      "MIOAVBGPIOEdgeTimeCapture|IOTimeSyncEdgeTimeCapture|0|MIOAVBRingBufferMemoryDescriptor|IOBufferMemoryDescrip"
      "tor|0|MIOAVBControllerHelper|IOService|0|MIOAVBValidate|IOService|1|MIOAVBValidateUserClient|IOUserClient|0|"
      "MIOAVBNub|IOService|1|MIOAVBAudioLoader|IOService|0|MIOAVBTimeSyncCapture|IOService|0|MIOAVBNubUserClient|IO"
      "UserClient|0|]^Ci1|" },
    { "com.apple.plugin.IOAVBControlPlugin", 251, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.plugin.IOAVBControlPlugin|^FsKEXT|^3s1440.7|^Gs500.6|^Ds/System/Library/"
      "Extensions/IOAVBFamily.kext/Contents/PlugIns/IOAVBControlPlugin.kext|^Es/System/Library/Extensions/IOAVBFami"
      "ly.kext/Contents/PlugIns/IOAVBControlPlugin.kext/Contents/MacOS/IOAVBControlPlugin|^4doy6ChNjKNxGG91wv84u8PQ"
      "==|^5doy6ChNjKNxGG91wv84u8PQ==|^HdXNWjWOTeA85adGGOcJeB97h7OnLiG1fpaGXkJkk7mAw=|^6sPrimary|^7t^I{=com.apple.i"
      "okit.IOAVBFamily|s500.6|=com.apple.iokit.IONetworkingFamily|s2.0|=com.apple.kpi.bsd|s11.1.0|=com.apple.kpi.i"
      "okit|s11.1.0|=com.apple.kpi.libkern|s11.1.0|=com.apple.kpi.mach|s11.1.0|=com.apple.kpi.private|s16.0|=com.ap"
      "ple.kpi.unsupported|s11.1.0|}^8f^9f^:t^;t^<ifb|^=l0|^>l0|^?i2a80|^@i8420|^Ai2a80|^J[i9|i8|i7|i6|i5|i3|i32|i5"
      "e|]^B[MIOAVBMACAddress|IOAVBMACAddressRange|0|MIOAVB1722ApplicationControlServiceUserClient|IOUserClient|0|M"
      "IOAVB1722ControlService|IOService|0|MIOAVB17221ACMPServiceUserClient|IOAVB1722ApplicationControlServiceUserC"
      "lient|0|MIOAVB17221AECPServiceUserClient|IOAVB1722ApplicationControlServiceUserClient|0|MIOAVB17221ACMPServi"
      "ce|IOAVB1722ApplicationControlService|0|MIOAVBMACAddressRange|OSObject|0|MIOAVB1722MAAPServiceUserClient|IOU"
      "serClient|0|MIOAVB1722MAAPService|IOAVB1722ControlService|0|MIOAVB17221AECPService|IOAVB1722ApplicationContr"
      "olService|0|MIOAVB1722ApplicationControlService|IOAVB1722ControlService|0|]^Ci0|" },
    { "com.apple.plugin.IOAVBDiscoveryPlugin", 252, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.plugin.IOAVBDiscoveryPlugin|^FsKEXT|^3s1440.7|^Gs1.0.0d22|^Ds/System/Lib"
      "rary/Extensions/IOAVBFamily.kext/Contents/PlugIns/IOAVBDiscoveryPlugin.kext|^Es/System/Library/Extensions/IO"
      "AVBFamily.kext/Contents/PlugIns/IOAVBDiscoveryPlugin.kext/Contents/MacOS/IOAVBDiscoveryPlugin|^4d0FCgJa75PVi"
      "iGybKKoRCIg==|^5d0FCgJa75PViiGybKKoRCIg==|^Hdsp2yd6h5Cw3/v6UxyAFwC3usBnWgRbfAugAw068IrZ8=|^6sPrimary|^7t^I{="
      "com.apple.iokit.IONetworkingFamily|s2.0|=com.apple.kpi.bsd|s10.0.0d1|=com.apple.kpi.iokit|s10.0.0d1|=com.app"
      "le.kpi.libkern|s10.0.0d1|=com.apple.kpi.mach|s10.0.0d1|=com.apple.kpi.private|s16.0|}^8f^9f^:t^;t^<ifc|^=l0|"
      "^>l0|^?i29b6|^@i7224|^Ai29b6|^J[i8|i7|i6|i5|i3|i32|]^B[MIOAVB17221Entity|IOService|0|MIOAVB17221EntityDiscov"
      "ery|IOService|0|MIOAVB17221EntityDiscoveryUserClient|IOUserClient|0|MIOAVB17221LocalEntity|IOAVB17221Entity|"
      "0|MIOAVB17221RemoteEntity|IOAVB17221Entity|0|MIOAVB17221EntityMAC|OSObject|0|]^Ci0|" },
    { "com.apple.plugin.IOAVBStreamingPlugin", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.plugin.IOAVBStreamingPlugin|^FsKEXT|^3s1440.7|^Gs500.6|^Ds/System/Librar"
      "y/Extensions/IOAVBFamily.kext/Contents/PlugIns/IOAVBStreamingPlugin.kext|^Es/System/Library/Extensions/IOAVB"
      "Family.kext/Contents/PlugIns/IOAVBStreamingPlugin.kext/Contents/MacOS/IOAVBStreamingPlugin|^4dZk98kThGMgaNwe"
      "AMReR0Xw==|^5dZk98kThGMgaNweAMReR0Xw==|^HdpZdnafZQrh+EnutXT/e25DUBOwdsAV0WPzcxFn7wgVo=|^6sPrimary|^7t^I{=com"
      ".apple.iokit.IOAVBFamily|s500.6|=com.apple.iokit.IONetworkingFamily|s2.0|=com.apple.iokit.IOSurface|s87.0|=c"
      "om.apple.iokit.IOTimeSyncFamily|s500.10|=com.apple.kpi.bsd|s11.1.0|=com.apple.kpi.iokit|s11.1.0|=com.apple.k"
      "pi.libkern|s11.1.0|=com.apple.kpi.mach|s11.1.0|=com.apple.kpi.private|s16.0|=com.apple.kpi.unsupported|s11.1"
      ".0|=com.apple.plugin.IOMRPPlugin|s500.6|=com.apple.plugin.IOgPTPPlugin|s625.1|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?"
      "i79c0|^@i14a58|^Ai79c0|^Ci0|" },
    { "com.apple.plugin.IOMRPPlugin", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.plugin.IOMRPPlugin|^FsKEXT|^3s1440.7|^Gs500.6|^Ds/System/Library/Extensi"
      "ons/IOAVBFamily.kext/Contents/PlugIns/IOMRPPlugin.kext|^Es/System/Library/Extensions/IOAVBFamily.kext/Conten"
      "ts/PlugIns/IOMRPPlugin.kext/Contents/MacOS/IOMRPPlugin|^4dL1vCUdTzPO2meEIHIb07iw==|^5dL1vCUdTzPO2meEIHIb07iw"
      "==|^HdtxiZCRTzPPIVlQsAV+4sdS+9ofPH007IOwxeUc9yX5A=|^6sPrimary|^7t^I{=com.apple.iokit.IOAVBFamily|s500.6|=com"
      ".apple.iokit.IONetworkingFamily|s2.0|=com.apple.kpi.bsd|s11.1.0|=com.apple.kpi.iokit|s11.1.0|=com.apple.kpi."
      "libkern|s11.1.0|=com.apple.kpi.mach|s11.1.0|=com.apple.kpi.private|s16.0|=com.apple.kpi.unsupported|s11.1.0|"
      "}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i6050|^@i12cbc|^Ai6050|^Ci0|" },
    { "com.apple.iokit.IOAVFamily", 35, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOAVFamily|^FsKEXT|^3s1.0.0|^Gs1.0.0|^Ds/System/Library/Extensions"
      "/IOAVFamily.kext|^Es/System/Library/Extensions/IOAVFamily.kext/Contents/MacOS/IOAVFamily|^4dMmNb87guOmWNrE+i"
      "IIVVQA==|^5dMmNb87guOmWNrE+iIIVVQA==|^Hd78ZjmsUrnnWZAkMiPNGLapUN9Pc/Ghl7HL1DeA5OBYQ=|^6sPrimary|^7t^I{=com.a"
      "pple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleAudioClockLibs|s1.0|=com.apple.driver.AppleIISCon"
      "troller|s1.0.0|=com.apple.iokit.IOAudio2Family|s1.0|=com.apple.iokit.IOCECFamily|s1.0|=com.apple.iokit.IOHDC"
      "PFamily|s1.0.0|=com.apple.kec.Libm|s1.0|=com.apple.kpi.bsd|s8.0.0b2|=com.apple.kpi.iokit|s8.0.0b2|=com.apple"
      ".kpi.libkern|s8.0.0b2|=com.apple.kpi.mach|s8.0.0b2|=com.apple.kpi.private|s8.0.0|=com.apple.kpi.unsupported|"
      "s8.0.0b2|}^8f^9f^:t^;t^<i23|^=l0|^>l0|^?i24fe4|^@i7f190|^Ai24fe4|^J[i9|i8|i7|i6|i5|i3|ie|i22|i21|i20|i1f|i1e"
      "|i1c|]^B[MIOAVSimpleVideoInterface|IOAVVideoInterface|0|MIOAVDisplayMemoryUserClient|IOAVUserClient|0|MIOAVA"
      "udioLinkDelegate|IOService|0|MIOAVSerializer|OSObject|12|MIOAVAbstractVideoInterface|IOAVInterface|0|MIOAVII"
      "SAudioDMAEventSource|IOEventSource|0|MIOAVControllerAddDeviceCompletion|OSObject|0|MIOAVController|IOService"
      "|0|MIOAVAudioInterface|IOAVInterface|0|MIOAVConcreteDisplayMemory|IOAVDisplayMemory|0|MIOAVVideoInterface|IO"
      "AVAbstractVideoInterface|0|MIOAVAudioInterfaceConcreteUserClient|IOAVAudioInterfaceUserClient|0|MIOAVInterfa"
      "ce|IOService|0|MIOAVDeviceConcreteUserClient|IOAVDeviceUserClient|0|MIOAVElement|OSObject|0|MIOAVAudioElemen"
      "t|IOAVElement|0|MIOAVAudioDriver|IOAudio2Device|0|MIOAVAudioPattern|OSObject|0|MIOAVWAVRecorder|OSObject|0|M"
      "IOAVCECInterface|IOAVControlInterface|0|MIOAVSplitDisplay|IOService|0|MIOAVVSDBElement|IOAVElement|0|MIOAVCo"
      "ntrollerConcreteUserClient|IOAVControllerUserClient|0|MIOAVControlInterface|IOAVInterface|0|MIOAVDMACommand|"
      "IODMACommand|8|MAppleIISAudioLinkDelegate|IOAVIISAudioLinkDelegate|0|MIOAVSplitDisplayVideoInterface|IOAVVid"
      "eoInterface|0|MIOAVUserClient|IOUserClient|0|MIOAVVideoColorElement|IOAVElement|0|MIOAVVideoTimingElement|IO"
      "AVElement|0|MIOAVDisplayMemory|IOService|0|MIOAVCECService|IOCECService|0|MIOAVDevice|IOService|0|MIOAVDevic"
      "eUserClient|IOAVUserClient|0|MIOAVAUPPacket|OSObject|0|MIOAVVideoInterfaceConcreteUserClient|IOAVVideoInterf"
      "aceUserClient|0|MIOAVValueSet|OSSet|0|MIOAVElementArray|OSArray|0|MIOAVService|IOService|0|MIOAVSliceVideoIn"
      "terface|IOAVAbstractVideoInterface|0|MIOAVCommandGate|IOCommandGate|3|MIOAVControlInterfaceConcreteUserClien"
      "t|IOAVControlInterfaceUserClient|0|MIOAVAsyncEventSource|IOTimerEventSource|3|MIOAVDisplayConnection|OSObjec"
      "t|0|MIOAVDisplayConnectionManager|IOService|1|MIOAVAudioDMADelegate|IOService|1|MIOAVDisplayMemoryConcreteUs"
      "erClient|IOAVDisplayMemoryUserClient|0|MIOAVCommandDelegateService|IOService|0|MIOAVServiceUserClient|IOAVUs"
      "erClient|0|MIOAVVideoInterfaceUserClient|IOAVUserClient|0|MIOAVAudioInterfaceUserClient|IOAVUserClient|0|MIO"
      "AVServiceConcreteUserClient|IOAVServiceUserClient|0|MIOAVControllerUserClient|IOAVUserClient|0|MIOAVTransact"
      "ionLog|OSObject|0|MIOAVAudioChannelLayoutElement|IOAVElement|0|MIOAVEventLog|OSObject|2|MIOAVIISAudioLinkDel"
      "egate|IOAVAudioLinkDelegate|0|MIOAVControlInterfaceUserClient|IOAVUserClient|0|MIOAVRegisterSet|OSObject|0|]"
      "^Cia|" },
    { "com.apple.iokit.IOAccessoryManager", 61, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOAccessoryManager|^FsKEXT|^3s1.0.0|^Gs1.0.0|^Ds/System/Library/Ex"
      "tensions/IOAccessoryManager.kext|^Es/System/Library/Extensions/IOAccessoryManager.kext/Contents/MacOS/IOAcce"
      "ssoryManager|^4d8f3P5gd8M1mmiQcHvIoumQ==|^5d8f3P5gd8M1mmiQcHvIoumQ==|^HdEW3qxKlyZgLQXe07Zc2gMyEb0y8oK4kK06IV"
      "tgMKooQ=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleOnboardSerial|s1."
      "0|=com.apple.iokit.IOHIDFamily|s2.0.0|=com.apple.iokit.IOSerialFamily|s1.0.4|=com.apple.kpi.bsd|s8.0|=com.ap"
      "ple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0.0b1|=com"
      ".apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i3d|^=l0|^>l0|^?i22316|^@ie64b4|^Ai22316|^J[i9|i8|i7|i6|i5|i3|i3b"
      "|i26|i3c|i1c|]^B[MIOServiceNotificationManager|OSObject|10|M_Message|OSObject|0|MIOPortFeatureUserClient|IOU"
      "serClient2022|0|MIOAccessoryConfigStreamInterface|IOService|0|MHSAIDTransmitPacketPool|IOCommandPool|0|MIOAc"
      "cessoryPowerSourceItem|OSObject|0|MIOAccessoryPowerSourceItemLowVoltageLimit|IOAccessoryPowerSourceItem|0|MI"
      "OAccessoryPowerSourceItemUSBHost|IOAccessoryPowerSourceItemLowVoltageLimit|0|MIOAccessoryPowerSourceItemOrio"
      "n|IOAccessoryPowerSourceItemLowVoltageLimit|0|MIOAccessoryPowerSourceItemUSBDevice|IOAccessoryPowerSourceIte"
      "mLowVoltageLimit|0|MIOAccessoryPowerSourceItemExternal|IOAccessoryPowerSourceItemLowVoltageLimit|0|MIOAccess"
      "oryPowerSourceItemUSB_ChargingPort|IOAccessoryPowerSourceItemLowVoltageLimit|0|MIOAccessoryPowerSourceItemUS"
      "B_DataContactDetect|IOAccessoryPowerSourceItem|0|MIOAccessoryPowerSourceItemUSB_TypeC_Current|IOAccessoryPow"
      "erSourceItemLowVoltageLimit|0|MIOAccessoryPowerSourceItemBrickID|IOAccessoryPowerSourceItemLowVoltageLimit|0"
      "|MIOAccessoryPowerSourceItemPD|IOAccessoryPowerSourceItem|0|MIOAccessoryPowerSourceItemRestrictions|IOAccess"
      "oryPowerSourceItem|0|MIOAccessoryPowerSourceItemCurrentBase|IOAccessoryPowerSourceItem|0|MIOAccessoryPowerSo"
      "urceItemCurrentOffset|IOAccessoryPowerSourceItem|0|MIOAccessoryPowerSourceItemBehavior|IOAccessoryPowerSourc"
      "eItem|0|MIOAccessoryPowerSourceItemDebounce|IOAccessoryPowerSourceItem|0|MIOAccessoryPowerSourceItemPDPlatfo"
      "rmCurrentLimit|IOAccessoryPowerSourceItem|0|MIOAccessoryPowerSourceItemBrickLimit|IOAccessoryPowerSourceItem"
      "|0|MIOAccessoryUSBPowerSourceDetect|IOService|0|MHSAIDAckPacket|OSObject|0|MIOAccessoryIDBusProxyPD|IOServic"
      "e|0|MIOPortFamily|IOService|2|MHSAIDTransmitPacket|HSAIDPacket|0|MIOPortTransportComponent|IOPortFamily|1|MI"
      "OAccessoryIDBusPD|IOService|0|MIOAccessoryIDBusPDSupplyData|IOAccessoryPowerSourceSupplyData|0|MIOPortTransp"
      "ortAIDBus|IOPortTransport|0|MIOAccessoryIDBusSystemStatesUserClient|IOUserClient2022|0|MIOAccessoryManager|I"
      "OPort|1|MHSAIDTransmitCommand|HSAIDCommand|0|MIOPortTunnelingTransportState|IOPortTransportState|0|MIOPortTr"
      "ansportState|IOService|3|MIOAccessoryHIDDeviceUserClient|IOUserClient|0|MIOPortTransportStateSD|IOPortTransp"
      "ortState|0|MIOPortFeatureLDCM|IOPortFeature|0|MIOPortAIDController|IOPort|0|MIOAccessoryOOBPairingInterface|"
      "IOService|0|MIOPortTransportUserClient|IOUserClient|0|MIOAccessoryPortSerial|IOAccessoryPort|0|MIOAccessoryP"
      "ort|IOAccessoryTransport|0|MIOAccessoryPortDataQueue|IOSharedDataQueue|0|MIOAccessoryOOBPairingInterfaceUser"
      "Client|IOUserClient|0|MIOPortTransportStateDisplayPort|IOPortTransportState|2|MIOAccessoryPowerSourceSupplyD"
      "ata|OSObject|0|MIOAccessoryHIDDeviceInterface|IOService|0|MIOAccessoryManagerHSAID|IOAccessoryManagerAID|0|M"
      "IOAccessoryIDBusHIDDevice|IOHIDDevice|0|MHSAIDUserClientHost|IOUserClient|0|MIOPortTransportStateCIO|IOPortT"
      "unnelingTransportState|0|MIOAccessoryPortIDBusSNTP|IOAccessoryPort|0|MIOAccessoryIDBusBulkData|IOService|0|M"
      "IOAccessoryPortUserClient|IOUserClient|0|MIOAccessoryHSAIDBulkDataEndpoint|IOAccessoryBulkDataEndpoint|0|MIO"
      "PortTransportComponentCC|IOPortTransportComponent|1|MIOPortTransportStateCC|IOPortTransportState|2|MIOAccess"
      "oryBulkDataEndpoint|IOService|0|MIOAccessoryManagerUserClient|IOUserClient|0|MIOPortFeaturePowerSource|IOPor"
      "tFamily|0|MIOPortFeaturePowerSourceOptionFixed|IOPortFeaturePowerSourceOption|0|MHSAIDUserClientAccessory|IO"
      "UserClient|0|MIOAccessoryDock30PinBuiltIn|IOAccessoryDock30Pin|0|MIOAccessoryPortSerialSync|IOAccessoryPortS"
      "erial|0|MIOAccessoryEAInterface|IOService|0|MIOAccessoryUSBTypeCCurrentDetect|IOService|0|MHSAIDReceivePacke"
      "t|HSAIDPacket|0|MIOAccessoryIDBusBulkDataEndpoint|IOAccessoryBulkDataEndpoint|0|MIOAccessoryPowerSourceBehav"
      "ior|OSObject|0|MIOPortTransportComponentCCUSBPDSOPp|IOPortTransportComponentCCUSBPD|1|MIOPortTransportCompon"
      "entCCUSBPD|IOPortTransportComponentCC|2|MIOPortUserClient|IOUserClient|0|MHSAIDPacket|IOCommand|0|MIOAccesso"
      "ryHSAIDBusTransport|IOAccessoryTransport|0|MIOAccessoryAuthProtocolInterface|IOAccessoryPort|0|MIOPortTransp"
      "ortComponentCCUSBPDSOP|IOPortTransportComponentCCUSBPD|1|MAIDSnifferInterface|IOService|0|MIOPortTransportSt"
      "atePCIe|IOPortTransportState|0|MIOAccessoryIDBusSystemStates|IOService|0|MIOAccessoryTRM|IOService|0|MAppleN"
      "otificationQueue|OSObject|f|MHSAIDCommand|IOCommand|0|MIOPortFeaturePower|IOPortFeature|0|MIOAccessoryManage"
      "rUSBC|IOAccessoryManager|1|MIOAccessoryConfigStreamUserClient|IOUserClient|0|MIOAccessoryDockUSB_UFP|IOAcces"
      "soryManager|0|MIOPortFeaturePowerIn|IOPortFeaturePower|0|MIOPortTransportStateUSB|IOPortTransportState|2|MIO"
      "PortTransportStateOrderedSet|OSOrderedSet|0|MIOPortTransportProtocolCCUSBPDSSAM|IOPortTransportProtocol|0|MI"
      "OPortTransportAIDBusUserClient|IOUserClient2022|0|MIOAccessoryManagerAID|IOAccessoryManager|0|MIOPortTranspo"
      "rtStateUSB2|IOPortTransportStateUSB|4|MIOAccessoryUSBConnectShim|IOService|0|MIOPortTransportProtocol|IOPort"
      "Family|0|MIOAccessoryTransport|IOService|0|MIOPortTransportStateUSB3|IOPortTransportStateUSB|3|MOSValueObjec"
      "t<IOAccessoryIDBusTransport::TransferData>|OSObject|0|MIOAccessoryIDBusTransport|IOAccessoryTransport|0|MIOA"
      "ccessoryIDBusUserClient|IOUserClient|0|MIOAccessoryDock30Pin|IOAccessoryManager|0|MIOPortFeaturePowerSourceO"
      "ption|OSObject|0|MIOAccessoryEAInterfaceUserClient|IOUserClient|0|MHSAIDTransmitCommandPool|IOCommandPool|0|"
      "MIOAccessoryManagerOrion|IOAccessoryManagerHSAID|0|MIOAccessoryHIDDeviceEndpoint|IOHIDDevice|0|MIOPort|IOPor"
      "tFamily|4|MIOAccessoryDock9Pin|IOAccessoryManagerAID|0|MIOPortTransport|IOPortTransportState|0|MIOPortTransp"
      "ortStateSWN|IOPortTunnelingTransportState|0|MIOAccessoryDock0PinBuiltin|IOAccessoryManager|0|MHSAIDReceivePa"
      "cketPool|IOCommandPool|0|MOSSetEquality|OSSet|7|MIOPortTransportStateIIC|IOPortTransportState|0|MIOAccessory"
      "PowerSource|IOAccessoryTransport|0|MIOPortFeature|IOPortFamily|0|MIOPortFeatureLDCMUserClient|IOPortFeatureU"
      "serClient|0|MIOAccessoryPortIDBus|IOAccessoryPort|0|MIOAccessoryHSAIDBulkData|IOService|0|MIOAccessoryIDBusE"
      "A|IOAccessoryEAInterface|0|MVADResourceArbiter|IOService|0|MVADResourceArbiterUserClient|IOUserClient|0|MOSO"
      "rderedSetEquality|OSOrderedSet|10|MIOPortFeatureRFCoEx|IOPortFeature|0|]^Ci13|" },
    { "com.apple.iokit.IOAccessoryPortUSB", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOAccessoryPortUSB|^FsKEXT|^3s1.0.0|^Ds/System/Library/Extensions/"
      "IOAccessoryPortUSB.kext|^Es/System/Library/Extensions/IOAccessoryPortUSB.kext/Contents/MacOS/IOAccessoryPort"
      "USB|^4dfs+bICQ2PGq7Y8XJydStuw==|^5dfs+bICQ2PGq7Y8XJydStuw==|^HdLjd9e0nsjHWEsSM0hc0tBgt//8KeaSTK2ofRjOqlsLw=|"
      "^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleOnboardSerial|s1.0|=com.ap"
      "ple.iokit.IOAccessoryManager|s1.0.0|=com.apple.iokit.IOSerialFamily|s1.0.4|=com.apple.iokit.IOUSBDeviceFamil"
      "y|s2.0.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsup"
      "ported|s8.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?ic29|^@i2638|^Aic29|^Ci0|" },
    { "com.apple.iokit.IOAudio2Family", 32, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOAudio2Family|^FsKEXT|^3s1.0|^Gs1.0|^Ds/System/Library/Extensions"
      "/IOAudio2Family.kext|^Es/System/Library/Extensions/IOAudio2Family.kext/Contents/MacOS/IOAudio2Family|^4dhaV+"
      "Ht94PfSvMIxhSjU3JA==|^5dhaV+Ht94PfSvMIxhSjU3JA==|^HdQheZEiwBs+SzIhbYCpw/5rys5ym2LauUG/LZrW7yAbA=|^6sPrimary|"
      "^7t^I{=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0"
      "|}^8f^9f^:t^;t^<i20|^=l0|^>l0|^?i9f0|^@i65b4|^Ai9f0|^J[i7|i6|i5|i3|]^B[MIOAudio2Device|IOService|1|MIOAudio2"
      "DeviceUserClient|IOUserClient|4|]^Ci7|" },
    { "com.apple.iokit.IOAudioFamily", 233, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOAudioFamily|^FsKEXT|^3s740.1|^Gs1.0|^Ds/System/Library/Extension"
      "s/IOAudioFamily.kext|^Es/System/Library/Extensions/IOAudioFamily.kext/Contents/MacOS/IOAudioFamily|^4dQ9kZXx"
      "7QP9q+V8jen3R+iw==|^5dQ9kZXx7QP9q+V8jen3R+iw==|^Hdx01pMCWDyCbDDxnx/pj2wMUPiSUqdL0r2US9bnOftOc=|^6sPrimary|^7"
      "t^I{=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9"
      ".0.0|}^8f^9f^:t^;t^<ie9|^=l0|^>l0|^?i6340|^@i22020|^Ai6340|^J[i7|i6|i5|i3|]^B[MIOAudioControl|IOService|0|MI"
      "OAudioControlUserClient|IOUserClient|0|MIOAudioTimerEvent|OSObject|0|MIOAudioEngineEntry|OSObject|0|MIOAudio"
      "Device|IOService|0|MIOAudioEngine|IOService|0|MIOAudioClientBufferSet|OSObject|0|MIOAudioEngineUserClient|IO"
      "UserClient|0|MIOAudioLevelControl|IOAudioControl|0|MIOAudioPort|IOService|0|MIOAudioStream|IOService|0|MIOAu"
      "dioSelectorControl|IOAudioControl|0|MIOAudioToggleControl|IOAudioControl|0|MIOAudioTimeIntervalFilter|OSObje"
      "ct|0|MIOAudioTimeIntervalFilterIIR|IOAudioTimeIntervalFilter|0|MIOAudioTimeIntervalFilterFIR|IOAudioTimeInte"
      "rvalFilter|0|]^Ci1|" },
    { "com.apple.iokit.IOBDStorageFamily", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOBDStorageFamily|^FsKEXT|^3s1.8|^Gs1.5|^Ds/System/Library/Extensi"
      "ons/IOBDStorageFamily.kext|^Es/System/Library/Extensions/IOBDStorageFamily.kext/Contents/MacOS/IOBDStorageFa"
      "mily|^4dK1c4nDHwMR2OVhW6WU5DyA==|^5dK1c4nDHwMR2OVhW6WU5DyA==|^Hdxg/FYW4sXL/Xhv0Oh6q3xHYOtZCfirX/mtohz0VZ7VE="
      "|^6sPrimary|^7t^Kt^I{=com.apple.iokit.IOCDStorageFamily|s1.7|=com.apple.iokit.IODVDStorageFamily|s1.7|=com.a"
      "pple.iokit.IOStorageFamily|s1.7|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8."
      "0|=com.apple.kpi.mach|s8.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i82f|^@i2d4c|^Ai82f|^Ci0|" },
    { "com.apple.iokit.IOBiometricFamily", 238, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOBiometricFamily|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Extensi"
      "ons/IOBiometricFamily.kext|^Es/System/Library/Extensions/IOBiometricFamily.kext/Contents/MacOS/IOBiometricFa"
      "mily|^4dzSca0enAMhCFlPym3zKmRw==|^5dzSca0enAMhCFlPym3zKmRw==|^HdnrU++5A8naj6BRSVl/sE8HvVuFHqJJ6WOriZoq4wfI4="
      "|^6sPrimary|^7t^I{=com.apple.driver.AppleSEPManager|s1.0.0|=com.apple.driver.IOSlaveProcessor|s1.0.0|=com.ap"
      "ple.iokit.AppleSEPGenericTransfer|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.li"
      "bkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;"
      "t^<iee|^=l0|^>l0|^?i36d0|^@if7e8|^Ai36d0|^J[i9|i8|i7|i6|i5|i3|id6|i28|i2b|]^B[MCachedUserContext|OSObject|1|"
      "MCachedSystemConfig|OSObject|1|MUserTimerEventSource|IOTimerEventSource|3|MIOBiometricService|IOService|1|MI"
      "OBiometricSensorInterface|IOSEPBiometricService|1|MIOBioPoolItem|OSObject|0|MIOBioPoolItemFactory|OSObject|0"
      "|MIOBioPool|OSObject|0|MIOGateLock|OSObject|1|MIOBioCondition|OSObject|0|MIOBioUtils|OSObject|0|MTaggedMemor"
      "yDescriptor|IOBufferMemoryDescriptor|0|MIOBioSEPSharedBuffer|IOBioPoolItem|0|MIOBioSEPSharedBufferFactory|IO"
      "BioPoolItemFactory|0|MIOBioShareableMemoryObject|OSObject|0|MIOBioSharedMemoryTransferQueue|IOBioArrayQueue|"
      "0|MIOBioQueue|OSObject|1|MIOBioArrayQueue|IOBioQueue|1|MIOBiometricUserClient|IOUserClient|0|MIOSEPBiometric"
      "Service|IOBiometricService|1|]^Ci2|" },
    { "com.apple.iokit.IOBluetoothFamily", 75, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOBluetoothFamily|^FsKEXT|^3s9.0.0|^Gs1.2b9|^Ds/System/Library/Ext"
      "ensions/IOBluetoothFamily.kext|^Es/System/Library/Extensions/IOBluetoothFamily.kext/Contents/MacOS/IOBluetoo"
      "thFamily|^4dmLdLC5MhN2WHTPt0vyj9Tg==|^5dmLdLC5MhN2WHTPt0vyj9Tg==|^HdPQz8gnUX5K/3K/oRlffpGcuhW9hiv+zhq6NlanLr"
      "tW0=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.iokit.IOReportFamily|s1.0|=com.ap"
      "ple.iokit.IOUSBHostFamily|s1.0.1|=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libker"
      "n|s9.0.0|=com.apple.kpi.mach|s9.0.0|=com.apple.kpi.private|s8.0.0|=com.apple.kpi.unsupported|s9.0.0|}^8f^9f^"
      ":t^;t^<i4b|^=l0|^>l0|^?iebe0|^@i3ac84|^Aiebe0|^J[i9|i8|i7|i6|i5|i3|i44|i1a|i1c|]^B[MIOBluetoothHCIController"
      "|IOService|1|MIOBluetoothHCIUserClient|IOUserClient|1|MIOBluetoothTimerEventSource|IOTimerEventSource|0|MIOB"
      "luetoothHIDChannel|IOService|0|MIOBluetoothDevice|IOBluetoothObject|1|MIOBluetoothACPIMethods|IOService|1|MI"
      "OBluetoothL2CAPChannel|IOBluetoothObject|0|MIOBluetoothInactivityTimerEventSource|IOTimerEventSource|0|MIOBl"
      "uetoothDataQueue|IOSharedDataQueue|0|MIOWorkQueue|IOEventSource|1|MIOBluetoothMemoryBlock|OSObject|0|MIOBlue"
      "toothL2CAPMemoryBlock|IOBluetoothMemoryBlock|0|MIOBluetoothL2CAPSupervisoryFrameMemoryBlock|IOBluetoothL2CAP"
      "MemoryBlock|0|MIOBluetoothL2CAPInformationFrameMemoryBlock|IOBluetoothL2CAPSupervisoryFrameMemoryBlock|0|MIO"
      "BluetoothACLMemoryDescriptor|IOGeneralMemoryDescriptor|0|MIOBluetoothMemoryDescriptorRetainer|OSObject|0|MIO"
      "BluetoothSCOMemoryDescriptorRetainer|OSObject|0|MIOBluetoothMemoryBlockQueue|OSObject|1|MIOBluetoothObject|I"
      "OService|1|MIOBluetoothLocalUtilityEventSource|IOEventSource|0|MIOBluetoothWorkLoop|IOWorkLoop|0|]^Ci0|" },
    { "com.apple.driver.IOBluetoothHIDDriver", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.IOBluetoothHIDDriver|^FsKEXT|^3s9.0.0|^Gs1.1f4|^Ds/System/Library"
      "/Extensions/IOBluetoothHIDDriver.kext|^Es/System/Library/Extensions/IOBluetoothHIDDriver.kext/Contents/MacOS"
      "/IOBluetoothHIDDriver|^4dLEUGl2+DOl2Lo/nwTELLoQ==|^5dLEUGl2+DOl2Lo/nwTELLoQ==|^HdTipfU0zHlo7iZXTNnMiCCOMGl71"
      "WVdrEHgdJ6HdzjSs=|^6sPrimary|^7t^I{=com.apple.iokit.IOBluetoothFamily|s2.0.0|=com.apple.iokit.IOHIDFamily|s1"
      ".5.2|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|}^8f^9f^:t^;f^<i0|^=l0|^"
      ">l0|^?i7e3d|^@i11628|^Ai7e3d|^Ci0|" },
    { "com.apple.iokit.IOBufferCopyEngineFamily", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOBufferCopyEngineFamily|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/"
      "Extensions/IOBufferCopyEngineFamily.kext|^Es/System/Library/Extensions/IOBufferCopyEngineFamily.kext/Content"
      "s/MacOS/IOBufferCopyEngineFamily|^4d+vnKGQihNdigcCUegew1Hg==|^5d+vnKGQihNdigcCUegew1Hg==|^Hd5J5MFoKUp/blaSSs"
      "cWYNUWPl9yq79UIssLV7lEAi5L4=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.k"
      "pi.libkern|s8.0|=com.apple.kpi.mach|s8.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?ie68|^@i88a8|^Aie68|^Ci0|" },
    { "com.apple.iokit.IOCDStorageFamily", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOCDStorageFamily|^FsKEXT|^3s1.8|^Gs1.0|^Ds/System/Library/Extensi"
      "ons/IOCDStorageFamily.kext|^Es/System/Library/Extensions/IOCDStorageFamily.kext/Contents/MacOS/IOCDStorageFa"
      "mily|^4d4ht9a5ptNEu3dXgBfkoKmw==|^5d4ht9a5ptNEu3dXgBfkoKmw==|^HdYou6xjeYmcmoRde+i7PNJM7zMaRG7F+rbU8WR389AdA="
      "|^6sPrimary|^7t^Kt^I{=com.apple.iokit.IOStorageFamily|s1.7|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0"
      "|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i9c8|^@i5fd8|^Ai9c8|^Ci0"
      "|" },
    { "com.apple.iokit.IOCECFamily", 33, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOCECFamily|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Extensions/IO"
      "CECFamily.kext|^Es/System/Library/Extensions/IOCECFamily.kext/Contents/MacOS/IOCECFamily|^4dWghBv6joNBKGf+Jg"
      "nk0+mg==|^5dWghBv6joNBKGf+Jgnk0+mg==|^HdgKnfxx66s0M/kGsdUrdrSPh/zbLCcwL631mT/yN+NMg=|^6sPrimary|^7t^I{=com.a"
      "pple.kpi.iokit|s14.0|=com.apple.kpi.libkern|s14.0|}^8f^9f^:t^;t^<i21|^=l0|^>l0|^?ia36|^@i2460|^Aia36|^J[i6|i"
      "5|]^B[MIOCECUserClient|IOUserClient|0|MIOCECMergeProperties|IOService|0|MIOCECService|IOService|0|]^Ci2|" },
    { "com.apple.iokit.IOCryptoAcceleratorFamily", 16, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOCryptoAcceleratorFamily|^FsKEXT|^3s1.0.1|^Gs1.0b1|^Ds/System/Lib"
      "rary/Extensions/IOCryptoAcceleratorFamily.kext|^Es/System/Library/Extensions/IOCryptoAcceleratorFamily.kext/"
      "Contents/MacOS/IOCryptoAcceleratorFamily|^4d+v2x4RDbOvi12mKw3zhmHQ==|^5d+v2x4RDbOvi12mKw3zhmHQ==|^HdsXU41V1+"
      "H1q0TZMoc4wNDI8VNR8CLm0DijGSE6/G4Nc=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com"
      ".apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i10|^=l0|^>l"
      "0|^?ibbf|^@i395c|^Aibbf|^J[i9|i7|i6|i5|i3|]^B[MIOAESAccelerator|IOCryptoAccelerator|1|MIOAESAcceleratorComma"
      "nd|IOCommand|20|MIOAESAcceleratorUserClient|IOUserClient|0|MIOCryptoAccelerator|IOService|1|]^Ci5|" },
    { "com.apple.driver.IODARTFamily", 42, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.IODARTFamily|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library/Extensions/IO"
      "DARTFamily.kext|^Es/System/Library/Extensions/IODARTFamily.kext/Contents/MacOS/IODARTFamily|^4ddbooYvCEOkSfS"
      "vYt/uba3g==|^5ddbooYvCEOkSfSvYt/uba3g==|^Hd2nxwpjmk2CXTmAIirdxnrx5h20OTfhTeJ5Iv8JBuZPA=|^6sPrimary|^7t^I{=co"
      "m.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libk"
      "ern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|}^8f^9f^:t^;t^<i2a|^=l0|^>l0|^?i25a0|^@i13ad0|"
      "^Ai25a0|^J[i8|i7|i6|i5|i3|i1c|]^B[MIODART|IOService|1|MIODARTMapperNub|IOService|23|MIODARTClient|IOUserClie"
      "nt|0|MIODARTMapper|IOMapper|23|MIODARTVMSpace|OSObject|173|MIODARTVMAllocatorGeneric|IODARTVMAllocator|1b|MI"
      "ODARTPIOAllocatorGeneric|IODARTVMAllocator|0|MIODARTMapperClient|IOUserClient|0|MIODARTVMAllocator|OSObject|"
      "1|]^Ci9|" },
    { "com.apple.iokit.IODVDStorageFamily", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IODVDStorageFamily|^FsKEXT|^3s1.8|^Gs1.0|^Ds/System/Library/Extens"
      "ions/IODVDStorageFamily.kext|^Es/System/Library/Extensions/IODVDStorageFamily.kext/Contents/MacOS/IODVDStora"
      "geFamily|^4dZ6tndLbSNf+UWe6j3zswyQ==|^5dZ6tndLbSNf+UWe6j3zswyQ==|^HdgutnFDeaeRL9gCglZwYHQNP+MHcbMprGKDq/v0EJ"
      "oo4=|^6sPrimary|^7t^Kt^I{=com.apple.iokit.IOCDStorageFamily|s1.7|=com.apple.iokit.IOStorageFamily|s1.7|=com."
      "apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|}^8f^9f^:t"
      "^;f^<i0|^=l0|^>l0|^?i807|^@i321c|^Ai807|^Ci0|" },
    { "com.apple.iokit.IODisplayPortFamily", 107, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IODisplayPortFamily|^FsKEXT|^3s1.0.0|^Gs1.0.0|^Ds/System/Library/E"
      "xtensions/IODisplayPortFamily.kext|^Es/System/Library/Extensions/IODisplayPortFamily.kext/Contents/MacOS/IOD"
      "isplayPortFamily|^4dIaqNOz7hOBKdILs7Wgt52w==|^5dIaqNOz7hOBKdILs7Wgt52w==|^HdjpA41FCmA/Zlq5+Gv7YHkIcF02OTh8aY"
      "fK6lW9uWOE0=|^6sPrimary|^7t^I{=com.apple.iokit.IOAVFamily|s1.0|=com.apple.iokit.IOAccessoryManager|s1.0|=com"
      ".apple.iokit.IOCECFamily|s1.0|=com.apple.iokit.IOHDCPFamily|s1.0.0|=com.apple.iokit.IOPortFamily|s1.0|=com.a"
      "pple.kpi.bsd|s8.0.0b2|=com.apple.kpi.iokit|s8.0.0b2|=com.apple.kpi.libkern|s8.0.0b2|=com.apple.kpi.mach|s8.0"
      ".0b2|=com.apple.kpi.private|s8.0.0|=com.apple.kpi.unsupported|s8.0.0b2|}^8f^9f^:t^;t^<i6b|^=l0|^>l0|^?i13370"
      "|^@i5c6a0|^Ai13370|^J[i9|i8|i7|i6|i5|i3|i43|i22|i21|i3d|i23|]^B[MIODPPortUserClient|IOAVUserClient|0|MIODPCo"
      "ntroller|IOAVController|0|MIODPServiceAUXOnly|IODPService|0|MIODPDevice|IOAVDevice|0|MIODPTXPort|IOService|3"
      "|MIODPTXVirtualPort|IODPTXPort|0|MIODPDeviceUserClient|IOAVUserClient|0|MIODPSwitch|IOService|1|MIODPSwitchA"
      "llocationState|OSObject|2|MIODPSwitchUFP|IODPTXPort|1|MIODPControllerConcreteUserClient|IODPControllerUserCl"
      "ient|0|MIODPSwitchEventLog|IOAVEventLog|1|MIODPService|IOAVService|0|MIODPLegacyDualDVIService|IODPService|0"
      "|MIODP13Service|IODPService|0|MIODPServiceUserClient|IOAVUserClient|0|MIODPServiceConcreteUserClient|IODPSer"
      "viceUserClient|0|MIODPSACAggressorTable|OSObject|0|MIODPRXPort|IOService|0|MIODPControllerUserClient|IOAVUse"
      "rClient|0|MIODPEmbeddedDevice|IODPDevice|0|MIODPHDMIPortController|IOPort|1|MIODPHDMIPortUserClient|IOUserCl"
      "ient|0|MIODPCECInterface|IOAVCECInterface|0|MIODPPortService|IOService|7|MIODPVirtualPortService|IODPPortSer"
      "vice|0|MIODPPortAnalyticsCollector|OSObject|7|MIODPVirtualDevice|IODPDevice|0|MIODPAgileLinkRateTable|IODPSA"
      "CAggressorTable|0|MIODPLinkRateRangeTable|OSObject|0|MIODPCECController|IOService|0|MIODPEventLog|IOAVEventL"
      "og|0|MIODPTXPortEventLog|IOAVEventLog|b|MIODPHDCPMessageTransport|IOHDCPMessageTransport|0|MIODPHDCPMessageT"
      "ransportDelayContentType|IODPHDCPMessageTransport|0|MIODPDeviceConcreteUserClient|IODPDeviceUserClient|0|]^C"
      "i4|" },
    { "com.apple.iokit.IOGPUFamily", 122, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOGPUFamily|^FsKEXT|^3s130.13|^Gs2.0.0|^Ds/System/Library/Extensio"
      "ns/IOGPUFamily.kext|^Es/System/Library/Extensions/IOGPUFamily.kext/Contents/MacOS/IOGPUFamily|^4dHMKvPebvPcK"
      "zK429jKoJtw==|^5dHMKvPebvPcKzK429jKoJtw==|^HdmN7cXgC/MSrV/RdnsYwX3cR28HN3gbfj20ar6mPaSwA=|^6sPrimary|^7t^I{="
      "com.apple.driver.AppleMobileFileIntegrity|s1.0.1|=com.apple.iokit.IOGraphicsFamily|s1.0.0b1|=com.apple.iokit"
      ".IOPCIFamily|s1.0.0b1|=com.apple.iokit.IOReportFamily|s1.0|=com.apple.iokit.IOSurface|s87.0|=com.apple.kpi.b"
      "sd|s9.0.0b1|=com.apple.kpi.iokit|s9.0.0b1|=com.apple.kpi.libkern|s9.0.0b1|=com.apple.kpi.mach|s9.0.0b1|=com."
      "apple.kpi.private|s10.0.0d3|=com.apple.kpi.unsupported|s9.0.0b1|}^8f^9f^:t^;t^<i7a|^=l0|^>l0|^?ibd5c|^@i4605"
      "4|^Aibd5c|^J[i9|i8|i7|i6|i5|i3|i24|i1a|i45|i4c|i14|]^B[MIOGPUVirtualMemory|IOGPUMemory|0|MIOGPUMemory|IOGPUO"
      "bject|3|MIOGPUWeakNamespace|OSObject|5|MIOGPUNamespace|IOGPUWeakNamespace|156|MIOGPUChannel|OSObject|2|MIOGP"
      "UBufferMemoryDescriptor|IOBufferMemoryDescriptor|898|MIOGPUMultiMemoryDescriptor|IOMultiMemoryDescriptor|0|M"
      "IOGPUSubMemoryDescriptor|IOSubMemoryDescriptor|0|MIOGPUGLDrawableUserClient|IOUserClient|0|MIOGPUDeviceUserC"
      "lient|IOUserClient|1|MIOGPUMTLLateEvalEvent|IOGPUObject|0|MIOGPUSurfaceMTL|IOUserClient|0|MIOSurfaceMTLShare"
      "dEventFence|OSObject|0|MIOGPUEventMachine|OSObject|1|MIOGPUObject|OSObject|f|MIOGPUMTLFence|IOGPUObject|0|MI"
      "OAccelGPURestartReport|IOService|0|MIOGPUBlockFencePort|OSObject|14|MIOGPUEventFence|OSObject|1|MIOGPUBlockF"
      "ence|IOGPUEventFence|1|MIOGPUSharedEventFence|IOGPUEventFence|0|MIOGPUMappingFence|IOGPUEventFence|0|MIOGPUF"
      "enceMachine|OSObject|1|MIOGPUKernelMappedMemory|IOGPUObject|1|MIOGPUDeviceShmem|IOGPUKernelMappedMemory|72|M"
      "IOGPUResource|IOGPUObject|1|MIOGPUIOCommandDescriptor|IOGPUObject|0|MIOGPUIOCommandBuffer|IOGPUObject|0|MIOG"
      "PUIOCommandQueue|IOGPUObject|0|MIOGPUDeviceAssertion|IOGPUObject|0|MIOGPUWorkQueue|IOGPUObject|1|MIOGPUWorkQ"
      "ueueState|OSObject|0|MIOGPUScheduler|OSObject|1|MIOGPUClientSharedMachine|OSObject|26|MIOGPUVnioDesc|IOGPUOb"
      "ject|0|MIOGPUDevice|IOGPUObject|1|MIOGPUGroupMemory|IOGPUMemory|7|MIOGPUStatistics|OSObject|1|MIOGPUCommandD"
      "escriptor|IOGPUObject|1|MIOGPUMappingCommand|IOGPUObject|0|MIOGPUMappingCommandDescriptor|IOGPUCommandDescri"
      "ptor|0|MIOGPUResourceSet|OSObject|9|MIOGPUWeakResourceSet|IOGPUResourceSet|d8|MIOGPUSegmentResourceList|OSOb"
      "ject|1|MIOGPUTask|IOGPUObject|1|MIOGPU|IOAccelerator|1|MIOGPUCommandQueue|IOGPUObject|1|MIOGPUAllocationInfo"
      "|OSObject|0|MIOGPUMemoryInfoUserClient|IOUserClient|0|MIOGPUMemoryMap|IOGPUObject|1|MIOGPUMTLEvent|IOGPUObje"
      "ct|1|MIOGPUSysMemory|IOGPUMemory|1|MIOGPUNotificationQueue|IOGPUObject|14|]^Ci1|" },
    { "com.apple.iokit.IOGameControllerFamily", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOGameControllerFamily|^FsKEXT|^3s13.4.9|^Ds/System/Library/Extens"
      "ions/IOGameControllerFamily.kext|^Es/System/Library/Extensions/IOGameControllerFamily.kext/Contents/MacOS/IO"
      "GameControllerFamily|^4dJ9TAWhp/NYOp8gXSXIIc0A==|^5dJ9TAWhp/NYOp8gXSXIIc0A==|^Hd9Bgf8zNixhMbzTO2pYkMoQZzcWzO"
      "dKJUoi+xrof271I=|^6sPrimary|^7t^I{=com.apple.iokit.IOHIDFamily|s2.0|=com.apple.kpi.bsd|s22.0|=com.apple.kpi."
      "iokit|s22.0|=com.apple.kpi.libkern|s12.0|=com.apple.kpi.mach|s22.0|=com.apple.kpi.private|s22.0|=com.apple.k"
      "pi.unsupported|s11.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i3506|^@i195dc|^Ai3506|^Ci0|" },
    { "com.apple.iokit.IOGraphicsFamily", 76, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOGraphicsFamily|^FsKEXT|^3s600|^Gs1.0.0b1|^Ds/System/Library/Exte"
      "nsions/IOGraphicsFamily.kext|^Es/System/Library/Extensions/IOGraphicsFamily.kext/IOGraphicsFamily|^4dBH26+sD"
      "aNwuBxCIYkWE5fg==|^5dBH26+sDaNwuBxCIYkWE5fg==|^Hdu3ayRH3NvYs3NCu6SKWkTdyx6Q++oRxpD3ZLG8IOcd4=|^6sPrimary|^7t"
      "^I{=com.apple.iokit.IOPCIFamily|s1.1|=com.apple.kpi.bsd|s8.0.0|=com.apple.kpi.iokit|s8.0.0|=com.apple.kpi.li"
      "bkern|s8.0.0|=com.apple.kpi.mach|s8.0.0|=com.apple.kpi.unsupported|s8.0.0|}^8f^9f^:t^;t^<i4c|^=l0|^>l0|^?i48"
      "2d|^@i353c8|^Ai482d|^J[i9|i7|i6|i5|i3|i45|]^B[MIOBacklightDisplay|IODisplay|0|MAppleBacklightDisplay|IOBackl"
      "ightDisplay|0|MIOBootFramebuffer|IOFramebuffer|0|MGTraceBuffer|OSObject|3|MIODisplay|IOService|0|MAppleDispl"
      "ay|IODisplay|0|MIODisplayParameterHandler|IOService|0|MIODisplayConnect|IOService|0|MIODisplayWrangler|IOSer"
      "vice|1|MIOGraphicsWorkLoop|IOWorkLoop|1|MIOGraphicsSystemWorkLoop|IOGraphicsWorkLoop|1|MIOGraphicsController"
      "WorkLoop|IOGraphicsWorkLoop|0|MIOFBController|OSObject|0|MIOFramebuffer|IOGraphicsDevice|0|M_IOFramebufferNo"
      "tifier|IONotifier|0|MIOFramebufferParameterHandler|IODisplayParameterHandler|0|MIOFramebufferI2CInterface|IO"
      "I2CInterface|0|MIOFramebufferUserClient|IOUserClient|0|MIOFramebufferSharedUserClient|IOUserClient|0|MIOGrap"
      "hicsDevice|IOService|0|MIOAccelerator|IOService|1|MIOAccelerationUserClient|IOUserClient|0|MIOGDiagnosticUse"
      "rClient|IOUserClient|0|MIOGDiagnosticGTraceClient|IOUserClient|0|MIODisplayAssertionUserClient|IOUserClient|"
      "0|MIOI2CInterface|IOService|0|MIOI2CInterfaceUserClient|IOUserClient|0|MGMetricsRecorder|OSObject|0|]^Ci1|" },
    { "com.apple.iokit.IOHDCPFamily", 34, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOHDCPFamily|^FsKEXT|^3s1.0.0|^Gs1.0.0|^Ds/System/Library/Extensio"
      "ns/IOHDCPFamily.kext|^Es/System/Library/Extensions/IOHDCPFamily.kext/Contents/MacOS/IOHDCPFamily|^4dExzBb4cF"
      "MJGY09znqWe+nA==|^5dExzBb4cFMJGY09znqWe+nA==|^HdUUpnl6etx0aiY+v6YNGefb/eyICbPDkFxCEkf6TKbEc=|^6sPrimary|^7t^"
      "I{=com.apple.kpi.iokit|s8.0.0b2|=com.apple.kpi.libkern|s8.0.0b2|=com.apple.kpi.mach|s8.0.0b2|}^8f^9f^:t^;t^<"
      "i22|^=l0|^>l0|^?i63a9|^@ie698|^Ai63a9|^J[i7|i6|i5|]^B[MIOHDCPMessageTransport|OSObject|0|MIOHDCPInterface|IO"
      "Service|1|MIOHDCP2TransmitterAuthSession|IOHDCP2AuthSession|0|MIOHDCP2ReceiverAuthSession|IOHDCP2AuthSession"
      "|0|MIOHDCPAuthSession|IOEventSource|0|MIOHDCP2LocalMessageTransport|IOHDCPMessageTransport|0|MIOHDCP2AuthSes"
      "sion|IOHDCPAuthSession|0|MIOHDCP2DPTransmitterAuthSession|IOHDCP2TransmitterAuthSession|0|MIOHDCP1Transmitte"
      "rAuthSession|IOHDCPAuthSession|0|]^Ci4|" },
    { "com.apple.driver.DiskImages", 77, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.DiskImages|^FsKEXT|^3s493.0.0|^Gs128|^Ds/System/Library/Extension"
      "s/IOHDIXController.kext|^Es/System/Library/Extensions/IOHDIXController.kext/Contents/MacOS/IOHDIXController|"
      "^4dw0t2YhkpOjqHTxh8EbBFnw==|^5dw0t2YhkpOjqHTxh8EbBFnw==|^Hd/w4EYavACQrrIotvMO2W3Hiv3NVfEWr7aPr0DPIx5HI=|^6sP"
      "rimary|^7t^I{=com.apple.iokit.IOStorageFamily|s1.0.0|=com.apple.kpi.bsd|s8.0.0b2|=com.apple.kpi.iokit|s8.0.0"
      "b2|=com.apple.kpi.libkern|s8.0.0b2|=com.apple.kpi.mach|s8.0.0b2|=com.apple.kpi.private|s10.0.0d1|=com.apple."
      "kpi.unsupported|s8.0.0b2|}^8f^9f^:t^;t^<i4d|^=l0|^>l0|^?i2136|^@ie0d0|^Ai2136|^J[i9|i8|i7|i6|i5|i3|i16|]^B[M"
      "IODiskImageBlockStorageDeviceOutKernel|IOHDIXHDDriveNub|0|MIOHDIXHDDriveOutKernel|IOHDIXHDDrive|0|MIOHDIXHDD"
      "riveOutKernelUserClient|IOUserClient|0|MIOHDIXCommandQueue|OSObject|1|MIOHDIXCommandPool|OSObject|1|MIOHDIXC"
      "ontroller|IOService|1|MIOHDIXControllerUserClient|IOUserClient|0|MIOHDIXHDDrive|IOService|1|MIOHDIXHDDriveNu"
      "b|IOBlockStorageDevice|1|MKDIURL|IOService|1|]^Ci5|" },
    { "com.apple.driver.DiskImages.FileBackingStore", 225, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.DiskImages.FileBackingStore|^FsKEXT|^3s493.0.0|^Ds/System/Library"
      "/Extensions/IOHDIXController.kext/Contents/PlugIns/AppleDiskImagesFileBackingStore.kext|^Es/System/Library/E"
      "xtensions/IOHDIXController.kext/Contents/PlugIns/AppleDiskImagesFileBackingStore.kext/Contents/MacOS/AppleDi"
      "skImagesFileBackingStore|^4dcOKmQGqcNs6jpzgZ8MuhHg==|^5dcOKmQGqcNs6jpzgZ8MuhHg==|^HdF8CY+yAIQBRNkEJHAkTMWude"
      "1ucnnu5fWH0aGpfa+V4=|^6sPrimary|^7t^I{=com.apple.driver.DiskImages|s128|=com.apple.driver.DiskImages.KernelB"
      "acked|s128|=com.apple.iokit.IOStorageFamily|s1.0.0|=com.apple.kpi.bsd|s8.0.0b2|=com.apple.kpi.iokit|s8.0.0b2"
      "|=com.apple.kpi.libkern|s8.0.0b2|=com.apple.kpi.mach|s8.0.0b2|=com.apple.kpi.private|s10.0.0d1|=com.apple.kp"
      "i.unsupported|s8.0.0b2|}^8f^9f^:t^;t^<ie1|^=l0|^>l0|^?i877|^@i1364|^Ai877|^J[i9|i8|i7|i6|i5|i3|i16|ie0|i4d|]"
      "^B[MKDIFileBackingStore|KDIBackingStore|1|]^Ci0|" },
    { "com.apple.driver.DiskImages.KernelBacked", 224, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.DiskImages.KernelBacked|^FsKEXT|^3s493.0.0|^Gs128|^Ds/System/Libr"
      "ary/Extensions/IOHDIXController.kext/Contents/PlugIns/AppleDiskImagesKernelBacked.kext|^Es/System/Library/Ex"
      "tensions/IOHDIXController.kext/Contents/PlugIns/AppleDiskImagesKernelBacked.kext/Contents/MacOS/AppleDiskIma"
      "gesKernelBacked|^4dgFhUPyUUOHGwBXkwyC5s2g==|^5dgFhUPyUUOHGwBXkwyC5s2g==|^HdYMDyi/noh0FJS5JAh3uV/9q5YEHQ6SXUx"
      "+hpIeEw388=|^6sPrimary|^7t^I{=com.apple.driver.DiskImages|s128|=com.apple.iokit.IOStorageFamily|s1.0.0|=com."
      "apple.kpi.bsd|s8.0.0b2|=com.apple.kpi.iokit|s8.0.0b2|=com.apple.kpi.libkern|s8.0.0b2|=com.apple.kpi.mach|s8."
      "0.0b2|=com.apple.kpi.unsupported|s8.0.0b2|}^8f^9f^:t^;t^<ie0|^=l0|^>l0|^?id4d|^@i8b94|^Aid4d|^J[i9|i7|i6|i5|"
      "i3|i16|i4d|]^B[MIODiskImageBlockStorageDeviceInKernel|IOHDIXHDDriveNub|1|MIOHDIXHDDriveInKernel|IOHDIXHDDriv"
      "e|1|MKDIObject|IOService|2|MKDIBackingStore|KDIObject|2|MKDIEncoding|KDIBackingStore|1|MKDIDiskImageNub|IOSe"
      "rvice|1|MKDIDiskImageNubUserClient|IOUserClient|0|MKDIDiskImage|KDIObject|1|MKDIShadowedDiskImage|KDIDiskIma"
      "ge|0|]^Ci4|" },
    { "com.apple.driver.DiskImages.RAMBackingStore", 226, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.DiskImages.RAMBackingStore|^FsKEXT|^3s493.0.0|^Ds/System/Library/"
      "Extensions/IOHDIXController.kext/Contents/PlugIns/AppleDiskImagesRAMBackingStore.kext|^Es/System/Library/Ext"
      "ensions/IOHDIXController.kext/Contents/PlugIns/AppleDiskImagesRAMBackingStore.kext/Contents/MacOS/AppleDiskI"
      "magesRAMBackingStore|^4duxxWveq2NIiKKrnZ+GSc+A==|^5duxxWveq2NIiKKrnZ+GSc+A==|^Hd8Gv/tu4fuqhDLNNKHcrBQCy2KTOk"
      "ZjqNdxgpIrTJnbg=|^6sPrimary|^7t^I{=com.apple.driver.DiskImages|s128|=com.apple.driver.DiskImages.KernelBacke"
      "d|s128|=com.apple.iokit.IOStorageFamily|s1.0.0|=com.apple.kpi.bsd|s8.0.0b2|=com.apple.kpi.iokit|s8.0.0b2|=co"
      "m.apple.kpi.libkern|s8.0.0b2|=com.apple.kpi.mach|s8.0.0b2|=com.apple.kpi.unsupported|s8.0.0b2|}^8f^9f^:t^;t^"
      "<ie2|^=l0|^>l0|^?i6a0|^@ib60|^Ai6a0|^J[i9|i7|i6|i5|i3|i16|ie0|i4d|]^B[MKDIRAMBackingStore|KDIBackingStore|0|"
      "]^Ci0|" },
    { "com.apple.driver.DiskImages.ReadWriteDiskImage", 228, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.DiskImages.ReadWriteDiskImage|^FsKEXT|^3s493.0.0|^Ds/System/Libra"
      "ry/Extensions/IOHDIXController.kext/Contents/PlugIns/AppleDiskImagesReadWriteDiskImage.kext|^Es/System/Libra"
      "ry/Extensions/IOHDIXController.kext/Contents/PlugIns/AppleDiskImagesReadWriteDiskImage.kext/Contents/MacOS/A"
      "ppleDiskImagesReadWriteDiskImage|^4dh7WrWuRPMQaTUxhbl23f9Q==|^5dh7WrWuRPMQaTUxhbl23f9Q==|^HdkMAWfyfm/pfkpvF1"
      "+Fmx9fe2+85XBRY4hDw7A55RvOw=|^6sPrimary|^7t^I{=com.apple.driver.DiskImages|s128|=com.apple.driver.DiskImages"
      ".KernelBacked|s128|=com.apple.iokit.IOStorageFamily|s1.0.0|=com.apple.kpi.bsd|s8.0.0b2|=com.apple.kpi.iokit|"
      "s8.0.0b2|=com.apple.kpi.libkern|s8.0.0b2|=com.apple.kpi.mach|s8.0.0b2|=com.apple.kpi.unsupported|s8.0.0b2|}^"
      "8f^9f^:t^;t^<ie4|^=l0|^>l0|^?i620|^@i558|^Ai620|^J[i9|i7|i6|i5|i3|i16|ie0|i4d|]^B[MKDIReadWriteDiskImage|KDI"
      "DiskImage|0|]^Ci0|" },
    { "com.apple.driver.DiskImages.UDIFDiskImage", 227, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.DiskImages.UDIFDiskImage|^FsKEXT|^3s493.0.0|^Ds/System/Library/Ex"
      "tensions/IOHDIXController.kext/Contents/PlugIns/AppleDiskImagesUDIFDiskImage.kext|^Es/System/Library/Extensi"
      "ons/IOHDIXController.kext/Contents/PlugIns/AppleDiskImagesUDIFDiskImage.kext/Contents/MacOS/AppleDiskImagesU"
      "DIFDiskImage|^4dvFOcnMenMneZy1nIiuLCOA==|^5dvFOcnMenMneZy1nIiuLCOA==|^HdXEOwbbT7z+KIa8vjSqwHMcUgH39H3dCp1L5l"
      "tw73RyM=|^6sPrimary|^7t^I{=com.apple.driver.DiskImages|s128|=com.apple.driver.DiskImages.KernelBacked|s128|="
      "com.apple.iokit.IOStorageFamily|s1.0.0|=com.apple.kpi.bsd|s8.0.0b2|=com.apple.kpi.iokit|s8.0.0b2|=com.apple."
      "kpi.libkern|s8.0.0b2|=com.apple.kpi.mach|s8.0.0b2|=com.apple.kpi.unsupported|s8.0.0b2|}^8f^9f^:t^;t^<ie3|^=l"
      "0|^>l0|^?i3980|^@ia368|^Ai3980|^J[i9|i7|i6|i5|i3|i16|ie0|i4d|]^B[MKDIUDIFDiskImage|KDIDiskImage|1|MKDIUDIFCa"
      "cheObject|OSObject|1|MKDIUDIFCacheBuffer|OSObject|5|MKDIUDIFEncoding|KDISecondaryEncoding|1|MKDISecondaryEnc"
      "oding|KDIEncoding|1|]^Ci0|" },
    { "com.apple.iokit.IOHIDFamily", 38, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOHIDFamily|^FsKEXT|^3s2.0.0|^Gs1.0.0b1|^Ds/System/Library/Extensi"
      "ons/IOHIDFamily.kext|^Es/System/Library/Extensions/IOHIDFamily.kext/Contents/MacOS/IOHIDFamily|^4dIptRTnxENq"
      "O842whWDqZbQ==|^5dIptRTnxENqO842whWDqZbQ==|^HdoUZNHucl+yAidUIbk5e8Vurjqor0WuxTYjzZkfl2YZw=|^6sPrimary|^7t^I{"
      "=com.apple.iokit.CoreAnalyticsFamily|s1.0|=com.apple.iokit.IOReportFamily|s1.0|=com.apple.kpi.bsd|s11.0|=com"
      ".apple.kpi.dsep|s11.0|=com.apple.kpi.iokit|s11.0|=com.apple.kpi.libkern|s11.0|=com.apple.kpi.mach|s11.0|=com"
      ".apple.kpi.private|s22.0|=com.apple.kpi.unsupported|s11.0|}^8f^9f^:t^;t^<i26|^=l0|^>l0|^?ibaf0|^@ia0ed0|^Aib"
      "af0|^J[i9|i8|i7|i6|i5|i4|i3|i1a|i13|]^B[MAppleEmbeddedHIDEventService|IOHIDEventService|4|MIOFastPathHIDServ"
      "ice|IOFastPathService|0|MIOFastPathHIDAccelService|IOFastPathHIDService|0|MIOFastPathHIDGyroService|IOFastPa"
      "thHIDService|0|MIOFastPathHIDButtonService|IOFastPathHIDService|0|MIOFastPathHIDLEDService|IOFastPathHIDServ"
      "ice|0|MIOFastPathUserClient|IOUserClient2022|0|MIOHIDUserDevice|IOHIDDevice|0|MAppleUserHIDDevice|IOHIDDevic"
      "e|9|MIOHIDEventServiceFastPathUserClient|IOUserClient2022|0|MIOHIDKeyboardEventDevice|IOHIDDeviceShim|0|MIOH"
      "IDEventServiceUserClient|IOUserClient2022|7c|MOSValueObject<AsyncCommitParam>|OSObject|0|MOSValueObject<Asyn"
      "cReportParam>|OSObject|0|MIOHIDOOBReportDescriptor|IOBufferMemoryDescriptor|0|MIOHIDLibUserClient|IOUserClie"
      "nt2022|0|MIOHIDAsyncReportQueue|IOEventSource|0|MIOHIDDevice|IOService|4|MIOHIDEventQueue|IOSharedDataQueue|"
      "0|MIOHIDElementProcessor|OSObject|0|MIOHIDRootElementProcessor|IOHIDElementProcessor|0|MIOHIDAccelElementPro"
      "cessor|IOHIDElementProcessor|0|MIOHIDGyroElementProcessor|IOHIDElementProcessor|0|MIOHIDThumbstickElementPro"
      "cessor|IOHIDElementProcessor|0|MIOHIDButtonElementProcessor|IOHIDElementProcessor|0|MIOHIDForceSensorElement"
      "Processor|IOHIDElementProcessor|0|MIOHIDProximityElementProcessor|IOHIDElementProcessor|0|MIOHIDLEDConstella"
      "tionElementProcessor|IOHIDElementProcessor|0|MIOHIDElementContainer|OSObject|1|MAppleUserHIDEventService|IOH"
      "IDEventDriver|8|MIOHIDDeviceElementContainer|IOHIDElementContainer|e|MIOHIDevice|IOService|0|MIOHIDElement|O"
      "SCollection|1|MIOHIDElementPrivate|IOHIDElement|f40|MIOHIDInterface|IOService|e|MIOHIDEventService|IOService"
      "|2|MIOHIDClientData|OSObject|7c|MIOHIDAction|OSObject|0|MIOHIDActionQueue|OSObject|0|MIOHIDProviderPropertyM"
      "erger|IOProviderPropertyMerger|0|MEventElementCollection|OSObject|0|MDigitizerTransducer|EventElementCollect"
      "ion|0|MTransducerState|OSObject|0|MIOHIDEventDriver|IOHIDEventService|1|MAppleEmbeddedKeyboard|IOHIDEventDri"
      "ver|0|MIOHIDEventRepairDriver|IOHIDEventDriver|0|MIOHIDEvent|OSObject|0|MIOHIDEventSource|IOEventSource|e|MI"
      "OHIDTestTimeSyncService|IOHIDTimeSyncService|0|MIOHIDReportElementQueue|IOHIDEventQueue|0|MIOHIDComplexEvent"
      "Driver|IOHIDEventService|0|MIOHIDPointingEventDevice|IOHIDDeviceShim|0|MIOHIDBTCETimeSyncService|IOHIDTimeSy"
      "ncService|0|MIOHIDConsumer|IOHIKeyboard|0|MIOHIDKeyboard|IOHIKeyboard|0|MIOHIDPointing|IOHITablet|0|MIOFastP"
      "athField|OSObject|0|MIOFastPathDescriptor|OSObject|0|MIOFastPathService|IOService|0|MIOHIDPointingDevice|IOH"
      "IDDeviceShim|0|MIOHIDKeyboardDevice|IOHIDDeviceShim|0|MIOHIDTimeSyncClientData|OSObject|0|MIOHIDTimeSyncServ"
      "ice|IOService|0|MIOHIDSystem_notificationData|OSObject|0|MIOHIDSystem|IOService|1|MOSValueObject<KeyboardRes"
      "erved>|OSObject|0|MIOHIKeyboard|IOHIDevice|0|MIOHIKeyboardMapper|OSObject|0|MIOHIPointing|IOHIDevice|0|MIOHI"
      "Tablet|IOHIPointing|0|MIOHITabletPointer|IOHIDevice|0|MIOHIDDeviceShim|IOHIDDevice|0|MIOHIDEventServiceQueue"
      "|IOSharedDataQueue|d|MIOHIDUserClient|IOUserClient2022|1|MIOHIDParamUserClient|IOUserClient2022|3|MIOHIDEven"
      "tSystemUserClient|IOUserClient2022|1|MIOHIDWorkLoop|IOWorkLoop|1|MOSValueObject<__ReportResult>|OSObject|0|M"
      "IOHIDResourceDeviceUserClient|IOUserClient2022|0|MIOHIDResourceQueue|IOSharedDataQueue|0|MIOHIDResource|IOSe"
      "rvice|1|MIOHIDEventDummyService|IOHIDEventService|0|MOSAction_IOHIDDevice__CompleteReport|OSAction|0|MOSActi"
      "on_IOHIDEventService__SetLED|OSAction|0|MOSAction_IOHIDEventService__SetUserProperties|OSAction|0|MOSAction_"
      "IOHIDEventService__CopyEvent|OSAction|0|]^Ci17|" },
    { "com.apple.driver.IOHIDPowerSource", 190, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.IOHIDPowerSource|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library/Extension"
      "s/IOHIDPowerSource.kext|^Es/System/Library/Extensions/IOHIDPowerSource.kext/Contents/MacOS/IOHIDPowerSource|"
      "^4d25Mk8HDtPmqHKuUI1bTsUg==|^5d25Mk8HDtPmqHKuUI1bTsUg==|^HdhEOFo62Y+rhagqpnXITy8P1XkfAGtZ97Q8VpmUYt1as=|^6sP"
      "rimary|^7t^I{=com.apple.driver.AppleCallbackPowerSource|s1.0|=com.apple.iokit.IOHIDFamily|s2.0|=com.apple.kp"
      "i.bsd|s11.0|=com.apple.kpi.iokit|s16.1|=com.apple.kpi.libkern|s16.1|=com.apple.kpi.mach|s16.1|=com.apple.kpi"
      ".private|s16.1|}^8f^9f^:t^;t^<ibe|^=l0|^>l0|^?i12f7|^@i8e00|^Ai12f7|^J[i8|i7|i6|i5|i3|i26|ibd|]^B[MIOHIDPowe"
      "rSourceController|IOService|1|MIOHIDPowerSourceClient|OSObject|0|MIOHIDPowerSource|AppleCallbackPowerSourceP"
      "rovider|1|MIOHIDTranslationServiceClient|OSObject|0|MIOHIDTranslationEventReq|OSObject|0|MIOHIDTranslationSe"
      "rvice|IOService|0|MIOHIDTranslationEvent|OSObject|0|]^Ci1|" },
    { "com.apple.driver.IOImageLoader", 96, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.IOImageLoader|^FsKEXT|^3s1.0.0|^Gs1.0|^Ds/System/Library/Extensio"
      "ns/IOImageLoader.kext|^Es/System/Library/Extensions/IOImageLoader.kext/Contents/MacOS/IOImageLoader|^4dl9Atl"
      "MkROumPDMIvqcXTuA==|^5dl9AtlMkROumPDMIvqcXTuA==|^Hdzfdmx+LRkzz0NV09hL8fpkOLL7xaiV42pGYYRSmKpWM=|^6sPrimary|^"
      "7t^I{=com.apple.driver.corecapture|s1.0.0|=com.apple.kec.corecrypto|s1.0|=com.apple.kpi.bsd|s13.0.0|=com.app"
      "le.kpi.iokit|s13.0.0|=com.apple.kpi.libkern|s13.0.0|=com.apple.kpi.mach|s13.0.0|=com.apple.kpi.private|s14.0"
      ".0|=com.apple.kpi.unsupported|s13.0.0|}^8f^9f^:t^;t^<i60|^=l0|^>l0|^?i25a1|^@i11d2c|^Ai25a1|^J[i9|i8|i7|i6|i"
      "5|i3|ia|i54|]^B[MIOImageLoaderRequest|IOService|0|MIOImageLoaderImageDictionary|OSDictionary|0|MIOImageLoade"
      "rDatastore|IOService|0|MIOImageLoaderHashstore|IOImageLoaderDatastore|0|MIOImageDescriptor|OSObject|0|MIOIma"
      "geLoaderUserClient|IOUserClient|0|MIOImageLoader|IOService|0|]^Ci2|" },
    { "com.apple.iokit.IOKitRegistryCompatibility", 78, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOKitRegistryCompatibility|^FsKEXT|^3s1|^Ds/System/Library/Extensi"
      "ons/IOKitRegistryCompatibility.kext|^Es/System/Library/Extensions/IOKitRegistryCompatibility.kext/Contents/M"
      "acOS/IOKitRegistryCompatibility|^4dDdGXTPcEMzGOxhF0eQbuwQ==|^5dDdGXTPcEMzGOxhF0eQbuwQ==|^Hdohr/d7WEX1rg8lDej"
      "shYME4xfNUtvvIFEunnqX4b0Lo=|^6sPrimary|^7t^I{=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|}^8f^9f^:"
      "t^;t^<i4e|^=l0|^>l0|^?i6a9|^@i8e8|^Ai6a9|^J[i6|i5|]^B[MIOKitRegistryCompatibility|IOService|1|]^Ci0|" },
    { "com.apple.iokit.IOMobileGraphicsFamily-DCP", 128, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOMobileGraphicsFamily-DCP|^FsKEXT|^3s343.0.0|^Gs1.0|^Ds/System/Li"
      "brary/Extensions/IOMobileGraphicsFamily-DCP.kext|^Es/System/Library/Extensions/IOMobileGraphicsFamily-DCP.ke"
      "xt/Contents/MacOS/IOMobileGraphicsFamily-DCP|^4dXxKG3sVjPLyBzbWtfsrDzA==|^5dXxKG3sVjPLyBzbWtfsrDzA==|^HdsH/P"
      "QlfDjU9O5rBfqLoJCojzBMXqCKMNs8FMwP3PJKE=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.app"
      "le.driver.AppleDCP|s1.0|=com.apple.driver.AppleM2ScalerCSCDriver|s1.0.0|=com.apple.driver.AppleMobileFileInt"
      "egrity|s1.0.1|=com.apple.driver.IOSlaveProcessor|s1.0.0|=com.apple.driver.RTBuddy|s1.0.0|=com.apple.iokit.IO"
      "AVFamily|s1.0.0|=com.apple.iokit.IOMobileGraphicsFamily|s1.0.0|=com.apple.iokit.IOSurface|s52.7.0|=com.apple"
      ".kpi.bsd|s8.4.1|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kp"
      "i.private|s10.0.0d3|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i80|^=l0|^>l0|^?i7a48|^@i24684|^Ai7a48|^J"
      "[i9|i8|i7|i6|i5|i3|i24|i7d|i23|i30|i28|i14|i7c|i7f|i1c|]^B[MIOMobileFramebufferAP|IOMobileFramebufferService"
      "|1|MAppleDCPLinkService|IOService|1|MDCPLink|OSObject|2|MDCPPowerManager|OSObject|2|]^Ci1|" },
    { "com.apple.iokit.IOMobileGraphicsFamily", 125, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOMobileGraphicsFamily|^FsKEXT|^3s343.0.0|^Gs1.0|^Ds/System/Librar"
      "y/Extensions/IOMobileGraphicsFamily.kext|^Es/System/Library/Extensions/IOMobileGraphicsFamily.kext/Contents/"
      "MacOS/IOMobileGraphicsFamily|^4dFRAaHbEIPAedtJh23pT8Lw==|^5dFRAaHbEIPAedtJh23pT8Lw==|^HdzwqpO8Oq3QRUyozOZSeB"
      "qXBs7PeK5Z0wcLNDUHUZAoU=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleM"
      "2ScalerCSCDriver|s1.0.0|=com.apple.driver.AppleMobileFileIntegrity|s1.0.1|=com.apple.iokit.IOAVFamily|s1.0.0"
      "|=com.apple.iokit.IOSurface|s52.7.0|=com.apple.kpi.bsd|s8.4.1|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libke"
      "rn|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s10.0.0d3|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t"
      "^;t^<i7d|^=l0|^>l0|^?i974c|^@i21ff4|^Ai974c|^J[i9|i8|i7|i6|i5|i3|i24|i23|i14|i7c|i1c|]^B[MIOAVHandlerInterna"
      "lDisplay|IOAVHandler|0|MIOMFBEvtMonTrampoline|OSObject|0|MIOMobileFramebufferUserClient|IOUserClient|4|MIOMo"
      "bileFramebuffer|IOService|1|MIOMobileFramebufferService|IOMobileFramebuffer|1|MIOMFBSwapIORequest|OSObject|0"
      "|MIOAVHandler|OSObject|0|MInterruptEventSourceBridge|OSObject|e|MTimerEventSourceBridge|OSObject|0|MAppleARM"
      "ParamFIFO|IOService|0|MUPAsynchronousScheduler|OSObject|e|MIOMobileFramebufferLegacy|IOMobileFramebufferServ"
      "ice|0|]^Ci2|" },
    { "com.apple.iokit.IONVMeFamily", 158, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IONVMeFamily|^FsKEXT|^3s2.1.0|^Gs1.2.0|^Ds/System/Library/Extensio"
      "ns/IONVMeFamily.kext|^Es/System/Library/Extensions/IONVMeFamily.kext/Contents/MacOS/IONVMeFamily|^4dgn9dV5QX"
      "MLCICifgJl1YXQ==|^5dgn9dV5QXMLCICifgJl1YXQ==|^HdTTGQUW+/3iyMBqMqCsURA+WyNN1s+iMfsT+4nPI6huQ=|^6sPrimary|^7t^"
      "I{=com.apple.driver.AppleA7IOP|s1.0.0|=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleEmbed"
      "dedPCIE|s1.0.0|=com.apple.driver.AppleMobileFileIntegrity|s1.0.1|=com.apple.driver.AppleNANDConfigAccess|s1."
      "0.0|=com.apple.driver.AppleSMC|s1.0.0|=com.apple.driver.IOSlaveProcessor|s1.0|=com.apple.driver.RTBuddy|s1.0"
      ".0|=com.apple.iokit.IOHIDFamily|s1.0|=com.apple.iokit.IOPCIFamily|s1.0.0|=com.apple.iokit.IOStorageFamily|s1"
      ".7.0|=com.apple.kec.corecrypto|s1.0|=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.lib"
      "kern|s9.0.0|=com.apple.kpi.mach|s9.0.0|=com.apple.kpi.private|s9.0.0|=com.apple.kpi.unsupported|s9.0.0|}^8f^"
      "9f^:t^;t^<i9e|^=l0|^>l0|^?iffa3|^@i5813c|^Aiffa3|^J[i9|i8|i7|i6|i5|i3|ia|i16|i45|i26|i30|i28|i40|i9d|i14|i53"
      "|i1c|i29|]^B[MAppleNVMeRequestPoolTagReserve|AppleNVMeRequestPool|1|MAppleEmbeddedNVMeController|AppleNVMeCo"
      "ntroller|1|MAppleANS3CGv2Controller|AppleANS2CGv2Controller|1|MAppleNVMeFWNamespaceUC|IOUserClient|0|MAppleE"
      "mbeddedNVMeTemperatureSensor|AppleEmbeddedHIDEventService|1|MAppleANS3NVMeController|AppleANS2CGNVMeControll"
      "er|0|MAppleANS2NVMeController|AppleEmbeddedNVMeController|1|MAppleANS2CGNVMeController|AppleANS2NVMeControll"
      "er|0|MIOEmbeddedNVMeBlockDevice|IONVMeBlockStorageDevice|1|MIONVMeEffaceableDevice|IOEmbeddedNVMeBlockDevice"
      "|0|MNVMeSEPNotifier|IOService|1|MAppleEmbeddedNVMeDiagnostics|AppleNANDConfigAccess|0|MAppleNVMeUpdateUC|IOU"
      "serClient|0|MAppleEmbeddedNVMeNVRAM|IONVRAMController|0|MIONVMeLifeboatBlockDevice|IOService|0|MAppleNVMeFWN"
      "amespaceDevice|AppleNVMeNamespaceDevice|0|MAppleNVMeEAN|AppleNVMeNamespaceDevice|1|MAppleNVMeEANUC|IOUserCli"
      "ent|1|MAppleNVMeSMARTUserClient|IOUserClient|0|MAppleNVMeNamespaceDevice|IOService|2|MAppleNVMeRequestPool|I"
      "OCommandPool|1|MAppleNVMeNamespaceUC|IOUserClient|0|MAppleNVMeWorkLoop|IOWorkLoop|2|MIONVMeController|IOServ"
      "ice|1|MAppleANS2CGv2Controller|AppleANS2NVMeController|1|MAppleNVMeBuffer|OSObject|5|MIONVMeControllerPolled"
      "Adapter|IOPolledInterface|1|MAppleNVMeController|IONVMeController|1|MAppleNVMeRequestTimer|IOTimerEventSourc"
      "e|1|MAppleNVMeRequest|IODMACommand|40|MIONVMeBlockStorageDevice|IOBlockStorageDevice|1|]^Ci0|" },
    { "com.apple.iokit.IONetworkingFamily", 50, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IONetworkingFamily|^FsKEXT|^3s3.4|^Gs1.0.0b1|^Ds/System/Library/Ex"
      "tensions/IONetworkingFamily.kext|^Es/System/Library/Extensions/IONetworkingFamily.kext/Contents/MacOS/IONetw"
      "orkingFamily|^4d02tkr+TSOOSlJ8OHZU8ONw==|^5d02tkr+TSOOSlJ8OHZU8ONw==|^HdOL2H4Tri7uIE7GkO6789o4qS3ngFII8WfUka"
      "cNSrnEo=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s10.0.0d1|=com.apple.kpi.iokit|s10.0.0d1|=com.apple.kpi.libkern"
      "|s10.0.0d1|=com.apple.kpi.mach|s10.0.0d1|=com.apple.kpi.private|s10.0.0d1|=com.apple.kpi.unsupported|s10.0.0"
      "d1|}^8f^9f^:t^;t^<i32|^=l0|^>l0|^?i1914|^@i1cb74|^Ai1914|^J[i9|i8|i7|i6|i5|i3|]^B[MIOEthernetController|IONe"
      "tworkController|4|MIOECStateNotifier|OSObject|0|MIOECTimeSyncHandler|OSObject|0|MIOEthernetInterface|IONetwo"
      "rkInterface|7|MIOKDP|IOService|0|MIOKernelDebugger|IOService|0|MIOMbufMemoryCursor|IOMemoryCursor|0|MIOMbufN"
      "aturalMemoryCursor|IOMbufMemoryCursor|0|MIOMbufBigMemoryCursor|IOMbufMemoryCursor|0|MIOMbufLittleMemoryCurso"
      "r|IOMbufMemoryCursor|0|MIONetworkController|IOService|1|MIONetworkData|OSObject|10|MIONetworkInterface|IOSer"
      "vice|1|MIONetworkMedium|OSObject|20|MIONetworkStack|IOService|1|MIONetworkStackUserClient|IOUserClient|1|MIO"
      "NetworkUserClient|IOUserClient|0|MIOOutputQueue|OSObject|0|MIOBasicOutputQueue|IOOutputQueue|0|MIOGatedOutpu"
      "tQueue|IOBasicOutputQueue|0|MIOPacketQueue|OSObject|0|]^Ci10|" },
    { "com.apple.iokit.AppleBCM5701Ethernet", 217, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.AppleBCM5701Ethernet|^FsKEXT|^3s11.0.0|^Ds/System/Library/Extensio"
      "ns/IONetworkingFamily.kext/Contents/PlugIns/AppleBCM5701Ethernet.kext|^Es/System/Library/Extensions/IONetwor"
      "kingFamily.kext/Contents/PlugIns/AppleBCM5701Ethernet.kext/Contents/MacOS/AppleBCM5701Ethernet|^4dUZqiOsCEOi"
      "CddUSyhZGopA==|^5dUZqiOsCEOiCddUSyhZGopA==|^HdEmLko83wyTwEmojLh63tilLvYUxgeLBdeyL4tczvKw8=|^6sPrimary|^7t^I{"
      "=com.apple.driver.mDNSOffloadUserClient|s1.0.0d6|=com.apple.iokit.IONetworkingFamily|s1.5.0|=com.apple.iokit"
      ".IOPCIFamily|s1.6|=com.apple.iokit.IOTimeSyncFamily|s500.10|=com.apple.kpi.bsd|s8.0.0b2|=com.apple.kpi.iokit"
      "|s8.0.0b2|=com.apple.kpi.libkern|s8.0.0b2|=com.apple.kpi.mach|s8.0.0b2|=com.apple.kpi.private|s13.0.0|}^8f^9"
      "f^:t^;t^<id9|^=l0|^>l0|^?i472e|^@i1b7b4|^Ai472e|^J[i8|i7|i6|i5|i3|i4f|i45|i32|i33|]^B[MBCM5701Enet|IOEtherne"
      "tController|1|MBCM5701UserClient|IOUserClient|0|MBCM5701EnetClock|IOTimeSyncNanosecondSnapshotService|1|MApp"
      "leBCM5701Placeholder|IOEthernetController|0|]^Ci0|" },
    { "com.apple.driver.AppleEthernetAquantiaAqtion", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleEthernetAquantiaAqtion|^FsKEXT|^3s1.0.64|^Gs1.0.33|^Ds/Syste"
      "m/Library/Extensions/IONetworkingFamily.kext/Contents/PlugIns/AppleEthernetAquantiaAqtion.kext|^Es/System/Li"
      "brary/Extensions/IONetworkingFamily.kext/Contents/PlugIns/AppleEthernetAquantiaAqtion.kext/Contents/MacOS/Ap"
      "pleEthernetAquantiaAqtion|^4dJ3T0z0wrPbWHWshGKBWCog==|^5dJ3T0z0wrPbWHWshGKBWCog==|^HdQcvqaBgP6MSUbdPof5N++mm"
      "qdKihXeZhR2+dSnTEhrA=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleEmbe"
      "ddedPCIE|s1.0.0|=com.apple.driver.mDNSOffloadUserClient|s1.0.0d6|=com.apple.iokit.IONetworkingFamily|s1.4.3|"
      "=com.apple.iokit.IOPCIFamily|s1.6|=com.apple.iokit.IOTimeSyncFamily|s500.10|=com.apple.kpi.bsd|s8.0.0b2|=com"
      ".apple.kpi.iokit|s8.0.0b2|=com.apple.kpi.libkern|s8.0.0b2|=com.apple.kpi.mach|s8.0.0b2|=com.apple.kpi.privat"
      "e|s8.0.0b2|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i7720|^@i27e28|^Ai7720|^Ci0|" },
    { "com.apple.AppleEthernetAquantiaAqtionFirmware", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.AppleEthernetAquantiaAqtionFirmware|^FsKEXT|^3s1.0.36|^Ds/System/Library"
      "/Extensions/IONetworkingFamily.kext/Contents/PlugIns/AppleEthernetAquantiaAqtionFirmware.kext|^Es/System/Lib"
      "rary/Extensions/IONetworkingFamily.kext/Contents/PlugIns/AppleEthernetAquantiaAqtionFirmware.kext/Contents/M"
      "acOS/AppleEthernetAquantiaAqtionFirmware|^4d11MC8PzfNaSCysNGkR5rkA==|^5d11MC8PzfNaSCysNGkR5rkA==|^HdWBgucO3x"
      "ug3YPJ65+geKpTH8BYFfQ5OZ3TLDkz9TrwM=|^6sPrimary|^7t^I{=com.apple.driver.AppleEthernetAquantiaAqtion|s1.0.33|"
      "=com.apple.iokit.IONetworkingFamily|s1.4.3|=com.apple.iokit.IOPCIFamily|s1.6|=com.apple.kpi.bsd|s8.0.0b2|=co"
      "m.apple.kpi.iokit|s8.0.0b2|=com.apple.kpi.libkern|s8.0.0b2|=com.apple.kpi.mach|s8.0.0b2|=com.apple.kpi.priva"
      "te|s8.0.0b2|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?ia54|^@idb8|^Aia54|^Ci0|" },
    { "com.apple.driver.AppleEthernetAquantiaAqtionPortMonitor", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleEthernetAquantiaAqtionPortMonitor|^FsKEXT|^3s1.0.0|^Gs1.0.0|"
      "^Ds/System/Library/Extensions/IONetworkingFamily.kext/Contents/PlugIns/AppleEthernetAquantiaAqtionPortMonito"
      "r.kext|^Es/System/Library/Extensions/IONetworkingFamily.kext/Contents/PlugIns/AppleEthernetAquantiaAqtionPor"
      "tMonitor.kext/Contents/MacOS/AppleEthernetAquantiaAqtionPortMonitor|^4dWb6rFTb0OWGtVLO71R9wBw==|^5dWb6rFTb0O"
      "WGtVLO71R9wBw==|^HdrSlPCzNEN/6H1E2djySx0/JZkllDPA3ubt1KsYj1Gak=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMP"
      "latform|s1.0.0|=com.apple.driver.AppleEmbeddedPCIE|s1.0.0|=com.apple.kpi.bsd|s8.0.0b2|=com.apple.kpi.iokit|s"
      "8.0.0b2|=com.apple.kpi.libkern|s8.0.0b2|=com.apple.kpi.mach|s8.0.0b2|=com.apple.kpi.private|s8.0.0b2|}^8f^9f"
      "^:t^;f^<i0|^=l0|^>l0|^?i9d5|^@idf0|^Ai9d5|^Ci0|" },
    { "com.apple.driver.AppleEthernetRL", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleEthernetRL|^FsKEXT|^3s1.0.0d1|^Ds/System/Library/Extensions/"
      "IONetworkingFamily.kext/Contents/PlugIns/AppleEthernetRL.kext|^Es/System/Library/Extensions/IONetworkingFami"
      "ly.kext/Contents/PlugIns/AppleEthernetRL.kext/Contents/MacOS/AppleEthernetRL|^4drg6XAT0qMfCkXo6qoGbgkQ==|^5d"
      "rg6XAT0qMfCkXo6qoGbgkQ==|^Hdw19Nw7mO/JbrK7g7GsNUPN9gFEh8p9uEkaFxhvywLFU=|^6sPrimary|^7t^I{=com.apple.driver."
      "AppleARMPlatform|s1.0|=com.apple.driver.AppleSkywalkAVB|s1.0|=com.apple.iokit.IONetworkingFamily|s1.5|=com.a"
      "pple.iokit.IOPCIFamily|s1.7|=com.apple.iokit.IOSkywalkFamily|s1.0|=com.apple.iokit.IOTimeSyncFamily|s500.10|"
      "=com.apple.kpi.bsd|s13.0.0|=com.apple.kpi.iokit|s13.0.0|=com.apple.kpi.libkern|s13.0.0|=com.apple.kpi.mach|s"
      "13.0.0|=com.apple.kpi.private|s22.0|=com.apple.kpi.unsupported|s13.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i25921|"
      "^@i2600c|^Ai25921|^Ci0|" },
    { "com.apple.driver.AppleI2CEthernetAquantia", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleI2CEthernetAquantia|^FsKEXT|^3s1.0.0|^Gs1.0.0|^Ds/System/Lib"
      "rary/Extensions/IONetworkingFamily.kext/Contents/PlugIns/AppleI2CEthernetAquantia.kext|^Es/System/Library/Ex"
      "tensions/IONetworkingFamily.kext/Contents/PlugIns/AppleI2CEthernetAquantia.kext/Contents/MacOS/AppleI2CEther"
      "netAquantia|^4dAxXLHAWwO6ugCPppvV/Tpw==|^5dAxXLHAWwO6ugCPppvV/Tpw==|^HdV+G5yRmZXZvutDXjo7dXL+hY5hsnVw+JwaJA4"
      "qybClg=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.iokit.IONetworkingFamily|s3.3|"
      "=com.apple.iokit.IOSkywalkFamily|s1.0|=com.apple.kpi.bsd|s14.0.0|=com.apple.kpi.iokit|s14.0.0|=com.apple.kpi"
      ".libkern|s14.0.0|=com.apple.kpi.mach|s14.0.0|=com.apple.kpi.private|s14.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i1"
      "aba|^@i831c|^Ai1aba|^Ci0|" },
    { "com.apple.driver.AppleSkywalkAVB", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleSkywalkAVB|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library/Extensions"
      "/IONetworkingFamily.kext/Contents/PlugIns/AppleSkywalkAVB.kext|^Es/System/Library/Extensions/IONetworkingFam"
      "ily.kext/Contents/PlugIns/AppleSkywalkAVB.kext/Contents/MacOS/AppleSkywalkAVB|^4dC5Sq0SB8NVS9RfQcA5KiGg==|^5"
      "dC5Sq0SB8NVS9RfQcA5KiGg==|^Hd3ad/F/i7a0TOblPPaf9eS4t8QNv8dxpcFSlD9w/aHIY=|^6sPrimary|^7t^I{=com.apple.iokit."
      "IONetworkingFamily|s1.5|=com.apple.iokit.IOSkywalkFamily|s1.0|=com.apple.iokit.IOTimeSyncFamily|s500.10|=com"
      ".apple.kpi.bsd|s13.0.0|=com.apple.kpi.iokit|s13.0.0|=com.apple.kpi.libkern|s13.0.0|=com.apple.kpi.mach|s13.0"
      ".0|=com.apple.kpi.private|s22.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i6c5|^@i1070|^Ai6c5|^Ci0|" },
    { "com.apple.driver.mDNSOffloadUserClient", 51, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.mDNSOffloadUserClient|^FsKEXT|^3s1.0.1b8|^Gs1.0.0d6|^Ds/System/Li"
      "brary/Extensions/IONetworkingFamily.kext/Contents/PlugIns/mDNSOffloadUserClient.kext|^Es/System/Library/Exte"
      "nsions/IONetworkingFamily.kext/Contents/PlugIns/mDNSOffloadUserClient.kext/Contents/MacOS/mDNSOffloadUserCli"
      "ent|^4d5KspwnumNKC4ZfluwJ1FYg==|^5d5KspwnumNKC4ZfluwJ1FYg==|^HdHMGVCSqnofWwTZPQ+EnLJ+hCNfQrnvIb//mUEWGsRY4=|"
      "^6sPrimary|^7t^I{=com.apple.iokit.IONetworkingFamily|s3.1|=com.apple.kpi.bsd|s13.0|=com.apple.kpi.iokit|s13."
      "0|=com.apple.kpi.libkern|s13.0|=com.apple.kpi.private|s13.0|}^8f^9f^:t^;t^<i33|^=l0|^>l0|^?i191a|^@i37d0|^Ai"
      "191a|^J[i8|i6|i5|i3|i32|]^B[MmDNSOffloadUserClient|IOUserClient|0|MmDNSHandoff|OSObject|0|]^Ci3|" },
    { "com.apple.iokit.IOPCIFamily", 69, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOPCIFamily|^FsKEXT|^3s2.9|^Gs1.0.0b1|^Ds/System/Library/Extension"
      "s/IOPCIFamily.kext|^Es/System/Library/Extensions/IOPCIFamily.kext/Contents/MacOS/IOPCIFamily|^4d41QARCOgO3eW"
      "8hhEt/Rd1w==|^5d41QARCOgO3eW8hhEt/Rd1w==|^Hdeg8/EwOesgf72CVwOfT/rZCB1z9QI9qM952k5lTOWEk=|^6sPrimary|^7t^I{=c"
      "om.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=co"
      "m.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i45|^=l0|^>l0|^?id950|^@i4163c|^Aid950|^J[i9|i8|i7|i6|i5|]^B[MIO"
      "PCIHostBridgeData|IOService|3|MIOPCIHostBridge|IOPCIBridge|2|MIOPCIBridge|IOService|2|MIOPCI2PCIBridge|IOPCI"
      "Bridge|2|MIOPCIEventSource|IOEventSource|8|MIOPCIDevice|IOService|9|MIOAGPDevice|IOPCIDevice|0|MIOPCIConfigu"
      "rator|IOService|3|MIOPCIMessagedInterruptController|IOInterruptController|2|]^Ci16|" },
    { "com.apple.iokit.IOPortFamily", 67, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOPortFamily|^FsKEXT|^3s1.0|^Gs1.0|^Ds/System/Library/Extensions/I"
      "OPortFamily.kext|^Es/System/Library/Extensions/IOPortFamily.kext/Contents/MacOS/IOPortFamily|^4dqbjLMphYONGo"
      "4U9cmgI9Wg==|^5dqbjLMphYONGo4U9cmgI9Wg==|^Hdy3PMudFmHzak1eZJECAo6WS5dA1IIiWhgSTyFW1yml8=|^6sPrimary|^7t^I{=c"
      "om.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.ap"
      "ple.kpi.private|s8.0.0b1|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i43|^=l0|^>l0|^?i4000|^@i84|^Ai4000|"
      "^J[i9|i8|i7|i6|i5|i3|]^Ci11|" },
    { "com.apple.iokit.IORSMFamily", 55, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IORSMFamily|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Extensions/IO"
      "RSMFamily.kext|^Es/System/Library/Extensions/IORSMFamily.kext/Contents/MacOS/IORSMFamily|^4dd37osiEKNOa9SiXp"
      "uNU1Ng==|^5dd37osiEKNOa9SiXpuNU1Ng==|^HdkridGsN2Zv85wQbcIUdBKTC4Lj7UI7FJITo0lGot848=|^6sPrimary|^7t^I{=com.a"
      "pple.kpi.bsd|s19.0.0|=com.apple.kpi.iokit|s19.0.0|=com.apple.kpi.libkern|s19.0.0|=com.apple.kpi.mach|s19.0.0"
      "|}^8f^9f^:t^;t^<i37|^=l0|^>l0|^?i854|^@i8eb0|^Ai854|^J[i7|i6|i5|i3|]^B[MIORSMMemoryDescriptorArray|OSArray|0"
      "|MIORSMReceiveQueueEntry|IOCommand|0|MIORSMCommand|IOCommand|0|MIORSMCommandQueue|OSObject|0|MIORSMReceiveQu"
      "eue|OSObject|0|MIORSMChannel|IOService|0|]^Ci1|" },
    { "com.apple.iokit.IOReportFamily", 26, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOReportFamily|^FsKEXT|^3s47|^Gs1.0|^Ds/System/Library/Extensions/"
      "IOReportFamily.kext|^Es/System/Library/Extensions/IOReportFamily.kext/Contents/MacOS/IOReportFamily|^4dtTviP"
      "zTtNbOebBK3vswiZw==|^5dtTviPzTtNbOebBK3vswiZw==|^HddCzHdPgODzlBIA8T7tVGj53+O1pX9HvOokdiHKeHGwk=|^6sPrimary|^"
      "7t^I{=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s"
      "8.0|}^8f^9f^:t^;t^<i1a|^=l0|^>l0|^?ib66|^@i2b4c|^Aib66|^J[i8|i7|i6|i5|]^B[MIOReportHub|IOService|1|MIOReport"
      "UserClient|IOUserClient|a|]^Ci18|" },
    { "com.apple.iokit.IOSCSIArchitectureModelFamily", 57, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOSCSIArchitectureModelFamily|^FsKEXT|^3s545.100.10|^Gs1.0.0|^Ds/S"
      "ystem/Library/Extensions/IOSCSIArchitectureModelFamily.kext|^Es/System/Library/Extensions/IOSCSIArchitecture"
      "ModelFamily.kext/Contents/MacOS/IOSCSIArchitectureModelFamily|^4dWMp2o79PNGCgQujfwTNouA==|^5dWMp2o79PNGCgQuj"
      "fwTNouA==|^HduUwPZ1u9NOVnFB0HPc1vjbdzhrUVqsc8434cfHh6DfY=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s8.9.9|=com.ap"
      "ple.kpi.iokit|s8.9.9|=com.apple.kpi.libkern|s8.9.9|=com.apple.kpi.mach|s8.9.9|=com.apple.kpi.private|s8.9.9|"
      "}^8f^9f^:t^;t^<i39|^=l0|^>l0|^?i25f8|^@i1d930|^Ai25f8|^J[i8|i7|i6|i5|i3|]^B[MIOSCSIPeripheralDeviceNub|IOSCS"
      "IProtocolServices|1|MIOSCSICommandGate|IOCommandGate|3|MIOSCSIPrimaryCommandsDevice|IOSCSIProtocolInterface|"
      "1|MIOSCSIProtocolServices|IOSCSIProtocolInterface|2|MSCSITask|IOCommand|0|MIOSCSIProtocolInterface|IOService"
      "|2|MIOSCSITargetDevice|IOSCSIPrimaryCommandsDevice|0|MAppleSCSISubsystemGlobals|IOService|1|MIOSCSIMultipath"
      "edLogicalUnit|IOSCSIPeripheralDeviceNub|0|MIOSCSIHierarchicalLogicalUnit|IOSCSIPeripheralDeviceNub|0|MSCSISu"
      "bsystemGlobalsUserClient|IOUserClient|0|MIOSCSILogicalUnitNub|IOSCSIPeripheralDeviceNub|1|]^Ci5|" },
    { "com.apple.iokit.IOSCSIBlockCommandsDevice", 58, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOSCSIBlockCommandsDevice|^FsKEXT|^3s545.100.10|^Gs1.0.0|^Ds/Syste"
      "m/Library/Extensions/IOSCSIArchitectureModelFamily.kext/Contents/PlugIns/IOSCSIBlockCommandsDevice.kext|^Es/"
      "System/Library/Extensions/IOSCSIArchitectureModelFamily.kext/Contents/PlugIns/IOSCSIBlockCommandsDevice.kext"
      "/Contents/MacOS/IOSCSIBlockCommandsDevice|^4dttY5xhnWOe2fUn3qSox4GQ==|^5dttY5xhnWOe2fUn3qSox4GQ==|^HdolV0EWm"
      "zpny7hexQjvod0l+rUsOPm7ltvx1JVvBYAEU=|^6sPrimary|^7t^I{=com.apple.iokit.IOSCSIArchitectureModelFamily|s1.0.0"
      "|=com.apple.iokit.IOStorageFamily|s1.0.0|=com.apple.kpi.bsd|s8.9.9|=com.apple.kpi.iokit|s8.9.9|=com.apple.kp"
      "i.libkern|s8.9.9|=com.apple.kpi.mach|s8.9.9|=com.apple.kpi.private|s8.9.9|}^8f^9f^:t^;t^<i3a|^=l0|^>l0|^?i20"
      "dd|^@i177c8|^Ai20dd|^J[i8|i7|i6|i5|i3|i16|i39|]^B[MIOUserSCSIPeripheralDeviceType07|IOSCSIPeripheralDeviceTy"
      "pe07|0|MIOUserSCSIPeripheralDeviceType00|IOSCSIPeripheralDeviceType00|0|MIOBlockStorageServices|IOBlockStora"
      "geDevice|1|MIOSCSIBlockCommandsDevice|IOSCSIPrimaryCommandsDevice|1|MAppleNVMeTranslationSMARTUserClient|IOU"
      "serClient|0|MIOSCSIPeripheralDeviceType00|IOSCSIBlockCommandsDevice|1|MIOSCSIPeripheralDeviceType07|IOSCSIBl"
      "ockCommandsDevice|0|MAppleSATLSMARTUserClient|IOUserClient|0|]^Ci2|" },
    { "com.apple.iokit.IOSCSIMultimediaCommandsDevice", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOSCSIMultimediaCommandsDevice|^FsKEXT|^3s545.100.10|^Gs1.0.0|^Ds/"
      "System/Library/Extensions/IOSCSIArchitectureModelFamily.kext/Contents/PlugIns/IOSCSIMultimediaCommandsDevice"
      ".kext|^Es/System/Library/Extensions/IOSCSIArchitectureModelFamily.kext/Contents/PlugIns/IOSCSIMultimediaComm"
      "andsDevice.kext/Contents/MacOS/IOSCSIMultimediaCommandsDevice|^4dTWvmpnP5PumO4upqDonTJw==|^5dTWvmpnP5PumO4up"
      "qDonTJw==|^HdzstKnsXdbY2fO4g2MBzy7+laEVLmQpCUGF4tZj1ZSwM=|^6sPrimary|^7t^I{=com.apple.iokit.IOBDStorageFamil"
      "y|s1.5.0|=com.apple.iokit.IOCDStorageFamily|s1.0.0|=com.apple.iokit.IODVDStorageFamily|s1.0.0|=com.apple.iok"
      "it.IOSCSIArchitectureModelFamily|s1.0.0|=com.apple.iokit.IOStorageFamily|s1.0.0|=com.apple.kpi.bsd|s8.9.9|=c"
      "om.apple.kpi.iokit|s8.9.9|=com.apple.kpi.libkern|s8.9.9|=com.apple.kpi.mach|s8.9.9|=com.apple.kpi.private|s8"
      ".9.9|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i172c|^@i14a78|^Ai172c|^Ci0|" },
    { "com.apple.iokit.IOSCSIReducedBlockCommandsDevice", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOSCSIReducedBlockCommandsDevice|^FsKEXT|^3s545.100.10|^Gs1.0.0|^D"
      "s/System/Library/Extensions/IOSCSIArchitectureModelFamily.kext/Contents/PlugIns/IOSCSIReducedBlockCommandsDe"
      "vice.kext|^Es/System/Library/Extensions/IOSCSIArchitectureModelFamily.kext/Contents/PlugIns/IOSCSIReducedBlo"
      "ckCommandsDevice.kext/Contents/MacOS/IOSCSIReducedBlockCommandsDevice|^4dJBcjrgDoOeeQK1UoMZ7mrg==|^5dJBcjrgD"
      "oOeeQK1UoMZ7mrg==|^HdoVd4//nJBWmXCjs4p1phuQgv09YfX+d8UM1kvQ4Anc4=|^6sPrimary|^7t^I{=com.apple.iokit.IOSCSIAr"
      "chitectureModelFamily|s1.0.0|=com.apple.iokit.IOStorageFamily|s1.0.0|=com.apple.kpi.bsd|s8.9.9|=com.apple.kp"
      "i.iokit|s8.9.9|=com.apple.kpi.libkern|s8.9.9|=com.apple.kpi.mach|s8.9.9|=com.apple.kpi.private|s8.9.9|}^8f^9"
      "f^:t^;f^<i0|^=l0|^>l0|^?ib02|^@i5a30|^Aib02|^Ci0|" },
    { "com.apple.iokit.SCSITaskUserClient", 249, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.SCSITaskUserClient|^FsKEXT|^3s545.100.10|^Ds/System/Library/Extens"
      "ions/IOSCSIArchitectureModelFamily.kext/Contents/PlugIns/SCSITaskUserClient.kext|^Es/System/Library/Extensio"
      "ns/IOSCSIArchitectureModelFamily.kext/Contents/PlugIns/SCSITaskUserClient.kext/Contents/MacOS/SCSITaskUserCl"
      "ient|^4d+aV1SlpANiaCtg9DWxna8w==|^5d+aV1SlpANiaCtg9DWxna8w==|^HdEr1Rahdkzyj6vQpedQvMZW4pkX/rgmh1eNLnFFZitDc="
      "|^6sPrimary|^7t^I{=com.apple.iokit.IOSCSIArchitectureModelFamily|s1.0.0|=com.apple.iokit.IOStorageFamily|s1."
      "0.0|=com.apple.kpi.bsd|s8.9.9|=com.apple.kpi.iokit|s8.9.9|=com.apple.kpi.libkern|s8.9.9|=com.apple.kpi.mach|"
      "s8.9.9|}^8f^9f^:t^;t^<if9|^=l0|^>l0|^?i89e|^@i50a8|^Ai89e|^J[i7|i6|i5|i3|i16|i39|]^B[MSCSITaskUserClientInit"
      "er|IOService|0|MSCSITaskUserClient|IOUserClient|0|MSTUCWorkLoopLock|IOEventSource|0|]^Ci0|" },
    { "com.apple.iokit.IOSCSIParallelFamily", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOSCSIParallelFamily|^FsKEXT|^3s3.0.0|^Gs1.2.0|^Ds/System/Library/"
      "Extensions/IOSCSIParallelFamily.kext|^Es/System/Library/Extensions/IOSCSIParallelFamily.kext/Contents/MacOS/"
      "IOSCSIParallelFamily|^4dQgKwSmsgNc+VzZ9y6FBUUw==|^5dQgKwSmsgNc+VzZ9y6FBUUw==|^HdGzaILm1G0kGoLYMNqSoEFYiBWiOA"
      "ZMONuyAHxytGv58=|^6sPrimary|^7t^I{=com.apple.iokit.IOPCIFamily|s2.7|=com.apple.iokit.IOSCSIArchitectureModel"
      "Family|s1.0.0|=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple"
      ".kpi.mach|s9.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i15a0|^@ie984|^Ai15a0|^Ci0|" },
    { "com.apple.iokit.IOSerialFamily", 59, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOSerialFamily|^FsKEXT|^3s11|^Gs1.0.4|^Ds/System/Library/Extension"
      "s/IOSerialFamily.kext|^Es/System/Library/Extensions/IOSerialFamily.kext/Contents/MacOS/IOSerialFamily|^4disc"
      "Jk+oFN/yTKvCf963t8A==|^5discJk+oFN/yTKvCf963t8A==|^HduJHEINIxHti7WZaHkscoKpoHkCFUFTf4JoR9QlAxKg4=|^6sPrimary"
      "|^7t^I{=com.apple.kpi.bsd|s10.0.0d2|=com.apple.kpi.iokit|s10.0.0d2|=com.apple.kpi.libkern|s10.0.0d2|=com.app"
      "le.kpi.mach|s10.0.0d2|=com.apple.kpi.private|s10.0.0d2|=com.apple.kpi.unsupported|s10.0.0d2|}^8f^9f^:t^;t^<i"
      "3b|^=l0|^>l0|^?idd0|^@i7cc8|^Aidd0|^J[i9|i8|i7|i6|i5|i3|]^B[MIOSerialBSDClient|IOService|2|MIOSerialDriverSy"
      "nc|IOService|0|MIOSerialStreamSync|IOService|2|MIORS232SerialStreamSync|IOSerialStreamSync|0|MIOModemSerialS"
      "treamSync|IOSerialStreamSync|0|]^Ci6|" },
    { "com.apple.iokit.IOSkywalkFamily", 52, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOSkywalkFamily|^FsKEXT|^3s1.0|^Gs1.0|^Ds/System/Library/Extension"
      "s/IOSkywalkFamily.kext|^Es/System/Library/Extensions/IOSkywalkFamily.kext/Contents/MacOS/IOSkywalkFamily|^4d"
      "sgjpMPurPoah8C+vq/vNhQ==|^5dsgjpMPurPoah8C+vq/vNhQ==|^HdHIyO4Zbpbld0S33KBIrnJ9qj4Nr8pjneJIrdmgxMxAk=|^6sPrim"
      "ary|^7t^I{=com.apple.driver.mDNSOffloadUserClient|s1.0.0d6|=com.apple.iokit.IONetworkingFamily|s3.2|=com.app"
      "le.kpi.bsd|s15.0.0|=com.apple.kpi.iokit|s15.0.0|=com.apple.kpi.libkern|s15.0.0|=com.apple.kpi.mach|s15.0.0|="
      "com.apple.kpi.private|s15.0.0|=com.apple.kpi.unsupported|s15.0.0|}^8f^9f^:t^;t^<i34|^=l0|^>l0|^?i5a90|^@i418"
      "80|^Ai5a90|^J[i9|i8|i7|i6|i5|i3|i32|i33|]^B[MIOSkywalkController|IOService|0|MIOSkywalkInterface|IOService|2"
      "|MIOSkywalkLegacyEthernet|IOEthernetController|1|MIOSkywalkLegacyEthernetInterface|IOEthernetInterface|1|MIO"
      "SkywalkBSDClient|IOService|2|MIOSkywalkKernelPipeBSDClient|IOSkywalkBSDClient|5|MIOSkywalkNetworkBSDClient|I"
      "OSkywalkBSDClient|4|MIOUserNetworkPacketQueueCompat|IOSkywalkPacketQueue|0|MIOUserNetworkRxCompletionQueueCo"
      "mpat|IOUserNetworkPacketQueueCompat|0|MIOUserNetworkRxSubmissionQueueCompat|IOUserNetworkPacketQueueCompat|0"
      "|MIOUserNetworkTxCompletionQueueCompat|IOUserNetworkPacketQueueCompat|0|MIOUserNetworkTxSubmissionQueueCompa"
      "t|IOUserNetworkPacketQueueCompat|0|MIOSkywalkPacketBufferPool|OSObject|2|MIOSkywalkPacket|IOCommand|b40|MIOS"
      "kywalkPacketBuffer|IOCommand|e40|MIOSkywalkNetworkPacket|IOSkywalkPacket|0|MIOUserNetworkWLAN|IOUserNetworkE"
      "thernet|4|MIOSkywalkCloneableNetworkPacket|IOSkywalkNetworkPacket|0|MIOSkywalkPacketQueue|IOEventSource|5|MI"
      "OSkywalkStatisticsReporter|IOSimpleReporter|2b|MIOSkywalkNetworkInterface|IOSkywalkInterface|1|MIOSkywalkLog"
      "icalLink|OSObject|4|MIOSkywalkTxSubmissionQueue|IOSkywalkPacketQueue|5|MIOSkywalkRxSubmissionQueue|IOSkywalk"
      "PacketQueue|5|MIOSkywalkRxCompletionQueue|IOSkywalkPacketQueue|5|MIOSkywalkMemorySegment|OSObject|34|MIOSkyw"
      "alkNetworkKDPPoller|OSObject|0|MIOSkywalkEthernetInterface|IOSkywalkNetworkInterface|1|MIOSkywalkNetworkCont"
      "roller|IOSkywalkController|0|MIOSkywalkTxCompletionQueue|IOSkywalkPacketQueue|5|MIOSkywalkQueueSet|OSObject|"
      "4|MIOSkywalkPacketPoller|IOTimerEventSource|0|MIOSkywalkNetworkNotificationHelper|OSObject|0|MIOUserNetworkP"
      "acket|IOSkywalkCloneableNetworkPacket|0|MIOUserNetworkEthernet|IOSkywalkEthernetInterface|1|MIOUserNetworkLo"
      "gicalLink|IOSkywalkLogicalLink|0|MIOUserNetworkPacketBufferPool|IOSkywalkPacketBufferPool|1|MIOUserNetworkPa"
      "cketQueue|IOSkywalkPacketQueue|4|MIOUserNetworkTxSubmissionQueue|IOUserNetworkPacketQueue|d|MIOUserNetworkMe"
      "morySegment|IOSkywalkMemorySegment|d0|MIOUserNetworkTxCompletionQueue|IOUserNetworkPacketQueue|4|MIOUserNetw"
      "orkRxCompletionQueue|IOUserNetworkPacketQueue|4|MIOUserNetworkRxSubmissionQueue|IOUserNetworkPacketQueue|1|M"
      "IOUserNetworkQueueSet|IOSkywalkQueueSet|0|MOSAction_IOUserNetworkEthernet__RxSQDataAvailable|OSAction|0|MOSA"
      "ction_IOUserNetworkEthernet__TxSQDataAvailable|OSAction|0|MOSAction_IOUserNetworkEthernet__DataAvailable|OSA"
      "ction|6|]^Ci8|" },
    { "com.apple.driver.IOSlaveProcessor", 40, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.IOSlaveProcessor|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Library/Extensi"
      "ons/IOSlaveProcessor.kext|^Es/System/Library/Extensions/IOSlaveProcessor.kext/Contents/MacOS/IOSlaveProcesso"
      "r|^4d5Co4NHr6Mser8wdMqngLAA==|^5d5Co4NHr6Mser8wdMqngLAA==|^HdO03NDX7ZqGLZhs4MCvRr30FZqVKq1dTQQ3FP64+VO84=|^6"
      "sPrimary|^7t^I{=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0.0|=com.apple.k"
      "pi.private|s8.0|}^8f^9f^:t^;t^<i28|^=l0|^>l0|^?i706|^@i1904|^Ai706|^J[i8|i7|i6|i5|]^B[MIOSlaveProcessor|IOSe"
      "rvice|2|MIOSlaveEndpoint|IOEventSource|2|MIOSlaveMemory|OSObject|1|MIOSlaveFirmware|IOService|1|MIOSlaveCPU|"
      "IOService|1|MIOSlaveMemoryBuffer|IOSlaveMemory|16|]^Ci17|" },
    { "com.apple.iokit.IOSlowAdaptiveClockingFamily", 27, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOSlowAdaptiveClockingFamily|^FsKEXT|^3s1.0.0|^Gs1.0.0|^Ds/System/"
      "Library/Extensions/IOSlowAdaptiveClockingFamily.kext|^Es/System/Library/Extensions/IOSlowAdaptiveClockingFam"
      "ily.kext/Contents/MacOS/IOSlowAdaptiveClockingFamily|^4dQCl6n9FuMueESd2JmlNtXA==|^5dQCl6n9FuMueESd2JmlNtXA=="
      "|^HdgFpDfox/YLR4QHvnpcsnCseYGyoFldim/z57xYBFivw=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iok"
      "it|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsu"
      "pported|s8.0|}^8f^9f^:t^;t^<i1b|^=l0|^>l0|^?ice0|^@i2f48|^Aice0|^J[i9|i8|i7|i6|i5|i3|]^B[MIOSlowAdaptiveCloc"
      "kingDomain|OSObject|0|MIOSlowAdaptiveClockingManager|IOService|1|]^Ci1|" },
    { "com.apple.iokit.IOStorageFamily", 22, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOStorageFamily|^FsKEXT|^3s2.1|^Gs1.0|^Ds/System/Library/Extension"
      "s/IOStorageFamily.kext|^Es/System/Library/Extensions/IOStorageFamily.kext/Contents/MacOS/IOStorageFamily|^4d"
      "qoyB7ZlbOgqIeaOxvJBHGA==|^5dqoyB7ZlbOgqIeaOxvJBHGA==|^Hdgh6qBBpKCLNq6CgLy4SP6CqEGlUfq022j4uqWmiZ0H0=|^6sPrim"
      "ary|^7t^Kt^I{=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.ma"
      "ch|s8.0|=com.apple.kpi.private|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i16|^=l0|^>l0|^?i2100|^@i"
      "1f700|^Ai2100|^J[i9|i8|i7|i6|i5|i3|]^B[MIOUserBlockStorageDevice|IOBlockStorageDevice|0|MIOAppleLabelScheme|"
      "IOFilterScheme|0|MIOApplePartitionScheme|IOPartitionScheme|0|MIOBlockStorageDevice|IOService|3|MIOBlockStora"
      "geDriver|IOStorage|3|MIODeblocker|IOMemoryDescriptor|0|MIOBreaker|IOSubMemoryDescriptor|0|MIOFDiskPartitionS"
      "cheme|IOPartitionScheme|1|MIOFilterScheme|IOStorage|0|MIOGUIDPartitionScheme|IOPartitionScheme|2|MIOMedia|IO"
      "Storage|b|MIOMediaBSDClient|IOService|b|MIOPartitionScheme|IOStorage|3|MIOStorage|IOService|4|]^Ci12|" },
    { "com.apple.iokit.IOStreamFamily", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOStreamFamily|^FsKEXT|^3s1.1.0|^Gs1.0|^Ds/System/Library/Extensio"
      "ns/IOStreamFamily.kext|^Es/System/Library/Extensions/IOStreamFamily.kext/Contents/MacOS/IOStreamFamily|^4dyK"
      "9vPFW3OFS3bAUlVQ0H4Q==|^5dyK9vPFW3OFS3bAUlVQ0H4Q==|^Hd7SKIl6zkG8Z81h2ykq2l9CWqveirm/tCMUGg5KJNW4Q=|^6sPrimar"
      "y|^7t^I{=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|}^8f^9f^:t^;f^<i0|^=l"
      "0|^>l0|^?i7fc|^@i3d38|^Ai7fc|^Ci0|" },
    { "com.apple.iokit.IOSurface", 36, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOSurface|^FsKEXT|^3s393.5.7|^Gs1.0|^Ds/System/Library/Extensions/"
      "IOSurface.kext|^Es/System/Library/Extensions/IOSurface.kext/Contents/MacOS/IOSurface|^4d/y+Ddax3MZyy69VXr6mV"
      "Hw==|^5d/y+Ddax3MZyy69VXr6mVHw==|^HdYcRzQQeLP3LkDKwhIICUpuLLtIU3SP8/zlgG5VKJYhE=|^6sPrimary|^7t^I{=com.apple"
      ".kpi.bsd|s9.0.0b1|=com.apple.kpi.iokit|s9.0.0b1|=com.apple.kpi.libkern|s9.0.0b1|=com.apple.kpi.mach|s9.0.0b1"
      "|=com.apple.kpi.private|s9.0.0b1|=com.apple.kpi.unsupported|s9.0.0b1|}^8f^9f^:t^;t^<i24|^=l0|^>l0|^?i6449|^@"
      "i2fde4|^Ai6449|^J[i9|i8|i7|i6|i5|i3|]^B[MIOSurfaceSharedEventListener|OSObject|6|MIOSurfaceSharedEventNotifi"
      "cationPort|IOSurfaceSharedEventListener|d|MIOSurfaceSharedEventReference|OSObject|6|MIOSurfaceSharedEvent|OS"
      "Object|7|MIOSurfaceSharedEventNotification|OSObject|0|MIOFenceTransaction|OSObject|0|MIOSurface|OSObject|7d|"
      "MIOSurfaceClient|OSObject|98|MIOSurfaceMemoryTag|OSObject|7d|MIOSurfaceDeviceCache|OSObject|5f|MIOSurfaceDes"
      "criptor|OSObject|0|MIOSurfaceDeviceMemoryRegion|IOSurfaceMemoryRegion|1|MIOSurfaceMemoryRegion|OSObject|1|MI"
      "OSurfaceRootParavirtMapperInterface|OSObject|0|MIOSurfaceRoot|IOService|1|MIOSurfaceRootUserClient|IOUserCli"
      "ent2022|27|MIOFence|OSObject|0|MIOSurfaceShared|OSObject|27|MIOSurfaceDescriptorContext|OSObject|0|MIOSurfac"
      "eDescriptorComponent|OSObject|0|MIOSurfaceMemoryPoolBunch|OSObject|0|MIOSurfaceMemoryPool|OSObject|0|MIOSurf"
      "aceSendRight|OSObject|0|MIOSurfaceWiredSendRight|IOSurfaceSendRight|0|MIOSurfaceTransaction|OSObject|0|]^Cid"
      "|" },
    { "com.apple.IOTextEncryptionFamily", 191, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.IOTextEncryptionFamily|^FsKEXT|^3s1.0.0|^Ds/System/Library/Extensions/IO"
      "TextEncryptionFamily.kext|^Es/System/Library/Extensions/IOTextEncryptionFamily.kext/Contents/MacOS/IOTextEnc"
      "ryptionFamily|^4dtJASupNvPp2OBbsFUYMyXA==|^5dtJASupNvPp2OBbsFUYMyXA==|^Hd/UCCGFEBH9PKMJNnq/ure1KMmBN9JqdRnqk"
      "7ZbLrShk=|^6sPrimary|^7t^I{=com.apple.driver.FairPlayIOKit|s3.8|=com.apple.kpi.bsd|s8.0|=com.apple.kpi.iokit"
      "|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.unsupported|s9.3.1|}^8f^9f^:t^;t^<"
      "ibf|^=l0|^>l0|^?i887|^@i1880|^Ai887|^J[i9|i7|i6|i5|i3|i1d|]^B[MIOTextCrypter|IOService|1|MTextCrypterSession"
      "|OSObject|0|MAppleFairplayTextCrypter|IOTextCrypter|1|MAppleFairplayTextCrypterSession|TextCrypterSession|0|"
      "]^Ci0|" },
    { "com.apple.iokit.IOThunderboltFamily", 91, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOThunderboltFamily|^FsKEXT|^3s9.3.3|^Gs1.0.0|^Ds/System/Library/E"
      "xtensions/IOThunderboltFamily.kext|^Es/System/Library/Extensions/IOThunderboltFamily.kext/Contents/MacOS/IOT"
      "hunderboltFamily|^4dHNZFabGMNR6ZZBlAz9lbvA==|^5dHNZFabGMNR6ZZBlAz9lbvA==|^HdAigtxqHxX6AOFKa4zM9+Y75wEcwu6Rmu"
      "mMu90EqWSgo=|^6sPrimary|^7t^I{=com.apple.driver.AppleSMC|s3.1.9|=com.apple.iokit.IOAccessoryManager|s1.0.0|="
      "com.apple.iokit.IOPortFamily|s1.0|=com.apple.kpi.bsd|s9.0|=com.apple.kpi.iokit|s9.0|=com.apple.kpi.libkern|s"
      "9.0|=com.apple.kpi.mach|s9.0|=com.apple.kpi.private|s9.0|}^8f^9f^:t^;t^<i5b|^=l0|^>l0|^?i85fb4|^@i1d75e0|^Ai"
      "85fb4|^J[i8|i7|i6|i5|i3|i43|i3d|i40|]^B[MIOThunderboltController|IOService|1|MIOThunderboltFamilyUserClient|"
      "IOUserClient|0|MIOThunderboltNHI|IOService|1|MIOThunderboltTRMPolicy|OSObject|1|MIOTBTTunnelDriverInterfaceT"
      "ype3|IOTBTTunnelDriverInterface|0|MIOThunderboltString|OSString|2f|MIOThunderboltCommand|IOCommand|3|MIOThun"
      "derboltCommandQueue|OSObject|2|MIOThunderboltSwitchIntelJHL9580|IOThunderboltSwitchOS2|0|MIOThunderboltFrame"
      "List|OSObject|0|MIOThunderboltSideband|IOThunderboltAbstractMicro|0|MIOThunderboltArray|OSArray|8|MIOThunder"
      "boltDictionary|OSDictionary|7|MIOThunderboltDispatchContextBlock|IOThunderboltDispatchContextAbstract|0|MIOT"
      "hunderboltTransmitQueue|OSObject|0|MIOThunderboltTransmitCommand|IOThunderboltCommand|0|MIOThunderboltWorkLo"
      "op|IOWorkLoop|2|MIOThunderboltControllerType5|IOThunderboltControllerGenericACIO|2|MIOThunderboltCommandGate"
      "|IOCommandGate|a|MIOThunderboltControllerType7|IOThunderboltControllerGenericACIO|0|MIOThunderboltNHITransmi"
      "tRing|OSObject|0|MIOThunderboltUserObjectExporter|OSObject|0|MIOThunderboltJTAG|OSObject|2|MIOThunderboltNum"
      "ber|OSNumber|109|MIOThunderboltSwitchDelegate|OSObject|1|MIOThunderboltReceiveCommand|IOThunderboltCommand|0"
      "|MIOThunderboltReceiveQueue|OSObject|0|MIOThunderboltNHIReceiveRing|OSObject|0|MIOThunderboltIECSNub|IOServi"
      "ce|0|MIOThunderboltConnectionManager|OSObject|1|MIOThunderboltControlPath|OSObject|2|MIOThunderboltConfigRea"
      "dCommand|IOThunderboltConfigCommand|b|MIOThunderboltConfigCommand|IOThunderboltCommand|9|MIOThunderboltConfi"
      "gMultiReadCommand|IOThunderboltConfigReadCommand|2|MIOThunderboltXDomainServiceClientManager|IOService|2|MIO"
      "ThunderboltSwitchType7|IOThunderboltSwitchOS2|0|MIOThunderboltConfigWriteCommand|IOThunderboltConfigCommand|"
      "8|MIOThunderboltConfigXDomainCommand|IOThunderboltConfigCommand|2|MIOThunderboltDeficitCommandQueue|IOThunde"
      "rboltCommandQueue|0|MIOThunderboltAbstractMicro|OSObject|0|MIOThunderboltSwitch|IOThunderboltNub|1|MIOThunde"
      "rboltPort|IOThunderboltNub|10|MIOThunderboltTimerCommand|IOCommand|2|MIOTBTTunnelUSBClientInterface|IOTBTTun"
      "nelClientInterface|4|MIOThunderboltTimerCommandQueue|OSObject|2|MIOThunderboltSwitchLegacy|IOThunderboltSwit"
      "ch|0|MIOThunderboltPath|IOThunderboltAbstractPath|0|MIOThunderboltHopSet|OSObject|20|MIOThunderboltConfigXDo"
      "mainPathRequestCommand|IOThunderboltConfigXDomainCommand|0|MIOThunderboltNub|IOService|2|MIOThunderboltSwitc"
      "hUSB4|IOThunderboltSwitchOS|1|MIOThunderboltMultiMapper|IOMapper|0|MIOThunderboltSwitchOS|IOThunderboltSwitc"
      "h|1|MIOThunderboltConfigResetCommand|IOThunderboltConfigCommand|4|MIOThunderboltControlPathListener|OSObject"
      "|9|MIOThunderboltConfigNotifyAckCommand|IOThunderboltConfigCommand|2|MIOThunderboltConfigCMOverrideCommand|I"
      "OThunderboltConfigCommand|2|MIOThunderboltConfigCompareSwapCommand|IOThunderboltConfigCommand|0|MIOTBTTunnel"
      "ActivationState|OSObject|0|MIOThunderboltConnectionManagerType5|IOThunderboltConnectionManager|2|MIOThunderb"
      "oltXDomainLink|IOService|0|MIOThunderboltLocalNode|IOService|2|MIOThunderboltXDomainService|IOService|0|MIOT"
      "BTTunnelDriverInterfaceType2|IOTBTTunnelDriverInterface|2|MIOThunderboltXDomainServiceClient|IOService|0|MIO"
      "ThunderboltConfigXDomainRequestCommand|IOThunderboltConfigXDomainCommand|0|MIOThunderboltSwitchIntelJHL8440|"
      "IOThunderboltSwitchUSB4|0|MIOThunderboltConfigXDomainResponseCommand|IOThunderboltConfigXDomainCommand|c|MIO"
      "ThunderboltData|OSData|0|MIOThunderboltTRMPolicyRoot|IOThunderboltTRMPolicy|2|MIOThunderboltPacketLoggerNub|"
      "IOService|0|MIOThunderboltTracebuffer|IOThunderboltDebugBlock|6|MIOThunderboltConfigXDomainUUIDRequestComman"
      "d|IOThunderboltConfigXDomainCommand|2|MIOThunderboltSwitchLC|IOThunderboltSwitchLegacy|0|MIOThunderboltConfi"
      "gXDomainROMReadRequestCommand|IOThunderboltConfigXDomainCommand|0|MIOThunderboltConfigXDomainPathControlRequ"
      "estCommand|IOThunderboltConfigXDomainPathRequestCommand|0|MIOThunderboltConfigXDomainROMChangedRequestComman"
      "d|IOThunderboltConfigXDomainCommand|0|MIOThunderboltXDPropertiesCache|OSObject|1|MIOThunderboltXDPropertiesD"
      "irectory|IOThunderboltDictionary|4|MIOThunderboltSwitchOS2|IOThunderboltSwitchOS|0|MIOThunderboltXDPropertie"
      "sEntry|OSObject|1a|MIOThunderboltXDPropertiesImmediateValue|IOThunderboltNumber|12|MIOThunderboltSwitchI2CCo"
      "mmandQueue|IOThunderboltI2CCommandQueue|0|MIOThunderboltXDPropertiesLeafData|IOThunderboltData|0|MIOThunderb"
      "oltXDPropertiesLeafText|IOThunderboltString|4|MIOThunderboltTunnelDriverType2|IOThunderboltTunnelDriver|0|MI"
      "OThunderboltXDLocalPropertiesCache|IOThunderboltXDPropertiesCache|2|MIOTBTTunnelUSBType2ClientInterface|IOTB"
      "TTunnelClientInterface|0|MIOThunderboltXDomainTransmitPath|IOThunderboltXDomainPath|0|MIOThunderboltSwitchTy"
      "pe6|IOThunderboltSwitchUSB4|0|MIOThunderboltXDomainPath|IOThunderboltAbstractPath|0|MIOThunderboltDebugBlock"
      "|OSObject|1|MIOThunderboltConfigXDomainPathCapabilitiesRequestCommand|IOThunderboltConfigXDomainPathRequestC"
      "ommand|0|MIOThunderboltFindCapabilityCommand|IOThunderboltCommand|2|MIOThunderboltConfigXDomainPathSetupRequ"
      "estCommand|IOThunderboltConfigXDomainPathRequestCommand|0|MIOThunderboltXDDirectory|OSObject|0|MIOThunderbol"
      "tConfigXDomainPathTeardownRequestCommand|IOThunderboltConfigXDomainPathRequestCommand|0|MIOThunderboltAbstra"
      "ctPath|OSObject|0|MIOThunderboltTunnelDriver|IOService|3|MIOThunderboltI2CCommandQueue|OSObject|0|MIOThunder"
      "boltI2CCommand|IOThunderboltCommand|4|MIOThunderboltConfigModifyQuadletCommand|IOThunderboltConfigCommand|0|"
      "MIOThunderboltConfigPollQuadletCommand|IOThunderboltConfigCommand|0|MIOThunderboltConfigReadQuadletCommand|I"
      "OThunderboltConfigCommand|4|MIOThunderboltEEPROM|OSObject|4|MIOThunderboltConfigWriteQuadletCommand|IOThunde"
      "rboltConfigCommand|4|MIOThunderboltSwitchDelegateACIO|IOThunderboltSwitchDelegate|2|MIOThunderboltConfigErro"
      "rCommand|IOThunderboltConfigCommand|2|MIOThunderboltCallbackEventSource|IOEventSource|2|MIOThunderboltConfig"
      "PrepareToSleepCommand|IOThunderboltConfigCommand|0|MIOThunderboltProtocolListener|IOThunderboltControlPathLi"
      "stener|2|MIOThunderboltSwitchType3|IOThunderboltSwitchLC|0|MIOThunderboltXDomainReceivePath|IOThunderboltXDo"
      "mainPath|0|MIOThunderboltSwitchType2|IOThunderboltSwitchLC|0|MIOThunderboltDispatchContextAbstract|IOCommand"
      "|0|MIOThunderboltXDomainServiceClientManagerMergeProperties|IOProviderPropertyMerger|0|MIOThunderboltIECSCom"
      "mand|IOThunderboltCommand|0|MIOThunderboltSRAMLog|IOThunderboltDebugBlock|0|MIOThunderboltIECSCommandQueue|O"
      "SObject|2|MIOThunderboltSwitchType1|IOThunderboltSwitchLegacy|0|MIOThunderboltSet|OSSet|4c|MIOThunderboltLin"
      "kController|IOThunderboltAbstractMicro|0|MIOTBTTunnelDPClientInterface|IOTBTTunnelClientInterface|8|MIOThund"
      "erboltPortMicro|IOThunderboltAbstractMicro|0|MIOThunderboltStatistics|OSObject|2|MIOThunderboltConfigXDomain"
      "LinkStatusRequestCommand|IOThunderboltConfigCommand|0|MIOThunderboltConfigXDomainPathSetupCompleteRequestCom"
      "mand|IOThunderboltConfigXDomainPathRequestCommand|0|MIOThunderboltDispatchContext|IOThunderboltDispatchConte"
      "xtAbstract|0|MIOThunderboltDispatchQueue|OSObject|22|MIOThunderboltConfigXDomainLinkChangeRequestCommand|IOT"
      "hunderboltConfigCommand|0|MIOThunderboltDispatchCallback|OSObject|0|MIOThunderboltControllerGenericACIO|IOTh"
      "underboltController|1|MIOThunderboltSwitchType5|IOThunderboltSwitchUSB4|2|MIOThunderboltCableState|OSObject|"
      "8|MIOTBTTunnelDriverInterface|OSObject|9|MIOTBTTunnelClientInterface|OSObject|4|MIOTBTTunnelClientInterfaceM"
      "anager|IOService|2|]^Cia|" },
    { "com.apple.iokit.IOTimeSyncFamily", 79, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOTimeSyncFamily|^FsKEXT|^3s1440.24|^Gs500.10|^Ds/System/Library/E"
      "xtensions/IOTimeSyncFamily.kext|^Es/System/Library/Extensions/IOTimeSyncFamily.kext/Contents/MacOS/IOTimeSyn"
      "cFamily|^4dzX8lh4jBM2GclUEaCdq3Tw==|^5dzX8lh4jBM2GclUEaCdq3Tw==|^Hd0Pd83k+QDOun6SsOxVMyAQ1G4cPJP/SaJrZUpWNO6"
      "EI=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0|=com.apple.iokit.IONetworkingFamily|s2.0|=com.a"
      "pple.iokit.IOSkywalkFamily|s1.0|=com.apple.kpi.bsd|s10.0.0d1|=com.apple.kpi.iokit|s10.0.0d1|=com.apple.kpi.l"
      "ibkern|s10.0.0d1|=com.apple.kpi.mach|s10.0.0d1|=com.apple.kpi.private|s20.0|}^8f^9f^:t^;t^<i4f|^=l0|^>l0|^?i"
      "d658|^@i330ac|^Aid658|^J[i8|i7|i6|i5|i3|i34|i32|i1c|]^B[MIOTimeSyncRootService|IOService|1|MIOTimeSyncDaemon"
      "ClientBase|IOService|4|MIOTimeSyncSyncUserClient|IOUserClient|0|MIOTimeSyncDaemonServiceBase|IOService|1|MIO"
      "TimeSyncTranslationMach|IOTimeSyncService|1|MIOTimeSyncFilteredService|IOTimeSyncService|1|MTSNAssistedInter"
      "face|TSNInterface|0|MTSNWiFiInterface|TSNBSDInterface|0|MTSNBSDTestInterface|TSNBSDStackInterface|0|MIOTimeS"
      "yncNanosecondSnapshotService|IOTimeSyncFilteredService|1|MIOTimeSyncTimeLineFilter|OSObject|1|MIOTimeSyncTim"
      "eLineFilterIIR|IOTimeSyncTimeLineFilter|1|MIOTimeSyncTimeLineFilter128|OSObject|0|MIOTimeSyncTimeLineFilterI"
      "IR128|IOTimeSyncTimeLineFilter128|0|MIOTimeSyncTimedEdgeGenerator|IOService|0|MTSNUserWiFiControlInterface|T"
      "SNWiFiControlInterface|0|MTSNInterface|IOService|0|MTSNITimeSyncHandler|OSObject|0|MIOTimeSyncEdgeTimeCaptur"
      "eUserClient|IOUserClient|0|MIOTimeSyncSyncDaemonClient|IOTimeSyncDaemonClientBase|1|MIOTimeSyncClockManager|"
      "IOService|1|MIOTimeSyncClockMapping|OSObject|3|MIOTimeSyncPersistentUserClockMapping|OSObject|0|MIOTimeSyncT"
      "imedEdgeGeneratorUserClient|IOUserClient|0|MIOTimeSyncUserClient|IOUserClient|0|MTSNWiFiControlInterface|IOS"
      "ervice|0|MTSNBSDInterface|TSNAssistedInterface|0|MIOTimeSyncEdgeTimeCapture|IOService|0|MIOTimeSyncIntervalF"
      "ilter|OSObject|1|MIOTimeSyncIntervalFilterIIR|IOTimeSyncIntervalFilter|2|MIOTimeSyncIntervalFilter128|OSObje"
      "ct|0|MIOTimeSyncIntervalFilterIIR128|IOTimeSyncIntervalFilter128|0|MTSNBSDStackInterface|TSNBSDInterface|0|M"
      "IOTimeSyncServiceDaemonClient|IOTimeSyncDaemonClientBase|6|MIOTimeSyncClockTestUserClient|IOUserClient|0|MIO"
      "TimeSyncService|IOService|3|MTSNPacketPool|OSObject|0|MIOTimeSyncClockManagerUserClient|IOUserClient|0|MIOTi"
      "meSyncUserFilteredService|IOTimeSyncFilteredService|0|MIOTimeSyncUserFilteredServiceUserClient|IOTimeSyncUse"
      "rClient|0|MIOTimeSyncTranslationPMGR|IOTimeSyncFilteredService|0|]^Ci4|" },
    { "com.apple.plugin.IOgPTPPlugin", 93, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.plugin.IOgPTPPlugin|^FsKEXT|^3s1440.24|^Gs625.1|^Ds/System/Library/Exten"
      "sions/IOTimeSyncFamily.kext/Contents/PlugIns/IOgPTPPlugin.kext|^Es/System/Library/Extensions/IOTimeSyncFamil"
      "y.kext/Contents/PlugIns/IOgPTPPlugin.kext/Contents/MacOS/IOgPTPPlugin|^4dZ2Tapu7XP3WrLcpyIgLL9g==|^5dZ2Tapu7"
      "XP3WrLcpyIgLL9g==|^Hd/HoDsbde/sZE4bL1ob+6BCFSQ6QbV/wYlcQxYLHUE0U=|^6sPrimary|^7t^I{=com.apple.iokit.IOHIDFam"
      "ily|s1.4|=com.apple.iokit.IONetworkingFamily|s2.0|=com.apple.iokit.IOSkywalkFamily|s1.0|=com.apple.iokit.IOT"
      "imeSyncFamily|s500.10|=com.apple.kec.Libm|s1.0|=com.apple.kpi.bsd|s20.0|=com.apple.kpi.iokit|s20.0|=com.appl"
      "e.kpi.libkern|s20.0|=com.apple.kpi.mach|s20.0|=com.apple.kpi.private|s20.0|}^8f^9f^:t^;t^<i5d|^=l0|^>l0|^?i2"
      "4d12|^@i74ac8|^Ai24d12|^J[i8|i7|i6|i5|i3|ie|i4f|i34|i32|i26|]^B[MIOTimeSyncNetworkPortUserClient|IOUserClien"
      "t|0|MIOTimeSyncPort|IOService|1|MIOTimeSyncNetworkPort|IOTimeSyncPort|0|MIOTimeSyncgPTPManagerDaemonClient|I"
      "OTimeSyncDaemonClientBase|1|MIOTimeSyncEthernetSoftDMAInterfaceAdapter|IOTimeSyncEthernetModernInterfaceAdap"
      "ter|0|MIOTimeSyncUnicastUDPv4PtPPort|IOTimeSyncFDPtPPort|0|MIOTimeSyncDaemonUserClient|IOUserClient2022|1|MI"
      "OTimeSyncDaemonServiceProcess|OSObject|2|MIOTimeSyncDaemonService|IOTimeSyncDaemonServiceBase|1|MIOTimeSyncP"
      "ortManager|IOService|0|MIOTimeSyncClockManagerDaemonClient|IOTimeSyncDaemonClientBase|2|MIOTimeSyncUnicastLi"
      "nkLayerPtPPort|IOTimeSyncFDPtPPort|0|MIOTimeSyncEthernetControllerAdapter|IOService|0|MIOTimeSyncEthernetCon"
      "creteControllerAdapter|IOTimeSyncEthernetControllerAdapter|0|MIOTimeSyncInterfaceAdapter|IOService|0|MIOTime"
      "SyncUnicastUDPv4EtEPort|IOTimeSyncFDEtEPort|0|MIOTimeSyncTimeSyncTimePort|IOTimeSyncLocalClockPort|2|MIOTime"
      "SyncgPTPManagerUserClient|IOUserClient|0|MIOTimeSyncEthernetPort|IOTimeSyncFDPtPPort|0|MIOTimeSyncFDPtPPort|"
      "IOTimeSyncNetworkPort|0|MIOTimeSyncDomain|IOTimeSyncService|2|MIOTimeSyncLocalClockPort|IOTimeSyncPort|1|MIO"
      "TimeSyncFDEtEPort|IOTimeSyncNetworkPort|0|MIOTimeSyncUnicastUDPv6PtPPort|IOTimeSyncFDPtPPort|0|MIOTimeSyncUs"
      "erFilteredServiceDaemonClient|IOTimeSyncServiceDaemonClient|0|MIOTimeSyncDomainDaemonClient|IOTimeSyncServic"
      "eDaemonClient|1|MIOTimeSyncTimeOfDayAnchorPort|IOTimeSyncTimeSyncTimePort|0|MIOTimeSyncgPTPManager|IOService"
      "|1|MIOTimeSyncDomainUserClient|IOTimeSyncUserClient|0|MIOTimeSyncTSNInterfaceAdapter|IOTimeSyncInterfaceAdap"
      "ter|0|MIOTimeSyncReverseSync|IOService|0|MIOTimeSyncTimeOfDayPort|IOTimeSyncLocalClockPort|0|MIOTimeSyncUnic"
      "astUDPv6EtEPort|IOTimeSyncFDEtEPort|0|MIOTimeSyncNetworkPortDaemonClient|IOTimeSyncDaemonClientBase|0|MIOTim"
      "eSyncEthernetModernInterfaceAdapter|IOTimeSyncEthernetInterfaceAdapter|0|MIOTimeSyncUnicastLinkLayerEtEPort|"
      "IOTimeSyncFDEtEPort|0|MIOTimeSyncEthernetInterfaceAdapter|IOTimeSyncInterfaceAdapter|0|MIOTSAEITimeSyncHandl"
      "er|OSObject|0|]^Ci1|" },
    { "com.apple.iokit.IOUSBDeviceFamily", 143, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOUSBDeviceFamily|^FsKEXT|^3s2.0.0|^Gs2.0.0|^Ds/System/Library/Ext"
      "ensions/IOUSBDeviceFamily.kext|^Es/System/Library/Extensions/IOUSBDeviceFamily.kext/Contents/MacOS/IOUSBDevi"
      "ceFamily|^4dejEJOblXMxmgH8CmqkPg3Q==|^5dejEJOblXMxmgH8CmqkPg3Q==|^HdcLUZVsKU0WaW1lutvwzQggAMPv8qh6hU+4ZtlPgP"
      "erU=|^6sPrimary|^7t^I{=com.apple.driver.usb.AppleUSBCommon|s1.0|=com.apple.kpi.bsd|s20.0|=com.apple.kpi.ioki"
      "t|s20.0|=com.apple.kpi.libkern|s20.0|=com.apple.kpi.mach|s20.0|=com.apple.kpi.private|s20.0|}^8f^9f^:t^;t^<i"
      "8f|^=l0|^>l0|^?i50a1|^@i2966c|^Ai50a1|^J[i8|i7|i6|i5|i3|i41|]^B[MIOUSBDeviceInterfaceReserved|IOService|0|MO"
      "SValueObject<AltInfo>|OSObject|c|MIOUSBDeviceInterface|IOService|8|MIOUSBDevicePipe|OSObject|8|MIOUSBDeviceC"
      "ontrolRequest|OSObject|2|MIOUSBDeviceInterfaceUserClient|IOUserClient|0|MAppleUSBCapabilityDescriptor|IOServ"
      "ice|0|MIOUSBDeviceController|IOService|1|MUSBStringIndex|OSObject|2|MUSBInterfaceAssociation|OSObject|0|MUSB"
      "Configuration|OSObject|2|MIOUSBDeviceConfigurator|IOService|2|MIOUSBDeviceDMACommand|IODMACommand|0|]^Ci3|" },
    { "com.apple.driver.AppleT7000USBOTGDevice", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleT7000USBOTGDevice|^FsKEXT|^3s1.0.0d1|^Gs1.0.0d1|^Ds/System/L"
      "ibrary/Extensions/IOUSBDeviceFamily.kext/Contents/PlugIns/AppleT7000USBOTGDevice.kext|^Es/System/Library/Ext"
      "ensions/IOUSBDeviceFamily.kext/Contents/PlugIns/AppleT7000USBOTGDevice.kext/Contents/MacOS/AppleT7000USBOTGD"
      "evice|^4dVEH7Zx90Mkaqk3bZxWzbYg==|^5dVEH7Zx90Mkaqk3bZxWzbYg==|^Hd7EntvY8N9jFxBkzUiaUjTs1nV2K6bJW2xmQ6Ysbcld8"
      "=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.2|=com.apple.driver.AppleTypeCPhy|s1.0|=com.apple"
      ".driver.usb.AppleUSBCommon|s1.0|=com.apple.iokit.IOAccessoryManager|s1.0|=com.apple.iokit.IOPortFamily|s1.0|"
      "=com.apple.iokit.IOUSBDeviceFamily|s2.0|=com.apple.kpi.bsd|s20.0|=com.apple.kpi.iokit|s20.0|=com.apple.kpi.l"
      "ibkern|s20.0|=com.apple.kpi.mach|s20.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i4d6e|^@i18634|^Ai4d6e|^Ci0|" },
    { "com.apple.driver.AppleUSBXDCI", 144, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleUSBXDCI|^FsKEXT|^3s1.0|^Gs1.0.0|^Ds/System/Library/Extension"
      "s/IOUSBDeviceFamily.kext/Contents/PlugIns/AppleUSBXDCI.kext|^Es/System/Library/Extensions/IOUSBDeviceFamily."
      "kext/Contents/PlugIns/AppleUSBXDCI.kext/Contents/MacOS/AppleUSBXDCI|^4dxuq/QSQzPC6664VpJXKRKg==|^5dxuq/QSQzP"
      "C6664VpJXKRKg==|^HdtDc/sGDbw8zIYCyeSq7iGRtEteX2ElwBQmX9+27XWCg=|^6sPrimary|^7t^I{=com.apple.driver.usb.Apple"
      "USBCommon|s1.0|=com.apple.iokit.IOUSBDeviceFamily|s2.0|=com.apple.kpi.bsd|s20.0|=com.apple.kpi.iokit|s20.0|="
      "com.apple.kpi.libkern|s20.0|=com.apple.kpi.mach|s20.0|=com.apple.kpi.private|s20.0|}^8f^9f^:t^;t^<i90|^=l0|^"
      ">l0|^?i87b4|^@i1f214|^Ai87b4|^J[i8|i7|i6|i5|i3|i8f|i41|]^B[MAppleUSBXDCITRBBlock|OSObject|110|MAppleUSBXDCIT"
      "RBPool|OSObject|4|MAppleUSBXDCIIsocTRBBlock|OSObject|0|MAppleUSBXDCI|IOUSBDeviceController|1|MAppleUSBXDCIEn"
      "dpoint|OSObject|0|MAppleUSBXDCIEventHandler|OSObject|0|]^Ci1|" },
    { "com.apple.driver.AppleUSBXDCIARM", 145, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleUSBXDCIARM|^FsKEXT|^3s1.0|^Gs1.0.0|^Ds/System/Library/Extens"
      "ions/IOUSBDeviceFamily.kext/Contents/PlugIns/AppleUSBXDCIARM.kext|^Es/System/Library/Extensions/IOUSBDeviceF"
      "amily.kext/Contents/PlugIns/AppleUSBXDCIARM.kext/Contents/MacOS/AppleUSBXDCIARM|^4dykVzE9G+Nge5uAPenzic1A==|"
      "^5dykVzE9G+Nge5uAPenzic1A==|^Hd2jyPw2F/NKbwoN8HUiD0Y0qawZRuRJpZYOOROOxLfu8=|^6sPrimary|^7t^I{=com.apple.driv"
      "er.AppleARMPlatform|s1.0.2|=com.apple.driver.AppleTypeCPhy|s1.0|=com.apple.driver.AppleUSBXDCI|s1.0|=com.app"
      "le.driver.usb.AppleUSBCommon|s1.0|=com.apple.iokit.IOAccessoryManager|s1.0|=com.apple.iokit.IOPortFamily|s1."
      "0|=com.apple.iokit.IOUSBDeviceFamily|s2.0|=com.apple.iokit.IOUSBHostFamily|s1.2|=com.apple.kpi.bsd|s20.0|=co"
      "m.apple.kpi.iokit|s20.0|=com.apple.kpi.libkern|s20.0|=com.apple.kpi.mach|s20.0|=com.apple.kpi.private|s20.0|"
      "}^8f^9f^:t^;t^<i91|^=l0|^>l0|^?ic1f4|^@i3ccf0|^Aic1f4|^J[i8|i7|i6|i5|i3|i44|i8f|i43|i3d|i41|i90|i6a|i1c|]^B["
      "MAppleT8112USBXDCI|AppleUSBXDCIARM|2|MAppleT8027USBXDCI|AppleUSBXDCIARM|0|MAppleT8030USBXDCI|AppleT8027USBXD"
      "CI|0|MAppleT8130USBXDCI|AppleUSBXDCIARM|0|MAppleT8150USBXDCI|AppleUSBXDCIARM|0|MAppleT8122USBXDCI|AppleUSBXD"
      "CIARM|0|MAppleT8132USBXDCI|AppleUSBXDCIARM|0|MAppleUSBXDCIARM|AppleUSBXDCI|1|MAppleT8140USBXDCI|AppleUSBXDCI"
      "ARM|0|MAppleT8103USBXDCI|AppleUSBXDCIARM|0|MAppleT8142USBXDCI|AppleUSBXDCIARM|0|]^Ci0|" },
    { "com.apple.iokit.IOUSBHostFamily", 68, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOUSBHostFamily|^FsKEXT|^3s1.2|^Gs1.0.1|^Ds/System/Library/Extensi"
      "ons/IOUSBHostFamily.kext|^Es/System/Library/Extensions/IOUSBHostFamily.kext/Contents/MacOS/IOUSBHostFamily|^"
      "4dS3DTIwC6O4qKRsEzyqaRSw==|^5dS3DTIwC6O4qKRsEzyqaRSw==|^Hdg+EVpLIQTWnjE9rHZ3Qt+PyxSbgEGdFpacfsl0t7YCs=|^6sPr"
      "imary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0|=com.apple.driver.AppleMobileFileIntegrity|s1.0.2|=com.a"
      "pple.driver.AppleSMC|s1.0.0|=com.apple.driver.usb.AppleUSBCommon|s1.0|=com.apple.driver.usb.AppleUSBHostPlat"
      "formProperties|s1.2|=com.apple.iokit.IOAccessoryManager|s1.0|=com.apple.iokit.IOPortFamily|s1.0|=com.apple.k"
      "pi.bsd|s23.0.0|=com.apple.kpi.iokit|s23.0.0|=com.apple.kpi.libkern|s23.0.0|=com.apple.kpi.mach|s23.0.0|=com."
      "apple.kpi.private|s23.0.0|=com.apple.kpi.unsupported|s23.0.0|}^8f^9f^:t^;t^<i44|^=l0|^>l0|^?i15098|^@i97e94|"
      "^Ai15098|^J[i9|i8|i7|i6|i3|i43|i3d|i5|i42|i41|i40|i14|i1c|]^B[MIOUSBHostInterfaceIterator|OSIterator|0|MAppl"
      "eUSBHostDeviceUserClient|AppleUSBHostUserClient|7|MAppleUSBHostInterfaceUserClient|AppleUSBHostUserClient|0|"
      "MAppleUSBHostFrameworkClient|IOUserClient|1|MAppleUSBHostResources|IOService|1|MAppleUSBHostResourcesBusPowe"
      "rClient|OSObject|0|MAppleUSBHostController|IOService|1|MIOUSBInterface|IOService|1|MAppleUSBHostPortInterrup"
      "tEventSource|IOInterruptEventSource|18|MAppleUSBHostPort|IOService|2|MIOUSBHostInterface|IOUSBInterface|17|M"
      "AppleUSBHostFrameworkInterfaceClient|AppleUSBHostFrameworkClient|5|MIOUSBHostDevice|IOUSBDevice|12|MIOUSBHos"
      "tIOSource|OSObject|1|MAppleUSBHostResourcesTypeC|AppleUSBHostResources|1|MAppleUSB20HostController|AppleUSBH"
      "ostController|0|MIOUSBHostPipe|IOUSBHostIOSource|1|MIOUSBHostStream|IOUSBHostIOSource|0|MIOUSBDevice|IOServi"
      "ce|1|MAppleUSBHostDMACommandPool|IOCommandPool|3|MAppleUSBHostDMACommand|IODMACommand|1|MAppleUSBHostBounced"
      "DMACommand|IODMACommand|11|MAppleUSBHostDARTDMACommand|AppleUSBHostDMACommand|68|MAppleUSBHostFrameworkDevic"
      "eClient|AppleUSBHostFrameworkClient|0|MAppleUSBHostControllerListElement|OSObject|0|MAppleUSBHostControllerI"
      "sochListElement|AppleUSBHostControllerListElement|0|MAppleUSBHostControllerIsochEndpoint|OSObject|0|MAppleUS"
      "BHostIORequestPool|AppleUSBRequestPool|18|MAppleUSBHostRequest|AppleUSBRequest|2|MAppleUSBIORequest|AppleUSB"
      "HostRequest|cd|MIOUSBDeviceUserClient|IOUserClient|1|MIOUSBDeviceUserClientV2|IOUSBDeviceUserClient|1|MIOUSB"
      "InterfaceUserClient|IOUSBDeviceUserClientV2|1|MIOUSBInterfaceUserClientV2|IOUSBInterfaceUserClient|1|MIOUSBI"
      "nterfaceUserClientV3|IOUSBInterfaceUserClientV2|1|MAppleUSBHostRequestCompleter|AppleUSBRequestCompleter|12|"
      "MAppleUSBHostDeviceIdler|OSObject|7|MAppleUSBHostBusCurrentPool|OSObject|1|MAppleUSBHostBusCurrentAllocator|"
      "OSObject|18|MAppleUSBHostBusCurrentClient|OSObject|1|MAppleUSBHostDMABufferMemoryDescriptor|IOBufferMemoryDe"
      "scriptor|35|MAppleUSBHostUserClient|IOUSBInterfaceUserClientV3|1|]^Ci14|" },
    { "com.apple.driver.usb.AppleEmbeddedUSBXHCIPCI", 222, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleEmbeddedUSBXHCIPCI|^FsKEXT|^3s1|^Gs1.0.0|^Ds/System/Libr"
      "ary/Extensions/IOUSBHostFamily.kext/Contents/PlugIns/AppleEmbeddedUSBXHCIPCI.kext|^Es/System/Library/Extensi"
      "ons/IOUSBHostFamily.kext/Contents/PlugIns/AppleEmbeddedUSBXHCIPCI.kext/Contents/MacOS/AppleEmbeddedUSBXHCIPC"
      "I|^4dV3H4DibgPbWrZlD9h6DsGw==|^5dV3H4DibgPbWrZlD9h6DsGw==|^HdBb8ZfWgk4ENejGpVEQO98ikMvVFy9gvQkEpPR95xbU8=|^6"
      "sPrimary|^7t^I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleEmbeddedPCIE|s1.0.0|=com.app"
      "le.driver.AppleEmbeddedUSBHost|s1.0.0|=com.apple.driver.usb.AppleSynopsysUSBXHCI|s1.0.0|=com.apple.driver.us"
      "b.AppleUSBCommon|s1.0|=com.apple.driver.usb.AppleUSBXHCI|s1.2|=com.apple.driver.usb.AppleUSBXHCIPCI|s1.2|=co"
      "m.apple.iokit.IOPCIFamily|s2.9|=com.apple.iokit.IOUSBHostFamily|s1.2|=com.apple.kpi.bsd|s8.0|=com.apple.kpi."
      "iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s16.5.0|=com.apple.kp"
      "i.unsupported|s8.0|}^8f^9f^:t^;t^<ide|^=l0|^>l0|^?i1ef8|^@i7ca0|^Ai1ef8|^J[i9|i8|i7|i6|i5|i3|i44|i45|idd|i8c"
      "|i41|i8d|i8b|i53|i1c|]^B[MAppleEmbeddedUSBXHCIFL1100Init|IOService|0|MAppleEmbeddedUSBXHCIFL1100|AppleUSBXHC"
      "IFL1100|0|MAppleEmbeddedUSBXHCIASMedia3142|AppleASMedia3142USBXHCI|1|]^Ci0|" },
    { "com.apple.driver.usb.AppleSynopsysUSB40XHCI", 142, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleSynopsysUSB40XHCI|^FsKEXT|^3s1|^Ds/System/Library/Extens"
      "ions/IOUSBHostFamily.kext/Contents/PlugIns/AppleSynopsysUSB40XHCI.kext|^Es/System/Library/Extensions/IOUSBHo"
      "stFamily.kext/Contents/PlugIns/AppleSynopsysUSB40XHCI.kext/Contents/MacOS/AppleSynopsysUSB40XHCI|^4dqf0G5V5y"
      "McSdRu/xvEzXeA==|^5dqf0G5V5yMcSdRu/xvEzXeA==|^HdBYwhoLGVGEOtyXSfmPnJt0kZfXYJpQUgyzRqJ6qONvk=|^6sPrimary|^7t^"
      "I{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleEmbeddedUSBHost|s1.0|=com.apple.driver.us"
      "b.AppleSynopsysUSBXHCI|s1.0|=com.apple.driver.usb.AppleUSBCommon|s1.0|=com.apple.driver.usb.AppleUSBXHCI|s1."
      "2|=com.apple.iokit.IOAccessoryManager|s1.0.0|=com.apple.iokit.IOPortFamily|s1.0|=com.apple.iokit.IOThunderbo"
      "ltFamily|s1.0.0|=com.apple.iokit.IOUSBHostFamily|s1.2|=com.apple.kpi.bsd|s15.0|=com.apple.kpi.iokit|s15.0|=c"
      "om.apple.kpi.libkern|s15.0|=com.apple.kpi.mach|s15.0|=com.apple.kpi.private|s16.5.0|=com.apple.kpi.unsupport"
      "ed|s15.0|}^8f^9f^:t^;t^<i8e|^=l0|^>l0|^?ifc59|^@i68fb0|^Aifc59|^J[i9|i8|i7|i6|i5|i3|i44|i5b|i43|i3d|i8c|i41|"
      "i8d|i8b|i1c|]^B[MAppleT6000USBXHCI|AppleT8103USBXHCI|0|MAppleT8142USBXHCI|AppleUSBXHCIARM|0|MAppleT8103USBXH"
      "CICommandRing|AppleSynopsysDRDUSBXHCICommandRing|0|MAppleT8142USBXHCICommandRing|AppleUSBXHCICommandRing|0|M"
      "AppleT8132USBXHCI|AppleUSBXHCIARM|0|MAppleT8132USBXHCICommandRing|AppleUSBXHCICommandRing|0|MAppleT8122USBXH"
      "CI|AppleUSBXHCIARM|0|MAppleT8103USB30XHCIPort|AppleUSB30XHCIARMPort|0|MAppleT6000USBXHCICommandRing|AppleSyn"
      "opsysDRDUSBXHCICommandRing|0|MAppleT8122USBXHCICommandRing|AppleUSBXHCICommandRing|0|MAppleT8112USBXHCIComma"
      "ndRing|AppleUSBXHCICommandRing|2|MAppleT8112USBXHCI|AppleUSBXHCIARM|2|MAppleT8103USBXHCI|AppleSynopsysDRDUSB"
      "XHCI|0|]^Ci0|" },
    { "com.apple.driver.usb.AppleSynopsysUSBXHCI", 141, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleSynopsysUSBXHCI|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library/E"
      "xtensions/IOUSBHostFamily.kext/Contents/PlugIns/AppleSynopsysUSBXHCI.kext|^Es/System/Library/Extensions/IOUS"
      "BHostFamily.kext/Contents/PlugIns/AppleSynopsysUSBXHCI.kext/Contents/MacOS/AppleSynopsysUSBXHCI|^4d64eqWlqJN"
      "6+CiJ2xd5zgvg==|^5d64eqWlqJN6+CiJ2xd5zgvg==|^HdTpOfnQHYlZTv6+OVIBGYpUZlfEODD5IlAfeJKynwV3c=|^6sPrimary|^7t^I"
      "{=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.AppleEmbeddedUSBHost|s1.0|=com.apple.driver.App"
      "leTypeCPhy|s1.0|=com.apple.driver.usb.AppleUSBCommon|s1.0|=com.apple.driver.usb.AppleUSBXHCI|s1.2|=com.apple"
      ".iokit.IOAccessoryManager|s1.0.0|=com.apple.iokit.IOPortFamily|s1.0|=com.apple.iokit.IOUSBHostFamily|s1.2|=c"
      "om.apple.kpi.bsd|s15.0|=com.apple.kpi.iokit|s15.0|=com.apple.kpi.libkern|s15.0|=com.apple.kpi.mach|s15.0|=co"
      "m.apple.kpi.private|s16.5.0|=com.apple.kpi.unsupported|s15.0|}^8f^9f^:t^;t^<i8d|^=l0|^>l0|^?ib590|^@i448c4|^"
      "Aib590|^J[i9|i8|i7|i6|i5|i3|i44|i43|i3d|i8c|i41|i6a|i8b|i1c|]^B[MAppleUSB20XHCIARMPort|AppleUSB20XHCITypeCPo"
      "rt|2|MAppleT8130USBXHCICommandRing|AppleUSBXHCICommandRing|0|MAppleUSBXHCIARM|AppleUSBXHCI|1|MAppleSynopsysD"
      "RDUSBXHCI|AppleUSBXHCIARM|0|MAppleSynopsysDRDUSBXHCICommandRing|AppleUSBXHCICommandRing|0|MAppleT8030USBXHCI"
      "|AppleT8101USBXHCI|0|MAppleT8101USB20XHCILightningPort|AppleUSB20XHCILightningPort|0|MAppleT8030USBXHCIComma"
      "ndRing|AppleSynopsysDRDUSBXHCICommandRing|0|MAppleT8027USBXHCI|AppleT8030USBXHCI|0|MAppleT8027USBXHCICommand"
      "Ring|AppleSynopsysDRDUSBXHCICommandRing|0|MAppleUSB30XHCIARMPort|AppleUSB30XHCITypeCPort|2|MAppleUSB20XHCILi"
      "ghtningPort|AppleUSB20XHCITypeCPort|0|MAppleT8101USBXHCI|AppleSynopsysDRDUSBXHCI|0|MAppleT8150USBXHCI|AppleU"
      "SBXHCIARM|0|MAppleUSBXHCIARMEndpointSoftRetry|AppleUSBXHCIEndpointSoftRetry|0|MAppleT8130USBXHCI|AppleUSBXHC"
      "IARM|0|MAppleT8140USBXHCI|AppleUSBXHCIARM|0|]^Ci2|" },
    { "com.apple.driver.usb.AppleUSBEHCI", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleUSBEHCI|^FsKEXT|^3s1.2|^Gs1.2|^Ds/System/Library/Extensi"
      "ons/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBEHCI.kext|^Es/System/Library/Extensions/IOUSBHostFamily.ke"
      "xt/Contents/PlugIns/AppleUSBEHCI.kext/Contents/MacOS/AppleUSBEHCI|^4dZhFcu+qPMgG6+MtgwYJX7Q==|^5dZhFcu+qPMgG"
      "6+MtgwYJX7Q==|^Hd8XogwhrkLxkSBbdNxZ8OpG6VO1lHp0o4AvLUGBkuWKw=|^6sPrimary|^7t^I{=com.apple.driver.usb.AppleUS"
      "BCommon|s1.0|=com.apple.iokit.IOUSBHostFamily|s1.2|=com.apple.kpi.bsd|s23.0.0|=com.apple.kpi.iokit|s23.0.0|="
      "com.apple.kpi.libkern|s23.0.0|=com.apple.kpi.mach|s23.0.0|=com.apple.kpi.private|s23.0.0|=com.apple.kpi.unsu"
      "pported|s23.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i8711|^@i2f598|^Ai8711|^Ci0|" },
    { "com.apple.driver.usb.AppleUSBEHCIPCI", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleUSBEHCIPCI|^FsKEXT|^3s1.2|^Gs1.2|^Ds/System/Library/Exte"
      "nsions/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBEHCIPCI.kext|^Es/System/Library/Extensions/IOUSBHostFam"
      "ily.kext/Contents/PlugIns/AppleUSBEHCIPCI.kext/Contents/MacOS/AppleUSBEHCIPCI|^4dBVDC4DKwPASAKQedCTnB+A==|^5"
      "dBVDC4DKwPASAKQedCTnB+A==|^HdkAYttpbRZKQGrxUVP0odEMfV8ecXLRlySHUYZ/xO5hM=|^6sPrimary|^7t^I{=com.apple.driver"
      ".usb.AppleUSBCommon|s1.0|=com.apple.driver.usb.AppleUSBEHCI|s1.2|=com.apple.iokit.IOPCIFamily|s2.9|=com.appl"
      "e.iokit.IOUSBHostFamily|s1.2|=com.apple.kpi.bsd|s23.0.0|=com.apple.kpi.iokit|s23.0.0|=com.apple.kpi.libkern|"
      "s23.0.0|=com.apple.kpi.mach|s23.0.0|=com.apple.kpi.private|s23.0.0|=com.apple.kpi.unsupported|s23.0.0|}^8f^9"
      "f^:t^;f^<i0|^=l0|^>l0|^?i1938|^@i5a64|^Ai1938|^Ci0|" },
    { "com.apple.driver.usb.AppleUSBHostBillboardDevice", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleUSBHostBillboardDevice|^FsKEXT|^3s1.0|^Ds/System/Library"
      "/Extensions/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBHostBillboardDevice.kext|^Es/System/Library/Extens"
      "ions/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBHostBillboardDevice.kext/Contents/MacOS/AppleUSBHostBillb"
      "oardDevice|^4dh9/vR6WDOzu9yi8r+a+XCg==|^5dh9/vR6WDOzu9yi8r+a+XCg==|^HdecEiK9zyESv1rrIgkZ3BdZxQiqxH5eAnhhTRne"
      "M8E9k=|^6sPrimary|^7t^I{=com.apple.driver.usb.AppleUSBCommon|s1.0|=com.apple.iokit.IOUSBHostFamily|s1.2|=com"
      ".apple.kpi.bsd|s23.0.0|=com.apple.kpi.iokit|s23.0.0|=com.apple.kpi.libkern|s23.0.0|=com.apple.kpi.mach|s23.0"
      ".0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?ib1d|^@i15a8|^Aib1d|^Ci0|" },
    { "com.apple.driver.usb.AppleUSBHostCompositeDevice", 137, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleUSBHostCompositeDevice|^FsKEXT|^3s1.2|^Gs1.0|^Ds/System/"
      "Library/Extensions/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBHostCompositeDevice.kext|^Es/System/Library"
      "/Extensions/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBHostCompositeDevice.kext/Contents/MacOS/AppleUSBHo"
      "stCompositeDevice|^4d0wPiD+j3OnGl8yrM7s1esQ==|^5d0wPiD+j3OnGl8yrM7s1esQ==|^Hd41hy7QO7ciTLIYcZdYV9c7FfucRZSeY"
      "wHdoTQPKpq1k=|^6sPrimary|^7t^I{=com.apple.driver.usb.AppleUSBCommon|s1.0|=com.apple.iokit.IOUSBHostFamily|s1"
      ".2|=com.apple.kpi.bsd|s23.0.0|=com.apple.kpi.iokit|s23.0.0|=com.apple.kpi.libkern|s23.0.0|=com.apple.kpi.mac"
      "h|s23.0.0|=com.apple.kpi.private|s23.0.0|}^8f^9f^:t^;t^<i89|^=l0|^>l0|^?ic61|^@i32b0|^Aic61|^J[i8|i7|i6|i5|i"
      "3|i44|i41|]^B[MAppleUSBHostCompositeDevice|IOService|5|MAppleUSBSortableConfigurationDescriptor|OSObject|5|M"
      "AppleUSBConfigurationDescriptorOrderedSet|OSOrderedSet|5|]^Ci3|" },
    { "com.apple.driver.usb.AppleUSBHostDeviceSupport", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleUSBHostDeviceSupport|^FsKEXT|^3s1.0|^Ds/System/Library/E"
      "xtensions/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBHostDeviceSupport.kext|^Es/System/Library/Extensions"
      "/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBHostDeviceSupport.kext/Contents/MacOS/AppleUSBHostDeviceSuppo"
      "rt|^4d1KbXqMjZOfCa1jeSSIFzog==|^5d1KbXqMjZOfCa1jeSSIFzog==|^HdIMSrjbxFz7R1nW5z4PE0/Mx3+jMLnJDW4kb16v5JgJQ=|^"
      "6sPrimary|^7t^I{=com.apple.driver.usb.AppleUSBCommon|s1.0|=com.apple.iokit.IOUSBHostFamily|s1.2|=com.apple.k"
      "pi.bsd|s23.0.0|=com.apple.kpi.iokit|s23.0.0|=com.apple.kpi.libkern|s23.0.0|=com.apple.kpi.mach|s23.0.0|=com."
      "apple.kpi.private|s23.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i753|^@i8cc|^Ai753|^Ci0|" },
    { "com.apple.driver.AppleUSBHostMergeProperties", 66, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleUSBHostMergeProperties|^FsKEXT|^3s1.2|^Gs1.0|^Ds/System/Libr"
      "ary/Extensions/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBHostMergeProperties.kext|^Es/System/Library/Ext"
      "ensions/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBHostMergeProperties.kext/Contents/MacOS/AppleUSBHostMe"
      "rgeProperties|^4dF4Llc+RhMTugwKNTLbq1+g==|^5dF4Llc+RhMTugwKNTLbq1+g==|^HdQFXr6wgXovQqxY6y0gYvnBIPD8amw9EMmtX"
      "f+FfXS1U=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s23.0.0|=com.apple.kpi.iokit|s23.0.0|=com.apple.kpi.libkern|s2"
      "3.0.0|=com.apple.kpi.private|s23.0.0|}^8f^9f^:t^;t^<i42|^=l0|^>l0|^?i6b1|^@ia78|^Ai6b1|^J[i8|i6|i5|i3|]^B[MA"
      "ppleUSBHostMergeProperties|IOProviderPropertyMerger|0|]^Ci3|" },
    { "com.apple.driver.usb.AppleUSBHostPacketFilter", 192, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleUSBHostPacketFilter|^FsKEXT|^3s1.0|^Gs1.0|^Ds/System/Lib"
      "rary/Extensions/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBHostPacketFilter.kext|^Es/System/Library/Exten"
      "sions/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBHostPacketFilter.kext/Contents/MacOS/AppleUSBHostPacketF"
      "ilter|^4dpayA2CJoNlqNb/GEzjfNVg==|^5dpayA2CJoNlqNb/GEzjfNVg==|^HdWuzHQtkAVIhI+ctxzVkc4gUIxx1Xj/OrnkHgzGh9BXk"
      "=|^6sPrimary|^7t^I{=com.apple.driver.usb.AppleUSBCommon|s1.0|=com.apple.iokit.IOUSBHostFamily|s1.2|=com.appl"
      "e.kpi.bsd|s23.0.0|=com.apple.kpi.iokit|s23.0.0|=com.apple.kpi.libkern|s23.0.0|=com.apple.kpi.mach|s23.0.0|=c"
      "om.apple.kpi.private|s23.0.0|=com.apple.kpi.unsupported|s23.0.0|}^8f^9f^:t^;t^<ic0|^=l0|^>l0|^?i11e9|^@i1c9c"
      "|^Ai11e9|^J[i9|i8|i7|i6|i5|i3|i44|i41|]^B[MAppleUSBHostPacketFilter|IOService|0|]^Ci0|" },
    { "com.apple.driver.usb.AppleUSBHostiOSDevice", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleUSBHostiOSDevice|^FsKEXT|^3s1.0|^Ds/System/Library/Exten"
      "sions/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBHostiOSDevice.kext|^Es/System/Library/Extensions/IOUSBHo"
      "stFamily.kext/Contents/PlugIns/AppleUSBHostiOSDevice.kext/Contents/MacOS/AppleUSBHostiOSDevice|^4dlXJx1ZHyPn"
      "Gk12jq7br5Ng==|^5dlXJx1ZHyPnGk12jq7br5Ng==|^Hd4MM1949+4waTOtvpLdNQs6KeVhNvqiWTewS4oFrNrGI=|^6sPrimary|^7t^I{"
      "=com.apple.driver.usb.AppleUSBCommon|s1.0|=com.apple.driver.usb.AppleUSBHostCompositeDevice|s1.2|=com.apple."
      "iokit.IOUSBHostFamily|s1.2|=com.apple.kpi.bsd|s23.0.0|=com.apple.kpi.iokit|s23.0.0|=com.apple.kpi.libkern|s2"
      "3.0.0|=com.apple.kpi.mach|s23.0.0|=com.apple.kpi.private|s23.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?idfa|^@i1984|"
      "^Aidfa|^Ci0|" },
    { "com.apple.driver.usb.AppleUSBHub", 138, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleUSBHub|^FsKEXT|^3s1.2|^Gs1.2|^Ds/System/Library/Extensio"
      "ns/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBHub.kext|^Es/System/Library/Extensions/IOUSBHostFamily.kext"
      "/Contents/PlugIns/AppleUSBHub.kext/Contents/MacOS/AppleUSBHub|^4dYByR0rVKNpK5f3sK8ul4dw==|^5dYByR0rVKNpK5f3s"
      "K8ul4dw==|^HdmC3Pfp/2uAvp25E9bpFy+tNM8EZEAB7xbJ6eemIFyZs=|^6sPrimary|^7t^I{=com.apple.driver.usb.AppleUSBCom"
      "mon|s1.0|=com.apple.iokit.IOUSBHostFamily|s1.2|=com.apple.kpi.bsd|s23.0.0|=com.apple.kpi.iokit|s23.0.0|=com."
      "apple.kpi.libkern|s23.0.0|=com.apple.kpi.mach|s23.0.0|}^8f^9f^:t^;t^<i8a|^=l0|^>l0|^?i4558|^@i1b9f8|^Ai4558|"
      "^J[i7|i6|i5|i3|i44|i41|]^B[MAppleUSB20HubPort|AppleUSBHubPort|10|MAppleUSB20Hub|AppleUSBHub|7|MAppleUSBHub|I"
      "OService|1|MAppleUSB30HubPort|AppleUSBHubPort|0|MAppleUSBHubPort|AppleUSBHostPort|1|MAppleUSB30Hub|AppleUSBH"
      "ub|0|MAppleUSB20CameraKitHub|AppleUSB20Hub|0|]^Ci1|" },
    { "com.apple.driver.AppleUSBMergeNub", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.AppleUSBMergeNub|^FsKEXT|^3s900.4.2|^Gs1.8|^Ds/System/Library/Ext"
      "ensions/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBMergeNub.kext|^Es/System/Library/Extensions/IOUSBHostF"
      "amily.kext/Contents/PlugIns/AppleUSBMergeNub.kext/Contents/MacOS/AppleUSBMergeNub|^4diYfOyi27M8ymap0239aq4w="
      "=|^5diYfOyi27M8ymap0239aq4w==|^HdbvCJvG3+gX73EvoiJCfBz/cctN+eckF3b8+U3EX+WGA=|^6sPrimary|^7t^I{=com.apple.dr"
      "iver.AppleUSBHostMergeProperties|s1.0|=com.apple.kpi.bsd|s23.0.0|=com.apple.kpi.iokit|s23.0.0|=com.apple.kpi"
      ".libkern|s23.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i611|^@i394|^Ai611|^Ci0|" },
    { "com.apple.driver.usb.AppleUSBRecoveryHost", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleUSBRecoveryHost|^FsKEXT|^3s1.2|^Ds/System/Library/Extens"
      "ions/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBRecoveryHost.kext|^Es/System/Library/Extensions/IOUSBHost"
      "Family.kext/Contents/PlugIns/AppleUSBRecoveryHost.kext/Contents/MacOS/AppleUSBRecoveryHost|^4dye3V3RB7OFG2R1"
      "a9QMzBwQ==|^5dye3V3RB7OFG2R1a9QMzBwQ==|^HdUo+5hDX2ciSfACmhZQfsxqW197FW0E8YcnPn2nmHaNM=|^6sPrimary|^7t^I{=com"
      ".apple.driver.usb.AppleUSBCommon|s1.0|=com.apple.iokit.IORSMFamily|s1.0|=com.apple.iokit.IOUSBHostFamily|s1."
      "2|=com.apple.kpi.bsd|s23.0.0|=com.apple.kpi.iokit|s23.0.0|=com.apple.kpi.libkern|s23.0.0|=com.apple.kpi.mach"
      "|s23.0.0|=com.apple.kpi.private|s23.0.0|=com.apple.kpi.unsupported|s23.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i1c"
      "22|^@ia94c|^Ai1c22|^Ci0|" },
    { "com.apple.driver.usb.AppleUSBUserHCI", 80, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleUSBUserHCI|^FsKEXT|^3s1|^Ds/System/Library/Extensions/IO"
      "USBHostFamily.kext/Contents/PlugIns/AppleUSBUserHCI.kext|^Es/System/Library/Extensions/IOUSBHostFamily.kext/"
      "Contents/PlugIns/AppleUSBUserHCI.kext/Contents/MacOS/AppleUSBUserHCI|^4dqNio3YT2MqOvrEuudGf/Mw==|^5dqNio3YT2"
      "MqOvrEuudGf/Mw==|^HdCZ+cGBa5fgzZGqV/vbwq94EZG1+/cG8OD2x9opFHXMk=|^6sPrimary|^7t^I{=com.apple.driver.usb.Appl"
      "eUSBCommon|s1.0|=com.apple.iokit.IOUSBHostFamily|s1.2|=com.apple.kpi.bsd|s23.0.0|=com.apple.kpi.iokit|s23.0."
      "0|=com.apple.kpi.libkern|s23.0.0|=com.apple.kpi.mach|s23.0.0|=com.apple.kpi.private|s23.0.0|}^8f^9f^:t^;t^<i"
      "50|^=l0|^>l0|^?i4028|^@i1854c|^Ai4028|^J[i8|i7|i6|i5|i3|i44|i41|]^B[MAppleUSBUserHCI|AppleUSBHostController|"
      "0|MAppleUSBUserHCITransferStructPool|OSObject|0|MAppleUSBUserHCIRequest|AppleUSBHostRequest|0|MAppleUSBUserH"
      "CIRequestPool|AppleUSBRequestPool|0|MAppleUSBUserHCIUserClient|IOUserClient|0|MAppleUSBUserHCIResources|IOSe"
      "rvice|1|MAppleUSBUserHCIPipe|IOUSBHostPipe|0|MAppleUSBUserHCITransferQueue|OSObject|0|MAppleUSBUserHCIIsochr"
      "onousTransferQueue|AppleUSBUserHCITransferQueue|0|MAppleUSBUserHCIPort|AppleUSBHostPort|0|MAppleUSBUserHCICo"
      "mmandQueue|OSObject|0|MAppleUSBUserHCIDevice|OSObject|0|]^Ci0|" },
    { "com.apple.driver.usb.AppleUSBVHCI", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleUSBVHCI|^FsKEXT|^3s1.2|^Gs1.2|^Ds/System/Library/Extensi"
      "ons/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBVHCI.kext|^Es/System/Library/Extensions/IOUSBHostFamily.ke"
      "xt/Contents/PlugIns/AppleUSBVHCI.kext/Contents/MacOS/AppleUSBVHCI|^4dNsBfUy7wNkqhF5R/UMxdsg==|^5dNsBfUy7wNkq"
      "hF5R/UMxdsg==|^Hd8df2byyGQiCEWRuJJMd0KHznQWUsYpLOSY52UhX2Nws=|^6sPrimary|^7t^I{=com.apple.driver.usb.AppleUS"
      "BCommon|s1.0|=com.apple.driver.usb.AppleUSBVHCICommon|s1.0|=com.apple.iokit.IOUSBHostFamily|s1.2|=com.apple."
      "kpi.bsd|s23.0.0|=com.apple.kpi.iokit|s23.0.0|=com.apple.kpi.libkern|s23.0.0|=com.apple.kpi.mach|s23.0.0|=com"
      ".apple.kpi.private|s23.0.0|=com.apple.kpi.unsupported|s23.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i4870|^@i199ac|^"
      "Ai4870|^Ci0|" },
    { "com.apple.driver.usb.AppleUSBVHCIRSM", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleUSBVHCIRSM|^FsKEXT|^3s1.2|^Gs1.2|^Ds/System/Library/Exte"
      "nsions/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBVHCIRSM.kext|^Es/System/Library/Extensions/IOUSBHostFam"
      "ily.kext/Contents/PlugIns/AppleUSBVHCIRSM.kext/Contents/MacOS/AppleUSBVHCIRSM|^4dGAbe9nGEOcGoTa06EmCWFg==|^5"
      "dGAbe9nGEOcGoTa06EmCWFg==|^Hd35vApRarU6aMInz19JllXTZHEWiGK7E5CNp9tUxdf6w=|^6sPrimary|^7t^I{=com.apple.driver"
      ".usb.AppleUSBCommon|s1.0|=com.apple.driver.usb.AppleUSBVHCI|s1.2|=com.apple.driver.usb.AppleUSBVHCICommon|s1"
      ".0|=com.apple.driver.usb.AppleUSBVHCICommonRSM|s1.0|=com.apple.iokit.IORSMFamily|s1.0|=com.apple.iokit.IOUSB"
      "HostFamily|s1.2|=com.apple.kpi.bsd|s23.0.0|=com.apple.kpi.iokit|s23.0.0|=com.apple.kpi.libkern|s23.0.0|=com."
      "apple.kpi.mach|s23.0.0|=com.apple.kpi.private|s23.0.0|=com.apple.kpi.unsupported|s23.0.0|}^8f^9f^:t^;f^<i0|^"
      "=l0|^>l0|^?i12bd|^@i2108|^Ai12bd|^Ci0|" },
    { "com.apple.driver.usb.AppleUSBXHCI", 140, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleUSBXHCI|^FsKEXT|^3s1.2|^Gs1.2|^Ds/System/Library/Extensi"
      "ons/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBXHCI.kext|^Es/System/Library/Extensions/IOUSBHostFamily.ke"
      "xt/Contents/PlugIns/AppleUSBXHCI.kext/Contents/MacOS/AppleUSBXHCI|^4dMFqM8LZDMFWUVGLmc0Tekg==|^5dMFqM8LZDMFW"
      "UVGLmc0Tekg==|^Hd0+9DIz31d/Oz5Ms7kCb6D1czlTC8f6J8BtdCJjIUNXQ=|^6sPrimary|^7t^I{=com.apple.driver.AppleARMPla"
      "tform|s1.0|=com.apple.driver.usb.AppleUSBCommon|s1.0|=com.apple.iokit.IOAccessoryManager|s1.0|=com.apple.iok"
      "it.IOPortFamily|s1.0|=com.apple.iokit.IOUSBHostFamily|s1.2|=com.apple.kpi.bsd|s23.0.0|=com.apple.kpi.iokit|s"
      "23.0.0|=com.apple.kpi.libkern|s23.0.0|=com.apple.kpi.mach|s23.0.0|=com.apple.kpi.private|s23.0.0|=com.apple."
      "kpi.unsupported|s23.0.0|}^8f^9f^:t^;t^<i8c|^=l0|^>l0|^?iaf44|^@i49da8|^Aiaf44|^J[i9|i8|i7|i6|i5|i3|i44|i43|i"
      "3d|i41|i1c|]^B[MAppleUSB20XHCITypeCPort|AppleUSB20XHCIPort|1|MAppleUSBXHCIRequestPool|AppleUSBRequestPool|4|"
      "MAppleUSBXHCIRequest|AppleUSBHostRequest|38|MAppleUSBXHCI|AppleUSBHostController|2|MAppleUSBXHCIInterrupter|"
      "OSObject|9|MAppleUSBXHCIInterrupterMSI|AppleUSBXHCIInterrupter|8|MAppleUSBXHCITransferRing|OSObject|16|MAppl"
      "eUSBXHCIIsochronousTransferRing|AppleUSBXHCITransferRing|3|MAppleUSBXHCIIsochronousRequestPool|AppleUSBXHCIR"
      "equestPool|3|MAppleUSBXHCIIsochronousRequest|AppleUSBXHCIRequest|60|MAppleUSBXHCICommandRing|OSObject|2|MApp"
      "leUSBXHCIPort|AppleUSBHostPort|2|MAppleUSB20XHCIPort|AppleUSBXHCIPort|3|MAppleUSBXHCITDPool|OSObject|3|MAppl"
      "eUSB30XHCITypeCPort|AppleUSB30XHCIPort|1|MAppleUSBXHCIStream|IOUSBHostStream|0|MAppleUSBXHCIEndpoint|OSObjec"
      "t|16|MAppleUSBXHCIIsochronousEndpoint|AppleUSBXHCIEndpoint|3|MAppleUSBXHCIStreamingEndpoint|AppleUSBXHCIEndp"
      "oint|0|MAppleUSBXHCIEndpointSoftRetry|AppleUSBXHCIEndpoint|0|MAppleUSB30XHCIPort|AppleUSBXHCIPort|3|MAppleUS"
      "BXHCIDevice|OSObject|2|MAppleUSBXHCIPipe|IOUSBHostPipe|1d|MAppleUSBXHCISparseRequestPool|AppleUSBXHCIRequest"
      "Pool|0|MAppleUSBXHCISparseRequest|AppleUSBXHCIRequest|0|]^Ci4|" },
    { "com.apple.driver.usb.AppleUSBXHCIPCI", 221, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.AppleUSBXHCIPCI|^FsKEXT|^3s1.2|^Gs1.2|^Ds/System/Library/Exte"
      "nsions/IOUSBHostFamily.kext/Contents/PlugIns/AppleUSBXHCIPCI.kext|^Es/System/Library/Extensions/IOUSBHostFam"
      "ily.kext/Contents/PlugIns/AppleUSBXHCIPCI.kext/Contents/MacOS/AppleUSBXHCIPCI|^4dNTglJsHjNtCvKR2iZgVL4w==|^5"
      "dNTglJsHjNtCvKR2iZgVL4w==|^HdhFpVfAxhcGIV+Cjea8UHJqUQ1OYdAvYrwPtTc/4Uhu8=|^6sPrimary|^7t^I{=com.apple.driver"
      ".AppleARMPlatform|s1.0|=com.apple.driver.usb.AppleUSBCommon|s1.0|=com.apple.driver.usb.AppleUSBXHCI|s1.2|=co"
      "m.apple.iokit.IOPCIFamily|s2.9|=com.apple.iokit.IOUSBHostFamily|s1.2|=com.apple.kpi.bsd|s23.0.0|=com.apple.k"
      "pi.iokit|s23.0.0|=com.apple.kpi.libkern|s23.0.0|=com.apple.kpi.mach|s23.0.0|=com.apple.kpi.private|s23.0.0|="
      "com.apple.kpi.unsupported|s23.0.0|}^8f^9f^:t^;t^<idd|^=l0|^>l0|^?i4df0|^@i1c894|^Ai4df0|^J[i9|i8|i7|i6|i5|i3"
      "|i44|i45|i8c|i41|i1c|]^B[MAppleIntelUSBXHCICommandRing|AppleUSBXHCICommandRing|0|MAppleIntelUSBXHCI|AppleUSB"
      "XHCIPCI|0|MAppleASMediaUSBXHCI|AppleUSBXHCIPCI|1|MAppleUSBXHCIPCI|AppleUSBXHCI|1|MAppleUSBXHCIFL1100CommandR"
      "ing|AppleUSBXHCIParkingCommandRing|0|MAppleUSBXHCIFL1100|AppleUSBXHCIPCI|0|MAppleASMediaUSBXHCIStreamingEndp"
      "oint|AppleUSBXHCIStreamingEndpoint|0|MAppleASMediaUSBXHCIDevice|AppleUSBXHCIDevice|6|MAppleASMedia1042USBXHC"
      "ICommandRing|AppleUSBXHCICommandRing|0|MAppleASMedia1042USBXHCI|AppleASMediaUSBXHCI|0|MAppleASMediaUSBXHCIIs"
      "ochronousRequestPool|AppleUSBXHCIIsochronousRequestPool|1|MAppleASMediaUSBXHCIIsochronousRequest|AppleUSBXHC"
      "IIsochronousRequest|14|MAppleUSBXHCITR|AppleIntelUSBXHCI|0|MAppleASMedia3142USBXHCI|AppleASMediaUSBXHCI|1|MA"
      "ppleASMedia3142USBXHCIUserClient|IOUserClient|0|MAppleUSBXHCIAR|AppleIntelUSBXHCI|0|MAppleUSBXHCIParkingComm"
      "andRing|AppleUSBXHCICommandRing|0|MAppleAMDUSBXHCIPCI|IOService|0|MAppleUSBXHCIARRequestPool|AppleUSBXHCIReq"
      "uestPool|0|MAppleUSBXHCIARRequest|AppleUSBXHCIRequest|0|MAppleUSBXHCIARIsochronousRequestPool|AppleUSBXHCIIs"
      "ochronousRequestPool|0|MAppleUSBXHCIARIsochronousRequest|AppleUSBXHCIIsochronousRequest|0|MAppleUSB30XHCICar"
      "dReaderPort|AppleUSB30XHCIPort|0|]^Ci1|" },
    { "com.apple.driver.usb.IOUSBHostHIDDevice", 236, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.usb.IOUSBHostHIDDevice|^FsKEXT|^3s1.2|^Gs1.0|^Ds/System/Library/E"
      "xtensions/IOUSBHostFamily.kext/Contents/PlugIns/IOUSBHostHIDDevice.kext|^Es/System/Library/Extensions/IOUSBH"
      "ostFamily.kext/Contents/PlugIns/IOUSBHostHIDDevice.kext/Contents/MacOS/IOUSBHostHIDDevice|^4d/dYv5czuMeGTCRA"
      "XARlx2A==|^5d/dYv5czuMeGTCRAXARlx2A==|^HdzaYSVfxiGvZbss4eG/KJpweJwtk7A/oOJNUDDD9iuew=|^6sPrimary|^7t^I{=com."
      "apple.driver.usb.AppleUSBCommon|s1.0|=com.apple.iokit.IOHIDFamily|s2.0|=com.apple.iokit.IOUSBHostFamily|s1.2"
      "|=com.apple.kpi.bsd|s23.0.0|=com.apple.kpi.iokit|s23.0.0|=com.apple.kpi.libkern|s23.0.0|=com.apple.kpi.mach|"
      "s23.0.0|}^8f^9f^:t^;t^<iec|^=l0|^>l0|^?i1a9b|^@i7514|^Ai1a9b|^J[i7|i6|i5|i3|i44|i26|i41|]^B[MAppleUSBHostBul"
      "kHIDDevice|IOUSBHostHIDDevice|0|MIOUSBHostHIDDevice|IOHIDDevice|0|]^Ci0|" },
    { "com.apple.iokit.IOUSBMassStorageDriver", 70, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOUSBMassStorageDriver|^FsKEXT|^3s280|^Gs1.0.0|^Ds/System/Library/"
      "Extensions/IOUSBMassStorageDriver.kext|^Es/System/Library/Extensions/IOUSBMassStorageDriver.kext/Contents/Ma"
      "cOS/IOUSBMassStorageDriver|^4dXH3njJXVNw2gMDwRD4SgcA==|^5dXH3njJXVNw2gMDwRD4SgcA==|^HdPxZD3OzD0ByjqQot0bDEnJ"
      "acyqFVEqKUShkwJEno40E=|^6sPrimary|^7t^I{=com.apple.iokit.IOPCIFamily|s1.0.1|=com.apple.iokit.IOSCSIArchitect"
      "ureModelFamily|s1.0.0|=com.apple.iokit.IOStorageFamily|s1.0.0|=com.apple.iokit.IOUSBHostFamily|s1.0.1|=com.a"
      "pple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|=co"
      "m.apple.kpi.private|s9.0.0|}^8f^9f^:t^;t^<i46|^=l0|^>l0|^?i36ee|^@i27680|^Ai36ee|^J[i8|i7|i6|i5|i3|i44|i16|i"
      "39|i45|]^B[MIOUSBMassStorageResource|IOService|1|MIOUSBMassStorageDriverNub|IOService|1|MIOUSBMassStorageUFI"
      "Driver|IOUSBMassStorageCBIDriver|0|MIOUSBMassStorageInterfaceNub|IOService|1|MIOUSBMassStorageDriverUFIStora"
      "geServices|IOBlockStorageDevice|0|MIOUSBMassStorageDriverUFIDevice|IOSCSIPrimaryCommandsDevice|0|MIOUSBMassS"
      "torageDriver|IOSCSIProtocolServices|1|MIOUSBMassStorageCBIDriverNub|IOUSBMassStorageDriverNub|0|MIOUSBMassSt"
      "orageResourceUserClient|IOUserClient|0|MIOUSBMassStorageDriverRequestTimer|IOTimerEventSource|0|MIOUSBMassSt"
      "orageUFIDriverNub|IOUSBMassStorageCBIDriverNub|0|MIOUSBMassStorageCBIDriver|IOUSBMassStorageDriver|0|MIOUSBM"
      "assStorageUASDriver|IOSCSIProtocolServices|0|MIOUSBMassStorageUASDriverCommand|IOCommand|0|]^Ci2|" },
    { "com.apple.iokit.IOUserEthernet", 81, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOUserEthernet|^FsKEXT|^3s1.0.1|^Ds/System/Library/Extensions/IOUs"
      "erEthernet.kext|^Es/System/Library/Extensions/IOUserEthernet.kext/Contents/MacOS/IOUserEthernet|^4d/P4bGNdMO"
      "vytGfsV7H2hyQ==|^5d/P4bGNdMOvytGfsV7H2hyQ==|^Hd4jLj7qM7kumaRnPrgASufCSyWpKc4gZOA/Je95WDd60=|^6sPrimary|^7t^I"
      "{=com.apple.driver.AppleMobileFileIntegrity|s1.0.2|=com.apple.iokit.IONetworkingFamily|s1.6.1|=com.apple.kpi"
      ".bsd|s8.0.0|=com.apple.kpi.iokit|s8.0.0|=com.apple.kpi.libkern|s8.0.0|=com.apple.kpi.mach|s8.0.0|=com.apple."
      "kpi.private|s8.0.0|}^8f^9f^:t^;t^<i51|^=l0|^>l0|^?i1301|^@i5894|^Ai1301|^J[i8|i7|i6|i5|i3|i32|i14|]^B[MIOUse"
      "rEthernetResourceUserClient|IOUserClient|0|MIOUserEthernetResource|IOService|1|MIOUserEthernetController|IOE"
      "thernetController|0|MIOUserEthernetInterface|IOEthernetInterface|0|]^Ci0|" },
    { "com.apple.driver.driverkit.serial", 242, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.driverkit.serial|^FsKEXT|^3s6.0.0|^Gs5.0|^Ds/System/Library/Exten"
      "sions/IOUserSerial.kext|^Es/System/Library/Extensions/IOUserSerial.kext/Contents/MacOS/IOUserSerial|^4dzQ+sk"
      "i+LN7er6g5GZlFWag==|^5dzQ+ski+LN7er6g5GZlFWag==|^Hds1vQyJfoehoMIdXFWbqUWFzZemBG5XGyNm7hkHTX6mc=|^6sPrimary|^"
      "7t^I{=com.apple.iokit.IOSerialFamily|s11.0|=com.apple.kpi.bsd|s19.0.0|=com.apple.kpi.iokit|s19.0.0|=com.appl"
      "e.kpi.libkern|s19.0.0|=com.apple.kpi.mach|s19.0.0|}^8f^9f^:t^;t^<if2|^=l0|^>l0|^?i9da|^@i61a8|^Ai9da|^J[i7|i"
      "6|i5|i3|i3b|]^B[MIOUserSerial|IOSerialStreamSync|1|MIOUserSerialUserClient|IOUserClient|0|]^Ci0|" },
    { "com.apple.iokit.IOVideoFamily", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.iokit.IOVideoFamily|^FsKEXT|^3s1.2.1|^Gs1.0|^Ds/System/Library/Extension"
      "s/IOVideoFamily.kext|^Es/System/Library/Extensions/IOVideoFamily.kext/Contents/MacOS/IOVideoFamily|^4ddVzRNR"
      "7WM+iwtUyErX+jbw==|^5ddVzRNR7WM+iwtUyErX+jbw==|^HdAMtC/RsQlVabJ9vVCeITS46g9VBI9Hqin8cpM1EC4sM=|^6sPrimary|^7"
      "t^I{=com.apple.iokit.IOStreamFamily|s1.0|=com.apple.kpi.iokit|s9.0|=com.apple.kpi.libkern|s9.0|=com.apple.kp"
      "i.mach|s9.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i808|^@i45e4|^Ai808|^Ci0|" },
    { "com.apple.kec.InvalidateHmac", 13, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.kec.InvalidateHmac|^FsKEXT|^3s1|^Ds/System/Library/Extensions/Invalidate"
      "Hmac.kext|^Es/System/Library/Extensions/InvalidateHmac.kext/Contents/MacOS/InvalidateHmac|^4dd66yoHKCOTeKceJ"
      "0r83eDg==|^5dd66yoHKCOTeKceJ0r83eDg==|^HdlU6he5KxvbGLo/m/ugD554jA3UnugjeZwPx+el6vZYE=|^6sPrimary|^7t^I{=com."
      "apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple.kpi.private|s8.0|=com.a"
      "pple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<id|^=l0|^>l0|^?if58|^@i11e0|^Aif58|^J[i9|i8|i7|i6|i5|]^Ci0|" },
    { "com.apple.nke.l2tp", 202, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.nke.l2tp|^FsKEXT|^3s1.9|^Ds/System/Library/Extensions/L2TP.kext|^Es/Syst"
      "em/Library/Extensions/L2TP.kext/Contents/MacOS/L2TP|^4d+KOJt8fWN4Cc589VkcoK0Q==|^5d+KOJt8fWN4Cc589VkcoK0Q==|"
      "^HdkCl5843SGRhiJCaqBjg5t6M+WH3JTKthdT1TL8oFjUI=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s8.0.0b1|=com.apple.kpi."
      "iokit|s8.0.0b1|=com.apple.kpi.libkern|s8.0.0b1|=com.apple.kpi.mach|s8.0.0b1|=com.apple.kpi.private|s10.0.0d1"
      "|=com.apple.kpi.unsupported|s8.0.0b1|=com.apple.nke.ppp|s1.8|}^8f^9f^:t^;t^<ica|^=l0|^>l0|^?i1108|^@i3f54|^A"
      "i1108|^J[ic9|i9|i8|i7|i6|i5|i3|]^Ci0|" },
    { "com.apple.kec.Libm", 14, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.kec.Libm|^FsKEXT|^3s1|^Gs1.0.0d0|^Ds/System/Library/Extensions/Libm.kext"
      "|^Es/System/Library/Extensions/Libm.kext/Contents/MacOS/Libm|^4dQgxtvvjwOeqGvuWOgABRVg==|^5dQgxtvvjwOeqGvuWO"
      "gABRVg==|^HdJgEyxtnhf4cdre67xEbe22zPHaLZb9L58TMj/di565o=|^6sPrimary|^7t^I{=com.apple.kpi.libkern|s8.0.0d0|}^"
      "8f^9f^:t^;t^<ie|^=l0|^>l0|^?i7078|^@i3998|^Ai7078|^J[i6|]^Ci6|" },
    { "com.apple.nke.ppp", 201, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.nke.ppp|^FsKEXT|^3s1.9|^Gs1.1|^Ds/System/Library/Extensions/PPP.kext|^Es"
      "/System/Library/Extensions/PPP.kext/Contents/MacOS/PPP|^4dCr2FagPqMMeZUQfaDaD3nw==|^5dCr2FagPqMMeZUQfaDaD3nw"
      "==|^HdxlaKSWkISpBQvdBWZ4uPjhOW5eJ4qM+nOF7tVYE7z1s=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s8.0.0b1|=com.apple.k"
      "pi.iokit|s8.0.0b1|=com.apple.kpi.libkern|s8.0.0b1|=com.apple.kpi.mach|s8.0.0b1|=com.apple.kpi.private|s10.0."
      "0d1|=com.apple.kpi.unsupported|s8.0.0b1|}^8f^9f^:t^;t^<ic9|^=l0|^>l0|^?i2170|^@i7444|^Ai2170|^J[i9|i8|i7|i6|"
      "i5|i3|]^Ci1|" },
    { "com.apple.nke.pppoe", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.nke.pppoe|^FsKEXT|^3s1.9|^Ds/System/Library/Extensions/PPPoE.kext|^Es/Sy"
      "stem/Library/Extensions/PPPoE.kext/Contents/MacOS/PPPoE|^4d3gGR6MjON22IONY/mL9VMg==|^5d3gGR6MjON22IONY/mL9VM"
      "g==|^HdNGPjE9Y0DZdayJjZIKFz4lcNcW+9GxhSDg4FwARyfEg=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s8.0.0b1|=com.apple."
      "kpi.iokit|s8.0.0b1|=com.apple.kpi.libkern|s8.0.0b1|=com.apple.kpi.mach|s8.0.0b1|=com.apple.kpi.private|s10.0"
      ".0d1|=com.apple.kpi.unsupported|s8.0.0b1|=com.apple.nke.ppp|s1.8|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?if59|^@i39a0|"
      "^Aif59|^Ci0|" },
    { "com.apple.security.quarantine", 24, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.security.quarantine|^FsKEXT|^3s4|^Gs1.0.0d1|^Ds/System/Library/Extension"
      "s/Quarantine.kext|^Es/System/Library/Extensions/Quarantine.kext/Contents/MacOS/Quarantine|^4dJhXfelbjNs2CGEp"
      "aa7RLtQ==|^5dJhXfelbjNs2CGEpaa7RLtQ==|^HdXS3LSsr1gX9f35ZMgr/DPkd1RFcVWXwglbwgEZ/YMws=|^6sPrimary|^7t^I{=com."
      "apple.kext.AppleMatch|s1.0.0d1|=com.apple.kpi.bsd|s10.0.0d2|=com.apple.kpi.dsep|s10.0.0d2|=com.apple.kpi.iok"
      "it|s7.0|=com.apple.kpi.libkern|s10.0.0d2|=com.apple.kpi.mach|s10.0.0d2|=com.apple.kpi.private|s10.0.0d2|=com"
      ".apple.kpi.unsupported|s10.0.0d2|=com.apple.security.sandbox|s1.0.0d1|}^8f^9f^:t^;t^<i18|^=l0|^>l0|^?if91|^@"
      "i8d9c|^Aif91|^J[i17|i9|i8|i7|i6|i5|i4|i3|i15|]^Ci2|" },
    { "com.apple.driver.RTBuddy", 48, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.RTBuddy|^FsKEXT|^3s1.0.0|^Gs1.0.0|^Ds/System/Library/Extensions/R"
      "TBuddy.kext|^Es/System/Library/Extensions/RTBuddy.kext/Contents/MacOS/RTBuddy|^4dhPKH+ZPJMFCmaDZqkGp7Fw==|^5"
      "dhPKH+ZPJMFCmaDZqkGp7Fw==|^Hds7/D8/WSK3yLrKQF+NCjh4SV4dzZVuLFR00OIvtwtDg=|^6sPrimary|^7t^I{=com.apple.driver"
      ".AppleA7IOP|s1.0|=com.apple.driver.AppleARMPlatform|s1.0.0|=com.apple.driver.IOSlaveProcessor|s1.0.0|=com.ap"
      "ple.iokit.CoreAnalyticsFamily|s1.0|=com.apple.iokit.IOReportFamily|s1.0|=com.apple.kec.corecrypto|s1.0|=com."
      "apple.kpi.bsd|s8.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|=com.apple.kpi.mach|s8.0|=com.apple"
      ".kpi.private|s8.0|=com.apple.kpi.unsupported|s8.0|}^8f^9f^:t^;t^<i30|^=l0|^>l0|^?iaa00|^@i44bbc|^Aiaa00|^J[i"
      "9|i8|i7|i6|i5|i3|ia|i1a|i13|i28|i1c|i29|]^B[MRTBuddyOSLogEndpoint|RTBuddyEndpoint|3|MRTBuddyVisibleMemoryImp"
      "l|RTBuddyVisibleMemory|1a|MRTBuddyRegisterFrameDecoder|RTBuddyCrashlogSectionDecoder|a|MRTBuddyRtkitDecoder|"
      "RTBuddyCrashlogSectionDecoder|a|MRTBuddyStringDecoder|RTBuddyCrashlogSectionDecoder|a|MRTBuddyVersionDecoder"
      "|RTBuddyCrashlogSectionDecoder|a|MRTBuddyProductVersionDecoder|RTBuddyCrashlogSectionDecoder|a|MRTBuddyHexDe"
      "coder|RTBuddyCrashlogSectionDecoder|c|MRTBuddyAutoBKPDecoder|RTBuddyHexDecoder|a|MRTBuddyUnknownDecoder|RTBu"
      "ddyHexDecoder|a|MRTBuddyMailboxDecoder|RTBuddyCrashlogSectionDecoder|a|MRTBuddyCoredumpDecoder|RTBuddyCrashl"
      "ogSectionDecoder|a|MRTBuddyCallStackDecoder|RTBuddyCrashlogSectionDecoder|a|MRTBuddyTimeDecoder|RTBuddyCrash"
      "logSectionDecoder|a|MRTBuddyStatisticsDecoder|RTBuddyCrashlogSectionDecoder|a|MRTBuddyHeapDecoder|RTBuddyCra"
      "shlogSectionDecoder|a|MRTBuddyAscDecoder|RTBuddyCrashlogSectionDecoder|a|MRTBuddyScmDecoder|RTBuddyCrashlogS"
      "ectionDecoder|a|MRTBuddySmbDecoder|RTBuddyCrashlogSectionDecoder|a|MRTBuddyNvramDecoder|RTBuddyCrashlogSecti"
      "onDecoder|a|MRTBuddyCoredumpMap|OSObject|8|MRTBuddyCoredumpMapEntry|OSObject|4e|MRTBuddyPatchBay|OSObject|1|"
      "MRTBuddyRoute|OSObject|1|MRTBuddy64|RTBuddy|0|MRTBuddyARG|RTBuddy|0|MRTBuddySlaveMemory|OSObject|3|MRTBuddyS"
      "laveBuffer|RTBuddySlaveMemory|1|MRTBuddyVisibleSlaveBuffer|RTBuddySlaveMemory|1a|MRTBuddySlaveMemoryDescript"
      "or|RTBuddySlaveMemory|a|MRTBuddyRemoteSlaveMemoryDescriptor|RTBuddySlaveMemoryDescriptor|0|MRTBuddyNativeSla"
      "veMemoryDescriptor|IOSlaveMemory|0|MRTBuddyFirmwareService|IOService|3|MRTBKeyObjectPair|OSObject|175|MRTBud"
      "dyFirmwareBundle|OSObject|0|MRTBuddyCL4Coredump|OSObject|0|MRTBuddySegment|OSObject|6c|MRTBuddySavedSegment|"
      "OSObject|0|MRTBuddySegmentSlice|OSObject|0|MRTBuddyOSLogSegmentSlice|RTBuddySegmentSlice|0|MRTBuddyCoreAnaly"
      "ticsEndpoint|RTBuddyBuiltinEndpoint|0|MRTBuddyRouteAdaptor|RTBuddyRoute|a|MRTBuddyCoprocDrivenCoredump|RTBud"
      "dyCoredump|0|MRTBuddyCrashlogSectionDecoder|OSObject|10|MRTBuddyRouteProvider|IOService|0|MRTBuddy|IOSlavePr"
      "ocessor|a|MRTBuddyEndpoint|IOSlaveEndpoint|44|MRTBuddyEndpointService|IOService|30|MRTBuddyIOReportingEndpoi"
      "nt|RTBuddyBuiltinEndpoint|7|MRTBuddyService|IOService|a|MRTBuddySlaveMemoryBuffer|IOSlaveMemoryBuffer|34|MRT"
      "BuddyCrashlogEndpoint|RTBuddyBuiltinEndpoint|8|MRTBuddyFirmware|IOSlaveFirmware|8|MRTBuddyManagementEndpoint"
      "|RTBuddyEndpoint|8|MRTBuddyCoredump|OSObject|5|MRTBuddyCrashlogDecoder|OSObject|a|MRTBuddyVisibleMemory|OSOb"
      "ject|1|MRTBuddyRouteOnly|RTBuddy|0|MRTBuddyUserClient|IOUserClient|0|MRTBuddySyslogEndpoint|RTBuddyEndpoint|"
      "7|MRTBuddyEndpointPSEventSource|IOEventSource|a|MRTBuddyKdebugEndpoint|RTBuddyEndpoint|6|MRTBuddyBinaryLogHa"
      "ndler|OSObject|a|MRTBuddyBinaryLogSourceInfo|OSObject|1|MRTBuddyBinaryLogEntryHandler|OSObject|5|MRTBuddyBin"
      "aryLogEntryHandlerOSLog|RTBuddyBinaryLogEntryHandler|3|MRTBuddyBinaryLogEntryHandlerTraceKit|RTBuddyBinaryLo"
      "gEntryHandler|3|MRTBuddyBinaryLogEntryHandlerSysLog|RTBuddyBinaryLogEntryHandler|3|MRTBuddyTraceKitEndpoint|"
      "RTBuddyBuiltinEndpoint|1|MRTBuddyTraceKitSession|OSObject|1|MRTBuddyTraceChunkEncoder|OSObject|3|MRTBuddyTra"
      "ceDataEncoder|OSObject|1|MRTBuddyTraceKitMessageEncoder|RTBuddyTraceDataEncoder|9|MRTBuddyBuiltinEndpoint|IO"
      "Service|3|MRTBuddyEntropyEndpoint|RTBuddyBuiltinEndpoint|0|]^Cie|" },
    { "com.apple.driver.SCDPProxy", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.SCDPProxy|^FsKEXT|^3s1.0.2|^Ds/System/Library/Extensions/SCDPProx"
      "y.kext|^Es/System/Library/Extensions/SCDPProxy.kext/Contents/MacOS/SCDPProxy|^4dBSN3asrIMjOMM9JY78pNWQ==|^5d"
      "BSN3asrIMjOMM9JY78pNWQ==|^HdvZD+IShw1Q88Y2u3rVmIKhHgs3gtE333lzdbnjnscBY=|^6sPrimary|^7t^I{=com.apple.driver."
      "AppleA7IOP|s1.0.0|=com.apple.driver.IOSlaveProcessor|s1.0.0|=com.apple.driver.RTBuddy|s1.0.0|=com.apple.ioki"
      "t.IODisplayPortFamily|s1.0|=com.apple.kpi.iokit|s14|=com.apple.kpi.libkern|s14|=com.apple.kpi.private|s22.0|"
      "}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i1cc0|^@i57b8|^Ai1cc0|^Ci0|" },
    { "com.apple.driver.SEPHibernation", 213, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.SEPHibernation|^FsKEXT|^3s1|^Ds/System/Library/Extensions/SEPHibe"
      "rnation.kext|^Es/System/Library/Extensions/SEPHibernation.kext/Contents/MacOS/SEPHibernation|^4dnNst3467Md+Y"
      "Jy30a9xUxw==|^5dnNst3467Md+YJy30a9xUxw==|^Hd5HTcDAou8siIEyUzj89R0NYOL9t5ddXWfMKliiJnMas=|^6sPrimary|^7t^I{=c"
      "om.apple.driver.AppleSEPManager|s1.0|=com.apple.driver.IOSlaveProcessor|s1.0|=com.apple.kpi.iokit|s8.0|=com."
      "apple.kpi.libkern|s8.0|}^8f^9f^:t^;t^<id5|^=l0|^>l0|^?i1140|^@i1d8c|^Ai1140|^J[i6|i5|i28|i2b|]^B[MHibernator"
      "|SEPHibernator|1|MHibernationService|SEPHibernatorService|1|]^Ci0|" },
    { "com.apple.security.sandbox", 23, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.security.sandbox|^FsKEXT|^3s300.0|^Gs1.0.0d1|^Ds/System/Library/Extensio"
      "ns/Sandbox.kext|^Es/System/Library/Extensions/Sandbox.kext/Contents/MacOS/Sandbox|^4dPUyDUpttNymWThOr+T6SSw="
      "=|^5dPUyDUpttNymWThOr+T6SSw==|^Hd2jhsQ+UzyRRBvf1nho/cMJeyRFuB7UzvjrO7QI2izEE=|^6sPrimary|^7t^I{=com.apple.dr"
      "iver.AppleMobileFileIntegrity|s1.0.1|=com.apple.iokit.IOStorageFamily|s2.1|=com.apple.kec.corecrypto|s1.0|=c"
      "om.apple.kext.AppleMatch|s1.0d1|=com.apple.kpi.bsd|s10.0.0d3|=com.apple.kpi.dsep|s10.0.0d3|=com.apple.kpi.io"
      "kit|s7.0|=com.apple.kpi.libkern|s10.0.0d3|=com.apple.kpi.mach|s10.0.0d3|=com.apple.kpi.private|s10.0.0d3|=co"
      "m.apple.kpi.unsupported|s10.0.0d3|}^8f^9f^:t^;t^<i17|^=l0|^>l0|^?i295ed|^@i4e8a0|^Ai295ed|^J[i9|i8|i7|i6|i5|"
      "i4|i3|i15|ia|i16|i14|]^Ci2|" },
    { "com.apple.driver.SoftRAID", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.SoftRAID|^FsKEXT|^3s8.6|^Ds/System/Library/Extensions/SoftRAID.ke"
      "xt|^Es/System/Library/Extensions/SoftRAID.kext/Contents/MacOS/SoftRAID|^4d9QjNurxqNEK8LRCVtDUFwQ==|^5d9QjNur"
      "xqNEK8LRCVtDUFwQ==|^HdWcM+CoKuebu06Zw6scXtsYHPbqJ/zNmzzoZ2dh9NT/o=|^6sPrimary|^7t^I{=com.apple.iokit.IOStora"
      "geFamily|s1.7|=com.apple.kpi.iokit|s11.0.0|=com.apple.kpi.libkern|s11.0.0|=com.apple.kpi.mach|s11.0.0|}^8f^9"
      "f^:t^;f^<i0|^=l0|^>l0|^?i2ea1|^@i35294|^Ai2ea1|^Ci0|" },
    { "com.apple.UVCService", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.UVCService|^FsKEXT|^3s1|^Ds/System/Library/Extensions/UVCService.kext|^E"
      "s/System/Library/Extensions/UVCService.kext/Contents/MacOS/UVCService|^4dsGSu2DsGPzW29AkC5mg6zQ==|^5dsGSu2Ds"
      "GPzW29AkC5mg6zQ==|^HdcD8+suACw660uDlDJjxADe6vrKyi9mcBJZCSIQ7bqFg=|^6sPrimary|^7t^I{=com.apple.iokit.IOUSBHos"
      "tFamily|s1.2|=com.apple.kpi.bsd|s18.7|=com.apple.kpi.iokit|s18.7|=com.apple.kpi.libkern|s18.7|=com.apple.kpi"
      ".mach|s18.7|=com.apple.kpi.private|s18.7|=com.apple.kpi.unsupported|s18.7|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i6fc"
      "|^@i804|^Ai6fc|^Ci0|" },
    { "com.apple.filesystems.acfs", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.filesystems.acfs|^FsKEXT|^3s589|^Gs589|^Ds/System/Library/Extensions/acf"
      "s.kext|^Es/System/Library/Extensions/acfs.kext/Contents/MacOS/acfs|^4dG2FNOkBJMmuyp/SsbUd/Lw==|^5dG2FNOkBJMm"
      "uyp/SsbUd/Lw==|^Hds6OANl+sQQbH9zUTU7LX9f4Ycv3tanqRi8+gDiKikd0=|^6sPrimary|^7t^I{=com.apple.iokit.IOStorageFa"
      "mily|s2.0|=com.apple.kpi.bsd|s19.0.0|=com.apple.kpi.iokit|s19.0.0|=com.apple.kpi.libkern|s19.0.0|=com.apple."
      "kpi.mach|s19.0.0|=com.apple.kpi.private|s19.0.0|=com.apple.kpi.unsupported|s19.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>"
      "l0|^?i3b4f2|^@ice6c4|^Ai3b4f2|^Ci0|" },
    { "com.apple.filesystems.acfsctl", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.filesystems.acfsctl|^FsKEXT|^3s589|^Gs589|^Ds/System/Library/Extensions/"
      "acfsctl.kext|^Es/System/Library/Extensions/acfsctl.kext/Contents/MacOS/acfsctl|^4d8WBqWndzPnWAobT1hsLleA==|^"
      "5d8WBqWndzPnWAobT1hsLleA==|^HdjNNXshbFT42Ot9ekbyag0RDHXRVLcmqXo2UU3mOQPZg=|^6sPrimary|^7t^I{=com.apple.drive"
      "r.AppleXsanScheme|s1.2.10|=com.apple.filesystems.acfs|s589|=com.apple.kpi.bsd|s19.0.0|=com.apple.kpi.libkern"
      "|s19.0.0|=com.apple.kpi.mach|s19.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i70d|^@ib00|^Ai70d|^Ci0|" },
    { "com.apple.filesystems.afpfs", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.filesystems.afpfs|^FsKEXT|^3s11.5|^Ds/System/Library/Extensions/afpfs.ke"
      "xt|^Es/System/Library/Extensions/afpfs.kext/Contents/MacOS/afpfs|^4dr3CQ9H1YMqusCIPNUjwS3A==|^5dr3CQ9H1YMqus"
      "CIPNUjwS3A==|^HdvJXK0ANfgx4MGZI8h1NwYXGYpPEzGJKUvHbhS2Qhlvk=|^6sPrimary|^7t^I{=com.apple.filesystems.hfs.enc"
      "odings.kext|s1.0|=com.apple.kpi.bsd|s8.0.0b2|=com.apple.kpi.iokit|s8.0.0b2|=com.apple.kpi.libkern|s8.0.0b2|="
      "com.apple.kpi.mach|s8.0.0b2|=com.apple.kpi.private|s10.0.0d1|=com.apple.kpi.unsupported|s8.0.0b2|=com.apple."
      "security.SecureRemotePassword|s1.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?id130|^@i38038|^Aid130|^Ci0|" },
    { "com.apple.filesystems.apfs", 193, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.filesystems.apfs|^FsKEXT|^3s2811.101.1|^Ds/System/Library/Extensions/apf"
      "s.kext|^Es/System/Library/Extensions/apfs.kext/Contents/MacOS/apfs|^4dWqxpibXUOfugT3AGvy+7QA==|^5dWqxpibXUOf"
      "ugT3AGvy+7QA==|^Hd7xD0cqTaLxOIH2Qa1KEg6+I1sdXWAwKYY/VqCJ4GA5k=|^6sPrimary|^7t^I{=com.apple.driver.AppleEffac"
      "eableStorage|s1.0|=com.apple.iokit.CoreAnalyticsFamily|s1.0|=com.apple.iokit.IOStorageFamily|s2.1|=com.apple"
      ".kec.corecrypto|s1.0|=com.apple.kpi.bsd|s15.0|=com.apple.kpi.dsep|s19.4.0|=com.apple.kpi.iokit|s15.0|=com.ap"
      "ple.kpi.libkern|s15.0|=com.apple.kpi.mach|s15.0|=com.apple.kpi.private|s15.0|=com.apple.kpi.unsupported|s15."
      "0|=com.apple.security.AppleImage4|s3.0.0|}^8f^9f^:t^;t^<ic1|^=l0|^>l0|^?i565ec|^@i165ea4|^Ai565ec|^J[i12|i9|"
      "i8|i7|i6|i5|i4|i3|ia|i16|i13|i2e|]^B[Mcom_apple_filesystems_apfs|IOService|1|MAppleAPFSContainer|IOPartition"
      "Scheme|4|MAppleAPFSSnapshot|IOMedia|1|MAppleAPFSGraft|IOService|16|MAppleAPFSVolume|IOMedia|d|MAppleAPFSUser"
      "Client|IOUserClient|0|MAppleAPFSVolumeBSDClient|IOMediaBSDClient|d|MAPFSCryptoContext|OSObject|240|MCryptoBu"
      "fferDescriptor|IOGeneralMemoryDescriptor|240|MAppleAPFSMedia|IOMedia|4|MAppleAPFSContainerScheme|IOStorage|4"
      "|MAPFSOSNumberAtomic|OSNumber|e41|MAppleAPFSMediaBSDClient|IOMediaBSDClient|4|]^Ci3|" },
    { "com.apple.nke.asp_tcp", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.nke.asp_tcp|^FsKEXT|^3s9.2|^Ds/System/Library/Extensions/asp_tcp.kext|^E"
      "s/System/Library/Extensions/asp_tcp.kext/Contents/MacOS/asp_tcp|^4dkBdxZMSAMyiubnSSVUREpQ==|^5dkBdxZMSAMyiub"
      "nSSVUREpQ==|^HdLq1A0Hz2v81AkP+euCNqodeeqxRX4J5CHa/l9Oiuts4=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s8.0.0b2|=co"
      "m.apple.kpi.iokit|s8.0.0b2|=com.apple.kpi.libkern|s8.0.0b2|=com.apple.kpi.mach|s8.0.0b2|=com.apple.kpi.priva"
      "te|s10.0.0d1|=com.apple.kpi.unsupported|s8.0.0b2|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i2f43|^@i7b3c|^Ai2f43|^Ci0|" },
    { "com.apple.filesystems.autofs", 246, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.filesystems.autofs|^FsKEXT|^3s3.0|^Ds/System/Library/Extensions/autofs.k"
      "ext|^Es/System/Library/Extensions/autofs.kext/Contents/MacOS/autofs|^4dmsQ6qBy4P3WN6bE4xIvQpg==|^5dmsQ6qBy4P"
      "3WN6bE4xIvQpg==|^HdWzrL1RuK8qEfCQg5wcxF4bItbyWJJfvS+7HhE3TMFUI=|^6sPrimary|^7t^I{=com.apple.kext.triggers|s1"
      ".0.0d1|=com.apple.kpi.bsd|s8.0.0|=com.apple.kpi.dsep|s10.0.0d3|=com.apple.kpi.iokit|s8.0.0|=com.apple.kpi.li"
      "bkern|s9.0.0d3|=com.apple.kpi.mach|s8.0.0|=com.apple.kpi.private|s10.0.0d1|=com.apple.kpi.unsupported|s9.0.0"
      "d3|}^8f^9f^:t^;t^<if6|^=l0|^>l0|^?i1727|^@i6d34|^Ai1727|^J[i9|i8|i7|i6|i5|i4|i3|ic3|]^Ci0|" },
    { "com.apple.filesystems.cd9660", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.filesystems.cd9660|^FsKEXT|^3s1.4.4|^Ds/System/Library/Extensions/cd9660"
      ".kext|^Es/System/Library/Extensions/cd9660.kext/Contents/MacOS/cd9660|^4dNmWfxSJnNvG/xrAjbFtvGg==|^5dNmWfxSJ"
      "nNvG/xrAjbFtvGg==|^HdAVh8ls4l6pMVRXrXR0BE4xSWUgdjb/AC61DvE4edWdE=|^6sPrimary|^7t^Kt^I{=com.apple.kpi.bsd|s9."
      "0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|=com.apple.kpi.priv"
      "ate|s10.0.0d1|=com.apple.kpi.unsupported|s9.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i18b6|^@i513c|^Ai18b6|^Ci0|" },
    { "com.apple.filesystems.cddafs", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.filesystems.cddafs|^FsKEXT|^3s2.6.1|^Ds/System/Library/Extensions/cddafs"
      ".kext|^Es/System/Library/Extensions/cddafs.kext/Contents/MacOS/cddafs|^4difF1ykm9NIGiOsp0E+oD2w==|^5difF1ykm"
      "9NIGiOsp0E+oD2w==|^HdqZQ0PjrzgAdFlJUswZSgURi5VU2Gz8Y+Q+/NBaxZiaI=|^6sPrimary|^7t^Kt^I{=com.apple.iokit.IOCDS"
      "torageFamily|s1.0.0|=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s15.0|=com.apple.kpi.libkern|s9.0.0|=com."
      "apple.kpi.mach|s9.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i1098|^@i291c|^Ai1098|^Ci0|" },
    { "com.apple.driver.corecapture", 84, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.corecapture|^FsKEXT|^3s1.0.4|^Gs1.0|^Ds/System/Library/Extensions"
      "/corecapture.kext|^Es/System/Library/Extensions/corecapture.kext/Contents/MacOS/corecapture|^4djIMU2SZQND+/C"
      "73V42Wsyg==|^5djIMU2SZQND+/C73V42Wsyg==|^Hd1xkdTRRgnD+mwus/+F9tCSm9rZ14LY8I57MMaMcl7MM=|^6sPrimary|^7t^I{=co"
      "m.apple.kpi.bsd|s8.0.0|=com.apple.kpi.iokit|s8.0.0|=com.apple.kpi.libkern|s8.0.0|=com.apple.kpi.mach|s8.0.0|"
      "=com.apple.kpi.private|s8.0.0|=com.apple.kpi.unsupported|s8.0.0|}^8f^9f^:t^;t^<i54|^=l0|^>l0|^?i6c3b|^@i272c"
      "0|^Ai6c3b|^J[i9|i8|i7|i6|i5|i3|]^B[MCCCapture|IOService|0|MCCPipe|IOService|2|MCCIOService|IOService|32|MCCP"
      "ipeUserClient|IOUserClient|0|MCCIOReporterHub|IOService|0|MCCStream|IOService|2|MCCDataSession|OSObject|0|MC"
      "CDataPipeBlob|OSObject|0|MCCDataPipeBlobOS|CCDataPipeBlob|0|MCCDataPipeBlobOD|CCDataPipeBlob|0|MCCDataPipeBl"
      "obMD|CCDataPipeBlob|0|MCCDataPipe|CCPipe|1|MCCIOReporterDataStream|CCDataStream|0|MCCDataPipeUserClient|CCPi"
      "peUserClient|0|MCCFaultReport|IOCommand|0|MCCDataStream|CCStream|1|MCCFaultReporter|IOService|0|MCCIOReporte"
      "rLogStream|CCLogStream|0|MCCLogPipe|CCPipe|2|MCCLogPipeUserClient|CCPipeUserClient|0|MCCLogStream|CCStream|2"
      "|]^Ci9|" },
    { "com.apple.kec.corecrypto", 10, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.kec.corecrypto|^FsKEXT|^3s26.0|^Gs1.0|^Ds/System/Library/Extensions/core"
      "crypto.kext|^Es/System/Library/Extensions/corecrypto.kext/Contents/MacOS/corecrypto|^4dCxMNXqirOt+r27ZllPYdT"
      "w==|^5dCxMNXqirOt+r27ZllPYdTw==|^HdAlD9U6BokNz/+KT8x6SGud/k/bLZcU/N4Rs3+wwAnqc=|^6sPrimary|^7t^Kt^I{=com.app"
      "le.kpi.bsd|s12.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s11.2|=com.apple.kpi.mach|s11.2|=com.apple"
      ".kpi.private|s11.2|=com.apple.kpi.unsupported|s11.2|}^8f^9f^:t^;t^<ia|^=l0|^>l0|^?i1e9b0|^@i69c7c|^Ai1e9b0|^"
      "J[i9|i8|i7|i6|i5|i3|]^Ci13|" },
    { "com.apple.filesystems.exfat", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.filesystems.exfat|^FsKEXT|^3s1.4|^Ds/System/Library/Extensions/exfat.kex"
      "t|^Es/System/Library/Extensions/exfat.kext/Contents/MacOS/exfat|^4dDgQUcSvhMjmOHXjcGCEmVg==|^5dDgQUcSvhMjmOH"
      "XjcGCEmVg==|^Hd+aJMwl1JRRgYboZwmXLcyE9g+kFGoETsteIn86GFHvs=|^6sPrimary|^7t^Kt^I{=com.apple.kpi.bsd|s8.0.0|=c"
      "om.apple.kpi.iokit|s15.0|=com.apple.kpi.libkern|s8.0.0|=com.apple.kpi.mach|s8.0.0|=com.apple.kpi.private|s15"
      "|=com.apple.kpi.unsupported|s8.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i1878|^@iad98|^Ai1878|^Ci0|" },
    { "com.apple.driver.iPodSBCDriver", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.driver.iPodSBCDriver|^FsKEXT|^3s1.7.1|^Ds/System/Library/Extensions/iPod"
      "Driver.kext/Contents/PlugIns/iPodSBCDriver.kext|^Es/System/Library/Extensions/iPodDriver.kext/Contents/PlugI"
      "ns/iPodSBCDriver.kext/Contents/MacOS/iPodSBCDriver|^4decLh8NasPIOP/2pbMUNVHQ==|^5decLh8NasPIOP/2pbMUNVHQ==|^"
      "HdEb9zzEretSShbTexCEkxQjAX0VRRVwfNiAw2zFjUjKg=|^6sPrimary|^7t^I{=com.apple.iokit.IOSCSIArchitectureModelFami"
      "ly|s2.5.0|=com.apple.iokit.IOSCSIBlockCommandsDevice|s2.5.0|=com.apple.iokit.IOStorageFamily|s1.6.0|=com.app"
      "le.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i6b7|^@ib80|^Ai6b7|^Ci0|" },
    { "com.apple.filesystems.lifs", 194, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.filesystems.lifs|^FsKEXT|^3s1|^Ds/System/Library/Extensions/lifs.kext|^E"
      "s/System/Library/Extensions/lifs.kext/Contents/MacOS/lifs|^4ds0ZQr6AtPvmmcsUHzb+TeQ==|^5ds0ZQr6AtPvmmcsUHzb+"
      "TeQ==|^HdsIvNWa87GEPgPQHU0T4a/h/2ujUBwTxc+g+QAh9xeZ4=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s14.1|=com.apple.k"
      "pi.iokit|s14.1|=com.apple.kpi.libkern|s14.1|=com.apple.kpi.mach|s8.0.0|=com.apple.kpi.private|s14.1|=com.app"
      "le.kpi.unsupported|s14.1|}^8f^9f^:t^;t^<ic2|^=l0|^>l0|^?i3f20|^@i1ae10|^Ai3f20|^J[i9|i8|i7|i6|i5|i3|]^B[Mcom"
      "_apple_filesystems_lifs|IOService|1|MAppleLIFSUserClient|IOUserClient|3|MIOCancelationWrapper|OSObject|0|MIO"
      "WrappedMemoryDescriptor|IOCancelationWrapper|0|]^Ci0|" },
    { "com.apple.kext.mcx.alr", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.kext.mcx.alr|^FsKEXT|^3s2.0.1|^Ds/System/Library/Extensions/mcxalr.kext|"
      "^Es/System/Library/Extensions/mcxalr.kext/Contents/MacOS/mcxalr|^4d4JtNbxNzOSS/Zk+tBZUdfw==|^5d4JtNbxNzOSS/Z"
      "k+tBZUdfw==|^HdnMoXxPEJMKHK9EtoYX7BS9DYCIAcF9+QLvVgD2sIqq8=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s9.0.0d8|=co"
      "m.apple.kpi.dsep|s9.0.0d8|=com.apple.kpi.libkern|s9.0.0d8|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i1558|^@i4478|^Ai155"
      "8|^Ci0|" },
    { "com.apple.filesystems.msdosfs", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.filesystems.msdosfs|^FsKEXT|^3s1.10|^Ds/System/Library/Extensions/msdosf"
      "s.kext|^Es/System/Library/Extensions/msdosfs.kext/Contents/MacOS/msdosfs|^4dxPqJyJTtNHqRWkULhlfY/g==|^5dxPqJ"
      "yJTtNHqRWkULhlfY/g==|^HdHCs605yvsmnM6KTDwGKUFG60BSGqYwIJBHAI67supnA=|^6sPrimary|^7t^Kt^I{=com.apple.kpi.bsd|"
      "s8.0.0|=com.apple.kpi.iokit|s15.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s8.0.0|=com.apple.kpi.pr"
      "ivate|s15|=com.apple.kpi.unsupported|s8.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i16c8|^@ic5c4|^Ai16c8|^Ci0|" },
    { "com.apple.filesystems.nfs", 196, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.filesystems.nfs|^FsKEXT|^3s1|^Ds/System/Library/Extensions/nfs.kext|^Es/"
      "System/Library/Extensions/nfs.kext/Contents/MacOS/nfs|^4dDcInDblMNVaqQQBMSLuBlA==|^5dDcInDblMNVaqQQBMSLuBlA="
      "=|^Hd2Fx3/zPe5ah4bBZCsjiQTtkV8ymGce7BtAL+cNc7Mns=|^6sPrimary|^7t^Kt^I{=com.apple.kec.corecrypto|s1.0|=com.ap"
      "ple.kext.triggers|s1.0.0d1|=com.apple.kpi.bsd|s15.0|=com.apple.kpi.iokit|s15.0|=com.apple.kpi.libkern|s15.0|"
      "=com.apple.kpi.mach|s15.0|=com.apple.kpi.private|s15.0|=com.apple.kpi.unsupported|s15.0|}^8f^9f^:t^;t^<ic4|^"
      "=l0|^>l0|^?ia6bc|^@i9d260|^Aia6bc|^J[i9|i8|i7|i6|i5|i3|ic3|ia|]^B[Mcom_apple_filesystems_nfs|IOService|1|]^C"
      "i0|" },
    { "com.apple.kec.pthread", 15, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.kec.pthread|^FsKEXT|^3s1|^Gs1.0|^Ds/System/Library/Extensions/pthread.ke"
      "xt|^Es/System/Library/Extensions/pthread.kext/Contents/MacOS/pthread|^4diaDBk560McyRUzG5aFQGpw==|^5diaDBk560"
      "McyRUzG5aFQGpw==|^Hd/jpyQmkcSYfg13mb0T8Zzp+/JlaEA/cMDppKZbLqKi0=|^6sPrimary|^7t^Kt^I{=com.apple.kpi.bsd|s12."
      "0|=com.apple.kpi.iokit|s13.0.0|=com.apple.kpi.libkern|s11.2|=com.apple.kpi.mach|s11.2|=com.apple.kpi.private"
      "|s11.2|=com.apple.kpi.unsupported|s11.2|}^8f^9f^:t^;t^<if|^=l0|^>l0|^?id4d|^@i5c00|^Aid4d|^J[i9|i8|i7|i6|i5|"
      "i3|]^Ci0|" },
    { "com.apple.filesystems.smbfs", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.filesystems.smbfs|^FsKEXT|^3s6.0|^Ds/System/Library/Extensions/smbfs.kex"
      "t|^Es/System/Library/Extensions/smbfs.kext/Contents/MacOS/smbfs|^4dexmJziQZMVaovso3LcU1YQ==|^5dexmJziQZMVaov"
      "so3LcU1YQ==|^Hd4IrfHBkzlD9NuaytvnpSVPzK8P0KbUt4hBqxxA+Hsvo=|^6sPrimary|^7t^Kt^I{=com.apple.kec.Compression|s"
      "1.0|=com.apple.kec.corecrypto|s1.0|=com.apple.kext.triggers|s1.0.0d1|=com.apple.kpi.bsd|s9.0.0|=com.apple.kp"
      "i.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|=com.apple.kpi.private|s10.0.0d1|=co"
      "m.apple.kpi.unsupported|s9.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i1ba5c|^@i7c634|^Ai1ba5c|^Ci0|" },
    { "com.apple.filesystems.tmpfs", 200, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.filesystems.tmpfs|^FsKEXT|^3s1|^Ds/System/Library/Extensions/tmpfs.kext|"
      "^Es/System/Library/Extensions/tmpfs.kext/Contents/MacOS/tmpfs|^4dYA+0ei2kMe+J4ukZQQAzEw==|^5dYA+0ei2kMe+J4uk"
      "ZQQAzEw==|^Hdor4/OJcwuTChJVQm2IGBxXgVz32kALnsZ0sEfLmdQcc=|^6sPrimary|^7t^I{=com.apple.kpi.bsd|s15.0|=com.app"
      "le.kpi.iokit|s15.0|=com.apple.kpi.libkern|s15.0|=com.apple.kpi.mach|s15.0|=com.apple.kpi.private|s15.0|=com."
      "apple.kpi.unsupported|s15.0|}^8f^9f^:t^;t^<ic8|^=l0|^>l0|^?id2a|^@i9680|^Aid2a|^J[i9|i8|i7|i6|i5|i3|]^Ci0|" },
    { "com.apple.kext.triggers", 195, 1,
      "^0i100000c|^1ic0000002|^2scom.apple.kext.triggers|^FsKEXT|^3s1.0|^Gs1.0.0d1|^Ds/System/Library/Extensions/tr"
      "iggers.kext|^Es/System/Library/Extensions/triggers.kext/Contents/MacOS/triggers|^4de6NC1HDaP8eOEiDZX5JPyw==|"
      "^5de6NC1HDaP8eOEiDZX5JPyw==|^HdjYOeTHxDDzZQhYZU53suKRJLmgm46GIqgq4CoHP7H+g=|^6sPrimary|^7t^Kt^I{=com.apple.k"
      "pi.bsd|s8.0.0|=com.apple.kpi.iokit|s8.0.0|=com.apple.kpi.libkern|s9.0.0d3|=com.apple.kpi.mach|s8.0.0|=com.ap"
      "ple.kpi.private|s20.0.0|=com.apple.kpi.unsupported|s9.0.0d3|}^8f^9f^:t^;t^<ic3|^=l0|^>l0|^?i9d0|^@i2808|^Ai9"
      "d0|^J[i9|i8|i7|i6|i5|i3|]^Ci2|" },
    { "com.apple.filesystems.udf", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.filesystems.udf|^FsKEXT|^3s2.5|^Ds/System/Library/Extensions/udf.kext|^E"
      "s/System/Library/Extensions/udf.kext/Contents/MacOS/udf|^4d9fqS77L7Mt6LLgEAnuE/5g==|^5d9fqS77L7Mt6LLgEAnuE/5"
      "g==|^HdMwQyFDa5p2oeCuB7xD74PUe9bfWxQ+FYJXftpiJ/iqQ=|^6sPrimary|^7t^Kt^I{=com.apple.kpi.bsd|s8.1.0|=com.apple"
      ".kpi.iokit|s15.0|=com.apple.kpi.libkern|s8.1.0|=com.apple.kpi.mach|s8.1.0|=com.apple.kpi.private|s15.0|=com."
      "apple.kpi.unsupported|s8.1.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?i5162|^@i2f3c4|^Ai5162|^Ci0|" },
    { "com.apple.filesystems.webdav", 0, 0,
      "^0i100000c|^1ic0000002|^2scom.apple.filesystems.webdav|^FsKEXT|^3s3.0.1|^Ds/System/Library/Extensions/webdav"
      "_fs.kext|^Es/System/Library/Extensions/webdav_fs.kext/Contents/MacOS/webdav_fs|^4dXQPzyNt2MwCSsiO55qxJ+Q==|^"
      "5dXQPzyNt2MwCSsiO55qxJ+Q==|^Hd5RDFXb1Y90kxiYMwdE3YKv6x08FGG/xWhVXg1vC3wDo=|^6sPrimary|^7t^Kt^I{=com.apple.kp"
      "i.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|=com.apple"
      ".kpi.private|s15.0|=com.apple.kpi.unsupported|s9.0.0|}^8f^9f^:t^;f^<i0|^=l0|^>l0|^?ie30|^@i5b64|^Aie30|^Ci0|" },
    { "com.apple.AppleUserHIDDrivers", 241, 2,
      "^2scom.apple.AppleUserHIDDrivers|^Ldt5bRXZNU6ugm83DHjaWmmgEHNS8sBkNTIx0O/siQ3yY=|^FR4|^3R5|^Ds/System/Librar"
      "y/DriverExtensions/com.apple.AppleUserHIDDrivers.dext|^Es/System/Library/DriverExtensions/com.apple.AppleUse"
      "rHIDDrivers.dext/|^4R3|^5R3|^HdSIPaRfeYFAaE4fv6O+/EaIzvZKJKrXE+0kimAAMhlMc=|^6sCodeless|^7t^8f^9f^:f^;f^<if1"
      "|^=lf1|^>lf1|^?i1|^@i1|^Ai0|^Ci1|" },
    { "com.apple.DriverKit-AppleUSBCHCOM", 0, 0,
      "^2scom.apple.DriverKit-AppleUSBCHCOM|^LdtRbfcbJ0GJ2wvowr2BXN6uQ6DnzQY44lsdMo/vVLjp0=|^FR4|^3R5|^Ds/System/Li"
      "brary/DriverExtensions/com.apple.DriverKit-AppleUSBCHCOM.dext|^Es/System/Library/DriverExtensions/com.apple."
      "DriverKit-AppleUSBCHCOM.dext/|^HdpdXp/bd+Hy0GeDMZc38JxXikmudQmFMOtQRAExX1fl8=|^6sCodeless|^7t^8f^9f^:f^;f^<i"
      "0|^=l0|^>l0|^?i0|^@i0|^Ai0|^Ci0|" },
    { "com.apple.DriverKit-AppleUSBFTDI", 0, 0,
      "^2scom.apple.DriverKit-AppleUSBFTDI|^LdBKmHpKXQJ+E0mE0shk9D1kMe4ycGk9EmDK5mPRuaKSE=|^FR4|^3R5|^Ds/System/Lib"
      "rary/DriverExtensions/com.apple.DriverKit-AppleUSBFTDI.dext|^Es/System/Library/DriverExtensions/com.apple.Dr"
      "iverKit-AppleUSBFTDI.dext/|^HdTMmF7Rk1Ze1CDpjv5LUmhZ8yLk8OgwcO2C4mj+6pEfw=|^6sCodeless|^7t^8f^9f^:f^;f^<i0|^"
      "=l0|^>l0|^?i0|^@i0|^Ai0|^Ci0|" },
    { "com.apple.DriverKit-AppleUSBSLCOM", 0, 0,
      "^2scom.apple.DriverKit-AppleUSBSLCOM|^LdUtqxNy4gyuAk8G0mfplRRHGGzSeZDVL/mQ0rnP+6bOk=|^FR4|^3R5|^Ds/System/Li"
      "brary/DriverExtensions/com.apple.DriverKit-AppleUSBSLCOM.dext|^Es/System/Library/DriverExtensions/com.apple."
      "DriverKit-AppleUSBSLCOM.dext/|^HdftSypUOfM4TIfCGMFsKPzy32FVOqz6Gq0Y4INDeJeRo=|^6sCodeless|^7t^8f^9f^:f^;f^<i"
      "0|^=l0|^>l0|^?i0|^@i0|^Ai0|^Ci0|" },
    { "com.apple.DriverKit.AppleUserECM", 0, 0,
      "^2scom.apple.DriverKit.AppleUserECM|^LdfVYKlgdyYLvdFK/SfzinkESgZshz7wHGM1nNOW0V7XM=|^FR4|^3R5|^Ds/System/Lib"
      "rary/DriverExtensions/com.apple.DriverKit.AppleUserECM.dext|^Es/System/Library/DriverExtensions/com.apple.Dr"
      "iverKit.AppleUserECM.dext/|^HdZrIDX48RiIRG3U3+ns4GZUX4WKzhaayMmy/y30Y0neY=|^6sCodeless|^7t^I{=com.apple.ioki"
      "t.IOSkywalkFamily|R8|}^8f^9f^:f^;f^<i0|^=l0|^>l0|^?i0|^@i0|^Ai0|^Ci0|" },
    { "com.apple.driver.AppleBSDKextStarterTMPFS", 0, 0,
      "^2scom.apple.driver.AppleBSDKextStarterTMPFS|^FsKEXT|^3s1|^Ds/System/Library/Extensions/AppleBSDKextStarter."
      "kext/Contents/PlugIns/AppleBSDKextStarterTMPFS.kext|^HdFvV59IptJLhmH+aLkjXLOnxZwl8VERr8dCIW4jwFu1g=|^6sPrima"
      "ry|^7t^I{=com.apple.driver.AppleBSDKextStarter|s1.0|}^8f^9f^:t^;f^<i0|^Ci0|" },
    { "com.apple.driver.AppleBSDKextStarterVPN", 0, 0,
      "^2scom.apple.driver.AppleBSDKextStarterVPN|^FsKEXT|^3s3|^Ds/System/Library/Extensions/AppleBSDKextStarter.ke"
      "xt/Contents/PlugIns/AppleBSDKextStarterVPN.kext|^HdabYWTn1G4v2R803s3ZcCli3TYY8EdB0F2RkKoUaO6Rw=|^6sPrimary|^"
      "7t^I{=com.apple.driver.AppleBSDKextStarter|s1.0|}^8f^9f^:t^;f^<i0|^Ci0|" },
    { "com.apple.driver.AppleStorageDrivers", 0, 0,
      "^2scom.apple.driver.AppleStorageDrivers|^FsKEXT|^3s562|^Ds/System/Library/Extensions/AppleStorageDrivers.kex"
      "t|^HdkiuRRy2CS4iUGFps5JXKZxnJn7a2kqr1s80PJgBj+oE=|^6sPrimary|^7t^8f^9f^:t^;f^<i0|^Ci0|" },
    { "com.apple.driver.AppleThunderboltEDMService", 0, 0,
      "^2scom.apple.driver.AppleThunderboltEDMService|^FsKEXT|^3s5.0.3|^Gs1.0.0|^Ds/System/Library/Extensions/Apple"
      "ThunderboltEDMService.kext|^HdtSyT+P1EV7Y6JRtZJMJG0MIBLBQ+XVsk2Q09xESP6Os=|^6sPrimary|^7t^8f^9f^:t^;f^<i0|^C"
      "i0|" },
    { "com.apple.driver.AppleTopCaseDriverV2", 0, 0,
      "^2scom.apple.driver.AppleTopCaseDriverV2|^FsKEXT|^3s9440.6|^Ds/System/Library/Extensions/AppleTopCase.kext/C"
      "ontents/PlugIns/AppleTopCaseDriverV2.kext|^HdIdwG1XNkQYh5kT0F3WvqWEn3C4rbGOOMMcLfyvprSHQ=|^6sPrimary|^7t^I{="
      "com.apple.driver.AppleMultitouchDriver|s237.1|=com.apple.iokit.IOHIDFamily|s1.4|=com.apple.kpi.bsd|s9.6.0|=c"
      "om.apple.kpi.iokit|s9.6.0|=com.apple.kpi.libkern|s9.6.0|=com.apple.kpi.mach|s9.6.0|=com.apple.kpi.private|s9"
      ".6.0|}^8f^9f^:t^;f^<i0|^Ci0|" },
    { "com.apple.driver.SCSIDeviceSpecifics", 0, 0,
      "^2scom.apple.driver.SCSIDeviceSpecifics|^FsKEXT|^3s562|^Ds/System/Library/Extensions/AppleStorageDrivers.kex"
      "t/Contents/PlugIns/SCSIDeviceSpecifics.kext|^HdHKGIaorvS2/tZkS57/heBmhs/pyc8JS4wv4KwluK+nQ=|^6sPrimary|^7t^I"
      "{=com.apple.iokit.IOSCSIBlockCommandsDevice|s1.0|=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com."
      "apple.kpi.libkern|s9.0.0|=com.apple.kpi.mach|s9.0.0|}^8f^9f^:t^;f^<i0|^Ci0|" },
    { "com.apple.driver.USBStorageDeviceSpecifics", 0, 0,
      "^2scom.apple.driver.USBStorageDeviceSpecifics|^FsKEXT|^3s562|^Ds/System/Library/Extensions/AppleStorageDrive"
      "rs.kext/Contents/PlugIns/USBStorageDeviceSpecifics.kext|^HdKUb6gwMLmCEWccT/57XWcJ8iY7N2VeZIqfOdR0DGicg=|^6sP"
      "rimary|^7t^I{=com.apple.kpi.bsd|s9.0.0|=com.apple.kpi.iokit|s9.0.0|=com.apple.kpi.libkern|s9.0.0|=com.apple."
      "kpi.mach|s9.0.0|}^8f^9f^:t^;f^<i0|^Ci0|" },
    { "com.apple.driver.usb.AppleUSBHostPlatformProperties", 0, 0,
      "^2scom.apple.driver.usb.AppleUSBHostPlatformProperties|^FsKEXT|^3s1.2|^Gs1.0|^Ds/System/Library/Extensions/I"
      "OUSBHostFamily.kext/Contents/PlugIns/AppleUSBHostPlatformProperties.kext|^Hdf80DuWhuWmt7YVOBjDVT5rX3Pdiv7hYh"
      "mHuc1hU4rxI=|^6sPrimary|^7t^I{=com.apple.driver.AppleUSBHostMergeProperties|s1.2|=com.apple.kpi.iokit|s23.0."
      "0|}^8f^9f^:t^;f^<i0|^Ci0|" },
    { "com.apple.driver.usb.IOUSBHostHIDDeviceSafeBoot", 0, 0,
      "^2scom.apple.driver.usb.IOUSBHostHIDDeviceSafeBoot|^FsKEXT|^3s1.2|^Gs1.2|^Ds/System/Library/Extensions/IOUSB"
      "HostFamily.kext/Contents/PlugIns/IOUSBHostHIDDeviceSafeBoot.kext|^HdDQ4Km1OVZnHgZaREAXq9PEH3cEqUc3ADc0af3VTg"
      "dw4=|^6sPrimary|^7t^I{=com.apple.driver.usb.AppleUSBCommon|s1.0|=com.apple.driver.usb.IOUSBHostHIDDevice|s1."
      "2|}^8f^9f^:t^;f^<i0|^Ci0|" },
    { "com.apple.iokit.IOHIDEventDriver", 0, 0,
      "^2scom.apple.iokit.IOHIDEventDriver|^FsKEXT|^3s2.0.0|^Ds/System/Library/Extensions/IOHIDFamily.kext/Contents"
      "/PlugIns/IOHIDEventDriver.kext|^Hd8S3hPzKzHh2/CtGJubXGCepuNFVAA3vtaXB2uiX+wOs=|^6sPrimary|^7t^I{=com.apple.i"
      "okit.IOHIDFamily|s1.5|=com.apple.kpi.bsd|s8.0.0b2|=com.apple.kpi.iokit|s8.0.0b2|=com.apple.kpi.libkern|s8.0."
      "0b2|=com.apple.kpi.mach|s8.0.0b2|=com.apple.kpi.private|s8.0.0|=com.apple.kpi.unsupported|s8.0.0b2|}^8f^9f^:"
      "t^;f^<i0|^Ci0|" },
    { "com.apple.iokit.IOHIDEventDriverSafeBoot", 0, 0,
      "^2scom.apple.iokit.IOHIDEventDriverSafeBoot|^FsKEXT|^3s2.0.0|^Ds/System/Library/Extensions/IOHIDFamily.kext/"
      "Contents/PlugIns/IOHIDEventDriverSafeBoot.kext|^Hd/VWOhivwan+4hQNcbgFBhsx/jkpGmMsi9kw2fweQG7Y=|^6sPrimary|^7"
      "t^I{=com.apple.iokit.IOHIDFamily|s1.5|=com.apple.kpi.bsd|s8.0.0b2|=com.apple.kpi.iokit|s8.0.0b2|=com.apple.k"
      "pi.libkern|s8.0.0b2|=com.apple.kpi.mach|s8.0.0b2|=com.apple.kpi.private|s8.0.0|=com.apple.kpi.unsupported|s8"
      ".0.0b2|}^8f^9f^:t^;f^<i0|^Ci0|" },
    { "com.apple.iokit.IOHIDSystem", 0, 0,
      "^2scom.apple.iokit.IOHIDSystem|^FsKEXT|^3s2.0.0|^Gs1.0.0b1|^Ds/System/Library/Extensions/IOHIDFamily.kext/Co"
      "ntents/PlugIns/IOHIDSystem.kext|^HdnHVazB1N0yvzdzNKUzQDJteInQdedDIzhfDXRFcomeo=|^6sPrimary|^7t^I{=com.apple."
      "iokit.IOHIDFamily|s1.5|=com.apple.iokit.IOReportFamily|s1.0|=com.apple.kpi.bsd|s8.0.0b2|=com.apple.kpi.iokit"
      "|s8.0.0b2|=com.apple.kpi.libkern|s8.0.0b2|=com.apple.kpi.mach|s8.0.0b2|=com.apple.kpi.private|s8.0.0|=com.ap"
      "ple.kpi.unsupported|s8.0.0b2|}^8f^9f^:t^;f^<i0|^Ci0|" },
    { "com.apple.iokit.IOStreamUserClient", 0, 0,
      "^2scom.apple.iokit.IOStreamUserClient|^FsKEXT|^3s1.1.0|^Gs1.0|^Ds/System/Library/Extensions/IOStreamFamily.k"
      "ext/Contents/PlugIns/IOStreamUserClient.kext|^HdLf2Yu5nbOHnByoHMgvFaMbuLW2o1P+LJTZ/ga6XhPR0=|^6sPrimary|^7t^"
      "I{=com.apple.iokit.IOStreamFamily|s1.0|=com.apple.kpi.iokit|s8.0|=com.apple.kpi.libkern|s8.0|}^8f^9f^:t^;f^<"
      "i0|^Ci0|" },
    { "com.apple.iokit.IOVideoDeviceUserClient", 0, 0,
      "^2scom.apple.iokit.IOVideoDeviceUserClient|^FsKEXT|^3s1.2.0|^Ds/System/Library/Extensions/IOVideoFamily.kext"
      "/Contents/PlugIns/IOVideoDeviceUserClient.kext|^HdcpUUM4iiPnvKdIrneuGfSsr2FSBYaqxXxu9n+UAwTfA=|^6sPrimary|^7"
      "t^I{=com.apple.iokit.IOStreamFamily|s1.0|=com.apple.iokit.IOVideoFamily|s1.0|=com.apple.kpi.iokit|s9.0|=com."
      "apple.kpi.libkern|s9.0|=com.apple.kpi.mach|s9.0|}^8f^9f^:t^;f^<i0|^Ci0|" },
    { "com.apple.kpi.bsd", 3, 1,
      "^2scom.apple.kpi.bsd|^FsKEXT|^3s25.4.0|^Gs8.0.0b1|^Ds/System/Library/Extensions/System.kext/PlugIns/BSDKerne"
      "l.kext|^4R0|^5R0|^Hd2EPxJBPNODxghp9uzxmHGgKMgXXEiENZ23nxQOZANls=|^6sPrimary|^7t^Kt^8t^9t^:t^;t^<i3|^=l0|^>l0"
      "|^?i0|^@i0|^Ai0|^Cid0|" },
    { "com.apple.kpi.dsep", 4, 1,
      "^2scom.apple.kpi.dsep|^FsKEXT|^3s25.4.0|^Gs8.0.0b1|^Ds/System/Library/Extensions/System.kext/PlugIns/MACFram"
      "ework.kext|^4R0|^5R0|^HdybWO5cmsP2qoq+Oa1Ax46XaUJgb0e90Wxo/V4Rqb1bg=|^6sPrimary|^7t^Kt^8t^9t^:t^;t^<i4|^=l0|"
      "^>l0|^?i0|^@i0|^Ai0|^Cib|" },
    { "com.apple.kpi.iokit", 5, 1,
      "^2scom.apple.kpi.iokit|^FsKEXT|^3s25.4.0|^Gs7.0|^Ds/System/Library/Extensions/System.kext/PlugIns/IOKit.kext"
      "|^4R0|^5R0|^Hdgrc4gOvB8Bl5h3fUhage5ggqchC9nIuUji2rozD/X3s=|^6sPrimary|^7t^Kt^8t^9t^:t^;t^<i5|^=l0|^>l0|^?i0|"
      "^@i0|^Ai0|^Ciea|" },
    { "com.apple.kpi.libkern", 6, 1,
      "^2scom.apple.kpi.libkern|^FsKEXT|^3s25.4.0|^Gs8.0.0d0|^Ds/System/Library/Extensions/System.kext/PlugIns/Libk"
      "ern.kext|^4R0|^5R0|^Hd0oc/ZO4lUkaPNygAZkbl2xDjUrmyYrMxvAkZNONbVCg=|^6sPrimary|^7t^Kt^8t^9t^:t^;t^<i6|^=l0|^>"
      "l0|^?i0|^@i0|^Ai0|^Ciec|" },
    { "com.apple.kpi.mach", 7, 1,
      "^2scom.apple.kpi.mach|^FsKEXT|^3s25.4.0|^Gs8.0.0d0|^Ds/System/Library/Extensions/System.kext/PlugIns/Mach.ke"
      "xt|^4R0|^5R0|^HdJN0pCMUq2dXypzhBfONU9RNBCCcpdsMhSfq7Mpu0dm0=|^6sPrimary|^7t^Kt^8t^9t^:t^;t^<i7|^=l0|^>l0|^?i"
      "0|^@i0|^Ai0|^Cidc|" },
    { "com.apple.kpi.private", 8, 1,
      "^2scom.apple.kpi.private|^FsKEXT|^3s25.4.0|^Gs8.0.0b1|^Ds/System/Library/Extensions/System.kext/PlugIns/Priv"
      "ate.kext|^4R0|^5R0|^HdJzoiO02RMP9Uk+IzOcuf65C6w7gTk3DW8MPrcyS/lLI=|^6sPrimary|^7t^Kt^8t^9t^:t^;t^<i8|^=l0|^>"
      "l0|^?i0|^@i0|^Ai0|^Cia5|" },
    { "com.apple.kpi.unsupported", 9, 1,
      "^2scom.apple.kpi.unsupported|^FsKEXT|^3s25.4.0|^Gs8.0.0b1|^Ds/System/Library/Extensions/System.kext/PlugIns/"
      "Unsupported.kext|^4R0|^5R0|^Hd08m8VENMihJTcmNIqO67qh4ko3AZk1Bp7gv7XtBkvjs=|^6sPrimary|^7t^Kt^8t^9t^:t^;t^<i9"
      "|^=l0|^>l0|^?i0|^@i0|^Ai0|^Ci94|" },
    { "com.apple.DriverKit-UVCUserService", 0, 0,
      "^2scom.apple.DriverKit-UVCUserService|^LdalyFVLhBH4ljm40uBPiJugU+SuoS97ImGb9O2I4DK3Y=|^FR4|^3R5|^Ds/System/L"
      "ibrary/DriverExtensions/com.apple.DriverKit-UVCUserService.dext|^Es/System/Library/DriverExtensions/com.appl"
      "e.DriverKit-UVCUserService.dext/|^Hdj0Q1lTStBg9uB998dKfyKrG2GPqC6ag905J0oYMFzsQ=|^6sCodeless|^7t^8f^9f^:f^;f"
      "^<i0|^=l0|^>l0|^?i0|^@i0|^Ai0|^Ci0|" },
    { "com.apple.driver.KextExcludeList", 0, 0,
      "^2scom.apple.driver.KextExcludeList|^FR9|^3s21.0.0|^Ds/Library/Apple/System/Library/Extensions/AppleKextExcl"
      "udeList.kext|^HdOt08kQkBphud5QFQUd+G80Qza9gb+jqHxjGViml6JHE=|^6sCodeless|^7t^Kf^8f^9f^:f^;f^<i0|^Ci0|" },
    { "com.apple.DriverKit-IOUserDockChannelSerial", 243, 2,
      "^2scom.apple.DriverKit-IOUserDockChannelSerial|^LdBgthrrqvFuxMlUpd9mZResGEDYnkuR3o4prWmoRH3+U=|^FR4|^3R5|^Ds"
      "/System/Library/DriverExtensions/com.apple.DriverKit-IOUserDockChannelSerial.dext|^Es/System/Library/DriverE"
      "xtensions/com.apple.DriverKit-IOUserDockChannelSerial.dext/|^4R6|^5R6|^HdVO1dJ6GXorYotX0q4kwiAfdCA6l8jxDh+zB"
      "/8s2XQzc=|^6sCodeless|^7t^8f^9f^:f^;f^<if3|^=lf3|^>lf3|^?i1|^@i1|^Ai0|^Ci1|" },
    { "com.apple.DriverKit-AppleBCMWLAN", 244, 2,
      "^2scom.apple.DriverKit-AppleBCMWLAN|^Ldv0AU8SatymFY0bkaRZ9roGv/J7lsECscCaNyuq1k0V4=|^FR4|^3R5|^Ds/System/Lib"
      "rary/DriverExtensions/com.apple.DriverKit-AppleBCMWLAN.dext|^Es/System/Library/DriverExtensions/com.apple.Dr"
      "iverKit-AppleBCMWLAN.dext/|^4R7|^5R7|^HdQNrRc5za3csteWJ7cVRzCx5UHSZcy7Afi7eBc+Murr0=|^6sCodeless|^7t^8f^9f^:"
      "f^;f^<if4|^=lf4|^>lf4|^?i1|^@i1|^Ai0|^Ci1|" },
    { "com.apple.AppleSunriseBluetooth", 0, 0,
      "^2scom.apple.AppleSunriseBluetooth|^Ld9t/L9Rrggmh59RiqMmmPTSFZEyY2yz2ssfGWO3u7QH8=|^FR4|^3R5|^Ds/System/Libr"
      "ary/DriverExtensions/com.apple.AppleSunriseBluetooth.dext|^Es/System/Library/DriverExtensions/com.apple.Appl"
      "eSunriseBluetooth.dext/|^Hd10fAQquqcil3tZMT76XrKSGrCHiRnB5DpPR6nZqs+ig=|^6sCodeless|^7t^8f^9f^:f^;f^<i0|^=l0"
      "|^>l0|^?i0|^@i0|^Ai0|^Ci0|" },
    { "com.apple.DriverKit-AppleEthernetE1000", 0, 0,
      "^2scom.apple.DriverKit-AppleEthernetE1000|^Ldeqat3ID9gUxTqtUE5+AQvm9WwNKBiLuLhftx23c5BvU=|^FR4|^3R5|^Ds/Syst"
      "em/Library/DriverExtensions/com.apple.DriverKit-AppleEthernetE1000.dext|^Es/System/Library/DriverExtensions/"
      "com.apple.DriverKit-AppleEthernetE1000.dext/|^HdibS8JHcrhn0vT0L0kywIA1rqhY/qLDBW4//s1Bk2QWs=|^6sCodeless|^7t"
      "^I{=com.apple.iokit.IOSkywalkFamily|R8|}^8f^9f^:f^;f^<i0|^=l0|^>l0|^?i0|^@i0|^Ai0|^Ci0|" },
    { "com.apple.DriverKit-AppleUSBSerial", 0, 0,
      "^2scom.apple.DriverKit-AppleUSBSerial|^LdYkiYBAHU0oegxAzFxFXpBU/4dtqzWPyPNmVEzQj3nXE=|^FR4|^3R5|^Ds/System/L"
      "ibrary/DriverExtensions/com.apple.DriverKit-AppleUSBSerial.dext|^Es/System/Library/DriverExtensions/com.appl"
      "e.DriverKit-AppleUSBSerial.dext/|^HdUq3WKHcaF1Zy0SLO3mSoW0CXlsK2R6C+RrNxiuIX/3k=|^6sCodeless|^7t^8f^9f^:f^;f"
      "^<i0|^=l0|^>l0|^?i0|^@i0|^Ai0|^Ci0|" },
    { "com.apple.driver.AppleCentauriBeta", 0, 0,
      "^2scom.apple.driver.AppleCentauriBeta|^LdThnFGcSsvXn7P2TVPdPrOcvqrI+Yg7/ML49FgfnR/eQ=|^FR4|^3R5|^Ds/System/L"
      "ibrary/DriverExtensions/AppleCentauriBeta.dext|^Es/System/Library/DriverExtensions/AppleCentauriBeta.dext/|^"
      "HdBqwBjDX8ZV2mDdwRqz2lOBLMGuCC/v9AFA1ndD3xUfg=|^6sCodeless|^7t^8f^9f^:f^;f^<i0|^=l0|^>l0|^?i0|^@i0|^Ai0|^Ci0"
      "|" },
    { "com.apple.driver.AppleMobileDevice", 0, 0,
      "^2scom.apple.driver.AppleMobileDevice|^FR9|^3s4.0|^Ds/Library/Apple/System/Library/Extensions/AppleMobileDev"
      "ice.kext|^Hd45a/pyDlrcSzNnpy4sRSDqvgDbkINmmDfly60nWWluM=|^6sCodeless|^7t^I{=com.apple.kpi.mach|R10|=com.appl"
      "e.kpi.iokit|R10|=com.apple.kpi.libkern|R10|=com.apple.kpi.bsd|R10|}^8f^9f^:f^;f^<i0|^Ci0|" },
    { "com.apple.DriverKit-AppleEthernetIXGBE", 0, 0,
      "^2scom.apple.DriverKit-AppleEthernetIXGBE|^LdJhGWK/s5gRgoGmkBpugmQwxCHZv6LvRQQRQB5x4CVG4=|^FR4|^3R5|^Ds/Syst"
      "em/Library/DriverExtensions/com.apple.DriverKit-AppleEthernetIXGBE.dext|^Es/System/Library/DriverExtensions/"
      "com.apple.DriverKit-AppleEthernetIXGBE.dext/|^HdbwrbckDD9pwc9Ik/QMEwPZ+VrWmtzSgyWyAkRY9mYBQ=|^6sCodeless|^7t"
      "^I{=com.apple.iokit.IOSkywalkFamily|R8|}^8f^9f^:f^;f^<i0|^=l0|^>l0|^?i0|^@i0|^Ai0|^Ci0|" },
    { "com.apple.DriverKit-AppleUSBPLCOM", 0, 0,
      "^2scom.apple.DriverKit-AppleUSBPLCOM|^LddL4HEpBoInhAvkoFXNF5Iv/2jDnbmlPSs2DJvDSPM1o=|^FR4|^3R5|^Ds/System/Li"
      "brary/DriverExtensions/com.apple.DriverKit-AppleUSBPLCOM.dext|^Es/System/Library/DriverExtensions/com.apple."
      "DriverKit-AppleUSBPLCOM.dext/|^HdFNkwNYhHAhMI7pbdla31tdrUCOr7jms/siZKgp4n7IY=|^6sCodeless|^7t^8f^9f^:f^;f^<i"
      "0|^=l0|^>l0|^?i0|^@i0|^Ai0|^Ci0|" },
    { "com.apple.DriverKit-AppleEthernetIXL", 0, 0,
      "^2scom.apple.DriverKit-AppleEthernetIXL|^Ld8wq1o64BWuq926E/fIi5gUwq/WETKwgGH2pk4SJoE+c=|^FR4|^3R5|^Ds/System"
      "/Library/DriverExtensions/com.apple.DriverKit-AppleEthernetIXL.dext|^Es/System/Library/DriverExtensions/com."
      "apple.DriverKit-AppleEthernetIXL.dext/|^HdLMC1sfdFWfl0bgQTxQ2TfXezA9jfcj1coB091M8wz+w=|^6sCodeless|^7t^I{=co"
      "m.apple.iokit.IOSkywalkFamily|R8|}^8f^9f^:f^;f^<i0|^=l0|^>l0|^?i0|^@i0|^Ai0|^Ci0|" },
    { "com.apple.driver.AppleCentauriControl", 0, 0,
      "^2scom.apple.driver.AppleCentauriControl|^LduGynJZjGwkxCJNOU2UlBm0gKT80eWEhcmdVfjcIe9XI=|^FR4|^3R5|^Ds/Syste"
      "m/Library/DriverExtensions/AppleCentauriControl.dext|^Es/System/Library/DriverExtensions/AppleCentauriContro"
      "l.dext/|^HdHfidRAHYulvYK/QAXusWLGqmzUtmExx2jTE3cUYB2vY=|^6sCodeless|^7t^8f^9f^:f^;f^<i0|^=l0|^>l0|^?i0|^@i0|"
      "^Ai0|^Ci0|" },
    { "com.apple.driver.AppleCentauriAlpha", 0, 0,
      "^2scom.apple.driver.AppleCentauriAlpha|^LdvVXvsUqqRE+JMwJoAES1J+PAlBu1Zd2/OvJwI7e43L0=|^FR4|^3R5|^Ds/System/"
      "Library/DriverExtensions/AppleCentauriAlpha.dext|^Es/System/Library/DriverExtensions/AppleCentauriAlpha.dext"
      "/|^HdLqMeUvRkdJh6crz8fKhp4xM8gR3jZ5aaaBC/6t8JBRw=|^6sCodeless|^7t^I{=com.apple.iokit.IOSkywalkFamily|R8|}^8f"
      "^9f^:f^;f^<i0|^=l0|^>l0|^?i0|^@i0|^Ai0|^Ci0|" },
    { "com.apple.AppleSunriseWLAN", 0, 0,
      "^2scom.apple.AppleSunriseWLAN|^Ldy6VlhYqKbPE6Q3QPhMwhhHkUJEf8vh7+BMKs02jFF0E=|^FR4|^3R5|^Ds/System/Library/D"
      "riverExtensions/com.apple.AppleSunriseWLAN.dext|^Es/System/Library/DriverExtensions/com.apple.AppleSunriseWL"
      "AN.dext/|^HdY5AJ+xDr9oDPcBL2aXP5Ooab9Vbz1kybHouxdMOho0s=|^6sCodeless|^7t^8f^9f^:f^;f^<i0|^=l0|^>l0|^?i0|^@i0"
      "|^Ai0|^Ci0|" },
    { "com.apple.gamecontroller.driver.XboxGamepad", 0, 0,
      "^2scom.apple.gamecontroller.driver.XboxGamepad|^LdI3bQDVu1ePhiLJKQPUi49rtrBT6JfX8XcOBGw7FbZ1M=|^FR4|^3s13.4."
      "9|^Ds/System/Library/DriverExtensions/XboxGamepad.dext|^Es/System/Library/DriverExtensions/XboxGamepad.dext/"
      "|^HdWh0zAUNgllf7aty7mHQFMA3iDvNnF8hpJCJ0q1xMww8=|^6sCodeless|^7t^8f^9f^:f^;f^<i0|^=l0|^>l0|^?i0|^@i0|^Ai0|^C"
      "i0|" },
    { "com.apple.DriverKit-Apple16X50PCI", 0, 0,
      "^2scom.apple.DriverKit-Apple16X50PCI|^LdzcPg5N3lJ7z59n4LJbSNqn83Fizgqui2ygorEB0XATI=|^FR4|^3R5|^Ds/System/Li"
      "brary/DriverExtensions/com.apple.DriverKit-Apple16X50PCI.dext|^Es/System/Library/DriverExtensions/com.apple."
      "DriverKit-Apple16X50PCI.dext/|^Hd/REnm8BvCwH2K8P5NpTwBFAaUGfRE76i0sTKLVJuU+Q=|^6sCodeless|^7t^8f^9f^:f^;f^<i"
      "0|^=l0|^>l0|^?i0|^@i0|^Ai0|^Ci0|" },
    { "com.apple.IOUserBluetoothSerialDriver", 250, 2,
      "^2scom.apple.IOUserBluetoothSerialDriver|^LdFSbKkNZDt8ZB9Cm44rknRKYxYjt113qBnMaFRrn8OsI=|^FR4|^3R5|^Ds/Syste"
      "m/Library/DriverExtensions/IOUserBluetoothSerialDriver.dext|^Es/System/Library/DriverExtensions/IOUserBlueto"
      "othSerialDriver.dext/|^4R11|^5R11|^HdoYUTaw1zeMKWA0bwjLmQZvHtN0wb8DJ7UsCREXQD1aI=|^6sCodeless|^7t^8f^9f^:f^;"
      "f^<ifa|^=lfa|^>lfa|^?i1|^@i1|^Ai0|^Ci1|" },
    { "com.apple.DriverKit-AppleEthernetMLX5", 0, 0,
      "^2scom.apple.DriverKit-AppleEthernetMLX5|^LdqCYE+VN0SO2HaAnwqv6QeSg/tKKG1ix1vMN4ryBm5+Q=|^FR4|^3R5|^Ds/Syste"
      "m/Library/DriverExtensions/com.apple.DriverKit-AppleEthernetMLX5.dext|^Es/System/Library/DriverExtensions/co"
      "m.apple.DriverKit-AppleEthernetMLX5.dext/|^Hd2mw0TEBJog9pybL0CvpB5Q/f/3iICfboZaVHERBFL9s=|^6sCodeless|^7t^I{"
      "=com.apple.iokit.IOSkywalkFamily|R8|}^8f^9f^:f^;f^<i0|^=l0|^>l0|^?i0|^@i0|^Ai0|^Ci0|" },
};

const char *const g_mac_kext_requests[MAC_KEXT_REQUESTS] = {
    "com.apple.kpi.bsd",
    "com.apple.kpi.dsep",
    "com.apple.kpi.iokit",
    "com.apple.kpi.libkern",
    "com.apple.kpi.mach",
    "com.apple.kpi.private",
    "com.apple.kpi.unsupported",
    "com.apple.kec.AppleEncryptedArchive",
    "com.apple.kec.Compression",
    "com.apple.kec.InvalidateHmac",
    "com.apple.kec.Libm",
    "com.apple.kec.corecrypto",
    "com.apple.kec.pthread",
    "com.apple.security.AppleImage4",
    "com.apple.driver.AppleMobileFileIntegrity",
    "com.apple.AppleSystemPolicy",
    "com.apple.kext.CoreTrust",
    "com.apple.security.quarantine",
    "com.apple.security.sandbox",
    "com.apple.driver.AppleARMPlatform",
    "com.apple.driver.FairPlayIOKit",
    "com.apple.AUC",
    "com.apple.driver.AppleBiometricSensor",
    "com.apple.driver.AppleCredentialManager",
    "com.apple.driver.AppleDiskImages2",
    "com.apple.driver.AppleFDEKeyStore",
    "com.apple.driver.AppleH11ANEInterface",
    "com.apple.driver.AppleIPAppender",
    "com.apple.driver.AppleLockdownMode",
    "com.apple.driver.AppleRSMChannel",
    "com.apple.driver.AppleSEPKeyStore",
    "com.apple.driver.AppleUIO",
    "com.apple.iokit.CoreAnalyticsFamily",
    "com.apple.iokit.EndpointSecurity",
    "com.apple.iokit.IOBluetoothFamily",
    "com.apple.iokit.IOGraphicsFamily",
    "com.apple.driver.DiskImages",
    "com.apple.iokit.IOKitRegistryCompatibility",
    "com.apple.iokit.IOReportFamily",
    "com.apple.iokit.IOTimeSyncFamily",
    "com.apple.iokit.IOUSBHostFamily",
    "com.apple.driver.usb.AppleUSBUserHCI",
    "com.apple.iokit.IOUSBMassStorageDriver",
    "com.apple.iokit.IOUserEthernet",
    "com.apple.driver.AppleMultiFunctionManager",
    "com.apple.iokit.IOAccessoryManager",
    "com.apple.driver.AppleMobileApNonce",
    "com.apple.driver.AppleT8110",
    "com.apple.driver.AppleT8110DART",
    "com.apple.driver.AppleThunderboltNHI",
    "com.apple.iokit.IOAVBFamily",
    "com.apple.driver.AppleOLYHAL",
    "com.apple.driver.AppleBCMWLANBusInterfacePCIe",
    "com.apple.driver.AppleBluetoothModule",
    "com.apple.driver.AppleT8112PCIe",
    "com.apple.driver.AppleT8103PCIeC",
    "com.apple.driver.AppleT8103PCIeCPIODMA",
    "com.apple.driver.AppleS5L8940XI2C",
    "com.apple.driver.AppleDisplayCrossbar",
    "com.apple.driver.AppleA7IOP-MXWrap-v1",
    "com.apple.driver.AppleM68Buttons",
    "com.apple.driver.AppleARMWatchdogTimer",
    "com.apple.driver.AppleA7IOP-ASCWrap-v4",
    "com.apple.driver.AppleS5L8960XNCO",
    "com.apple.driver.AppleProResHW",
    "com.apple.driver.AppleAVE2",
    "com.apple.driver.AppleJPEGDriver",
    "com.apple.driver.AppleT8112PMGR",
    "com.apple.driver.AppleMCA2-T8112",
    "com.apple.AGXG14G",
    "com.apple.driver.AppleGPIOICController",
    "com.apple.driver.AppleMobileDispH14G-DCP",
    "com.apple.driver.DCPAVFamilyProxy",
    "com.apple.driver.AppleInterruptControllerV2",
    "com.apple.driver.AppleSPMI",
    "com.apple.driver.AppleStockholmControl",
    "com.apple.driver.AppleSPMIPMU",
    "com.apple.driver.AppleSMC",
    "com.apple.driver.AppleDCP",
    "com.apple.driver.AppleAVD",
    "com.apple.driver.usb.AppleSynopsysUSB40XHCI",
    "com.apple.driver.AppleUSBXDCIARM",
    "com.apple.driver.AppleT8112TypeCPhy",
    "com.apple.driver.AppleS8000AES",
    "com.apple.driver.AppleS8000DWI",
    "com.apple.driver.AppleS5L8920XPWM",
    "com.apple.driver.AppleEventLogHandler",
    "com.apple.driver.AppleM2ScalerCSCDriver",
    "com.apple.driver.AudioDMAController-T8112",
    "com.apple.driver.AppleSerialShim",
    "com.apple.driver.AppleSART",
    "com.apple.driver.AppleSPIMC",
    "com.apple.driver.AppleSamsungSerial",
    "com.apple.driver.IODARTFamily",
    "com.apple.driver.RTBuddy",
    "com.apple.driver.AppleOnboardSerial",
    "com.apple.iokit.IOSerialFamily",
    "com.apple.iokit.IONVMeFamily",
    "com.apple.driver.AppleSEPManager",
    "com.apple.driver.AppleT8020SOCTuner",
    "com.apple.driver.ApplePassthroughPPM",
    "com.apple.driver.AppleT8112CLPC",
    "com.apple.driver.AppleFirmwareKit",
    "com.apple.AppleEmbeddedSimpleSPINORFlasher",
    "com.apple.driver.AppleSmartIO2",
    "com.apple.driver.AppleTypeCRetimer",
    "com.apple.driver.AppleCS42L84Audio",
    "com.apple.driver.AppleHPM",
    "com.apple.driver.AppleSN012776Amp",
    "com.apple.driver.AppleDiagnosticDataAccessReadOnly",
    "com.apple.driver.AppleSSE",
    "com.apple.AGXFirmwareKextG14GRTBuddy",
    "com.apple.driver.ApplePMPFirmware",
    "com.apple.driver.DCPDPFamilyProxy",
    "com.apple.driver.AppleEmbeddedAudio",
    "com.apple.driver.AppleDCPDPTXProxy",
    "com.apple.driver.ApplePMP",
    "com.apple.driver.AppleSPU",
    "com.apple.iokit.IOHIDFamily",
    "com.apple.plugin.IOgPTPPlugin",
    "com.apple.AppleFSCompression.AppleFSCompressionTypeDataless",
    "com.apple.AppleFSCompression.AppleFSCompressionTypeZlib",
    "com.apple.driver.AppleSyntheticGameController",
    "com.apple.BootCache",
    "com.apple.security.BootPolicy",
    "com.apple.filesystems.hfs.kext",
    "com.apple.filesystems.hfs.encodings.kext",
    "com.apple.driver.IOHIDPowerSource",
    "com.apple.iokit.IONetworkingFamily",
    "com.apple.iokit.IOSurface",
    "com.apple.IOTextEncryptionFamily",
    "com.apple.driver.usb.AppleUSBHostPacketFilter",
    "com.apple.filesystems.apfs",
    "com.apple.filesystems.lifs",
    "com.apple.filesystems.nfs",
    "com.apple.driver.AppleBSDKextStarterTMPFS",
    "com.apple.driver.AppleBSDKextStarter",
    "com.apple.driver.AppleBSDKextStarterVPN",
    "com.apple.driver.AppleAuthCP",
    "com.apple.AppleUserHIDDrivers",
    "com.apple.iokit.IOHIDEventDriverSafeBoot",
    "com.apple.filesystems.tmpfs",
    "com.apple.nke.ppp",
    "com.apple.nke.l2tp",
    "com.apple.nke.pptp",
    "com.apple.driver.AppleFileSystemDriver",
    "com.apple.driver.AppleThunderboltPCIDownAdapter",
    "com.apple.driver.AppleThunderboltUSBDownAdapter",
    "com.apple.driver.AppleThunderboltDPInAdapter",
    "com.apple.iokit.IOUSBDeviceFamily",
    "com.apple.iokit.IOPCIFamily",
    "com.apple.driver.AppleUSBDeviceNCM",
    "com.apple.driver.AppleSmartBatteryManager",
    "com.apple.driver.AppleBTM",
    "com.apple.driver.AppleThunderboltIP",
    "com.apple.driver.SEPHibernation",
    "com.apple.driver.AppleTrustedAccessory",
    "com.apple.driver.AppleSEPHDCPManager",
    "com.apple.iokit.AppleBCM5701Ethernet",
    "com.apple.driver.AppleBluetoothDebug",
    "com.apple.driver.AppleConvergedIPCOLYBTControl",
    "com.apple.driver.usb.AppleEmbeddedUSBXHCIPCI",
    "com.apple.driver.usb.AppleUSBXHCIPCI",
    "com.apple.iokit.IOStorageFamily",
    "com.apple.driver.AppleXsanScheme",
    "com.apple.driver.DiskImages.FileBackingStore",
    "com.apple.driver.DiskImages.RAMBackingStore",
    "com.apple.driver.DiskImages.UDIFDiskImage",
    "com.apple.driver.DiskImages.ReadWriteDiskImage",
    "com.apple.driver.DiskImages.KernelBacked",
    "com.apple.driver.AppleConvergedPCI",
    "com.apple.driver.AppleUVDMDriver",
    "com.apple.driver.AppleAOPVoiceTrigger",
    "com.apple.driver.AppleAOPAudio",
    "com.apple.driver.AppleUSBAudio",
    "com.apple.driver.usb.cdc",
    "com.apple.driver.usb.AppleUSBHostCompositeDevice",
    "com.apple.driver.usb.AppleUSBHub",
    "com.apple.driver.usb.IOUSBHostHIDDeviceSafeBoot",
    "com.apple.driver.usb.IOUSBHostHIDDevice",
    "com.apple.driver.CoreKDL",
    "com.apple.driver.AppleMesaSEPDriver",
    "com.apple.driver.AppleBiometricServices",
    "com.apple.iokit.IOSCSIArchitectureModelFamily",
    "com.apple.iokit.IOSkywalkFamily",
    "com.apple.DriverKit-IOUserDockChannelSerial",
    "com.apple.driver.driverkit.serial",
    "com.apple.DriverKit-AppleBCMWLAN",
    "com.apple.driver.AppleUSBMassStorageInterfaceNub",
    "com.apple.filesystems.autofs",
    "com.apple.driver.AppleALSColorSensor",
    "com.apple.iokit.IOHIDEventDriver",
    "com.apple.iokit.IOSCSIBlockCommandsDevice",
    "com.apple.iokit.SCSITaskUserClient",
    "com.apple.IOUserBluetoothSerialDriver",
    "com.apple.plugin.IOAVBControlPlugin",
    "com.apple.plugin.IOAVBDiscoveryPlugin",
};
