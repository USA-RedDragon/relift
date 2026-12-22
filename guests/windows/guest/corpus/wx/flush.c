#include "probe.h"

__attribute__((noinline, section(".target"))) static int target(void) { return 42; }
static int (*volatile call)(void) = target;

static int probe(void)
{
    if (call() != 42)
        return 1;
    if (!FlushInstructionCache(GetCurrentProcess(), (void *)call, 1))
        return 2;
    scan((void *)call, "r--");
    REFUSE(call, "flush");
}
