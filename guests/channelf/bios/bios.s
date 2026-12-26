/**
 * relift's own Fairchild Channel F BIOS: the two 1 KiB PSUs (0x0000-0x03FF
 * and 0x0400-0x07FF) as one 2 KiB image. MIT licensed, part of relift.
 *
 * Written from relift's behavioural specification of the console BIOS
 * (entry points, results, port timing and clock counts) without the
 * original code: every routine is our own, timed to the specified clocks.
 * The font glyphs are our own drawings with the specified lit-pixel counts
 * and palette columns. The built-in games are a stub in this version.
 */

PUSHK = 0x0107
POPK = 0x011E

        .org 0x0000
reset:  LISU 7
        LISL 7
rclr:   LR A,IS
        AI 0xFF
        LR IS,A
        CLR
        LR S,A
        NOP
        BC rclr
        LISL 3
        LI 0x28
        LR S,A
        DCI 0x0800
        LM
        CI 0x55
        BNZ builtin
        JMP 0x0802

builtin:
        LI 0xD6
        LR 3,A
        PI clearscreen
        .assert $ == 0x0020
bgame:  LI 0x4A
        LR 0,A
        PI prompt
        .assert $ == 0x0026
        BR bgame

        .org 0x0083
speedtable:
        .db 0x22, 0x13, 0x07, 0x03, 0x03
        .assert $ == 0x0088
getflags:
        LISU 4
        LISL 6
        LR A,D
        LR 1,A
        LR A,S
        LR 0,A
        POP

        .assert $ == 0x008F
delay:  LI 0xFF
        LR 6,A
dinner: DS 6
        BNZ dinner
        DS 5
        BNZ delay
        POP

        .assert $ == 0x0099
prompt: LR K,P
        PI PUSHK
        LI 0x33
        LR 1,A
        LI 0x13
        LR 2,A
        PI drawchar
        .assert $ == 0x00A6
        LI 0x8B
        LR 0,A
        PI drawchar
        .assert $ == 0x00AC
        PI waitkey
        LI 0x33
        LR 1,A
        LI 0x13
        LR 2,A
        LIS 0xD
        LR 0,A
        PI drawchar
        .assert $ == 0x00BA
        PI drawchar
        .assert $ == 0x00BD
        PI POPK
        PK

        .assert $ == 0x00C1
waitkey:
        INS 0
        COM
        NI 0x0F
        BZ waitkey
        LR 4,A
        LI 0xFF
        LR 5,A
wdeb:   DS 5
        BNZ wdeb
        BR delay

        .assert $ == 0x00D0
clearscreen:
        LR K,P
        PI PUSHK
        CLR
        LR 2,A
ctop:   LI 0x7E
        LR 1,A
        LR A,3
        OI 0x10
        LR 0,A
        PI drawchar
        .assert $ == 0x00E0
        LIS 5
        LR 1,A
cblank: LIS 0xD
        LR 0,A
        PI drawchar
        .assert $ == 0x00E7
        DS 1
        LR A,1
        CI 0x73
        BNZ cblank
        LR A,2
        AI 5
        LR 2,A
        LISU 3
        LISL 7
        LIS 3
        NS S
        LR A,2
        BZ cend
        CI 0x31
        BP ctop
        CLR
        LR 3,A
        LR A,2
cend:   CI 0x41
        BNZ ctop
        .assert $ == 0x0103
        PI POPK
        PK

        .assert $ == 0x0107
pushk:  LR A,IS
        LR 7,A
        LISU 7
        LISL 3
        LR A,S
        LR IS,A
        LR A,KU
        LR S,A
        LR A,IS
        INC
        LR IS,A
        LR A,KL
        LR S,A
        LR A,IS
        INC
        LR IS,A
        LR A,IS
        LISU 7
        LISL 3
        LR S,A
        LR A,7
        LR IS,A
        POP

        .assert $ == 0x011E
popk:   LR A,IS
        LR 7,A
        LISU 7
        LISL 3
        LR A,S
        AI 0xFF
        LR IS,A
        LR A,S
        LR KL,A
        LR A,IS
        AI 0xFF
        LR IS,A
        LR A,S
        LR KU,A
        LR A,IS
        LISU 7
        LISL 3
        LR S,A
        LR A,7
        LR IS,A
        POP
        .assert $ == 0x0135

        .org 0x0224
selectmenu:
        LR K,P
        PI PUSHK
smloop: LI 0x85
        LR 0,A
        PI prompt
        .assert $ == 0x022E
        LR A,4
        CI 8
        BNZ smmode
        PI POPK
        PK
        .assert $ == 0x0237
smmode: CI 2
        BNZ smtime
        LI 0x8E
        LR 0,A
        PI prompt
        .assert $ == 0x0241
        LR A,4
        LISU 3
        LISL 4
        LR S,A
        BR smloop
smtime: CI 1
        BNZ smloop
        LI 0x8C
        LR 0,A
        PI prompt
        .assert $ == 0x0251
        DCI timetable
        LR A,4
        SR 1
        ADC
        LM
        LISU 7
        LISL 1
        LR I,A
        CLR
        LR S,A
        LISU 6
        LISL 7
        LIS 0xF
        LR S,A
        PI drawtimer
        .assert $ == 0x0264
        LISU 4
        LISL 5
        LR A,S
        OI 0x20
        LR S,A
        BR smloop
        .assert $ == 0x026C
timetable:
        .db 0x02, 0x05, 0x10, 0x10, 0x20

        .assert $ == 0x0271
drawtimer:
        LR K,P
        PI PUSHK
        LISU 7
        LISL 2
        LR A,D
        LR 4,A
        LR A,S
        LR 3,A
        SR 4
        OI 0x80
        LR 0,A
        LI 0x2A
        LR 1,A
        LI 0x33
        LR 2,A
        PI drawchar
        .assert $ == 0x0288
        LR A,3
        NI 0x0F
        OI 0x80
        LR 0,A
        PI drawchar
        .assert $ == 0x0291
        LI 0x91
        LR 0,A
        PI drawchar
        .assert $ == 0x0297
        LR A,4
        SR 4
        OI 0x80
        LR 0,A
        PI drawchar
        .assert $ == 0x029F
        LR A,4
        NI 0x0F
        OI 0x80
        LR 0,A
        PI drawchar
        .assert $ == 0x02A8
        PI POPK
        PK

        .assert $ == 0x02AC
scoreleft:
        LR K,P
        PI PUSHK
        LISL 6
        LI 0x17
        BR score
        .assert $ == 0x02B5
scoreright:
        LR K,P
        PI PUSHK
        LISL 7
        LI 0x50
score:  LR 1,A
        LI 0x33
        LR 2,A
        LISU 2
        LI 0x67
        ASD S
        LR S,A
        SR 4
        OI 0x40
        LR 0,A
        NOP
        PI drawchar
        .assert $ == 0x02CD
        LR A,S
        NI 0x0F
        OI 0x40
        LR 0,A
        PI drawchar
        .assert $ == 0x02D6
        PI POPK
        PK
        .assert $ == 0x02DA

        .org 0x0679
drawchar:
        DCI font
drawchardc:
        LR K,P
        PI PUSHK
        LR A,IS
        LISU 6
        LISL 4
        LR I,A
        LR A,3
        LR I,A
        LR A,4
        LR S,A
        LIS 5
        LR 4,A
        LR A,0
        NI 0xC0
        LR 3,A
        XS 0
        LR 0,A
        NI 0x3F
        CI 0x15
        BNZ dc30
        LISU 4
        LISL 0
        LIS 2
        LR 4,A
        PI moveobj
        .assert $ == 0x069D
        LI 0x15
        LR 0,A
        .assert $ == 0x06A0
dcblit: PI blit
        LR A,1
        AI 6
        LR 1,A
        LISU 6
        LISL 6
        LR A,D
        LR 4,A
        LR A,D
        LR 3,A
        LR A,S
        LR IS,A
        NOP
        PI POPK
        PK
        .assert $ == 0x06B4
dc30:   CI 0x30
        BNZ dc31
        LISU 2
        LISL 1
        PI moveobj
        .assert $ == 0x06BD
        LISL 0
        LR A,S
        LR 0,A
        BR dcblit
dc31:   CI 0x31
        BNZ dc32
        LISU 2
        LISL 4
        PI moveobj
        .assert $ == 0x06CB
        LISL 3
        LR A,S
        LR 0,A
        BR dcblit
dc32:   CI 0x32
        BNZ dc33
        LISU 3
        LISL 0
        PI moveobj
        .assert $ == 0x06D9
        LI 0x14
        LR 0,A
        BR dcblit
dc33:   CI 0x33
        BNZ dcblit
        LISU 3
        LISL 2
        PI moveobj
        .assert $ == 0x06E7
        LI 0x14
        LR 0,A
        BR dcblit

        .assert $ == 0x06EC
moveobj:
        LR K,P
        PI PUSHK
        LR A,S
        XS 1
        BNZ momove
        LR A,I
        LR A,D
        XS 2
        BZ mosame
momove: LR A,1
        LR 5,A
        LR A,2
        LR 6,A
        LR A,S
        LR 1,A
        LR A,5
        LR I,A
        LR A,S
        LR 2,A
        LR A,6
        LR D,A
        LIS 0xD
        LR 0,A
        DCI font
        PI blit
        DCI font
        LR A,I
        LR 1,A
        LR A,D
        LR 2,A
mosame: PI POPK
        PK

        .assert $ == 0x0718
blit:   LR A,0
        SL 1
        ADC
        AS 0
        ADC
        LI 0x40
        OUTS 0
        LR A,4
        LR 6,A
brow:   LR 5,A
        LM
        LR 7,A
        LR A,2
        XI 0xFF
        NI 0x3F
        LR 8,A
        NOP
        INS 5
        NI 0xC0
        AS 8
        OUTS 5
bpix:   LR A,1
        COM
        AI 4
        OUTS 4
        LR A,7
        NS 7
        LR A,3
        BM blit1
        CLR
blit1:  COM
        DS 8
        OUTS 1
        LR A,7
        SL 1
        LR 7,A
        LI 0x60
        OUTS 0
        LI 0x50
        OUTS 0
        LR A,1
        INC
        LR 1,A
        LIS 4
        LR 8,A
bwait:  DS 8
        BNZ bwait
        DS 5
        BNZ bpix
        LR A,1
        COM
        AS 4
        COM
        LR 1,A
        LR A,2
        INC
        LR 2,A
        LR A,4
        DS 6
        BNZ brow
        LR A,4
        COM
        INC
        AS 2
        LR 2,A
        CLR
        OUTS 0
        POP

        .assert $ == 0x0767
/** Glyphs 0x00-0x1D, 5 rows each, pixel columns in bits 7-3. */
font:   .db 0xF8, 0x88, 0x88, 0x88, 0xF8
        .db 0x20, 0x20, 0x20, 0x20, 0x20
        .db 0xF8, 0x08, 0xF8, 0x80, 0xF8
        .db 0xF8, 0x08, 0xF8, 0x08, 0xF8
        .db 0x88, 0x88, 0xF8, 0x08, 0x08
        .db 0xF8, 0x80, 0xF8, 0x08, 0xF8
        .db 0xF8, 0x80, 0xF8, 0x88, 0xF8
        .db 0xF8, 0x08, 0x10, 0x20, 0x20
        .db 0xF8, 0x88, 0xF8, 0x88, 0xF8
        .db 0xF8, 0x88, 0xF8, 0x08, 0xF8
        .db 0xF8, 0x80, 0x98, 0x88, 0xF8
        .db 0xF8, 0x08, 0x38, 0x00, 0x20
        .db 0xF8, 0x20, 0x20, 0x20, 0x20
        .db 0x00, 0x00, 0x00, 0x00, 0x00
        .db 0xF8, 0xA8, 0xA8, 0xA8, 0xA8
        .db 0x88, 0x50, 0x20, 0x50, 0x88
        .db 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
        .db 0x00, 0x20, 0x00, 0x20, 0x00
        .db 0x00, 0x00, 0xF8, 0x00, 0x00
        .db 0x50, 0x50, 0x50, 0x50, 0x50
        .db 0xA0, 0xA0, 0xA0, 0xA0, 0xA0
        .db 0xC0, 0xC0, 0x00, 0x00, 0x00
        .db 0x08, 0x08, 0x08, 0x08, 0x08
        .db 0x20, 0x20, 0x20, 0x20, 0x20
        .db 0x10, 0x10, 0x20, 0x40, 0x40
        .db 0x08, 0x10, 0x20, 0x40, 0x80
        .db 0x00, 0x18, 0x60, 0x80, 0x00
        .db 0x00, 0x80, 0x60, 0x18, 0x00
        .db 0x80, 0x40, 0x20, 0x10, 0x08
        .db 0x40, 0x40, 0x20, 0x10, 0x10
        .assert $ == 0x07FD
        .db 0x00, 0x00, 0x00
