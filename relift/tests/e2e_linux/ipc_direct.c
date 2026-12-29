#if defined(__powerpc__)
static long call(long nr, long a, long b, long c, long d, long e)
{
    register long r0 __asm__("r0") = nr, r3 __asm__("r3") = a, r4 __asm__("r4") = b;
    register long r5 __asm__("r5") = c, r6 __asm__("r6") = d, r7 __asm__("r7") = e;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5), "r"(r6), "r"(r7) : "memory", "cr0");
    return r3;
}
#elif defined(__riscv)
static long call(long nr, long a, long b, long c, long d, long e)
{
    register long a0 __asm__("a0") = a, a1 __asm__("a1") = b, a2 __asm__("a2") = c;
    register long a3 __asm__("a3") = d, a4 __asm__("a4") = e, a7 __asm__("a7") = nr;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a7) : "memory");
    return a0;
}
#elif defined(__x86_64__)
static long call(long nr, long a, long b, long c, long d, long e)
{
    register long r10 __asm__("r10") = d, r8 __asm__("r8") = e;
    __asm__ volatile("syscall" : "+a"(nr) : "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8) : "rcx", "r11", "memory");
    return nr;
}
#else
#error Unsupported Linux ABI
#endif

#if defined(__powerpc__)
enum { mq = 399, send = 400, recv = 401, mc = 402, sem = 393, sc = 394, shm = 395, hc = 396, attach = 397, detach = 398, quit = 1 };
enum { msg_size = 104, sem_size = 80, shm_size = 104, count = 76, nsems = 64, segsz = 76 };
#elif defined(__riscv)
enum { mq = 186, send = 189, recv = 188, mc = 187, sem = 190, sc = 191, shm = 194, hc = 195, attach = 196, detach = 197, quit = 93 };
#if __riscv_xlen == 32
enum { msg_size = 88, sem_size = 64, shm_size = 84, count = 64, nsems = 52, segsz = 36 };
#else
enum { msg_size = 120, sem_size = 88, shm_size = 112, count = 80, nsems = 64, segsz = 48 };
#endif
#else
enum { mq = 68, send = 69, recv = 70, mc = 71, sem = 64, sc = 66, shm = 29, hc = 31, attach = 30, detach = 67, quit = 60 };
enum { msg_size = 120, sem_size = 104, shm_size = 112, count = 80, nsems = 80, segsz = 48 };
#endif

static unsigned long record[17];
static long message[2] = {7, 0x123456}, reply[2];

static int messages(void)
{
    long id = call(mq, 0, 0600, 0, 0, 0);
    if (id < 0)
        return 31;
    record[msg_size / sizeof(long)] = 77;
    int bad = call(send, id, (long)message, sizeof(long), 04000, 0) ||
        call(mc, id, 2, (long)record, 0, 0) || record[count / sizeof(long)] != 1 || record[msg_size / sizeof(long)] != 77 ||
        call(recv, id, (long)reply, sizeof(long), -8, 04000) != sizeof(long) || reply[0] != 7 || reply[1] != message[1] ||
        call(recv, id, (long)reply, sizeof(long), 0, 04000) != -42;
    return call(mc, id, 0, 0, 0, 0) || bad ? 32 : 0;
}

static int semaphores(void)
{
    long id = call(sem, 0, 3, 0600, 0, 0);
    if (id < 0)
        return 33;
    record[sem_size / sizeof(long)] = 78;
    int bad = call(sc, id, 0, 2, (long)record, 0) || record[nsems / sizeof(long)] != 3 || record[sem_size / sizeof(long)] != 78 ||
        call(sc, id, 1, 16, 5, 0) || call(sc, id, 1, 12, 0, 0) != 5;
#if !defined(__powerpc__)
    static short op[] = {1, -5, 0};
    static long long zero[2];
#if defined(__riscv)
    long change = 193, timed = sizeof(long) == 4 ? 420 : 192;
#else
    long change = 65, timed = 220;
#endif
    bad = bad || call(change, id, (long)op, 1, 0, 0) || call(sc, id, 1, 12, 0, 0) ||
        call(timed, id, (long)op, 1, (long)zero, 0) != -11;
#endif
    return call(sc, id, 0, 0, 0, 0) || bad ? 34 : 0;
}

static int memory(void)
{
    long id = call(shm, 0, 4097, 0600, 0, 0);
    if (id < 0)
        return 35;
    record[shm_size / sizeof(long)] = 79;
    int bad = call(hc, id, 2, (long)record, 0, 0) || record[segsz / sizeof(long)] != 4097 || record[shm_size / sizeof(long)] != 79;
    long p = call(attach, id, 0, 0, 0, 0);
    if (call(hc, id, 0, 0, 0, 0) || (unsigned long)p >= (unsigned long)-4095)
        return 36;
    *(volatile char *)(p + 4096) = 41;
    return call(detach, p, 0, 0, 0, 0) || call(detach, p, 0, 0, 0, 0) != -22 || bad ? 37 : 0;
}

__attribute__((noreturn)) void _start(void)
{
    int rc = messages();
    if (!rc)
        rc = semaphores();
    if (!rc)
        rc = memory();
    call(quit, rc, 0, 0, 0, 0);
    __builtin_unreachable();
}
