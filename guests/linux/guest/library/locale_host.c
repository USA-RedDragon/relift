#include "loc.h"
#include <assert.h>
#include <stdio.h>
int main(void)
{
    loc_config cfg = {.size = sizeof cfg, .version = LOC_ABI};
    loc_instance *instance = NULL;
    assert(!loc_open(&cfg, &instance));
    uint64_t out;
    assert(!loc_call_exercise(instance, 0, &out) && out == 42);
    assert(loc_call_exercise(instance, 1, &out) == LOC_IMPORT);
    assert(!loc_close(instance));
    puts("SysV: C locale, ctype tables, wide classification, unsupported locale OK");
}
