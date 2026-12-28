#if defined(__riscv)
#define N_OPENAT 56
#define N_CLOSE 57
#define N_READ 63
#define N_WRITE 64
#define N_DUP 23
#define N_EXIT 93
#define N_MMAP 222
#define N_MPROTECT 226
#define N_MUNMAP 215
#define N_BRK 214
#define N_MREMAP 216
#define N_MSYNC 227
#define N_MINCORE 232
#define N_MADVISE 233
#if __riscv_xlen == 32
#define MMAP_OFF 1
#else
#define MMAP_OFF 4096
#endif

static long call6(long nr, long p0, long p1, long p2, long p3, long p4, long p5)
{
    register long a0 __asm__("a0") = p0;
    register long a1 __asm__("a1") = p1;
    register long a2 __asm__("a2") = p2;
    register long a3 __asm__("a3") = p3;
    register long a4 __asm__("a4") = p4;
    register long a5 __asm__("a5") = p5;
    register long a7 __asm__("a7") = nr;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5), "r"(a7) : "memory");
    return a0;
}
#elif defined(__x86_64__)
#define N_OPENAT 257
#define N_CLOSE 3
#define N_READ 0
#define N_WRITE 1
#define N_DUP 32
#define N_EXIT 60
#define N_MMAP 9
#define N_MPROTECT 10
#define N_MUNMAP 11
#define N_BRK 12
#define N_MREMAP 25
#define N_MSYNC 26
#define N_MINCORE 27
#define N_MADVISE 28
#define MMAP_OFF 4096

static long call6(long nr, long p0, long p1, long p2, long p3, long p4, long p5)
{
    register long r10 __asm__("r10") = p3;
    register long r8 __asm__("r8") = p4;
    register long r9 __asm__("r9") = p5;
    __asm__ volatile("syscall" : "+a"(nr) : "D"(p0), "S"(p1), "d"(p2), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return nr;
}
#endif

static long call4(long nr, long p0, long p1, long p2, long p3)
{
    return call6(nr, p0, p1, p2, p3, 0, 0);
}

static long memory_calls(void)
{
    long heap = call4(N_BRK, 0, 0, 0, 0);
    if (heap <= 0 || call4(N_BRK, heap + 4096, 0, 0, 0) != heap + 4096)
        return 12;
    *(volatile char *)(heap + 4095) = 'h';
    if (*(volatile char *)(heap + 4095) != 'h' || call4(N_BRK, heap, 0, 0, 0) != heap)
        return 13;
    long map = call6(N_MMAP, 0, 4096, 3, 0x22, -1, 0);
    if (map < 0 && map >= -4095)
        return 14;
    *(volatile char *)map = 'm';
    long area = call4(N_MREMAP, map, 4096, 8192, 1);
    if ((area < 0 && area >= -4095) || *(volatile char *)area != 'm')
        return 15;
    *(volatile char *)(area + 4096) = 'p';
    unsigned char residency[2] = { 0, 0 };
    if (call4(N_MINCORE, area, 8192, (long)residency, 0) || !(residency[0] & 1) || !(residency[1] & 1))
        return 16;
    if (call4(N_MSYNC, area, 8192, 5, 0) != -22 || call4(N_MSYNC, area, 8192, 4, 0))
        return 17;
    if (call4(N_MADVISE, area + 4096, 4096, 4, 0) || *(volatile char *)(area + 4096) != 0 || *(volatile char *)area != 'm')
        return 18;
    if (call4(N_MUNMAP, area, 8192, 0, 0) || call4(N_MINCORE, area, 8192, (long)residency, 0) != -12)
        return 19;
    return 0;
}

static long run(void)
{
    static const char content[4096] = "file";
    static const char next[] = "next";
    static const char filename[] = "basic-fd-fixture";
    char buf = 0;
    long fd = call4(N_OPENAT, -100, (long)filename, 0101, 0600);
    if (fd < 0)
        return 1;
    if (call4(N_WRITE, fd, (long)content, sizeof content, 0) != sizeof content ||
        call4(N_WRITE, fd, (long)next, sizeof next, 0) != sizeof next || call4(N_CLOSE, fd, 0, 0, 0))
        return 2;
    fd = call4(N_OPENAT, -100, (long)filename, 0, 0);
    if (fd < 0)
        return 3;
    long copy = call4(N_DUP, fd, 0, 0, 0);
    if (copy < 0 || copy == fd)
        return 4;
    if (call4(N_READ, fd, (long)&buf, 1, 0) != 1 || buf != 'f')
        return 5;
    if (call4(N_CLOSE, fd, 0, 0, 0) || call4(N_READ, fd, (long)&buf, 1, 0) != -9)
        return 6;
    if (call4(N_READ, copy, (long)&buf, 1, 0) != 1 || buf != 'i')
        return 7;
    long map = call6(N_MMAP, 0, 4096, 1, 2, copy, MMAP_OFF);
    if (map < 0 && map >= -4095)
        return 8;
    if (call4(N_CLOSE, copy, 0, 0, 0) || *(volatile const char *)map != 'n')
        return 9;
    if (call4(N_MPROTECT, map + 1, 4096, 0, 0) != -22 ||
        call4(N_MPROTECT, map, 4096, 0, 0) || call4(N_MPROTECT, map, 4096, 1, 0))
        return 10;
    if (*(volatile const char *)map != 'n' || call4(N_MUNMAP, map, 4096, 0, 0))
        return 11;
    return memory_calls();
}

__attribute__((noreturn)) void _start(void)
{
    call4(N_EXIT, run(), 0, 0, 0);
    __builtin_unreachable();
}
