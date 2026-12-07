/* lswx and stswx with the byte count in XER, against the machine's results. */
#include <coreinit/debug.h>
#include <stdint.h>

static uint8_t src[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

static void lsw(uint32_t n, uint32_t *r5, uint32_t *r6, uint32_t *r7)
{
    register uint32_t a asm("r5") = 0xAAAAAAAA, b asm("r6") = 0xBBBBBBBB, c asm("r7") = 0xCCCCCCCC;
    register uint32_t cnt asm("r10") = n;
    register const uint8_t *p asm("r8") = src;
    register uint32_t z asm("r9") = 0;
    asm volatile("mtxer %4\n lswx 5, %3, %5"
                 : "+r"(a), "+r"(b), "+r"(c)
                 : "r"(p), "r"(cnt), "r"(z)
                 : "memory", "xer");
    *r5 = a; *r6 = b; *r7 = c;
}

static void stsw(uint32_t n, uint8_t *dst)
{
    register uint32_t a asm("r5") = 0x01020304, b asm("r6") = 0x05060708, c asm("r7") = 0x090A0B0C;
    register uint32_t cnt asm("r10") = n;
    register uint8_t *p asm("r8") = dst;
    register uint32_t z asm("r9") = 0;
    asm volatile("mtxer %4\n stswx 5, %3, %5"
                 :
                 : "r"(a), "r"(b), "r"(c), "r"(p), "r"(cnt), "r"(z)
                 : "memory", "xer");
}

int main(void)
{
    uint32_t counts[] = {0, 1, 3, 4, 6, 8, 9, 12};
    for (unsigned i = 0; i < sizeof counts / sizeof *counts; i++) {
        uint32_t a, b, c;
        lsw(counts[i], &a, &b, &c);
        OSReport("lswx %2u: %08x %08x %08x\n", counts[i], a, b, c);
        uint8_t out[16] = {0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE};
        stsw(counts[i], out);
        uint32_t w[4];
        for (int k = 0; k < 4; k++)
            w[k] = (uint32_t)out[4 * k] << 24 | (uint32_t)out[4 * k + 1] << 16 | (uint32_t)out[4 * k + 2] << 8 | out[4 * k + 3];
        OSReport("stswx %2u: %08x %08x %08x %08x\n", counts[i], w[0], w[1], w[2], w[3]);
    }
    return 0;
}
