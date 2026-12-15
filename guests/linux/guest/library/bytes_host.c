#include "bytes.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    bytes_config cfg = {.size = sizeof cfg, .version = BYTES_ABI};
    bytes_instance *instance = NULL;
    assert(!bytes_open(&cfg, &instance));
    uint64_t addr, out = 0;
    assert(!bytes_guest_alloc(instance, 16, &addr));
    assert(!bytes_call_wide(instance, addr, &out) && out == 42);
    assert(bytes_call_wide(instance, UINT64_MAX - 4, &out) == BYTES_MEMORY);
    assert(!bytes_call_exercise(instance, addr, &out) && out == 42);
    assert(!strcmp(bytes_guest_ptr(instance, addr, 16), "ppacked"));
    assert(bytes_call_exercise(instance, UINT64_MAX - 4, &out) == BYTES_MEMORY);
    assert(!bytes_close(instance));
    puts("SysV: checked byte ranges, overlapping move and strings OK");
}
