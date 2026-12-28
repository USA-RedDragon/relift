static inline long call(long nr, long a, long b, long c, long d, long e, long f)
{
    long out;
    register long arg4 __asm__("r10") = d;
    register long arg5 __asm__("r8") = e;
    register long arg6 __asm__("r9") = f;
    __asm__ volatile ("syscall" : "=a" (out) : "a" (nr), "D" (a), "S" (b), "d" (c),
                      "r" (arg4), "r" (arg5), "r" (arg6) : "rcx", "r11", "memory");
    return out;
}

__attribute__((noreturn)) static void finish(int status)
{
    call(231, status, 0, 0, 0, 0, 0);
    __builtin_unreachable();
}

static volatile unsigned *seen;

static void receive(int sig)
{
    if (sig == 10)
        (*seen)++;
}

__asm__(".text\n"
        ".type restore,@function\n"
        "restore:\n"
        "mov $15,%eax\n"
        "syscall\n"
        "ud2\n"
        ".size restore, .-restore\n");

extern void restore(void);

static long transfer(long fd, unsigned long *word, int write)
{
#if EVENT_VECTOR == 1
    if (!write) {
        unsigned char *bytes = (unsigned char *)word;
        unsigned long vec[] = {(unsigned long)bytes, 4, (unsigned long)(bytes + 4), 4};
        return call(19, fd, (long)vec, 2, 0, 0, 0);
    }
#endif
    return call(write, fd, (long)word, 8, 0, 0, 0);
}

static void interrupt(long fd, int write, int restart)
{
    unsigned long word = ~1ul;
    if (write && transfer(fd, &word, 1) != 8)
        finish(51);
    seen[0] = seen[1] = 0;
    long pid = call(57, 0, 0, 0, 0, 0, 0);
    if (pid < 0)
        finish(52);
    if (!pid) {
        const struct {
            void (*handler)(int);
            unsigned long flags;
            void (*restorer)(void);
            unsigned long mask;
        } act = {receive, restart ? 0x14000000 : 0x4000000, restore, 0};
        if (call(13, 10, (long)&act, 0, 8, 0, 0))
            finish(53);
        word = 1;
        seen[1] = 1;
        long rc = transfer(fd, &word, write);
        finish(rc == (restart ? 8 : -4) && *seen && word == 1 ? 0 : 54);
    }
    unsigned status = 0;
    long delay[2] = {0, 10000000};
    for (int i = 0; i < 200 && !seen[1]; i++)
        call(35, (long)delay, 0, 0, 0, 0, 0);
    for (int i = 0; i < 50 && !*seen; i++) {
        call(35, (long)delay, 0, 0, 0, 0, 0);
        if (!*seen)
            call(62, pid, 10, 0, 0, 0, 0);
    }
    word = 1;
    if (restart || !*seen) {
        if (transfer(fd, &word, !write) != 8)
            finish(55);
    }
    long reaped = 0;
    for (int i = 0; i < 200 && !reaped; i++) {
        reaped = call(61, pid, (long)&status, 1, 0, 0, 0);
        if (!reaped)
            call(35, (long)delay, 0, 0, 0, 0, 0);
    }
    if (!reaped) {
        call(62, pid, 9, 0, 0, 0, 0);
        call(61, pid, (long)&status, 0, 0, 0, 0);
    }
    if (reaped != pid || status || !*seen)
        finish(56 + 2 * write + restart);
    if (write && (transfer(fd, &word, 0) != 8 || word != (restart ? 1 : ~1ul)))
        finish(60);
}

static void flags(void)
{
    long fd = call(290, 2, 1, 0, 0, 0, 0);
    long alias = call(32, fd, 0, 0, 0, 0, 0);
    int sockets[2];
    if (fd < 0 || alias < 0 || call(53, 1, 2, 0, (long)sockets, 0, 0))
        finish(61);
    char byte = 0;
    long vec[2] = {(long)&byte, 1};
    long control[3] = {20, 0x100000001, fd};
    long msg[7] = {0, 0, (long)vec, 1, (long)control, 24, 0};
    if (call(46, sockets[0], (long)msg, 0, 0, 0, 0) != 1)
        finish(62);
    control[2] = 0;
    if (call(47, sockets[1], (long)msg, 0, 0, 0, 0) != 1 || control[2] == fd || control[2] < 3)
        finish(63);
    long received = control[2];
    long pid = call(57, 0, 0, 0, 0, 0, 0);
    if (!pid)
        finish(call(72, received, 4, 2048, 0, 0, 0) ? 64 : 0);
    unsigned status = 0;
    if (pid < 0 || call(61, pid, (long)&status, 0, 0, 0, 0) != pid || status ||
        call(72, alias, 3, 0, 0, 0, 0) != 2050)
        finish(65);
    unsigned long word;
    if (transfer(fd, &word, 0) != 8 || word != 1 || transfer(alias, &word, 0) != 8 || word != 1 ||
        transfer(received, &word, 0) != -11)
        finish(66);
    int off = 0;
    if (call(16, alias, 0x5421, (long)&off, 0, 0, 0) || call(72, received, 3, 0, 0, 0, 0) != 2)
        finish(67);
}

__attribute__((noreturn)) void _start(void)
{
    long base = call(9, 0, 4096, 3, 0x21, -1, 0);
    long fd = call(290, 0, 0, 0, 0, 0, 0);
    if (base <= 0 || fd < 0)
        finish(68);
    seen = (volatile unsigned *)base;
#if EVENT_VECTOR == 3
    unsigned long longbuf[2] = {1, 1};
    if (call(1, fd, (long)longbuf, 16, 0, 0, 0) != -22)
        finish(69);
    unsigned long shortvec[] = {(unsigned long)longbuf, 4, (unsigned long)longbuf + 4, 4};
    if (call(20, fd, (long)shortvec, 2, 0, 0, 0) != -22)
        finish(70);
#endif
    interrupt(fd, 0, 0);
    interrupt(fd, 0, 1);
    interrupt(fd, 1, 0);
    interrupt(fd, 1, 1);
    flags();
    finish(0);
}
