/**
 * @file present_place.c
 * @brief Where a picture sits in a window (present.h): plain geometry, shared with hosts that have no Vulkan.
 */
#include "present.h"

#include <string.h>

void rl_present_place(uint32_t shown_w, uint32_t shown_h, uint32_t win_w, uint32_t win_h, bool integer,
                      rl_present_rect *out)
{
    memset(out, 0, sizeof *out);
    if (!shown_w || !shown_h || !win_w || !win_h)
        return;
    uint64_t w, h;
    uint32_t k = win_w / shown_w < win_h / shown_h ? win_w / shown_w : win_h / shown_h;
    if (integer && k >= 1) {
        w = (uint64_t)shown_w * k;
        h = (uint64_t)shown_h * k;
    } else if ((uint64_t)win_w * shown_h <= (uint64_t)win_h * shown_w) {
        w = win_w;
        h = ((uint64_t)win_w * shown_h + shown_w / 2) / shown_w;
    } else {
        h = win_h;
        w = ((uint64_t)win_h * shown_w + shown_h / 2) / shown_h;
    }
    out->w = (uint32_t)(w < win_w ? w : win_w);
    out->h = (uint32_t)(h < win_h ? h : win_h);
    out->x = (win_w - out->w) / 2;
    out->y = (win_h - out->h) / 2;
}

uint32_t rl_present_overlay_blend(uint32_t frame, uint32_t over)
{
    uint32_t a = over >> 24;
    if (a == 255)
        return over | 0xff000000u;
    if (!over)
        return frame | 0xff000000u;
    uint32_t k = 255 - a, r = 0;
    for (uint32_t s = 0; s < 24; s += 8) {
        uint32_t c = ((over >> s) & 255) + (((frame >> s) & 255) * k + 127) / 255;
        r |= (c > 255 ? 255 : c) << s;
    }
    return r | 0xff000000u;
}
