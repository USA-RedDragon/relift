/**
 * @file present.c
 * @brief The PlayStation picture to the host (ps1.h): the display area as
 * RGB888 through the window layer's present, where the runtime's picture
 * settings apply as for the other guests.
 */
#include "ps1.h"

#include <relift/window.h>

bool rl_ps1_present(struct rl_window *w, const rl_ps1 *m)
{
    static uint8_t rgb[640 * 480 * 3];
    uint32_t width = 0, height = 0;
    rl_ps1_display(m, rgb, &width, &height);
    return rl_window_present_rgb(w, rgb, width, height);
}
