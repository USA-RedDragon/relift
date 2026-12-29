#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>

extern int relift_test_main(const char *) __attribute__((weak));
static unsigned opened;

int ps_open(const char *path, int flags, ...)
{
    va_list args;
    va_start(args, flags);
    int mode = va_arg(args, int);
    va_end(args);
    ++opened;
    assert(!strcmp(path, "out/zero-smoke.txt"));
    assert(flags == 0xa01 && mode == 0600);
    return open(path, O_WRONLY | O_CREAT | O_EXCL, mode);
}

int main(void)
{
    if (!relift_test_main) {
        puts("missing relift_test_main: no smoke result");
        return 1;
    }
    char huge[2048];
    memset(huge, 'x', sizeof huge);
    huge[sizeof huge - 1] = 0;
    assert(relift_test_main(NULL) && relift_test_main("") && relift_test_main(huge));
    assert(!opened);
    assert(!relift_test_main("out"));
    assert(relift_test_main("out"));
    assert(opened == 2);
    puts("smoke entry: invalid paths rejected and overwrite refused");
    return 0;
}
