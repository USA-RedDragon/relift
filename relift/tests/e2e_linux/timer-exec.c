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

__asm__(".text\n"
        ".global _start\n"
        ".type _start,@function\n"
        "_start:\n"
        "mov (%rsp),%rdi\n"
        "lea 8(%rsp),%rsi\n"
        "call launch\n"
        "ud2\n"
        ".size _start, .-_start\n");

__attribute__((noreturn, used)) static void launch(long argc, char **argv)
{
    long spec[4] = {0, 0, 0, 1};
    if (argc == 2) {
        long fd = argv[1][0] - '0';
        long alias = argv[1][1] - '0';
        long gone = argv[1][2] - '0';
        unsigned long word;
        if (call(287, gone, (long)spec, 0, 0) != -9)
            finish(81);
        if (call(287, fd, (long)spec, 0, 0))
            finish(82);
        if (call(0, alias, (long)&word, 8, 0) != 8 || word != 1)
            finish(83);
        if (call(0, fd, (long)&word, 8, 0) != -11)
            finish(84);
        spec[3] = 20000000;
        if (call(286, fd, 0, (long)spec, 0) || call(3, fd, 0, 0, 0))
            finish(85);
        struct { int fd; short events, revents; } pollfd = {(int)alias, 1, 0};
        if (call(7, (long)&pollfd, 1, 2000, 0) != 1 || pollfd.revents != 1)
            finish(86);
        if (call(0, alias, (long)&word, 8, 0) != 8 || word != 1)
            finish(87);
        finish(0);
    }
    long gone = call(283, 1, 02004000, 0, 0);
    long fd = call(32, gone, 0, 0, 0);
    long alias = call(32, fd, 0, 0, 0);
    if (gone < 3 || fd < 3 || alias < 3 || gone > 9 || fd > 9 || alias > 9)
        finish(88);
    if (call(286, gone, 1, (long)spec, 0))
        finish(89);
    char fds[] = {(char)('0' + fd), (char)('0' + alias), (char)('0' + gone), 0};
    char *args[] = {argv[0], fds, 0};
    char *env[] = {0};
    call(59, (long)"/proc/self/exe", (long)args, (long)env, 0);
    finish(90);
}
