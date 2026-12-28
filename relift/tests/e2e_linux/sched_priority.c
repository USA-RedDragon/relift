#if defined(__powerpc__) && !defined(__powerpc64__)
enum { priority_max = 159, priority_min = 160, quit = 1 };
static long call(long nr, long arg)
{
    register long r0 __asm__("r0") = nr;
    register long r3 __asm__("r3") = arg;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : : "cr0", "memory");
    return r3;
}
#elif defined(__riscv)
enum { priority_max = 125, priority_min = 126, quit = 93 };
static long call(long nr, long arg)
{
    register long a0 __asm__("a0") = arg;
    register long a7 __asm__("a7") = nr;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
    return a0;
}
#elif defined(__x86_64__)
enum { priority_max = 146, priority_min = 147, quit = 60 };
static long call(long nr, long arg)
{
    long out;
    __asm__ volatile("syscall" : "=a"(out) : "a"(nr), "D"(arg) : "rcx", "r11", "memory");
    return out;
}
#endif

static int check(void)
{
    long max_fifo = call(priority_max, 1);
    long min_fifo = call(priority_min, 1);
    if (max_fifo == -38 || min_fifo == -38)
        return 140 + (max_fifo == -38) + 2 * (min_fifo == -38);
    if (max_fifo != 99 || min_fifo != 1)
        return 144;

    const int policies[] = {-1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 0x40000000, 0x7fffffff};
    for (unsigned i = 0; i < sizeof policies / sizeof *policies; ++i) {
        int policy = policies[i];
        int rt = policy == 1 || policy == 2;
        int valid = policy >= 0 && policy <= 7 && policy != 4;
        if (call(priority_max, policy) != (rt ? 99 : valid ? 0 : -22))
            return 150 + (int)i;
        if (call(priority_min, policy) != (rt ? 1 : valid ? 0 : -22))
            return 170 + (int)i;
    }
    return 0;
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    call(quit, check());
    __builtin_unreachable();
}
