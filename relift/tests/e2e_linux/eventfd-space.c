static inline long call(long nr, long a, long b, long c, long d)
{
    long out;
    register long arg4 __asm__("r10") = d;
    __asm__ volatile ("syscall" : "=a" (out) : "a" (nr), "D" (a), "S" (b), "d" (c),
                      "r" (arg4) : "rcx", "r11", "memory");
    return out;
}

__attribute__((noreturn)) static void finish(int status)
{
    call(231, status, 0, 0, 0);
    __builtin_unreachable();
}

static long transfer(long fd, unsigned long *word, int write)
{
#ifdef EVENT_VECTOR
    if (write) {
        unsigned long vec[] = {(unsigned long)word, 8};
        return call(20, fd, (long)vec, 1, 0);
    }
#endif
    return call(write, fd, (long)word, 8, 0);
}

__attribute__((noreturn)) void _start(void)
{
    long fd = call(290, 0, 1, 0, 0);
    unsigned long word = ~2ul;
    if (fd < 0 || transfer(fd, &word, 1) != 8)
        finish(81);
    struct { int fd; short events, revents; } poll = {(int)fd, 4, 0};
    word = 2;
    if (call(7, (long)&poll, 1, 0, 0) != 1 || poll.revents != 4 ||
        call(72, fd, 4, 2048, 0) || transfer(fd, &word, 1) != -11 || call(72, fd, 4, 0, 0))
        finish(82);
    int pipe[2];
    if (call(22, (long)pipe, 0, 0, 0))
        finish(83);
    long pid = call(57, 0, 0, 0, 0);
    if (pid < 0)
        finish(84);
    char byte = 1;
    if (!pid) {
        long delay[2] = {0, 250000000};
        if (call(0, pipe[0], (long)&byte, 1, 0) != 1 || call(35, (long)delay, 0, 0, 0) ||
            transfer(fd, &word, 0) != 8 || word != 1)
            finish(85);
        finish(0);
    }
    long before[2], after[2];
    if (call(228, 2, (long)before, 0, 0) || call(1, pipe[1], (long)&byte, 1, 0) != 1 ||
        transfer(fd, &word, 1) != 8 || call(228, 2, (long)after, 0, 0))
        finish(86);
    unsigned status = 0;
    if (call(61, pid, (long)&status, 0, 0) != pid || status)
        finish(87);
    if ((after[0] - before[0]) * 1000000000L + after[1] - before[1] >= 100000000L)
        finish(88);
    if (call(7, (long)&poll, 1, 0, 0) || poll.revents)
        finish(89);
    finish(0);
}
