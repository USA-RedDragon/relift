/**
 * The SIO0 oracle test program: a pad on port 1 (none on port 2) and a
 * memory card in slot 1 (none in slot 2). It first sends A5h 5Ah with /CS
 * high as a start mark for the traces, then the cases, each a whole
 * exchange with /CS low, each byte waited for (RX not empty) and its /ACK
 * waited for with a timeout. It waits on RX not empty and on fixed delays
 * only, never on SR bits 0 and 2, where psx-spx and the oracle differ:
 *   1 pad read 01 42 00 00 00 on port 1
 *   2 pad read on port 2 (nothing there)
 *   3 card write sector 3Fh (clears FLAG bit 3)
 *   4 card read sector 3Fh
 *   5 card write with a bad checksum
 *   6 card read of sector 400h (bad sector)
 *   7 card Get ID ('S')
 *   8 card invalid command
 *   9 card read on slot 2 (no card)
 *  10 pad read on port 1 again
 *  11 an IRQ7 poll of port 1: up to 9 bytes, each /ACK waited for as IRQ7
 *     in I_STAT with a timeout and acknowledged at once in psx-spx's order
 *     (I_STAT bit 7 first, then CR bit 4), stopping at the first byte
 *     without one; acknowledging while /ACK is still low re-triggers IRQ7
 *     (psx-spx), so this exchanges one byte more than the pad sends
 *  12 the same poll of port 2 (nothing there)
 */
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;
#define OUT ((volatile u32 *)0x1F801000)
#define IMASK (*(volatile u32 *)0x1F801074)
#define ISTAT (*(volatile u32 *)0x1F801070)
#define DATA (*(volatile u8 *)0x1F801040)
#define STAT (*(volatile u32 *)0x1F801044)
#define MODE (*(volatile u16 *)0x1F801048)
#define CTRL (*(volatile u16 *)0x1F80104A)
#define BAUD (*(volatile u16 *)0x1F80104E)

static u8 xfer(u8 b)
{
    DATA = b;
    while (!(STAT & 2)) {
    }
    u8 in = DATA;
    for (u32 i = 0; i < 4000; i++) {
        if (STAT & 0x200) {
            CTRL = CTRL | 0x10;
            for (volatile u32 k = 0; k < 20; k++) {
            }
            return in;
        }
    }
    return in;
}

static void exchange(u32 port, const u8 *b, u32 n)
{
    CTRL = 0x1003 | (port ? 0x2000 : 0);
    (void)DATA;
    for (volatile u32 k = 0; k < 50; k++) {
    }
    for (u32 i = 0; i < n; i++)
        xfer(b[i]);
    CTRL = 0;
    for (volatile u32 k = 0; k < 200; k++) {
    }
}

static u8 buf[140];

static void card_write(u32 sector, int bad)
{
    buf[0] = 0x81;
    buf[1] = 'W';
    buf[2] = buf[3] = 0;
    buf[4] = (u8)(sector >> 8);
    buf[5] = (u8)sector;
    u8 x = buf[4] ^ buf[5];
    for (u32 i = 0; i < 128; i++) {
        buf[6 + i] = (u8)(i * 7 + 1);
        x ^= buf[6 + i];
    }
    buf[134] = bad ? (u8)(x ^ 0x55) : x;
    buf[135] = buf[136] = buf[137] = 0;
    exchange(0, buf, 138);
}

static void card_read(u32 slot, u32 sector)
{
    for (u32 i = 0; i < 140; i++)
        buf[i] = 0;
    buf[0] = 0x81;
    buf[1] = 'R';
    buf[4] = (u8)(sector >> 8);
    buf[5] = (u8)sector;
    exchange(slot, buf, 140);
}

static u32 irq_poll(u32 port)
{
    u32 n = 0;
    ISTAT = ~0x80u;
    CTRL = 0x1003 | (port ? 0x2000 : 0);
    (void)DATA;
    for (volatile u32 k = 0; k < 50; k++) {
    }
    static const u8 cmd[9] = {0x01, 0x42, 0, 0, 0, 0, 0, 0, 0};
    for (u32 i = 0; i < 9; i++) {
        DATA = cmd[i];
        u32 t = 0;
        while (!(ISTAT & 0x80) && t < 3000)
            t++;
        while (!(STAT & 2)) {
        }
        buf[i] = DATA;
        n++;
        if (!(ISTAT & 0x80))
            break;
        ISTAT = ~0x80u;
        CTRL = CTRL | 0x10;
    }
    CTRL = 0;
    for (volatile u32 k = 0; k < 200; k++) {
    }
    return n;
}

int main(void)
{
    IMASK = 0;
    CTRL = 0x40;
    MODE = 0x000D;
    BAUD = 0x0088;
    CTRL = 0x0001;
    DATA = 0xA5;
    for (volatile u32 k = 0; k < 400; k++) {
    }
    DATA = 0x5A;
    for (volatile u32 k = 0; k < 400; k++) {
    }
    static const u8 pad[5] = {0x01, 0x42, 0x00, 0x00, 0x00};
    exchange(0, pad, 5);
    exchange(1, pad, 5);
    card_write(0x3F, 0);
    card_read(0, 0x3F);
    card_write(0x3F, 1);
    card_read(0, 0x400);
    static const u8 s[10] = {0x81, 'S', 0, 0, 0, 0, 0, 0, 0, 0};
    exchange(0, s, 10);
    static const u8 bad[4] = {0x81, 'X', 0, 0};
    exchange(0, bad, 4);
    card_read(1, 0x3F);
    exchange(0, pad, 5);
    u32 a = irq_poll(0);
    u32 b = irq_poll(1);
    OUT[0] = a;
    OUT[1] = b;
    OUT[2] = 0xC0FFEE;
    for (;;) {
    }
    OUT[0] = 1;
    OUT[1] = 2;
    OUT[2] = 0xC0FFEE;
    for (;;) {
    }
}
void __start(void) { __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n jal main\n nop"); }
