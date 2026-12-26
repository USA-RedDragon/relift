	.syntax unified
	.text
	.arm
	.macro stub name
	.align 2
	.global \name
	.type \name, %function
\name:
	mvn r0, #0
	bx lr
	nop
	.endm
	stub sceKernelCreateThread
	stub sceKernelStartThread
	stub sceKernelExitDeleteThread
	stub sceKernelDelayThread
	stub sceKernelWaitThreadEnd
	stub sceKernelGetThreadId
	stub sceKernelCreateSema
	stub sceKernelSignalSema
	stub sceKernelWaitSema
	stub sceKernelCreateMutex
	stub sceKernelLockMutex
	stub sceKernelUnlockMutex
	stub sceKernelCreateEventFlag
	stub sceKernelSetEventFlag
	stub sceKernelWaitEventFlag
	stub sceKernelCreateLwMutex
	stub sceKernelLockLwMutex
	stub sceKernelUnlockLwMutex
	stub sceKernelAllocMemBlock
	stub sceKernelGetMemBlockBase
	stub sceKernelFreeMemBlock
	stub sceKernelExitProcess
	stub sceClibPrintf
	stub sceCtrlPeekBufferPositive
