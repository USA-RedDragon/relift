/** @file test_wii_settings.c
 * Decode the two public WiiBrew settings layouts independently of the writer.
 */
#include "runner.h"
#include "wii_settings.h"
#include <relift/settings.h>
#include <string.h>

static unsigned word(const uint8_t *p)
{
    return p[0] * 256u + p[1];
}
TEST(wii_settings_layout)
{
    uint8_t b[16384], text[256];
    rl_wii_settings(b, text, 'P', "de_DE.UTF-8", true);
    CHECK(!memcmp(b, "SCv0", 4));
    CHECK(!memcmp(b + 16380, "SCed", 4));
    unsigned count = word(b + 4);
    CHECK_EQ(word(b + 6), 8 + count * 2);
    for (unsigned i = 0; i < count; i++) {
        unsigned start = word(b + 6 + 2 * i), end = word(b + 8 + 2 * i);
        CHECK(start < end && end < 0x3fae);
        unsigned type = b[start] >> 5, p = start + 2 + (b[start] & 31);
        unsigned size = 1;
        if (type == 1) {
            size = word(b + p) + 1;
            p += 2;
        } else if (type == 2)
            size = b[p++] + 1;
        else if (type == 5)
            size = 4;
        CHECK_EQ(end, p + size);
    }
    const uint8_t *lang = b + word(b + word(b + 0x3fe4));
    CHECK(!memcmp(lang,
                  "\x66"
                  "IPL.LNG\x02",
                  9));
    CHECK_EQ(b[word(b + word(b + 0x3ff8)) + 7], 1);
    const uint8_t *bt = b + word(b + word(b + 0x3fc2));
    CHECK_EQ(word(bt + 8), 0x460);
    CHECK_EQ(bt[10], 4);
    CHECK_EQ(bt[11], 2);
    CHECK_EQ(bt[16], 1);
    CHECK(!memcmp(bt + 11, bt + 11 + 70 * 10, 4 * 70));
    CHECK_EQ(text[0], ('A' ^ 0xfa));
    uint32_t mask = 0x73b5dbfa;
    for (unsigned i = 0; i < 256 && text[i]; i++) {
        text[i] ^= (uint8_t)mask;
        mask = (mask << 1) | (mask >> 31);
    }
    CHECK(!memcmp(text, "AREA=EUR\r\nMODEL=RVL-001(EUR)", 28));
    CHECK(strstr((char *)text, "VIDEO=PAL\r\n"));
}

TEST(wii_settings_sensor_bar_position)
{
    uint8_t b[16384], text[256];
    rl_wii_declare_settings();
    rl_wii_settings(b, text, 'E', "en_US.UTF-8", true);
    const uint8_t *bar = b + word(b + word(b + 0x3fb8));
    CHECK(!memcmp(bar, "\x65" "BT.BAR", 7));
    CHECK_EQ(bar[7], 1); /* above the screen */
    rl_settings_set("wii.sensor_bar", "below");
    rl_wii_settings(b, text, 'E', "en_US.UTF-8", true);
    CHECK_EQ(b[word(b + word(b + 0x3fb8)) + 7], 0);
    rl_settings_set("wii.sensor_bar", "above");
}
