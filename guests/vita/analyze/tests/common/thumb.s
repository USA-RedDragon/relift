	.syntax unified
	.cpu cortex-a9
	.fpu neon
	.text
	.thumb
	.thumb_func
	.global module_start
module_start:
	push {r4, lr}
	movw r0, #:lower16:fptab
	movt r0, #:upper16:fptab
	ldr r1, [r0]
	blx r1
	movs r0, #2
	bl switcher
	bl switch_h
	bl it_func
	bl neon_func
	blx stub_a
	ldr r2, =arm_func
	blx r2
	movs r0, #0
	pop {r4, pc}
	.ltorg
	.thumb_func
switcher:
	cmp r0, #3
	bhi 5f
	tbb [pc, r0]
1:	.byte (10f-1b)/2, (11f-1b)/2, (12f-1b)/2, (13f-1b)/2
10:	movs r0, #10
	bx lr
11:	movs r0, #11
	bx lr
12:	movs r0, #12
	bx lr
13:	movs r0, #13
	bx lr
5:	movs r0, #0
	bx lr
	.thumb_func
switch_h:
	cmp r0, #2
	bhi.w 6f
	tbh [pc, r0, lsl #1]
2:	.hword (20f-2b)/2, (21f-2b)/2, (22f-2b)/2
20:	movw r0, #0x1234
	bx lr
21:	mov.w r0, #0x55
	bx lr
22:	adds r0, #3
	bx lr
6:	movs r0, #1
	bx lr
	.thumb_func
it_func:
	cmp r0, #5
	ite gt
	movgt r0, #1
	movle r0, #0
	itt eq
	addeq r0, r0, #4
	subeq.w r1, r1, #0x100
	bx lr
	.thumb_func
neon_func:
	vld1.32 {d0, d1}, [r0]
	vadd.i32 q0, q0, q0
	vst1.32 {d0, d1}, [r0]
	bx lr
	.thumb_func
ptr_target:
	push {r3, lr}
	blx stub_b
	pop {r3, pc}
	.thumb_func
	.global exported_fn
exported_fn:
	movs r0, #7
	bx lr
	.thumb_func
	.global module_stop
module_stop:
	movs r0, #0
	bx lr
	.arm
	.align 2
arm_func:
	push {r4, lr}
	mov r0, #1
	blx thumb_from_arm
	pop {r4, pc}
	.thumb
	.thumb_func
thumb_from_arm:
	adds r0, #1
	bx lr
	.arm
	.align 2
stub_a:
	mvn r0, #0
	bx lr
	nop
stub_b:
	mvn r0, #0
	bx lr
	nop
	.data
	.align 2
fptab:
	.word ptr_target
	.word 0
