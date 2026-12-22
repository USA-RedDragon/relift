#include "probe.h"

__attribute__((noinline, section(".target"))) static int target(void) { return 42; }
static int (*volatile call)(void) = target;

static int probe(void)
{
    if (call() != 42)
        return 1;
    SIZE_T written = 0;
    BYTE replacement = 0;
    if (!WriteProcessMemory(GetCurrentProcess(), (void *)call, &replacement, 1, &written) || written != 1 ||
        *(volatile BYTE *)call != replacement)
        return 2;
    scan((void *)call, "r--");
    REFUSE(call, "writeprocess");
}
