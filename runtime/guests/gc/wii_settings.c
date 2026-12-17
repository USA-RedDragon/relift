/** @file wii_settings.c
 * WiiBrew /shared2/sys/SYSCONF and /title/00000001/00000002/data/setting.txt.
 * The index at the end of SYSCONF points into the offset table, not the
 * records. */
#include "wii_settings.h"
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <relift/settings.h>

static const char *const codes[] = {"auto", "ja", "en", "de", "fr", "es", "it", "nl", "zh", "zh-Hant", "ko"};
static const char *const labels[] = {"Host language",
                                     "Japanese",
                                     "English",
                                     "German",
                                     "French",
                                     "Spanish",
                                     "Italian",
                                     "Dutch",
                                     "Simplified Chinese",
                                     "Traditional Chinese",
                                     "Korean"};
static const char *const bar_places[] = {"above", "below"};
static const char *const bar_labels[] = {"Above the screen", "Below the screen"};
void rl_wii_declare_settings(void)
{
    static const rl_setting_def defs[] = {
        {.key = "system.language",
         .type = RL_SETTING_ENUM,
         .label = "Game language",
         .page = "Console",
         .order = 20,
         .help = "The language the game shows",
         .description = "The Wii console language, or the host language when supported.",
         .apply = RL_APPLY_START,
         .choices = codes,
         .choice_labels = labels,
         .nchoices = sizeof codes / sizeof codes[0],
         .env = "RELIFT_SYSTEM_LANGUAGE"},
        {.key = "system.widescreen",
         .type = RL_SETTING_BOOL,
         .label = "Widescreen",
         .page = "Console",
         .order = 30,
         .help = "Ask Wii games for 16:9 instead of 4:3",
         .description = "The aspect ratio reported to Wii games at startup.",
         .def_int = 1,
         .apply = RL_APPLY_START,
         .env = "RELIFT_WII_WIDESCREEN"},
        {.key = "debug.ios_trace",
         .type = RL_SETTING_BOOL,
         .label = "Wii IOS trace",
         .description = "Debugging: log each IOS request with its arguments, its reply, each reply that waits for the "
                        "game to take the last one, and the Hollywood IPC interrupt's raises, masks and acknowledgements.",
         .apply = RL_APPLY_START,
         .env = "RELIFT_WII_IOS_TRACE",
         .audience = RL_AUDIENCE_DEBUG},
        {.key = "wii.sensor_bar",
         .type = RL_SETTING_ENUM,
         .label = "Sensor bar position",
         .page = "Console",
         .order = 40,
         .help = "Where the Wii's sensor bar sits: above or below the screen",
         .description = "The console's sensor bar setting; Wii Remote pointing is aimed to match it.",
         .apply = RL_APPLY_START,
         .env = "RELIFT_WII_SENSOR_BAR",
         .choices = bar_places,
         .choice_labels = bar_labels,
         .nchoices = 2}};
    rl_settings_declare_runtime();
    rl_settings_declare(defs, sizeof defs / sizeof defs[0]);
}

static unsigned word(const uint8_t *p)
{
    return p[0] * 256u + p[1];
}
static unsigned value_at(const uint8_t *data, const char *name)
{
    unsigned count = word(data + 4), len = (unsigned)strlen(name);
    if (count > 2048)
        return 0;
    for (unsigned i = 0; i < count; i++) {
        unsigned start = word(data + 6 + i * 2), end = word(data + 8 + i * 2);
        if (start < 8 + 2 * count || end > 16380 || start + 1 + len >= end)
            continue;
        if ((data[start] & 31) + 1u != len || memcmp(data + start + 1, name, len))
            continue;
        unsigned value = start + 1 + len;
        if ((data[start] >> 5) == 1)
            value += 2;
        if (value < end)
            return value;
    }
    return 0;
}
void rl_wii_settings_update(uint8_t sys[16384], const uint8_t defaults[16384])
{
    if (memcmp(sys, "SCv0", 4) || memcmp(sys + 16380, "SCed", 4)) {
        memcpy(sys, defaults, 16384);
        return;
    }
    const char *names[] = {"IPL.AR", "IPL.LNG", "IPL.SADR", "IPL.E60", "DEV.CTC", "DEV.VIM"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        unsigned to = value_at(sys, names[i]), from = value_at(defaults, names[i]);
        if (to && from)
            sys[to] = defaults[from];
    }
}

static void put16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}
static uint8_t language(const char *locale)
{
    static const char *const languages[] = {"ja", "en", "de", "fr", "es", "it", "nl", "zh", "zh", "ko"};
    if (locale) {
        if (!strncmp(locale, "zh_TW", 5) || !strncmp(locale, "zh_HK", 5) || !strncmp(locale, "zh-Hant", 7))
            return 8;
        for (unsigned i = 0; i < 10; i++)
            if (!strncmp(locale, languages[i], 2))
                return (uint8_t)i;
    }
    return 1;
}
void rl_wii_settings(uint8_t sys[16384], uint8_t text[256], char region, const char *locale)
{
    rl_wii_declare_settings();
    uint32_t selected = rl_setting_enum("system.language");
    if (selected)
        locale = codes[selected];
    bool wide = rl_setting_bool("system.widescreen");
    uint8_t bar_above = rl_setting_enum("wii.sensor_bar") == 0;
    const char *area = "USA", *game = "US";
    uint8_t country = 49, code = 1;
    bool pal = false;
    if (region == 'J') {
        area = "JPN";
        game = "JP";
        country = 1;
        code = 0;
    } else if (region == 'K' || region == 'Q' || region == 'T') {
        area = "KOR";
        game = "KR";
        country = 136;
        code = 6;
    } else if (region == 'W') {
        area = "TWN";
        game = "JP";
        country = 128;
        code = 5;
    } else if (region && strchr("PDFISHUXYZR", region)) {
        area = "EUR";
        game = "EU";
        country = 110;
        code = 2;
        pal = true;
    }
    int len = snprintf((char *)text, 256,
                       "AREA=%s\r\nMODEL=RVL-001(%s)\r\nDVD=0\r\nMPCH=0x7FFE\r\nCODE="
                       "RL\r\nSERNO=000000000\r\nVIDEO=%s\r\nGAME=%s\r\n",
                       area, area, pal ? "PAL" : "NTSC", game);
    uint32_t pattern = 0x73b5dbfa;
    for (int i = 0; i < len; i++) {
        text[i] ^= (uint8_t)pattern;
        pattern = (pattern << 1) | (pattern >> 31);
    }
    memset(text + len, 0, (size_t)(256 - len));
    enum { BIG = 1, SMALL = 2, BYTE = 3, LONG = 5, FLAG = 7 };
    const struct {
        unsigned index;
        const char *name;
        unsigned type, size;
        uint8_t value;
    } items[] = {{0x3fb8, "BT.BAR", BYTE, 1, bar_above},
                 {0x3fba, "BT.MOT", BYTE, 1, 1},
                 {0x3fbc, "BT.SPKV", BYTE, 1, 88},
                 {0x3fbe, "BT.SENS", LONG, 4, 3},
                 {0x3fc0, "BT.CDIF", BIG, 0x205, 0},
                 {0x3fc2, "BT.DINF", BIG, 0x461, 4},
                 {0x3fc6, "DEV.CTC", BYTE, 1, code},
                 {0x3fc8, "DEV.VIM", BYTE, 1, pal},
                 {0x3fcc, "NET.WCFG", LONG, 4, 0},
                 {0x3fce, "NET.WCPC", FLAG, 1, 0},
                 {0x3fd2, "NET.CTPC", LONG, 4, 0},
                 {0x3fd8, "IPL.SND", BYTE, 1, 1},
                 {0x3fda, "IPL.SADR", BIG, 0x1007, country},
                 {0x3fdc, "IPL.SSV", BYTE, 1, 0},
                 {0x3fde, "IPL.PGS", BYTE, 1, 1},
                 {0x3fe0, "IPL.PC", SMALL, 74, 0},
                 {0x3fe2, "IPL.NIK", SMALL, 22, 0},
                 {0x3fe4, "IPL.LNG", BYTE, 1, language(locale)},
                 {0x3fe8, "IPL.IDL", SMALL, 2, 0},
                 {0x3fee, "IPL.E60", BYTE, 1, pal},
                 {0x3ff0, "IPL.DH", BYTE, 1, 0},
                 {0x3ff2, "IPL.CD2", FLAG, 1, 0},
                 {0x3ff4, "IPL.CD", FLAG, 1, 1},
                 {0x3ff8, "IPL.AR", BYTE, 1, wide},
                 {0x3ffa, "IPL.CB", LONG, 4, 0}};
    unsigned count = sizeof items / sizeof items[0], at = 8 + count * 2;
    memset(sys, 0, 16384);
    memcpy(sys, "SCv0", 4);
    memcpy(sys + 16380, "SCed", 4);
    put16(sys + 4, count);
    for (unsigned i = 0; i < count; i++) {
        unsigned type = items[i].type, size = items[i].size, n = (unsigned)strlen(items[i].name);
        put16(sys + items[i].index, 6 + 2 * i);
        put16(sys + 6 + 2 * i, at);
        sys[at++] = (uint8_t)((type << 5) | (n - 1));
        memcpy(sys + at, items[i].name, n);
        at += n;
        if (type == BIG) {
            put16(sys + at, size - 1);
            at += 2;
        }
        if (type == SMALL)
            sys[at++] = (uint8_t)(size - 1);
        uint8_t *data = sys + at;
        at += size;
        data[type == LONG ? 3 : 0] = items[i].value;
        if (!strcmp(items[i].name, "IPL.PC"))
            data[2] = 20;
        if (!strcmp(items[i].name, "IPL.NIK")) {
            for (unsigned j = 0; j < 6; j++)
                data[j * 2 + 1] = (uint8_t)"relift"[j];
            data[21] = 6;
        }
        if (!strcmp(items[i].name, "BT.DINF"))
            for (unsigned j = 0; j < 4; j++) {
                uint8_t *remote = data + 1 + 70 * j;
                remote[0] = 2;
                remote[4] = 1;
                remote[5] = (uint8_t)(j + 1);
                strcpy((char *)remote + 6, "Nintendo RVL-CNT-01");
                memcpy(remote + 10 * 70, remote, 70);
            }
    }
    put16(sys + 6 + 2 * count, at);
}
