#include "demo.h"
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>

static int event(void *opaque, uint64_t value, uint64_t *result)
{
    *(uint64_t *)opaque = value;
    *result = 0;
    return 0;
}

int main(void)
{
#ifdef DYNAMIC
    void *so = dlopen("./libdemo.so", RTLD_NOW | RTLD_LOCAL);
    assert(so && !dlsym(so, "main") && !dlsym(so, "rl_arm64_dispatch_miss"));
#define GET(name) __typeof__(&demo_##name) name = dlsym(so, "demo_" #name); assert(name)
#else
#define GET(name) __typeof__(&demo_##name) name = demo_##name
#endif
    GET(open); GET(close); GET(call_add); GET(call_bump); GET(call_peek); GET(call_poke); GET(call_first);
    uint64_t final = 0, r = 0;
    demo_config cfg = {.size = sizeof cfg, .version = DEMO_ABI, .user = &final};
    demo_instance *a = NULL;
    assert(open(&cfg, &a) == DEMO_IMPORT && !a);
    cfg.notify = event;
    for (int i = 0; i < 2; i++) {
        assert(!open(&cfg, &a));
        assert(!call_add(a, 5, 7, &r) && r == 12);
        assert(!call_bump(a, 0, &r) && r == 41);
        assert(!call_bump(a, 2, &r) && r == 43);
        unsigned char buf[] = {8, 7};
        assert(!call_first(a, buf, 2, &r) && r == 9 && buf[0] == 9 && buf[1] == 7);
        assert(call_first(a, NULL, 2, &r) == DEMO_ARGUMENT);
        assert(call_peek(a, UINT64_MAX - 3, &r) == DEMO_MEMORY && r == 9);
        assert(call_poke(a, 0, &r) == DEMO_MEMORY);
        assert(!close(a) && final == 143);
        final = 0;
    }
#ifdef DYNAMIC
    assert(!dlclose(so));
#endif
    puts("counter: 41 -> 43 -> fini 143; reset, import and memory errors OK");
}
