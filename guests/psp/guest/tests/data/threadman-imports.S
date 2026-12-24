.set noreorder

#include "pspimport.s"

IMPORT_START "ThreadManForUser",0x40010000
IMPORT_FUNC "ThreadManForUser",0xE81CAF8F,sceKernelCreateCallback
IMPORT_FUNC "ThreadManForUser",0xC11BA8C4,sceKernelNotifyCallback
IMPORT_FUNC "ThreadManForUser",0xEDBA5844,sceKernelDeleteCallback
IMPORT_FUNC "ThreadManForUser",0x68DA9E36,sceKernelDelayThreadCB
IMPORT_FUNC "ThreadManForUser",0x349D6D6C,sceKernelCheckCallback
IMPORT_FUNC "ThreadManForUser",0xB7D098C6,sceKernelCreateMutex
IMPORT_FUNC "ThreadManForUser",0xF8170FBE,sceKernelDeleteMutex
IMPORT_FUNC "ThreadManForUser",0x5BF4DD27,sceKernelLockMutexCB
