#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef CHANNEL_NATIVE
static FILE *fixture_open(const char *path, const char *mode)
{
    const char *root = getenv("CHANNEL_DIR");
    char mapped[4096];
    if (!root || snprintf(mapped, sizeof mapped, "%s/%s", root, strrchr(path, '/') + 1) >= (int)sizeof mapped)
        return NULL;
    return fopen(mapped, mode);
}
#define fopen fixture_open
#endif
#include "../channel.c"
#ifdef CHANNEL_NATIVE
#undef fopen
#endif

#ifndef CHANNEL_FRAMES
#define CHANNEL_FRAMES 40
#endif
int main(void)
{
    const unsigned count = CHANNEL_FRAMES;
    if (!rl_channel_open())
        return 1;
    static uint8_t rgb[240 * 160 * 3];
    static int16_t pcm[548 * 2];
    for (unsigned i = 0; i < sizeof rgb; i++)
        rgb[i] = (uint8_t)(i * 37u + 11u);
    for (unsigned i = 0; i < sizeof pcm / sizeof pcm[0]; i++)
        pcm[i] = (int16_t)(i * 97u);
    for (unsigned i = 0; i < count; i++) {
#ifdef __wasm__
        if (i == count / 2 && __builtin_wasm_memory_grow(0, 1) == (size_t)-1)
            return 4;
#endif
        uint32_t pad;
        if (!rl_channel_keys(&pad) || pad != (i ^ 0x12345678u))
            return 2;
        if (!rl_channel_video(240, 160, rgb) || !rl_channel_audio(32768, 2, pcm, 548))
            return 3;
    }
    return 0;
}
