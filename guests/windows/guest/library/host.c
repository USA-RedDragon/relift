#include "winprobe.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static int dispatch(void *user, const char *name, winprobe_frame *f, uint64_t *out)
{
    if (!strcmp(name, "notify.dll!observe")) {
        uint64_t *p = f->map(f, f->args[0], sizeof *p, 1);
        assert(p && *p == 7 && f->args[1] == 2 && f->args[4] == 5);
        *p = 10;
        assert(!winprobe_call_mix(*(winprobe_instance **)user, 2, 2., 4, 4.f, 6, out));
        return 0;
    }
    assert(!strcmp(name, "late.dll!later") && f->args[0] == 1246);
    *out = 17;
    return 0;
}
int main(void)
{
    winprobe_instance *a;
    winprobe_config cfg = {.size = sizeof cfg, .version = WINPROBE_ABI};
    assert(winprobe_open(&cfg, &a) == WINPROBE_IMPORT);
    cfg.dispatch = dispatch;
    cfg.user = &a;
    assert(!winprobe_open(&cfg, &a));
    uint64_t r;
    assert(!winprobe_call_ask(a, 7, &r) && r == 27);
    puts("PE: eager + delay imports, guest pointer mapping and reentrant host OK");
    assert(!winprobe_call_mix(a, 2, 2., 4, 4.f, 6, &r));
    assert(r == 37 + 2 + 1024 + 3 * 4 + 129 + 7 * 6);
    assert(winprobe_call_peek(a, UINT64_MAX, &r) == WINPROBE_MEMORY);
    assert(!winprobe_close(a));
    printf("Linux ELF host: PE attach, relocated state + positional xmm1/xmm3 + fifth argument = %lu, invalid pointer rejected\n", (unsigned long)r);
}
