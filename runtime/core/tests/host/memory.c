/* Include the CPU ABI under test with -include. Also runs freestanding under qemu-ppc. */
static int check(void)
{
    uint8_t b[18];
    for (unsigned i = 0; i < sizeof b; i++)
        b[i] = (uint8_t)i;
    if (rl_ld16(b, 1) != 0x0201 || rl_ld32(b, 1) != 0x04030201 || rl_ld64(b, 1) != 0x0807060504030201ULL)
        return 1;
    rl_st16(b, 1, 0x1234);
    rl_st32(b, 3, 0x56789abc);
    rl_st64(b, 7, 0x1122334455667788ULL);
    if (b[1] != 0x34 || b[2] != 0x12 || b[3] != 0xbc || b[6] != 0x56 || b[7] != 0x88 || b[14] != 0x11)
        return 2;
#ifdef RL_TEST_WIDE_MEMORY
    rl_u128 x = rl_ld128(b, 1);
#ifdef __SIZEOF_INT128__
    uint64_t lo = (uint64_t)x, hi = (uint64_t)(x >> 64);
#else
    uint64_t lo = x.lo, hi = x.hi;
#endif
    if (lo != 0x778856789abc1234ULL || hi != 0x100f112233445566ULL)
        return 3;
    rl_st128(b, 0, x);
    if (b[0] != 0x34 || b[15] != 16 || b[17] != 17)
        return 4;
#endif
    return 0;
}

#ifdef RL_TEST_PPC_START
void _start(void)
{
    __asm__ volatile("mr 3,%0; li 0,1; sc" : : "r"(check()) : "r0", "r3", "memory");
}
#else
int main(void) { return check(); }
#endif
