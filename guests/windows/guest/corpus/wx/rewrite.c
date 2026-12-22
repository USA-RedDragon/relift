#include "probe.h"

__attribute__((noinline, section(".target"))) static int target(void) { return 42; }
static int (*volatile call)(void) = target;

static int probe(void)
{
    if (call() != 42)
        return 1;
    DWORD old;
    if (!VirtualProtect((void *)call, 1, PAGE_READWRITE, &old))
        return 2;
    *(volatile BYTE *)call = 0;
    if (!VirtualProtect((void *)call, 1, PAGE_EXECUTE_READ, &old))
        return 3;
    scan((void *)call, "r--");
    REFUSE(call, "rewrite");
}
