#if defined(CAPTURE_GB)
#include "../guests/gb/exact/gbmain.c"
#elif defined(CAPTURE_GBA)
#include "../guests/gba/run/gbamain.c"
#elif defined(CAPTURE_N64)
#include "../guests/n64/run/n64main.c"
#elif defined(CAPTURE_NDS)
#include "../guests/nds/run/ndsmain.c"
#elif defined(CAPTURE_SMS)
#include "../guests/sms/run/smsmain.c"
#endif

#if defined(CAPTURE_GB) || defined(CAPTURE_GBA) || defined(CAPTURE_N64) || defined(CAPTURE_NDS) || defined(CAPTURE_SMS)
int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    char path[4096];
#if !defined(CAPTURE_NDS)
    int16_t pcm[] = {0, -1, 1, -32768, 32767, -258, 258, 127};
    snprintf(path, sizeof path, "%s/audio.wav", argv[1]);
    host capture = {.wav = path, .wav_pcm = pcm, .wav_frames = 4};
    if (!wav_write(&capture))
        return 1;
    snprintf(path, sizeof path, "%s/empty.wav", argv[1]);
    capture.wav_pcm = NULL;
    capture.wav_frames = 0;
    if (!wav_write(&capture))
        return 1;
#endif
    snprintf(path, sizeof path, "%s/frame.png", argv[1]);
#if defined(CAPTURE_GBA)
    static uint16_t pixels[W * H_PX];
    for (unsigned i = 0; i < W * H_PX; i++)
        pixels[i] = (uint16_t)(i * 109u + i / W);
    return !write_png(path, pixels);
#elif defined(CAPTURE_NDS)
    static uint32_t pixels[W * H_PX];
    static uint8_t shown[W * H_PX * 3];
    for (unsigned i = 0; i < W * H_PX; i++)
        pixels[i] = i * 10007u + 11;
    for (unsigned i = 0; i < sizeof shown; i++)
        shown[i] = (uint8_t)(i * 13 + i / (W * 3));
    if (!write_png(path, pixels))
        return 1;
    snprintf(path, sizeof path, "%s/shown.png", argv[1]);
    return !write_rgb_png(path, shown);
#elif defined(CAPTURE_N64) || defined(CAPTURE_SMS)
    enum {WIDTH = 21844, HEIGHT = 2};
    static uint8_t rgb[WIDTH * HEIGHT * 3];
    for (unsigned i = 0; i < sizeof rgb; i++)
        rgb[i] = (uint8_t)(i * 17 + i / 17);
    return !write_png(path, rgb, WIDTH, HEIGHT);
#else
    return 0;
#endif
}
#endif
