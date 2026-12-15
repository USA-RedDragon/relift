#include "winprobe.h"
#include <assert.h>
#include <stdio.h>
int main(void)
{
    winprobe_instance *a;
    winprobe_config cfg = {.size = sizeof cfg, .version = WINPROBE_ABI};
    assert(!winprobe_open(&cfg, &a));
    uint64_t r;
    assert(!winprobe_call_mix(a, 2, 2., 4, 4.f, 6, &r));
    assert(r == 37 + 2 + 1024 + 3 * 4 + 129 + 7 * 6);
    assert(winprobe_call_peek(a, UINT64_MAX, &r) == WINPROBE_MEMORY);
    assert(!winprobe_close(a));
    printf("Linux ELF host: PE attach, relocated state + positional xmm1/xmm3 + fifth argument = %lu, invalid pointer rejected\n", (unsigned long)r);
}
