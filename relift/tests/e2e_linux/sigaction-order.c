typedef struct {
    unsigned long handler, flags, restorer, mask;
} action;

static long exchange(long sig, const action *in, action *out)
{
    long result;
    register long bytes __asm__("r10") = 8;
    __asm__ volatile ("syscall" : "=a" (result) : "a" (13L), "D" (sig), "S" (in), "d" (out), "r" (bytes)
                      : "rcx", "r11", "memory");
    return result;
}

__attribute__((noreturn)) void _start(void)
{
    action next = {1, 0, 0, 0x2000}, old = {73, 0, 0, 0};
    action *bad = (action *)1;
    long status = 0;
    if (exchange(9, &next, &old) != -22 || old.handler != 73)
        status |= 1;
    if (exchange(0, &next, &old) != -22 || old.handler != 73)
        status |= 2;
    if (exchange(10, &next, bad) != -14)
        status |= 4;
    if (exchange(10, 0, &old) || old.handler != 1 || old.mask != next.mask)
        status |= 8;
    old.handler = 73;
    if (exchange(10, bad, &old) != -14 || old.handler != 73)
        status |= 16;
    if (exchange(10, 0, &old) || old.handler != 1 || old.mask != next.mask)
        status |= 32;
    if (exchange(9, bad, &old) != -14)
        status |= 64;
    __asm__ volatile ("syscall" :: "a" (231L), "D" (status) : "rcx", "r11", "memory");
    __builtin_unreachable();
}
