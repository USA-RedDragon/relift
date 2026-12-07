/**
 * @file test_apu.c
 * @brief The sound unit against the NanoBoyAdvance oracle: register scripts
 * replayed at the ticks the oracle made them, with the mixer's sample count
 * and hash compared at the end (vectors_apu.h), the registers' read back, and
 * the host's sample ring.
 */
#include "mach.h"
#include "vectors_apu.h"

TEST(scripts_make_the_oracles_samples)
{
    unsigned bad = 0;
    for (unsigned i = 0; i < sizeof gba_apu_scripts / sizeof gba_apu_scripts[0]; i++) {
        const gba_apu_script *s = &gba_apu_scripts[i];
        mach m = mach_new();
        CHECK(m.g != NULL);
        for (unsigned w = 0; w < s->write_count; w++)
            mach_wr(&m, s->writes[w].tick, 0x04000000u + s->writes[w].off, 1, s->writes[w].value);
        mach_to(&m, s->end);
        rl_gba_audio_sync(m.g, s->end);
        uint64_t n = 0, h = rl_gba_audio_hash(m.g, &n);
        if (n != s->samples || h != s->hash) {
            printf("%s: %llu samples hash %016llx, oracle %llu %016llx\n", s->name, (unsigned long long)n, (unsigned long long)h,
                   (unsigned long long)s->samples, (unsigned long long)s->hash);
            bad++;
        }
        mach_free(&m);
    }
    CHECK_EQ(bad, 0u);
}

TEST(the_status_register_follows_the_channels)
{
    mach m = mach_new();
    mach_wr(&m, 10, 0x04000084u, 1, 0x80);
    mach_wr(&m, 20, 0x04000063u, 1, 0xF0);
    mach_wr(&m, 30, 0x04000065u, 1, 0x80);
    CHECK_EQ(mach_rd(&m, 40, 0x04000084u, 1), 0x81u);
    mach_wr(&m, 50, 0x04000063u, 1, 0x00);
    CHECK_EQ(mach_rd(&m, 60, 0x04000084u, 1), 0x80u);
    mach_wr(&m, 70, 0x04000084u, 1, 0x00);
    CHECK_EQ(mach_rd(&m, 80, 0x04000084u, 1), 0x00u);
    mach_free(&m);
}

TEST(the_host_takes_the_samples_made)
{
    mach m = mach_new();
    mach_wr(&m, 10, 0x04000084u, 1, 0x80);
    mach_wr(&m, 20, 0x04000081u, 1, 0xFF);
    mach_wr(&m, 30, 0x04000080u, 1, 0x77);
    mach_wr(&m, 40, 0x04000082u, 1, 0x02);
    mach_wr(&m, 50, 0x04000063u, 1, 0xF0);
    mach_wr(&m, 60, 0x04000064u, 1, 0x00);
    mach_wr(&m, 70, 0x04000065u, 1, 0x84);
    mach_to(&m, 200000);
    rl_gba_audio_sync(m.g, 200000);
    int16_t pcm[2048];
    uint32_t n = rl_gba_audio_take(m.g, pcm, 1024);
    CHECK(n > 300);
    int16_t lo = 0, hi = 0;
    for (uint32_t i = 0; i < n * 2; i++) {
        lo = pcm[i] < lo ? pcm[i] : lo;
        hi = pcm[i] > hi ? pcm[i] : hi;
    }
    CHECK(lo < -1000 && hi > 1000);
    CHECK_EQ(rl_gba_audio_take(m.g, pcm, 1024), 0u);
    mach_free(&m);
}
