.syntax unified
.arch armv4t
.text
.arm
.globl start
start:
    push {r4, lr}
    mov r4, r0
    bl thunk_tick
    bl thunk_ord
    ldr r3, =0x12008
    mov lr, pc
    ldr pc, [r3]
    bl armfn
    ldr r3, =thumbfn
    mov lr, pc
    bx r3
    ldr r3, =0x12080
    ldr r3, [r3, #4]
    mov lr, pc
    bx r3
    mov r0, r4
    bl switchfn
    pop {r4, pc}
.ltorg
.org 0x100
thunk_tick:
    ldr ip, [pc]
    ldr pc, [ip]
    .word 0x12004
.org 0x110
thunk_ord:
    ldr ip, [pc]
    ldr pc, [ip]
    .word 0x12000
.org 0x120
.thumb
.thumb_func
thumb_thunk:
    ldr r3, [pc, #4]
    ldr r3, [r3]
    bx r3
    nop
    .word 0x12010
.org 0x200
.arm
armfn:
    push {r4, lr}
    bl armleaf
    pop {r4, pc}
.org 0x240
armleaf:
    mov r0, #1
    bx lr
.org 0x300
.thumb
.thumb_func
thumbfn:
    push {r4, lr}
    bl thumb_thunk
    ldr r3, =armleaf
    bl call_via_r3
    pop {r4, pc}
.ltorg
.org 0x380
.thumb_func
call_via_r3:
    bx r3
.org 0x400
.arm
vmeth0:
    mov r0, #0
    bx lr
.org 0x410
vmeth1:
    mov r0, #1
    bx lr
.org 0x500
switchfn:
    cmp r0, #3
    addls pc, pc, r0, lsl #2
    b dflt
    b case0
    b case1
    b case2
    b case3
case0:
    mov r0, #10
    bx lr
case1:
    mov r0, #11
    bx lr
case2:
    mov r0, #12
    bx lr
case3:
    mov r0, #13
    bx lr
dflt:
    mvn r0, #0
    bx lr
.org 0x600
    .word 0xe7f000f0
    .word 0xe7f000f0
.org 0x700
exported:
    mov r0, #7
    bx lr
.org 0x720
pdatafn:
    mov r0, #8
    bx lr
.org 0x740
.thumb
.thumb_func
pdata_thumb:
    movs r0, #9
    bx lr
.org 0x760
.arm
tls_cb:
    bx lr
