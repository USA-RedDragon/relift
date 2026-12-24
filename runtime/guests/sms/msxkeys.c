/**
 * @file msxkeys.c
 * @brief The MSX keyboard matrix names (msxkeys.h).
 */
#include "msxkeys.h"

#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>

static const struct {
    const char *id, *oracle;
} msx_keys[88] = {
    {"0", "0"},
    {"1", "1"},
    {"2", "2"},
    {"3", "3"},
    {"4", "4"},
    {"5", "5"},
    {"6", "6"},
    {"7", "7"},
    {"8", "8"},
    {"9", "9"},
    {"minus", "-"},
    {"equals", "^"},
    {"backslash", "yen"},
    {"lbracket", "@"},
    {"rbracket", "["},
    {"semicolon", ";"},
    {"apostrophe", ":"},
    {"grave", "]"},
    {"comma", ","},
    {"period", "."},
    {"slash", "/"},
    {"dead", "_"},
    {"a", "a"},
    {"b", "b"},
    {"c", "c"},
    {"d", "d"},
    {"e", "e"},
    {"f", "f"},
    {"g", "g"},
    {"h", "h"},
    {"i", "i"},
    {"j", "j"},
    {"k", "k"},
    {"l", "l"},
    {"m", "m"},
    {"n", "n"},
    {"o", "o"},
    {"p", "p"},
    {"q", "q"},
    {"r", "r"},
    {"s", "s"},
    {"t", "t"},
    {"u", "u"},
    {"v", "v"},
    {"w", "w"},
    {"x", "x"},
    {"y", "y"},
    {"z", "z"},
    {"shift", "shift"},
    {"ctrl", "ctrl"},
    {"graph", "graph"},
    {"caps", "caps"},
    {"code", "kana"},
    {"f1", "f1"},
    {"f2", "f2"},
    {"f3", "f3"},
    {"f4", "f4"},
    {"f5", "f5"},
    {"esc", "esc"},
    {"tab", "tab"},
    {"stop", "stop"},
    {"bs", "bs"},
    {"select", "select"},
    {"return", "return"},
    {"space", "space"},
    {"home", "home"},
    {"ins", "ins"},
    {"del", "del"},
    {"left", "left"},
    {"up", "up"},
    {"down", "down"},
    {"right", "right"},
    {"kp_multiply", "kp*"},
    {"kp_plus", "kp+"},
    {"kp_divide", "kp/"},
    {"kp_0", "kp0"},
    {"kp_1", "kp1"},
    {"kp_2", "kp2"},
    {"kp_3", "kp3"},
    {"kp_4", "kp4"},
    {"kp_5", "kp5"},
    {"kp_6", "kp6"},
    {"kp_7", "kp7"},
    {"kp_8", "kp8"},
    {"kp_9", "kp9"},
    {"kp_minus", "kp-"},
    {"kp_comma", "kp,"},
    {"kp_period", "kp."},
};

const char *sms_msx_key_id(unsigned index)
{
    return index < SMS_MSX_KEY_COUNT ? msx_keys[index].id : NULL;
}

const char *sms_msx_key_oracle(unsigned index)
{
    return index < SMS_MSX_KEY_COUNT ? msx_keys[index].oracle : NULL;
}

static bool same(const char *a, const char *b)
{
    while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
        a++;
        b++;
    }
    return !*a && !*b;
}

int sms_msx_key_find(const char *oracle)
{
    if (same(oracle, "code"))
        return 52;
    for (unsigned i = 0; i < SMS_MSX_KEY_COUNT; i++)
        if (same(msx_keys[i].oracle, oracle))
            return (int)i;
    return -1;
}

void sms_msx_key_press(uint8_t rows[SMS_PPI_ROWS], unsigned index)
{
    if (index < SMS_MSX_KEY_COUNT)
        rows[index / 8u] = (uint8_t)(rows[index / 8u] | 1u << (index % 8u));
}
