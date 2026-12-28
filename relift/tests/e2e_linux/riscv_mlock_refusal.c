#if defined(__riscv)
enum { n_mmap = 222, n_mlock = 228, n_madvise = 233, n_munmap = 215, n_exit = 93 };
static long call(long n, long p0, long p1, long p2, long p3, long p4, long p5)
{
    register long a0 __asm__("a0") = p0, a1 __asm__("a1") = p1, a2 __asm__("a2") = p2;
    register long a3 __asm__("a3") = p3, a4 __asm__("a4") = p4, a5 __asm__("a5") = p5, a7 __asm__("a7") = n;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5), "r"(a7) : "memory");
    return a0;
}
#else
enum { n_mmap = 9, n_mlock = 149, n_madvise = 28, n_munmap = 11, n_exit = 60 };
static long call(long n, long p0, long p1, long p2, long p3, long p4, long p5)
{
    register long r10 __asm__("r10") = p3, r8 __asm__("r8") = p4, r9 __asm__("r9") = p5;
    __asm__ volatile("syscall" : "+a"(n) : "D"(p0), "S"(p1), "d"(p2), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return n;
}
#endif

static long run(void)
{
    enum { page = 4096, pages = 17 };
    long start = call(n_mmap, 0, pages * page, 3, 0x22, -1, 0);
    if ((unsigned long)start >= (unsigned long)-4095)
        return 51;
#if defined(__riscv)
    const long denied = -11;
#else
    const long denied = -1;
#endif
    for (int i = 0; i < pages; ++i) {
        long addr = start + i * page;
        volatile char *byte = (volatile char *)addr;
        *byte = 'q';
        long r = call(n_mlock, addr, page, 0, 0, 0, 0);
        if (r != denied)
            return r == -12 ? 52 : 53;
    }
    for (int i = 0; i < pages; ++i) {
        long addr = start + i * page;
        if (call(n_madvise, addr, page, 4, 0, 0, 0) || *(volatile char *)addr)
            return 54;
    }
    return call(n_munmap, start, pages * page, 0, 0, 0, 0) ? 55 : 0;
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    call(n_exit, run(), 0, 0, 0, 0, 0);
    __builtin_unreachable();
}
