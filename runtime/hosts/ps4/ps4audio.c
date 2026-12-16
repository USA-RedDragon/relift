/** @file ps4audio.c
 *  @brief Silent output only. The GC machine still clocks its own audio DMA.
 */
#include <relift/audio.h>

rl_audio_out *rl_audio_open(uint32_t rate, uint32_t channels)
{
    (void)rate;
    (void)channels;
    static rl_audio_out output;
    return &output;
}

void rl_audio_close(rl_audio_out *o) { (void)o; }

void rl_audio_write(rl_audio_out *o, const int16_t *pcm, uint32_t frames)
{
    (void)o;
    (void)pcm;
    (void)frames;
}

void rl_audio_pause(rl_audio_out *o, bool paused)
{
    (void)o;
    (void)paused;
}
