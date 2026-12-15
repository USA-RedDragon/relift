#include <stdint.h>
#include <stdio.h>

uint64_t choose(uint64_t which)
{
    if (which == 4)
        __asm__ volatile(".byte 0xec");
    if (which > 2)
        return (uint64_t)fputs("unexpected call", stderr);
    return (uintptr_t)(which == 0 ? stdin : which == 1 ? stdout : stderr);
}
