#include "streams.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    streams_config cfg = {.size = sizeof cfg, .version = STREAMS_ABI};
    streams_instance *instance = NULL;
    assert(!streams_open(&cfg, &instance));
    uint64_t out = 0;
    for (int i = 0; i < 3; ++i) {
        assert(!streams_call_choose(instance, i, &out));
        assert(out == STREAMS_STDIN + (unsigned)i);
    }
    assert(streams_call_choose(instance, 3, &out) == STREAMS_IMPORT);
    assert(!streams_close(instance));
    puts("SysV: opaque stdin/out/err tokens and refused import OK");
}
