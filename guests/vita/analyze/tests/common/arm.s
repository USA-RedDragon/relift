	.syntax unified
	.cpu cortex-a9
	.fpu neon
	.text
	.arm
	.align 2
	.global module_start
	.type module_start, %function
module_start:
	push {r4, lr}
	mov r0, #1
	bl dispatch
	movw r1, #:lower16:by_address
	movt r1, #:upper16:by_address
	blx r1
	bl vfp_func
	bl stub_c
	mov r0, #0
	pop {r4, pc}
	.type dispatch, %function
dispatch:
	cmp r0, #2
	ldrls pc, [pc, r0, lsl #2]
	b 9f
	.word 30f
	.word 31f
	.word 32f
30:	mov r0, #30
	bx lr
31:	mov r0, #31
	bx lr
32:	mov r0, #32
	bx lr
9:	mvn r0, #0
	bx lr
	.type by_address, %function
by_address:
	add r0, r0, #5
	bx lr
	.type vfp_func, %function
vfp_func:
	vmov d0, r0, r1
	vadd.f64 d1, d0, d0
	vmov r0, r1, d1
	bx lr
	.global module_stop
	.type module_stop, %function
module_stop:
	mov r0, #0
	bx lr
	.align 2
stub_c:
	mvn r0, #0
	bx lr
	nop
	.data
	.align 2
	.word 0
