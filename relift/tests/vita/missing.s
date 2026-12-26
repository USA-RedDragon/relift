	.arch armv7-a
	.fpu softvfp
	.text
	.text
	.align	2
.LC0:
	.ascii	"before the missing import\012\000"
	.align	2
.LC1:
	.ascii	"after the missing import\012\000"
	.text
	.align	1
	.p2align 2,,3
	.global	module_start
	.syntax unified
	.thumb
	.thumb_func
	.type	module_start, %function
module_start:
	push	{r3, lr}
	movw	r0, #:lower16:.LC0
	movt	r0, #:upper16:.LC0
	bl	sceClibPrintf
	movs	r2, #1
	movw	r1, #:lower16:.LANCHOR0
	movt	r1, #:upper16:.LANCHOR0
	movs	r0, #0
	bl	sceCtrlPeekBufferPositive
	movw	r0, #:lower16:.LC1
	movt	r0, #:upper16:.LC1
	bl	sceClibPrintf
	movs	r0, #0
	pop	{r3, lr}
	b	sceKernelExitProcess
	.data
	.align	2
	.set	.LANCHOR0,. + 0
	.type	pad, %object
pad:
	.space	16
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
