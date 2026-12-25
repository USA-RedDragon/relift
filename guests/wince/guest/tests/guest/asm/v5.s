.syntax unified
.arch armv5te
.text
.arm
.globl start
start:
    push {r4, lr}
    clz r0, r1
    ldr r3, =callee
    blx r3
    blx tfn
    pop {r4, pc}
.ltorg
.org 0x100
.type callee, %function
callee:
    mov r0, #1
    bx lr
.org 0x120
.thumb
.thumb_func
tfn:
    movs r0, #2
    bx lr
