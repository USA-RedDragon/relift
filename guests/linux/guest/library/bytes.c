#include <stdint.h>
#include <string.h>

uint64_t exercise(uint64_t addr)
{
    char *p = (char *)(uintptr_t)addr;
    if (memset(p, 0, 16) != p || memcpy(p, "packed", 6) != p || memmove(p + 1, p, 7) != p + 1)
        return 1;
    if (memchr(p, 'c', 7) != p + 3 || memchr(p, 'q', 7) || memcmp(p, "ppacked", 7) || strlen(p) != 7)
        return 2;
    if (strcmp(p, "ppacked") || strncmp(p, "ppac", 4) || strncmp(p, "ppac", 5) <= 0)
        return 3;
    return 42;
}
