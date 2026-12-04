/* Arguments, environment, exit code. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    return 3;
}
