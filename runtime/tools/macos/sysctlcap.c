#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>

static void cap(const char *name)
{
    int mib[CTL_MAXNAME];
    size_t n = CTL_MAXNAME;
    if (sysctlnametomib(name, mib, &n) != 0) {
        printf("missing %s\n", name);
        return;
    }
    int q[CTL_MAXNAME + 2] = { 0, 4 };
    memcpy(q + 2, mib, n * sizeof(int));
    unsigned char fmt[256];
    size_t fl = sizeof fmt;
    unsigned kind = 0;
    if (sysctl(q, (unsigned)n + 2, fmt, &fl, NULL, 0) == 0)
        memcpy(&kind, fmt, 4);
    size_t len = 0;
    if (sysctlbyname(name, NULL, &len, NULL, 0) != 0) {
        printf("unreadable %s\n", name);
        return;
    }
    unsigned char *v = malloc(len + 1);
    if (sysctlbyname(name, v, &len, NULL, 0) != 0) {
        printf("unreadable %s\n", name);
        free(v);
        return;
    }
    printf("%s|", name);
    for (size_t i = 0; i < n; i++)
        printf("%s%d", i ? "," : "", mib[i]);
    printf("|%u|", kind & 0xf);
    for (size_t i = 0; i < len; i++)
        printf("%02x", v[i]);
    printf("\n");
    free(v);
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
        cap(argv[i]);
    return 0;
}
