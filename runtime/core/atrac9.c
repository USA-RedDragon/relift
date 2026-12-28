/** @file atrac9.c
 * @brief Complete-superframe input and output checks shared by all guests.
 */
#include "atrac9_backend.h"
#include "core.h"

static const rl_atrac9_backend *current(void)
{
#ifdef RL_HOST_ATRAC9
    return rl_host_atrac9_backend();
#else
    return NULL;
#endif
}

bool rl_atrac9_available(void) { return current() != NULL; }

rl_atrac9 *rl_atrac9_open(const uint8_t *config, uint32_t len)
{
    if (!config || len != 4)
        return NULL;
    const rl_atrac9_backend *b = current();
    if (!b) {
        if (rl_once(UINT64_C(0x4154524143394f46)))
            rl_log(RL_LOG_WARN, "atrac9", "this build has no ATRAC9 decoder; stream unavailable");
        return NULL;
    }
    rl_atrac9 *d = b->open(config);
    if (d)
        d->backend = b;
    return d;
}

const rl_atrac9_info *rl_atrac9_get_info(const rl_atrac9 *d) { return d ? &d->info : NULL; }

int32_t rl_atrac9_decode(rl_atrac9 *d, const uint8_t *data, uint32_t len, int16_t *pcm, uint32_t capacity)
{
    if (!d || !data || !pcm || len != d->info.bytes || capacity < d->info.frames)
        return -1;
    return d->backend->decode(d, data, pcm);
}

bool rl_atrac9_reset(rl_atrac9 *d) { return d && d->backend->reset(d); }

void rl_atrac9_close(rl_atrac9 *d)
{
    if (d)
        d->backend->close(d);
}
