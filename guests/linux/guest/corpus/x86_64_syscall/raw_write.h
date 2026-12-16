#include <sys/syscall.h>

static long sc3(long nr, long a, long b, long c)
{
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "0"(nr), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory", "cc");
    return r;
}

static long raw_write(void)
{
    static const char msg[] = "raw write\n";
    return sc3(SYS_write, 1, (long)msg, sizeof msg - 1);
}
