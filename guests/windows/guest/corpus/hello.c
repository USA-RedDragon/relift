/* Arguments, environment, exit code, and the last error a failed system call leaves for the next call to read. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

int main(int argc, char **argv)
{
    printf("hello from a lifted Windows program\n");
    printf("argc %d\n", argc);
    for (int i = 1; i < argc; i++)
        printf("argv[%d] %s\n", i, argv[i]);
    const char *v = getenv("RELIFT_CORPUS");
    printf("RELIFT_CORPUS %s\n", v ? v : "(unset)");
    char buf[64];
    snprintf(buf, sizeof buf, "%d-%s-%x", 42, "x", 0xbeef);
    printf("%s %zu\n", buf, strlen(buf));
    /* Mono's g_getenv: a missing variable is one whose lookup fails with ERROR_ENVVAR_NOT_FOUND; any other error is
     * read as a variable set to "". Nothing between the two calls may change the last error. */
    wchar_t wbuf[16];
    DWORD got = GetEnvironmentVariableW(L"RELIFT_SURELY_UNSET", wbuf, 16);
    DWORD err = GetLastError();
    printf("missing variable: %lu, last error %lu\n", (unsigned long)got, (unsigned long)err);
    SetLastError(1234);
    printf("last error kept across calls: %lu\n", (unsigned long)GetLastError());
    return 3;
}
