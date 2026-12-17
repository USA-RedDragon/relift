/* GNU ld --wrap, Linux: hook all emitted frames, not just samples dequeued by a test. */
#include "ps1_int.h"
#include <stdlib.h>
#include <unistd.h>
void __real_ps1_spu_output(ps1_spu *, int16_t, int16_t);
void __wrap_ps1_spu_output(ps1_spu *s, int16_t l, int16_t r)
{
    int16_t pcm[] = {l, r};
    if (write(3, pcm, sizeof pcm) != sizeof pcm) abort();
    __real_ps1_spu_output(s, l, r);
}
