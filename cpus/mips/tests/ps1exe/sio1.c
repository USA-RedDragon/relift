typedef unsigned u32;
typedef unsigned short u16;
typedef unsigned char u8;

#define REG32(addr) (*(volatile u32 *)(addr))
#define REG16(addr) (*(volatile u16 *)(addr))
#define REG8(addr) (*(volatile u8 *)(addr))

int __start(void)
{
    u32 status = REG32(0x1f801054);
    REG32(0x1f801058) = 0x00050137;
    REG8(0x1f801059) = 2;
    u32 mode_ctrl = REG32(0x1f801058);
    REG32(0x1f80105c) = 0x12345678;
    u32 misc_baud = (u32)REG16(0x1f80105e) << 16 | REG16(0x1f80105c);
    REG8(0x1f80105a) = 0x40;
    u32 after = REG32(0x1f801058) | REG32(0x1f80105c);
    REG32(0x1f801000) = status | ((mode_ctrl == 0x00050237) << 8);
    REG32(0x1f801004) = (misc_baud == 0x12345678) | ((after == 0) << 1);
    REG32(0x1f801008) = 0xc0ffee;
    return 0;
}
