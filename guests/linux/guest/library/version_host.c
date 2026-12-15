#include "version.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static char order[8];
static size_t used;
static int dispatch(void *user, const char *name, version_frame *frame, uint64_t *out)
{
    assert(!strcmp(name, "strlen@GLIBC_2.2.5"));
    for (size_t i = 0; i < 8; ++i) {
        const char *p = frame->map(frame, frame->args[0] + i, 1, 0);
        if (!p)
            return 1;
        if (!i && used < sizeof order)
            order[used++] = *p;
        if (!*p) {
            *out = i;
            return 0;
        }
    }
    return 1;
}

int main(void)
{
    version_config cfg = {.size = sizeof cfg, .version = VERSION_ABI, .dispatch = dispatch};
    version_instance *instance = NULL;
    assert(!version_open(&cfg, &instance));
    uint64_t out = 0;
    assert(!version_call_measure(instance, 1, &out) && out == 13);
    assert(!version_call_measure(instance, 0, &out) && out == 16);
    assert(!version_thread_detach(instance));
    assert(!version_call_measure(instance, 0, &out) && out == 10);
    assert(!version_close(instance));
    assert(!strcmp(order, "saatto"));
    puts("SysV: versioned strlen, weak symbol, local-dynamic TLS and detach OK");
}
