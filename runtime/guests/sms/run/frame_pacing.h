#ifndef RELIFT_SMS_FRAME_PACING_H
#define RELIFT_SMS_FRAME_PACING_H

#include "sms.h"

#include <relift/pacing.h>

static inline uint64_t sms_frame_wait(rl_pacing_frame_clock *clock, uint64_t now_ns, const sms *m)
{
    bool sg = m->system == SMS_SYSTEM_SG;
    uint32_t ticks = sg ? SMS_TMS_LINE * sms_tms_lines(&m->tms) : SMS_VDP_LINE * sms_vdp_lines(&m->vdp);
    uint32_t hz = m->region == SMS_REGION_PAL ? SMS_VDP_PAL_HZ : SMS_VDP_NTSC_HZ_NUMERATOR;
    uint64_t numerator = ticks * 1000000000ull * sms_hz_denominator(m->region);
    return rl_pacing_frame_wait_ratio_ns(clock, now_ns, numerator, hz);
}

#endif
