static long sys3(long n, long a, long b, long c)
{
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return r;
}

static unsigned long fib(unsigned n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

void _start(void)
{
    static const char msg[] = "hello from a lifted Linux guest\n";
    sys3(1, 1, (long)msg, sizeof msg - 1);
    unsigned long f = fib(20);
    char buf[32];
    int n = 0;
    char t[24];
    int k = 0;
    while (f) {
        t[k++] = (char)('0' + f % 10);
        f /= 10;
    }
    static const char pre[] = "fib(20) = ";
    for (unsigned i = 0; i < sizeof pre - 1; i++)
        buf[n++] = pre[i];
    while (k)
        buf[n++] = t[--k];
    buf[n++] = '\n';
    sys3(1, 1, (long)buf, n);
    sys3(231, 7, 0, 0);
    for (;;) {
    }
}
