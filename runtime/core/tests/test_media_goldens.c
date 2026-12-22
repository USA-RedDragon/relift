#include "runner.h"
#include "zip.h"

#include <relift/audio.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

TEST(zip_crc32_matches_the_standard_check_value)
{
    CHECK_EQ(rl_zip_crc32((const uint8_t *)"123456789", 9), 0xcbf43926u);
    CHECK_EQ(rl_zip_crc32(NULL, 0), 0u);
}

TEST(audio_streaming_wav_serializes_two_writes_with_mono_rate_and_length)
{
    static const uint8_t expected[] = {
        'R', 'I', 'F', 'F', 44, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0,
        1, 0, 1, 0, 0x22, 0x56, 0, 0, 0x44, 0xac, 0, 0, 2, 0, 16, 0,
        'd', 'a', 't', 'a', 8, 0, 0, 0, 0x34, 0x12, 0xfe, 0xff, 0, 0x80, 0xff, 0x7f,
    };
    char path[512];
    int n = snprintf(path, sizeof path, "%s/wav-XXXXXX", t_tmpdir());
    if (!T_CHECK_SETUP(n > 0 && (size_t)n < sizeof path))
        return;
    int fd = mkstemp(path);
    if (!T_CHECK_SETUP(fd >= 0))
        return;
    close(fd);
    unlink(path);
    if (!T_CHECK_SETUP(setenv("RELIFT_AUDIO_WAV", path, 1) == 0))
        return;
    rl_audio_set_backend(rl_audio_null_backend());
    rl_audio_out *out = rl_audio_open(22050, 1);
    if (T_CHECK_SETUP(out != NULL)) {
        const int16_t samples[] = { 0x1234, -2, -32768, 32767 };
        rl_audio_write(out, samples, 2);
        rl_audio_write(out, samples + 2, 2);
        rl_audio_close(out);
    }
    rl_audio_set_backend(NULL);
    unsetenv("RELIFT_AUDIO_WAV");
    uint8_t got[sizeof expected + 1];
    FILE *f = fopen(path, "rb");
    size_t len = f ? fread(got, 1, sizeof got, f) : 0;
    if (f)
        fclose(f);
    unlink(path);
    CHECK_EQ(len, sizeof expected);
    CHECK(memcmp(got, expected, sizeof expected) == 0);
}
