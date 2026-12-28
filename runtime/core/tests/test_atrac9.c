#include "runner.h"
#include <relift/atrac9.h>
#include <string.h>

static const uint8_t dual_config[] = { 254, 114, 11, 32 };

#ifndef RL_HOST_ATRAC9
TEST(atrac9_no_decoder_does_not_return_a_silent_stream)
{
    CHECK(!rl_atrac9_available());
    CHECK(!rl_atrac9_open(dual_config, sizeof dual_config));
    CHECK(!rl_atrac9_open(dual_config, sizeof dual_config));
}
#else
#include "../../third_party/libatrac9/src/band_extension.h"

TEST(atrac9_band_extension_only_reads_positive_widths)
{
    for (unsigned mode = 0; mode < 5; ++mode) {
        for (unsigned band = 0; band < 6; ++band) {
            int count = BexEncodedValueCounts[mode][band];
            CHECK(count >= 0 && count <= 4);
            for (int i = 0; i < count; ++i)
                CHECK(BexDataLengths[mode][band][i] > 0);
        }
    }
}

static const uint8_t dual[90] = {
    [2] = 3, [3] = 156, [4] = 4, [5] = 200, [8] = 48,
    [47] = 3, [48] = 156, [49] = 4, [50] = 200, [53] = 104
};

TEST(atrac9_dual_mono_keeps_channels_and_resets_overlap)
{
    CHECK(rl_atrac9_available());
    rl_atrac9 *d = rl_atrac9_open(dual_config, sizeof dual_config);
    CHECK(d);
    const rl_atrac9_info *info = rl_atrac9_get_info(d);
    CHECK_EQ(info->rate, 48000);
    CHECK_EQ(info->channels, 2);
    CHECK_EQ(info->bytes, 90);
    CHECK_EQ(info->frames, 256);
    int16_t first[512], next[512];
    CHECK_EQ(rl_atrac9_decode(d, dual, sizeof dual, first, 256), 256);
    CHECK(first[128] != 0 && first[129] != 0 && first[128] != first[129]);
    const uint8_t mono_config[] = { 254, 112, 5, 128 };
    for (unsigned ch = 0; ch < 2; ++ch) {
        rl_atrac9 *mono = rl_atrac9_open(mono_config, sizeof mono_config);
        CHECK(mono);
        int16_t samples[256];
        CHECK_EQ(rl_atrac9_decode(mono, dual + 45 * ch, 45, samples, 256), 256);
        for (unsigned i = 0; i < 256; ++i)
            CHECK(samples[i] == first[2 * i + ch]);
        rl_atrac9_close(mono);
    }
    CHECK_EQ(rl_atrac9_decode(d, dual, sizeof dual, next, 256), 256);
    CHECK(memcmp(first, next, sizeof first));
    CHECK(rl_atrac9_reset(d));
    CHECK_EQ(rl_atrac9_decode(d, dual, sizeof dual, next, 256), 256);
    CHECK(!memcmp(first, next, sizeof first));
    rl_atrac9_close(d);
}

TEST(atrac9_checks_the_whole_superframe_before_publishing_pcm)
{
    CHECK(!rl_atrac9_open(NULL, 4));
    CHECK(!rl_atrac9_open(dual_config, 3));
    CHECK(!rl_atrac9_open((uint8_t[]){254, 126, 11, 32}, 4));
    rl_atrac9 *d = rl_atrac9_open(dual_config, 4);
    CHECK(d);
    int16_t pcm[512], guard[512];
    memset(guard, 0x55, sizeof guard);
    memcpy(pcm, guard, sizeof pcm);
    for (uint32_t n = 0; n < sizeof dual; ++n)
        CHECK(rl_atrac9_decode(d, dual, n, pcm, 256) < 0);
    CHECK(rl_atrac9_decode(d, dual, 90, pcm, 255) < 0);
    int16_t fresh[512];
    CHECK_EQ(rl_atrac9_decode(d, dual, 90, fresh, 256), 256);
    uint8_t bad[90];
    memcpy(bad, dual, sizeof bad);
    bad[45] = 0x40;
    CHECK(rl_atrac9_decode(d, bad, sizeof bad, pcm, 256) < 0);
    CHECK(!memcmp(pcm, guard, sizeof pcm));
    CHECK_EQ(rl_atrac9_decode(d, dual, 90, pcm, 256), 256);
    CHECK(!memcmp(fresh, pcm, sizeof fresh));
    rl_atrac9_close(d);
}
#endif
