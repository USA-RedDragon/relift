.text
main:
    b start
    .word 0
start:
    mov x1, #0x200000
    svc #1
    cbnz w0, fail
    mov x19, x1
    add x20, x19, #0x4000
    mrs x21, tpidrro_el0
    adr x1, port
    svc #0x1f
    cbnz w0, fail
    mov w22, w1
    adr x1, sm_init
    bl send
    adr x1, sm_get
    bl send
    ldr w22, [x21, #12]
    adr x1, init
    bl send
    adr x1, nrr
    mov x2, x20
    mov x3, #0x1000
    bl copy
    adr x1, register_nrr
    bl request
    str x20, [x21, #56]
    bl dispatch
    mov w24, #2
load:
    adr x1, nro
    mov x2, x19
    mov x3, #0x3000
    bl copy
    adr x1, load_nro
    bl request
    add x2, x19, #0x3000
    str x19, [x21, #56]
    str x2, [x21, #72]
    bl dispatch
    ldr x23, [x21, #32]
    cbz x23, fail
    ldr w1, [x23, #4]
    add x1, x23, x1
    ldrsw x2, [x1, #4]
    add x1, x1, x2
    ldr x2, [x1, #8]
    add x2, x23, x2
    ldp x3, x4, [x2]
    cmp x4, #1027
    b.ne fail
    ldr x5, [x2, #16]
    add x5, x23, x5
    str x5, [x23, x3]
    ldp x3, x4, [x2, #24]
    cmp w4, #1025
    b.ne fail
    lsr x4, x4, #32
    mov x5, #24
    ldr w10, [x23, #0x28]
    add x10, x23, x10
    ldr w6, [x23, #0x78]
    add x6, x10, x6
    madd x7, x4, x5, x6
    ldr w8, [x7]
    ldr w9, [x23, #0x70]
    add x9, x10, x9
    ldr w8, [x9, x8]
    adr x9, callback_name
    ldr w9, [x9]
    cmp w8, w9
    b.ne fail
    adr x9, callback_symbol
    ldr x9, [x9, #8]
    adr x10, main
    add x9, x10, x9
    str x9, [x23, x3]
    ldr x8, [x6, #56]
    add x8, x23, x8
    blr x8
    cmp w0, #42
    b.ne fail
    adr x1, unload_nro
    bl request
    str x23, [x21, #56]
    bl dispatch
    ldr w0, [x19, #0x3000]
    cmp w0, #42
    b.ne fail
    str wzr, [x19, #0x3000]
    subs w24, w24, #1
    b.ne load
    adr x1, unregister_nrr
    bl request
    str x20, [x21, #56]
    bl dispatch
    adr x0, done
    mov x1, #9
    svc #0x27
    svc #7
fail:
    adr x0, failed
    mov x1, #7
    svc #0x27
    svc #7
    b fail
callback:
    add w0, w0, #5
    ret
copy:
    ldp x4, x5, [x1], #16
    stp x4, x5, [x2], #16
    subs x3, x3, #16
    b.ne copy
    ret
request:
    mov x2, x21
    mov x3, #96
    b copy
send:
    mov x15, x30
    bl request
    mov x30, x15
dispatch:
    mov w0, w22
    svc #0x21
    cbnz w0, fail
    ldr w0, [x21, #24]
    cbnz w0, fail
    ret
.org 0x1000
    .byte 0
callback_name:
    .asciz "inc"
.org 0x1038
callback_symbol:
    .word 1, 0x10012
    .quad callback-main, 8
port:
    .asciz "sm:"
done:
    .ascii "unloaded\n"
failed:
    .ascii "failed\n"
.p2align 4
.macro pid_request cmd, words, flags=1, handle=0
    .word 4, 0x80000000+\words, \flags, 0, 0, \handle, 0, 0
    .ascii "SFCI"
    .word 0, \cmd, 0
    .quad 0
.endm
sm_init:
    pid_request 0, 10
sm_get:
    .word 4, 10, 0, 0
    .ascii "SFCI"
    .word 0, 1, 0
    .asciz "ldr:ro"
.p2align 3
init:
    pid_request 4, 10, 3, 0xffff8001
register_nrr:
    pid_request 2, 14
    .quad 0, 0x1000
load_nro:
    pid_request 0, 18
    .quad 0, 0x3000, 0, 0x1000
unload_nro:
    pid_request 1, 12
    .quad 0
unregister_nrr:
    pid_request 3, 12
    .quad 0
.org 0x2000
nro:
    b entry
    .word mod0-nro
    .quad 0
    .ascii "NRO0"
    .word 0, 0x3000, 0
    .word 0, 0x1000, 0x1000, 0x1000, 0x2000, 0x1000, 0x1000, 0
    .fill 32, 1, 0x22
    .word 0, 0, 0, 0
    .word names-nro-0x1000, names_end-names, symbols-nro-0x1000, symbols_end-symbols
entry:
    stp x29, x30, [sp, #-16]!
    adr x9, slots
    ldp x0, x8, [x9]
    ldr w0, [x0]
    blr x8
    adr x9, bss
    str w0, [x9]
    ldp x29, x30, [sp], #16
    ret
entry_end:
.org 0x3000
mod0:
    .ascii "MOD0"
    .word dynamic-mod0, bss-mod0, bss-mod0+0x1000, 0, 0, bss-mod0+8
names:
    .byte 0
    .asciz "inc"
    .asciz "entry"
names_end:
.p2align 3
symbols:
    .zero 24
    .word 1, 0x12
    .quad 0, 0
    .word 5, 0x10012
    .quad entry-nro, entry_end-entry
symbols_end:
rela:
    .quad slots-nro, 1027, value-nro
    .quad slots-nro+8, 0x100000401, 0
value:
    .word 37
.org 0x4000
slots:
    .quad 0, 0
dynamic:
    .quad 7, rela-nro, 8, 48, 9, 24
    .quad 5, names-nro, 10, names_end-names, 6, symbols-nro, 11, 24
    .quad 0, 0
.org 0x5000
bss:
nrr:
