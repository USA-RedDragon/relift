#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "word_io.h"

int main(void)
{
    const uint16_t pixels[] = { 0xf800, 0x001f };
    const int16_t pcm[] = { -2, -32768, 1, 32767 };
    const uint8_t expected[] = { 0x00, 0xf8, 0x1f, 0x00, 0xfe, 0xff, 0x00, 0x80, 0x01, 0x00, 0xff, 0x7f };
    assert(rl_write_le16(stdout, pixels, sizeof pixels / sizeof pixels[0]));
    assert(rl_write_le16(stdout, (const uint16_t *)pcm, sizeof pcm / sizeof pcm[0]));
    return fwrite(expected, 1, sizeof expected, stdout) != sizeof expected;
}
