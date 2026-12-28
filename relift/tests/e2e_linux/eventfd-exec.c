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
    if (argc == 2) {
        long fd = (unsigned char)argv[1][0] - '0';
        if (call(72, fd, 3, 0, 0) != 2)
            finish(71);
        if (call(72, fd, 4, 2048 | 1024, 0) || call(72, fd, 3, 0, 0) != 3074)
            finish(72);
        unsigned long word;
        if (call(0, fd, (long)&word, 8, 0) != -11)
            finish(73);
        finish(0);
    }
    long fd = call(290, 0, 0, 0, 0);
    if (fd < 3 || fd > 9)
        finish(74);
    long pid = call(57, 0, 0, 0, 0);
    if (pid < 0)
        finish(75);
    if (!pid) {
        char fd_text[2] = {(char)('0' + fd), 0};
        char *args[] = {argv[0], fd_text, 0};
        char *env[] = {0};
        call(59, (long)"/proc/self/exe", (long)args, (long)env, 0);
        finish(76);
    }
    unsigned status = 0;
    if (call(61, pid, (long)&status, 0, 0) != pid)
        finish(77);
    if (status)
        finish((status >> 8) ? status >> 8 : 78);
    if (call(72, fd, 3, 0, 0) != 3074)
        finish(79);
    finish(0);
}
