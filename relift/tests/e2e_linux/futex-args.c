static long futex(unsigned *word, unsigned op, unsigned val, unsigned *other, unsigned val3)
{
    long out;
    register unsigned long arg4 __asm__("r10") = 0;
    register unsigned *arg5 __asm__("r8") = other;
    register unsigned long arg6 __asm__("r9") = val3;
    __asm__ volatile ("syscall" : "=a" (out) : "a" (202L), "D" (word), "S" ((unsigned long)op),
                      "d" ((unsigned long)val), "r" (arg4), "r" (arg5), "r" (arg6) : "rcx", "r11", "memory");
    return out;
}

__attribute__((noreturn)) void _start(void)
{
    unsigned a = 7, b = 8;
    unsigned *misaligned = (unsigned *)((unsigned char *)&a + 1);
    unsigned *unmapped = (unsigned *)16384UL;
    unsigned status = 0;
    if (futex(misaligned, 128, 7, 0, 0) != -22)
        status |= 1;
    if (futex(misaligned, 129, 1, 0, 0) != -22)
        status |= 2;
    if (futex(&a, 384, 9, 0, 0) != -38)
        status |= 4;
    if (futex(unmapped, 129, 1, 0, 0) != 0 || futex(unmapped, 1, 1, 0, 0) != -14)
        status |= 8;
    if (futex(&a, 133, 0, &b, 0x10fff000) != 0 || b != 7)
        status |= 16;
    if (futex(&a, 131, 0, misaligned, 0) != -22)
        status |= 32;
    __asm__ volatile ("syscall" :: "a" (231L), "D" ((unsigned long)status) : "rcx", "r11", "memory");
    __builtin_unreachable();
}