/** @file test_wii_remote.c
 * @brief WiiBrew Wiimote report examples (without the HID transaction byte).
 */
#include "wii_remote.h"
#include "runner.h"
#include <string.h>

TEST(wii_remote_led_status_and_nunchuk)
{
    rl_wii_remote r;
    rl_wii_remote_init(&r, RL_WII_NUNCHUK);
    r.input.buttons = 0x1008;
    uint8_t b[22];
    CHECK(rl_wii_remote_output(&r, (uint8_t[]){0x11, 0x53}, 2, b) == 5);
    CHECK(!memcmp(b, (uint8_t[]){0x22, 0x10, 8, 0x11, 0}, 5));
    CHECK(r.rumble);
    CHECK(rl_wii_remote_output(&r, (uint8_t[]){0x15, 0}, 2, b) == 7);
    CHECK(!memcmp(b, (uint8_t[]){0x20, 0x10, 8, 0x52, 0, 0, 0xc0}, 7));
    CHECK(!r.rumble);
    CHECK(rl_wii_remote_output(&r, (uint8_t[]){0x12, 4, 0x35}, 3, b) == 5);
    CHECK(rl_wii_remote_poll(&r, b) == 22);
    CHECK(!memcmp(b, (uint8_t[]){0x35, 0x10, 8, 128, 128, 154, 128, 128, 128, 128, 154, 3}, 12));
}
TEST(wii_remote_extensions_and_memory)
{
    rl_wii_remote r;
    rl_wii_remote_init(&r, RL_WII_CLASSIC);
    uint8_t b[22];
    CHECK(rl_wii_remote_output(&r, (uint8_t[]){0x16, 4, 0xa4, 0, 0xf0, 1, 0x55}, 7, b) == 5);
    CHECK(rl_wii_remote_output(&r, (uint8_t[]){0x16, 4, 0xa4, 0, 0xfb, 1, 0}, 7, b) == 5);
    CHECK(rl_wii_remote_output(&r, (uint8_t[]){0x17, 4, 0xa4, 0, 0xfa, 0, 6}, 7, b) == 22);
    CHECK(!memcmp(b, (uint8_t[]){0x21, 0, 0, 0x50, 0, 0xfa, 0, 0, 0xa4, 0x20, 1, 1}, 12));
    CHECK(rl_wii_remote_output(&r, (uint8_t[]){0x17, 0, 0, 0, 0x16, 0, 20}, 7, b) == 22);
    CHECK(b[3] == 0xf0 && b[6] == 128 && b[10] == 154);
    CHECK(rl_wii_remote_poll(&r, b) == 22 && b[3] == 0x30 && b[5] == 0x26);
    CHECK(rl_wii_remote_output(&r, (uint8_t[]){0x17, 4, 0xa4, 0, 255, 0, 2}, 7, b) == 22 && (b[3] & 15));
    CHECK(rl_wii_remote_output(&r, (uint8_t[]){0x16, 4, 0xa4, 0, 0, 16, 0}, 7, b) == 5 && b[4]);
    r.mode = 0x32;
    r.input.classic = 0x10;
    CHECK(rl_wii_remote_poll(&r, b) == 11);
    CHECK(!memcmp(b + 3, (uint8_t[]){0xa0, 0x20, 0x10, 0, 0xff, 0xef}, 6));
}

TEST(wii_remote_speaker_pcm_adpcm_and_mute)
{
    rl_wii_remote r;
    rl_wii_remote_init(&r, RL_WII_BARE);
    uint8_t b[22];
    rl_wii_remote_output(&r, (uint8_t[]){0x14, 4}, 2, b);
    uint8_t config[] = {0x16, 4, 0xa2, 0, 1, 7, 0, 0, 0xd0, 7, 0x7f, 12, 14};
    rl_wii_remote_output(&r, config, sizeof config, b);
    rl_wii_remote_output(&r, (uint8_t[]){0x18, 8, 0x08}, 3, b);
    CHECK(r.frames == 2 && r.rate == 3000 && r.samples[0] == 15 && r.samples[1] == 0);
    config[7] = 0x40;
    config[10] = 0xff;
    rl_wii_remote_output(&r, config, sizeof config, b);
    rl_wii_remote_output(&r, (uint8_t[]){0x18, 16, 0x80, 0x7f}, 4, b);
    CHECK(r.frames == 2 && r.rate == 6000 && r.samples[0] == -32768 && r.samples[1] == 32512);
    rl_wii_remote_output(&r, (uint8_t[]){0x19, 4}, 2, b);
    rl_wii_remote_output(&r, (uint8_t[]){0x18, 8, 0x80}, 3, b);
    CHECK(!r.frames);
}

TEST(wii_remote_sensor_bar_and_modes)
{
    rl_wii_remote r;
    rl_wii_remote_init(&r, RL_WII_BARE);
    uint8_t b[22];
    rl_wii_remote_output(&r, (uint8_t[]){0x13, 6}, 2, b);
    rl_wii_remote_output(&r, (uint8_t[]){0x1a, 6}, 2, b);
    rl_wii_remote_output(&r, (uint8_t[]){0x16, 4, 0xb0, 0, 0x30, 1, 8}, 7, b);
    rl_wii_remote_output(&r, (uint8_t[]){0x16, 4, 0xb0, 0, 0x33, 1, 1}, 7, b);
    r.input.visible = true;
    r.input.x = 512;
    r.input.y = 384;
    r.mode = 0x37;
    CHECK(rl_wii_remote_poll(&r, b) == 22);
    CHECK(!memcmp(b + 6, (uint8_t[]){192, 128, 0x56, 64, 128, 255, 255, 255, 255, 255}, 10));
    CHECK(!rl_wii_remote_poll(&r, b));
    static const unsigned lengths[] = {3, 6, 11, 18, 22, 22, 22, 22, 0, 0, 0, 0, 0, 22, 22, 22};
    for (unsigned i = 0; i < 16; i++) {
        if (!lengths[i])
            continue;
        r.mode = 0x30 + i;
        CHECK(rl_wii_remote_poll(&r, b) == lengths[i] && b[0] == 0x30 + i);
    }
    CHECK(r.mode == 0x3e);
}
