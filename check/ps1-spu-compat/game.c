/* Linux test driver: retain normal harness boot, neutral pad, card and sink.
 * Mark exact PCM boundaries at each emulated VBlank before the stop hook. */
#include "ps1run.h"
#include "ps1_int.h"
static void trace_hook(rl_ps1 *, void (*)(void *, uint64_t), void *);
#define rl_ps1_set_vblank_hook trace_hook
#include "../../guests/ps1/guest/tests/harness.c"
#undef rl_ps1_set_vblank_hook

static unsigned starts;
void __real_ps1_spu_key(ps1_spu *, uint32_t, uint16_t);
void __wrap_ps1_spu_key(ps1_spu *s, uint32_t off, uint16_t value)
{
    if (off < 0x18c && value) ++starts;
    __real_ps1_spu_key(s, off, value);
}
static void boundary(void *user, uint64_t n)
{
    rl_ps1_spu_samples(g_m, NULL, 0);
    printf("pcm %llu %lu %u\n", (unsigned long long)n, g_samples, starts);
    on_vblank(user, n);
}
static void trace_hook(rl_ps1 *m, void (*hook)(void *, uint64_t), void *user)
{
    if (hook != on_vblank) abort();
    rl_ps1_set_vblank_hook(m, boundary, user);
}
