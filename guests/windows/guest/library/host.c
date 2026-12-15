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
#ifdef REDIRECT
    assert(!winprobe_call_ask(a, 1246, &r) && r == 17);
    assert(!winprobe_call_indirect(a, 1246, &r) && r == 17);
    assert(!winprobe_call_direct(a, 1246, &r) && r == 18);
    assert(!winprobe_call_tail(a, 1246, &r) && r == 17);
    assert(!winprobe_close(a));
    puts("PE: locked mod redirected ask to late.dll!later");
    return 0;
#endif
    assert(!winprobe_call_ask(a, 7, &r) && r == 27);
    puts("PE: eager + delay imports, guest pointer mapping and reentrant host OK");
    uint64_t g = 0, g2 = 0;
    assert(winprobe_guest_alloc(a, 64, &g) == 0 && g && !(g & 15));
    uint64_t *p = winprobe_guest_ptr(a, g, 64);
    assert(p && !winprobe_guest_ptr(a, g, 1u << 20) && !winprobe_guest_ptr(a, 8, 8));
    const uint8_t *header = winprobe_guest_ptr(a, 0x10000, 2);
    assert(header && header[0] == 'M' && header[1] == 'Z');
    p[3] = 0x1234567890;
    assert(!winprobe_call_peek(a, g + 24, &r) && r == 0x1234567890);
    assert(!winprobe_call_wide(a, 1, 2, 3, 4, 5, 6, 7, 8, 9, 2., 4.f, 12, &r));
    assert(r == 1 + 5 + 8 + 3 * 9 + 1024 + 129 + 7 * 12);
    assert(winprobe_guest_alloc(a, (uint64_t)1 << 40, &g2) == WINPROBE_RESOURCE);
    assert(!winprobe_guest_free(a, g) && winprobe_guest_free(a, g + 8) == WINPROBE_ARGUMENT);
    puts("PE: host-owned guest buffers OK");
    assert(!winprobe_call_mix(a, 2, 2., 4, 4.f, 6, &r));
    assert(r == 37 + 2 + 1024 + 3 * 4 + 129 + 7 * 6);
    assert(winprobe_call_peek(a, UINT64_MAX, &r) == WINPROBE_MEMORY);
    assert(!winprobe_close(a));
    printf("Linux ELF host: PE attach, relocated state + positional xmm1/xmm3 + fifth argument = %lu, invalid pointer rejected\n", (unsigned long)r);
}