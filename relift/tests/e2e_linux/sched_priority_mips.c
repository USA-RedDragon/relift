#if defined(__mips__)
#if _MIPS_SIM == _ABIO32
enum { nr_max = 4163, nr_min = 4164, nr_exit = 4001 };
#elif _MIPS_SIM == _ABIN32
enum { nr_max = 6143, nr_min = 6144, nr_exit = 6058 };
#else
enum { nr_max = 5143, nr_min = 5144, nr_exit = 5058 };
#endif
static long call(long selector, long arg)
{
    register long nr __asm__("$2") = selector;
    register long a0 __asm__("$4") = arg;
    register long err __asm__("$7");
    __asm__ volatile("syscall" : "+r"(nr), "=r"(err) : "r"(a0) : "memory");
    return err ? -nr : nr;
}
#elif defined(__x86_64__)
enum { nr_max = 146, nr_min = 147, nr_exit = 60 };
static long call(long selector, long arg)
{
    __asm__ volatile("syscall" : "+a"(selector) : "D"(arg) : "rcx", "r11", "memory");
    return selector;
}
#else
#error Unsupported Linux ABI
#endif

static int check(long nr, long rt)
{
    static const int policies[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, -1, (-2147483647 - 1), 2147483647, 0x40000000};
    for (unsigned i = 0; i < sizeof policies / sizeof *policies; ++i) {
        int p = policies[i];
        long expect = p == 1 || p == 2 ? rt : p >= 0 && p <= 7 && p != 4 ? 0 : -22;
        if (call(nr, p) != expect)
            return 1 + (int)i;
    }
#if __SIZEOF_LONG__ > 4
    if (call(nr, 0x100000001L) != rt || call(nr, 0x100000004L) != -22)
        return 14;
#endif
    return 0;
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    int hi = check(nr_max, 99);
    int lo = check(nr_min, 1);
    call(nr_exit, hi && lo ? 100 : hi ? 60 + hi : lo ? 80 + lo : 0);
    __builtin_unreachable();
}
