#include "streams.h"
#include <assert.h>
#include <stdio.h>

#include <string.h>
static void fault(void *user, int status, uint64_t pc, const char *name)
{
    if (*(int *)user)
        assert(status == STREAMS_GUEST && pc && !name);
    else
        assert(status == STREAMS_IMPORT && pc != 0 && !strcmp(name, "fputs@GLIBC_2.2.5"));
    ++*(int *)user;
}

int main(void)
{
    int count = 0;
    streams_config cfg = {.size = sizeof cfg, .version = STREAMS_ABI, .user = &count, .fault = fault};
    streams_instance *instance = NULL;
    assert(!streams_open(&cfg, &instance));
    uint64_t out = 0;
    for (int i = 0; i < 3; ++i) {
        assert(!streams_call_choose(instance, i, &out));
        assert(out == STREAMS_STDIN + (unsigned)i);
    }
    assert(!streams_call_choose(instance, 12, &out) && out == 42);
    assert(!streams_call_choose(instance, 11, &out) && out == 42);
    assert(!streams_call_choose(instance, 10, &out) && out == 42);
    uint64_t pc, args[] = {5};
    assert(!streams_call_choose(instance, 9, &pc));
    assert(!streams_guest_call(instance, pc, args, 1, &out) && out == 42);
    assert(streams_guest_call(instance, pc, args, 13, &out) == STREAMS_ARGUMENT);
    assert(streams_guest_call(instance, 0, args, 1, &out) == STREAMS_ARGUMENT);
    assert(!streams_call_choose(instance, 8, &out) && out == 42);
    assert(!streams_call_choose(instance, 7, &out) && out == 42);
    assert(!streams_call_choose(instance, 6, &out) && out == 42);
    assert(!streams_call_choose(instance, 5, &out) && out == 42);
    assert(streams_call_choose(instance, 3, &out) == STREAMS_IMPORT);
    assert(streams_call_choose(instance, 4, &out) == STREAMS_GUEST);
    assert(count == 2 && !streams_close(instance));
    puts("SysV: opaque stdin/out/err tokens and refused import OK");
}
