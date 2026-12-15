#include "sysv.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "peer.c"

static int dispatch(void *user, const char *name, sysv_frame *frame, word *out)
{
    if (!strcmp(name, "forwarded")) {
        for (unsigned i = 0; i < 12; ++i)
            assert(frame->args[i] == i + 1);
        *out = frame->args[11];
        return 0;
    }
    assert(!strcmp(name, "blend"));
    word *a = frame->args;
    *out = blend(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
    ++*(int *)user;
    return 0;
}

int main(void)
{
    int count = 0;
    sysv_config cfg = {.size = sizeof cfg, .version = SYSV_ABI, .user = &count};
    sysv_instance *instance = NULL;
    assert(sysv_open(&cfg, &instance) == SYSV_IMPORT && !instance);
    cfg.dispatch = dispatch;
    assert(!sysv_open(&cfg, &instance) && count == 1);
    word out = 0;
    assert(!sysv_call_forward(instance, sysv_guest_gate("forwarded"), &out) && out == 12);
    assert(!sysv_call_wide(instance, 1,2,3,4,5,6,7,8,9,10,11,12, &out));
    assert(out == 1+6+3*7+5*8+7*9+11*10+13*11+17*12);
    assert(!sysv_call_compute(instance, 101, 97, 83, 79, 73, 71, 67, 59, &out));
#ifdef REDIRECT
    assert(out == blend(101,97,83,79,73,71,67,59));
#else
    assert(out == blend(1,2,3,4,5,6,7,8) + blend(59,67,71,73,79,83,97,101));
#endif
    assert(!sysv_guest_gate(NULL) && !sysv_guest_gate("unknown"));
    word via = 0, pc = sysv_guest_gate("blend");
    assert(pc && !sysv_call_indirect(instance, pc, &via));
    assert(via == blend(1,2,3,4,5,6,7,8));
    assert(count == 3 && !sysv_close(instance));
    printf("SysV: constructor and eight-argument dependency result %llu\n", (unsigned long long)out);
}