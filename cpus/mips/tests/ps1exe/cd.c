typedef unsigned int u32;
typedef unsigned char u8;
#define OUT ((volatile u32 *)0x1F801000)
#define CD ((volatile u8 *)0x1F801800)
static void command(u8 c, const u8 *p, int n)
{
    CD[0] = 0;
    for (int i = 0; i < n; i++)
        CD[2] = p[i];
    CD[1] = c;
}
static void ack(void)
{
    CD[0] = 1;
    CD[3] = 0x1F;
}
static u8 wait_for(u8 want)
{
    for (;;) {
        u8 t;
        CD[0] = 1;
        do
            t = CD[3] & 7;
        while (!t);
        if (t == want)
            return t;
        ack();
    }
}
int main(void)
{
    static const u8 loc[3] = {0x00, 0x02, 0x05};
    CD[0] = 1;
    CD[2] = 0x1F;
    ack();
    command(0x02, loc, 3);
    wait_for(3);
    ack();
    command(0x06, 0, 0);
    wait_for(3);
    ack();
    wait_for(1);
    CD[0] = 0;
    CD[3] = 0x80;
    ack();
    u32 first = 0, sum = 0;
    for (u32 i = 0; i < 0x800; i++) {
        u32 b = CD[2];
        if (i < 4)
            first |= b << (8 * i);
        sum += b;
    }
    command(0x09, 0, 0);
    wait_for(3);
    ack();
    wait_for(2);
    ack();
    OUT[0] = first;
    OUT[1] = sum;
    OUT[2] = 0xC0FFEE;
    for (;;) {
    }
}
void __start(void) { __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n jal main\n nop"); }
