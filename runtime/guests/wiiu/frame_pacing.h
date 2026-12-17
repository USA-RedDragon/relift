#ifndef RELIFT_WIIU_FRAME_PACING_H
#define RELIFT_WIIU_FRAME_PACING_H

#include <relift/pacing.h>

/* GX2’s software model uses an exact 60 Hz output grid independent of the
 * swap interval. This is not a measured rate of the TV or GamePad panel. */
#define GX2_VSYNC_NS_NUM 1000000000ull
#define GX2_VSYNC_HZ 60u

static inline uint64_t gx2_vsync_index(uint64_t epoch, uint64_t now)
{
    return rl_pacing_period_index_ns(now - epoch, GX2_VSYNC_NS_NUM, GX2_VSYNC_HZ);
}

static inline uint64_t gx2_vsync_at_ns(uint64_t epoch, uint64_t index)
{
    return epoch + rl_pacing_period_elapsed_ns(index, GX2_VSYNC_NS_NUM, GX2_VSYNC_HZ);
}

static inline uint64_t gx2_last_vsync_ns(uint64_t epoch, uint64_t now)
{
    return gx2_vsync_at_ns(epoch, gx2_vsync_index(epoch, now));
}

static inline uint64_t gx2_vsync_wait_at_ns(uint64_t epoch, uint64_t last_flip, uint64_t now,
                                           uint32_t interval, bool swap, bool credit)
{
    uint32_t stride = interval == 2 ? 2u : 1u;
    uint64_t anchor = last_flip > epoch ? gx2_vsync_index(epoch, last_flip) : 0;
    uint64_t deadline = gx2_vsync_at_ns(epoch, anchor + stride);
    if (!swap) {
        /* Pair with a paced swap only while its frame is still current. */
        if (credit && now >= last_flip && now < deadline)
            return 0;
        /* An interval is a stride on the original grid, not a fresh grid
         * rounded from the last flip. Wait for the strictly next boundary. */
        uint64_t current = gx2_vsync_index(epoch, now);
        uint64_t next = anchor + ((current - anchor) / stride + 1u) * stride;
        return gx2_vsync_at_ns(epoch, next) - now;
    }

    /* A swap can use its already reached deadline, including when the guest
     * called GX2WaitForVsync first. Don't force another full tick. */
    return deadline > now ? deadline - now : 0;
}

#endif
