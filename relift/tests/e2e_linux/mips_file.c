#if ABI_BITS == 64
enum { Open = 5002, Read = 5000, Close = 5003, Brk = 5012, Fstat = 5005, Clock = 5222 };
#elif ABI_BITS == 32
enum { Open = 6002, Read = 6000, Close = 6003, Brk = 6012, Fstat = 6005, Clock = 6403 };
#else
#define WRITE_NR 4004
enum { Open = 4005, Read = 4003, Close = 4006, Brk = 4045, Fstat = 4215, Clock = 4403 };
#endif

static long call(long nr, long first, long second, long third)
{
    register long v0 __asm__("$2") = nr;
    register long a0 __asm__("$4") = first;
    register long a1 __asm__("$5") = second;
    register long a2 __asm__("$6") = third;
    register long failed __asm__("$7");
    __asm__ volatile("syscall" : "+r" (v0), "=r" (failed) : "r" (a0), "r" (a1), "r" (a2) : "memory");
    return failed ? -1 : v0;
}

__attribute__((noreturn)) void _start(void)
{
    static const char greeting[] = "read: ";
    long long stat[13], time[2];
    stat[7] = -1;
    time[0] = time[1] = -1;
    long fd = call(Open, (long)"stdin", 0, 0);
    long data = call(Brk, 0, 0, 0);
    int ok = fd >= 0 && call(Fstat, fd, (long)stat, 0) == 0 && stat[7] == 4 &&
        call(Clock, 0, (long)time, 0) == 0 && time[0] > 0 && time[1] >= 0 && time[1] < 1000000000 &&
        data > 0 && call(Brk, data + 4096, 0, 0) == data + 4096 &&
        call(Read, fd, data, 4) == 4 && call(Close, fd, 0, 0) == 0 &&
        call(Read, fd, data, 1) == -1 &&
        call(WRITE_NR, 1, (long)greeting, sizeof greeting - 1) == sizeof greeting - 1 &&
        call(WRITE_NR, 1, data, 4) == 4;
    call(EXIT_NR, ok ? 47 : 99, 0, 0);
    __builtin_unreachable();
}
