	.arch armv7-a
	.fpu softvfp
	.text
	.text
	.align	2
.LC0:
	.ascii	"worker %d round %d: counter %d (len %u)\012\000"
	.text
	.align	1
	.p2align 2,,3
	.syntax unified
	.thumb
	.thumb_func
	.type	worker, %function
worker:
	push	{r4, r5, r6, r7, r8, r9, r10, fp, lr}
	movw	r3, #21846
	movt	r3, 21845
	ldr	r5, [r1]
	movs	r7, #1
	movw	r4, #:lower16:.LANCHOR0
	movt	r4, #:upper16:.LANCHOR0
	adds	r2, r5, r7
	movw	r8, #:lower16:.LC0
	movt	r8, #:upper16:.LC0
	lsl	r9, r7, r5
	sub	sp, sp, #20
	mov	r10, r0
	smull	r1, r3, r3, r2
	movs	r6, #0
	sub	r3, r3, r2, asr #31
	add	r3, r3, r3, lsl #1
	subs	r2, r2, r3
	lsls	r7, r7, r2
.L2:
	mov	fp, #0
	str	fp, [sp]
	add	r3, sp, #12
	mov	r1, r9
	movs	r2, #4
	ldr	r0, [r4]
	str	fp, [sp, #12]
	bl	sceKernelWaitEventFlag
	mov	r2, fp
	movs	r1, #1
	ldr	r0, [r4, #4]
	bl	sceKernelLockMutex
	mov	r2, fp
	movs	r1, #1
	ldr	r0, .L6
	bl	sceKernelLockLwMutex
	ldr	r1, [r4, #40]
	movs	r0, #10
	ldr	r2, [r4, #44]
	ldr	r3, [r1]
	mla	r3, r0, r3, r5
	ldr	r0, .L6
	adds	r3, r3, #1
	str	r3, [r1]
	add	r3, r4, r2, lsl #2
	movs	r1, #1
	add	r2, r2, r1
	str	r2, [r4, #44]
	str	r5, [r3, #48]
	bl	sceKernelUnlockLwMutex
	movs	r1, #1
	ldr	r0, [r4, #4]
	bl	sceKernelUnlockMutex
	ldr	r3, [r4, #40]
	mov	r1, r5
	mov	r2, r6
	mov	r0, r8
	ldr	r3, [r3]
	str	r10, [sp]
	bl	sceClibPrintf
	ldr	r0, [r4]
	mov	r1, r7
	bl	sceKernelSetEventFlag
	cbz	r6, .L3
	ldr	r0, [r4, #72]
	mov	r1, r6
	bl	sceKernelSignalSema
	add	r0, r5, #100
	add	sp, sp, #20
	pop	{r4, r5, r6, r7, r8, r9, r10, fp, pc}
.L3:
	movs	r6, #1
	b	.L2
.L7:
	.align	2
.L6:
	.word	.LANCHOR0+8
	.text
	.align	2
.LC1:
	.ascii	"runs\000"
	.align	2
.LC2:
	.ascii	"lost\000"
	.align	2
.LC3:
	.ascii	"counter\000"
	.align	2
.LC4:
	.ascii	"memblock failed: 0x%08x\012\000"
	.align	2
.LC5:
	.ascii	"done\000"
	.align	2
.LC6:
	.ascii	"count\000"
	.align	2
.LC7:
	.ascii	"turn\000"
	.align	2
.LC8:
	.ascii	"lw\000"
	.align	2
.LC9:
	.ascii	"main %s: sema overflow 0x%08x\012\000"
	.align	2
.LC10:
	.ascii	"worker\000"
	.align	2
.LC11:
	.ascii	"order\000"
	.align	2
.LC12:
	.ascii	" %d\000"
	.align	2
.LC13:
	.ascii	"\012counter %d, exit sum %d, free 0x%08x\012\000"
	.text
	.align	1
	.p2align 2,,3
	.global	module_start
	.syntax unified
	.thumb
	.thumb_func
	.type	module_start, %function
module_start:
	push	{r4, r5, r6, r7, r8, r9, r10, fp, lr}
	movs	r3, #0
	mov	r2, #4096
	sub	sp, sp, #44
	movw	r1, #53344
	movt	r1, 3104
	movw	r0, #:lower16:.LC3
	movt	r0, #:upper16:.LC3
	bl	sceKernelAllocMemBlock
	movs	r3, #0
	str	r3, [sp, #20]
	subs	r3, r0, #0
	mov	fp, r3
	blt	.L11
	add	r1, sp, #20
	bl	sceKernelGetMemBlockBase
	mov	r6, r0
	cbz	r0, .L22
.L11:
	mov	r1, fp
	movw	r0, #:lower16:.LC4
	movt	r0, #:upper16:.LC4
	bl	sceClibPrintf
	movs	r0, #1
	bl	sceKernelExitProcess
	add	sp, sp, #44
	pop	{r4, r5, r6, r7, r8, r9, r10, fp, pc}
.L22:
	movw	r7, #:lower16:.LANCHOR0
	movt	r7, #:upper16:.LANCHOR0
	ldr	r1, [sp, #20]
	mov	r2, r0
	str	r0, [sp]
	movs	r3, #3
	str	r1, [r7, #40]
	mov	r1, r0
	movw	r0, #:lower16:.LC5
	movt	r0, #:upper16:.LC5
	bl	sceKernelCreateSema
	mov	r3, r6
	mov	r2, r6
	mov	r1, r6
	str	r0, [r7, #72]
	movw	r0, #:lower16:.LC6
	movt	r0, #:upper16:.LC6
	mov	r10, #256
	movt	r10, 4096
	bl	sceKernelCreateMutex
	mov	r3, r6
	mov	r2, r6
	str	r0, [r7, #4]
	mov	r1, #4096
	movw	r0, #:lower16:.LC7
	movt	r0, #:upper16:.LC7
	bl	sceKernelCreateEventFlag
	mov	r3, r0
	mov	r0, r7
	mov	r2, r6
	movw	r1, #:lower16:.LC8
	movt	r1, #:upper16:.LC8
	movw	r9, #:lower16:worker
	movt	r9, #:upper16:worker
	str	r3, [r0], #8
	mov	r3, r6
	str	r6, [sp]
	movw	r8, #:lower16:.LC10
	movt	r8, #:upper16:.LC10
	bl	sceKernelCreateLwMutex
	movs	r1, #4
	ldr	r0, [r7, #72]
	bl	sceKernelSignalSema
	mov	r4, r0
	bl	sceKernelGetThreadId
	movw	r3, #:lower16:.LC2
	movt	r3, #:upper16:.LC2
	movw	r1, #:lower16:.LC1
	movt	r1, #:upper16:.LC1
	mov	r2, r4
	cmp	r0, r6
	it	le
	movle	r1, r3
	mov	r4, r6
	movw	r0, #:lower16:.LC9
	movt	r0, #:upper16:.LC9
	bl	sceClibPrintf
	str	r6, [sp, #24]
.L13:
	mov	r2, r10
	mov	r1, r9
	movs	r5, #0
	mov	r3, #16384
	mov	r0, r8
	strd	r5, r5, [sp, #4]
	str	r5, [sp]
	add	r4, sp, r4, lsl #2
	bl	sceKernelCreateThread
	ldr	r3, [sp, #24]
	add	r2, sp, #24
	movs	r1, #4
	str	r0, [r4, #28]
	add	r3, sp, r3, lsl #2
	ldr	r0, [r3, #28]
	bl	sceKernelStartThread
	ldr	r4, [sp, #24]
	adds	r4, r4, #1
	str	r4, [sp, #24]
	cmp	r4, #2
	ble	.L13
	mov	r0, #1000
	add	r4, sp, #28
	mov	r8, r5
	bl	sceKernelDelayThread
	movs	r1, #1
	ldr	r0, [r7]
	bl	sceKernelSetEventFlag
	ldr	r0, [r7, #72]
	mov	r2, r5
	movs	r1, #3
	bl	sceKernelWaitSema
.L14:
	ldr	r0, [r4], #4
	add	r1, sp, #24
	movs	r2, #0
	str	r8, [sp, #24]
	bl	sceKernelWaitThreadEnd
	ldr	r3, [sp, #24]
	add	r5, r5, r3
	add	r3, sp, #40
	cmp	r4, r3
	bne	.L14
	movw	r0, #:lower16:.LC11
	movt	r0, #:upper16:.LC11
	bl	sceClibPrintf
	ldr	r3, [r7, #44]
	cmp	r3, #0
	ble	.L15
	ldr	r4, .L23
	movw	r8, #:lower16:.LC12
	movt	r8, #:upper16:.LC12
.L16:
	ldr	r1, [r4], #4
	mov	r0, r8
	bl	sceClibPrintf
	ldr	r3, [r7, #44]
	adds	r6, r6, #1
	cmp	r3, r6
	bgt	.L16
.L15:
	ldr	r3, [r7, #40]
	mov	r0, fp
	ldr	r4, [r3]
	bl	sceKernelFreeMemBlock
	mov	r2, r5
	mov	r3, r0
	mov	r1, r4
	movw	r0, #:lower16:.LC13
	movt	r0, #:upper16:.LC13
	bl	sceClibPrintf
	movs	r0, #0
	bl	sceKernelExitProcess
	add	sp, sp, #44
	pop	{r4, r5, r6, r7, r8, r9, r10, fp, pc}
.L24:
	.align	2
.L23:
	.word	.LANCHOR0+48
	.data
	.align	3
	.set	.LANCHOR0,. + 0
	.type	flags, %object
flags:
	.space	4
	.type	mutex, %object
mutex:
	.space	4
	.type	lw, %object
lw:
	.space	32
	.type	counter, %object
counter:
	.space	4
	.type	turns, %object
turns:
	.space	4
	.type	order, %object
order:
	.space	24
	.type	sema, %object
sema:
	.space	4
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
