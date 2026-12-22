#include "probe.h"

__attribute__((noinline, section(".target"))) static int target(void) { return 42; }
static int (*volatile call)(void) = target;

static int probe(void)
{
    if (call() != 42)
        return 1;
    DWORD old;
    if (!VirtualProtect((void *)call, 1, PAGE_READONLY, &old))
        return 2;
    scan((void *)call, "r--");
    REFUSE(call, "module");
}
