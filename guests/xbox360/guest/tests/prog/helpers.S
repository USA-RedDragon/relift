    .text

    .globl __savegprlr_28
__savegprlr_14: std 14, -0x98(1)
__savegprlr_15: std 15, -0x90(1)
__savegprlr_16: std 16, -0x88(1)
__savegprlr_17: std 17, -0x80(1)
__savegprlr_18: std 18, -0x78(1)
__savegprlr_19: std 19, -0x70(1)
__savegprlr_20: std 20, -0x68(1)
__savegprlr_21: std 21, -0x60(1)
__savegprlr_22: std 22, -0x58(1)
__savegprlr_23: std 23, -0x50(1)
__savegprlr_24: std 24, -0x48(1)
__savegprlr_25: std 25, -0x40(1)
__savegprlr_26: std 26, -0x38(1)
__savegprlr_27: std 27, -0x30(1)
__savegprlr_28: std 28, -0x28(1)
__savegprlr_29: std 29, -0x20(1)
__savegprlr_30: std 30, -0x18(1)
__savegprlr_31: std 31, -0x10(1)
    stw 12, -0x8(1)
    blr

    .globl __restgprlr_28
__restgprlr_14: ld 14, -0x98(1)
__restgprlr_15: ld 15, -0x90(1)
__restgprlr_16: ld 16, -0x88(1)
__restgprlr_17: ld 17, -0x80(1)
__restgprlr_18: ld 18, -0x78(1)
__restgprlr_19: ld 19, -0x70(1)
__restgprlr_20: ld 20, -0x68(1)
__restgprlr_21: ld 21, -0x60(1)
__restgprlr_22: ld 22, -0x58(1)
__restgprlr_23: ld 23, -0x50(1)
__restgprlr_24: ld 24, -0x48(1)
__restgprlr_25: ld 25, -0x40(1)
__restgprlr_26: ld 26, -0x38(1)
__restgprlr_27: ld 27, -0x30(1)
__restgprlr_28: ld 28, -0x28(1)
__restgprlr_29: ld 29, -0x20(1)
__restgprlr_30: ld 30, -0x18(1)
__restgprlr_31: ld 31, -0x10(1)
    lwz 12, -0x8(1)
    mtlr 12
    blr

__savefpr_14: stfd 14, -0x90(12)
__savefpr_15: stfd 15, -0x88(12)
__savefpr_16: stfd 16, -0x80(12)
__savefpr_17: stfd 17, -0x78(12)
__savefpr_18: stfd 18, -0x70(12)
__savefpr_19: stfd 19, -0x68(12)
__savefpr_20: stfd 20, -0x60(12)
__savefpr_21: stfd 21, -0x58(12)
__savefpr_22: stfd 22, -0x50(12)
__savefpr_23: stfd 23, -0x48(12)
__savefpr_24: stfd 24, -0x40(12)
__savefpr_25: stfd 25, -0x38(12)
__savefpr_26: stfd 26, -0x30(12)
__savefpr_27: stfd 27, -0x28(12)
__savefpr_28: stfd 28, -0x20(12)
__savefpr_29: stfd 29, -0x18(12)
__savefpr_30: stfd 30, -0x10(12)
__savefpr_31: stfd 31, -0x8(12)
    blr

__restfpr_14: lfd 14, -0x90(12)
__restfpr_15: lfd 15, -0x88(12)
__restfpr_16: lfd 16, -0x80(12)
__restfpr_17: lfd 17, -0x78(12)
__restfpr_18: lfd 18, -0x70(12)
__restfpr_19: lfd 19, -0x68(12)
__restfpr_20: lfd 20, -0x60(12)
__restfpr_21: lfd 21, -0x58(12)
__restfpr_22: lfd 22, -0x50(12)
__restfpr_23: lfd 23, -0x48(12)
__restfpr_24: lfd 24, -0x40(12)
__restfpr_25: lfd 25, -0x38(12)
__restfpr_26: lfd 26, -0x30(12)
__restfpr_27: lfd 27, -0x28(12)
__restfpr_28: lfd 28, -0x20(12)
__restfpr_29: lfd 29, -0x18(12)
__restfpr_30: lfd 30, -0x10(12)
__restfpr_31: lfd 31, -0x8(12)
    blr

__savevmx_14: li 11, -0x120
    stvx 14, 11, 12
__savevmx_15: li 11, -0x110
    stvx 15, 11, 12
__savevmx_16: li 11, -0x100
    stvx 16, 11, 12
__savevmx_17: li 11, -0xf0
    stvx 17, 11, 12
__savevmx_18: li 11, -0xe0
    stvx 18, 11, 12
__savevmx_19: li 11, -0xd0
    stvx 19, 11, 12
__savevmx_20: li 11, -0xc0
    stvx 20, 11, 12
__savevmx_21: li 11, -0xb0
    stvx 21, 11, 12
__savevmx_22: li 11, -0xa0
    stvx 22, 11, 12
__savevmx_23: li 11, -0x90
    stvx 23, 11, 12
__savevmx_24: li 11, -0x80
    stvx 24, 11, 12
__savevmx_25: li 11, -0x70
    stvx 25, 11, 12
__savevmx_26: li 11, -0x60
    stvx 26, 11, 12
__savevmx_27: li 11, -0x50
    stvx 27, 11, 12
__savevmx_28: li 11, -0x40
    stvx 28, 11, 12
__savevmx_29: li 11, -0x30
    stvx 29, 11, 12
__savevmx_30: li 11, -0x20
    stvx 30, 11, 12
__savevmx_31: li 11, -0x10
    stvx 31, 11, 12
    blr

__restvmx_14: li 11, -0x120
    lvx 14, 11, 12
__restvmx_15: li 11, -0x110
    lvx 15, 11, 12
__restvmx_16: li 11, -0x100
    lvx 16, 11, 12
__restvmx_17: li 11, -0xf0
    lvx 17, 11, 12
__restvmx_18: li 11, -0xe0
    lvx 18, 11, 12
__restvmx_19: li 11, -0xd0
    lvx 19, 11, 12
__restvmx_20: li 11, -0xc0
    lvx 20, 11, 12
__restvmx_21: li 11, -0xb0
    lvx 21, 11, 12
__restvmx_22: li 11, -0xa0
    lvx 22, 11, 12
__restvmx_23: li 11, -0x90
    lvx 23, 11, 12
__restvmx_24: li 11, -0x80
    lvx 24, 11, 12
__restvmx_25: li 11, -0x70
    lvx 25, 11, 12
__restvmx_26: li 11, -0x60
    lvx 26, 11, 12
__restvmx_27: li 11, -0x50
    lvx 27, 11, 12
__restvmx_28: li 11, -0x40
    lvx 28, 11, 12
__restvmx_29: li 11, -0x30
    lvx 29, 11, 12
__restvmx_30: li 11, -0x20
    lvx 30, 11, 12
__restvmx_31: li 11, -0x10
    lvx 31, 11, 12
    blr

    .globl saved_mix
    .type saved_mix, @function
saved_mix:
    mflr 12
    bl __savegprlr_28
    addi 12, 1, -0x28
    bl __savefpr_30
    addi 12, 1, -0x40
    bl __savevmx_30
    stdu 1, -0x100(1)
    mr 28, 3
    mr 29, 4
    mr 30, 5
    lfd 30, 0(29)
    lfd 31, 8(29)
    lvx 30, 0, 30
    li 11, 16
    lvx 31, 11, 30
    mr 3, 28
    bl mix_leaf
    nop
    fadd 1, 30, 31
    stfd 1, 16(29)
    vadduwm 2, 30, 31
    li 11, 32
    stvx 2, 11, 30
    add 3, 3, 28
    addi 1, 1, 0x100
    addi 12, 1, -0x40
    bl __restvmx_30
    addi 12, 1, -0x28
    bl __restfpr_30
    b __restgprlr_28
    .size saved_mix, . - saved_mix
