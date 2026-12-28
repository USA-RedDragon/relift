/** @file support.c
 * @brief Single-threaded WASI: no fault handlers and no guest thread placement (exit and the thread object come from core/thread.c).
 */
#include "core.h"
#include "channel.h"
#include <relift/pad_audio.h>
#include <stdlib.h>

bool rl_fault_reports_exec_access(void) { return false; }

void rl_fault_thread_init(void) {}

void rl_place_guest_thread(void) {}

void rl_place_guest_core(int core, int ncores)
{
    (void)core;
    (void)ncores;
}

void rl_place_guest_core_release(void) {}

/** @brief The channel to the page carries no controller output, so rumble has nowhere to go. */
void rl_pad_haptics(uint32_t player, uint32_t side, const rl_haptic *h)
{
    (void)player;
    (void)side;
    (void)h;
}

rl_pad_output_result rl_pad_output(uint32_t player, rl_pad_output_kind kind, const uint8_t *value, size_t bytes)
{
    if (kind != RL_PAD_OUTPUT_RUMBLE)
        return RL_PAD_OUTPUT_UNSUPPORTED;
    if (!value || bytes != 2 || player >= 4)
        return RL_PAD_OUTPUT_FAILED;
    return rl_channel_rumble((uint8_t)player, value[0], value[1]) ? RL_PAD_OUTPUT_ACCEPTED : RL_PAD_OUTPUT_NO_DEVICE;
}
