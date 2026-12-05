typedef unsigned int u32;
#define OUT ((volatile u32 *)0x1F801000)
#define GP0 (*(volatile u32 *)0x1F801810)
#define GP1 (*(volatile u32 *)0x1F801814)
static u32 xy(int x, int y) { return ((u32)y << 16) | ((u32)x & 0xFFFF); }
int main(void)
{
    GP1 = 0x00000000;
    GP1 = 0x08000001;
    GP1 = 0x05000000;
    GP1 = 0x03000000;
    GP0 = 0xE1000400;
    GP0 = 0xE3000000;
    GP0 = 0xE4000000 | (239 << 10) | 319;
    GP0 = 0xE5000000;
    GP0 = 0x02400000;
    GP0 = xy(0, 0);
    GP0 = xy(320, 240);
    GP0 = 0x300000FF;
    GP0 = xy(40, 200);
    GP0 = 0x0000FF00;
    GP0 = xy(280, 200);
    GP0 = 0x00FF0000;
    GP0 = xy(160, 20);
    GP0 = 0x6000C000;
    GP0 = xy(10, 10);
    GP0 = xy(16, 16);
    GP0 = 0x62FFFFFF;
    GP0 = xy(100, 210);
    GP0 = xy(120, 20);
    GP0 = 0x40FFFFFF;
    GP0 = xy(0, 239);
    GP0 = xy(319, 0);
    OUT[0] = 1;
    OUT[1] = 2;
    OUT[2] = 0xC0FFEE;
    for (;;) {
    }
}
void __start(void) { __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n jal main\n nop"); }
