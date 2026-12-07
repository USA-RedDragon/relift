#include <coreinit/debug.h>
#include <coreinit/time.h>

static int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

int main(void)
{
    OSReport("hello relift\n");
    OSReport("fib(20) = %d\n", fib(20));
    OSReport("%08x %s %5.2f\n", 0xCAFE0402u, "wiiu", 3.14159);
    return 0;
}
