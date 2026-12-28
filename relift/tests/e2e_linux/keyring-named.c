static long call(long nr, long a, long b, long c, long d, long e)
{
    long out;
    register long arg4 __asm__("r10") = d;
    register long arg5 __asm__("r8") = e;
    __asm__ volatile ("syscall" : "=a" (out) : "a" (nr), "D" (a), "S" (b), "d" (c), "r" (arg4), "r" (arg5)
                      : "rcx", "r11", "memory");
    return out;
}

__attribute__((noreturn)) static void finish(int status)
{
    call(231, status, 0, 0, 0, 0);
    __builtin_unreachable();
}

__attribute__((noreturn)) void _start(void)
{
    unsigned pid = (unsigned)call(39, 0, 0, 0, 0, 0);
    static char name[] = "relift-native-test-00000000";
    for (unsigned i = 0; i < 8; ++i) {
        unsigned n = (pid >> (4u * i)) & 15u;
        name[sizeof name - 2 - i] = (char)(n < 10 ? '0' + n : 'a' + n - 10);
    }
    long ring = call(250, 1, (long)name, 0, 0, 0);
    if (ring <= 0 || call(250, 0, -3, 0, 0, 0) != ring)
        finish(71);
    if (call(250, 5, ring, 0x3f1b0000, 0, 0) != 0 || call(250, 1, (long)name, 0, 0, 0) != 0)
        finish(78);
    static const char type[] = "user", desc[] = "sample", data[] = {42, 0, 255};
    long key = call(248, (long)type, (long)desc, (long)data, sizeof data, -3);
    if (key <= 0)
        finish(72);
    long anchor = call(250, 0, -2, 1, 0, 0);
    if (anchor <= 0 || call(250, 8, ring, anchor, 0, 0) != 0)
        finish(77);
    long anon = call(250, 1, 0, 0, 0, 0);
    if (anon <= 0 || anon == ring || call(250, 10, -3, (long)type, (long)desc, 0) != -126)
        finish(73);
    if (call(250, 1, (long)name, 0, 0, 0) != ring || call(250, 10, -3, (long)type, (long)desc, 0) != key)
        finish(74);
    char result[3];
    if (call(250, 11, key, (long)result, sizeof result, 0) != (long)sizeof result)
        finish(75);
    if (result[0] != data[0] || result[1] != data[1] || result[2] != data[2])
        finish(76);
    finish(0);
}
