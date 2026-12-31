/** @file fast_loop_wire.inc
 * @brief Standalone C11 consumer of authored compiler fixtures only. */
#include "fast_loop_wire.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void refused(const rl_fast_loop_pin *pin, const uint8_t *bytes, size_t n)
{
    rl_fast_loop_view out;
    memset(&out, 0xa5, sizeof out);
    uint8_t saved[sizeof out];
    memcpy(saved, &out, sizeof out);
    assert(rl_fast_loop_read(pin, bytes, n, &out) != NULL);
    assert(!memcmp(saved, &out, sizeof out));
}

static void exercise(const rl_fast_loop_pin *pin, uint8_t *bytes, size_t n)
{
    rl_fast_loop_view v;
    assert(rl_fast_loop_read(pin, bytes, n, &v) == NULL);
    assert(v.profile == pin->profile);
    for (size_t i = 0; i < 12; i++) {
        refused(pin, bytes, i);
        bytes[i] ^= 128;
        refused(pin, bytes, n);
        bytes[i] ^= 128;
    }
    uint8_t profile = bytes[8];
    bytes[8] = 3;
    const char *reason = rl_fast_loop_read(pin, bytes, n, &v);
    assert(reason && !strcmp(reason, "FAST loop wire plain profile unavailable"));
    bytes[8] = profile;
    size_t pos = 12;
    for (size_t k = 0; k < RL_FL_COUNT; k++) {
        const rl_fast_loop_span *s = &v.fields[k];
        const rl_fast_loop_native *a = &pin->fields[k];
        assert(s->count == a->count && s->bytes == bytes + pos + 4);
        refused(pin, bytes, pos);
        uint8_t length[4];
        memcpy(length, bytes + pos, 4);
        memset(bytes + pos, 255, 4);
        refused(pin, bytes, n);
        memcpy(bytes + pos, length, 4);
        pos += 4;
        for (size_t j = 0; j < s->count; j++) {
            assert(rl_fast_loop_word(s, j) == a->words[j]);
            if (k == RL_FL_HEADER || k == RL_FL_PAYLOAD || k == RL_FL_REACHABLE ||
                k == RL_FL_READER || k == RL_FL_ONE || k == RL_FL_TWO) {
                if (j >= 10 && j + 1 != s->count)
                    continue;
            }
            bytes[pos + 4 * j] ^= 1;
            refused(pin, bytes, n);
            bytes[pos + 4 * j] ^= 1;
        }
        size_t width = 4;
        if (k == RL_FL_SH || k == RL_FL_CONTEXT || k == RL_FL_WAITS)
            width = 8;
        else if (k == RL_FL_ROWS)
            width = 12;
        else if (k == RL_FL_READS)
            width = 24;
        else if (k == RL_FL_GUARDS)
            width = 32;
        if (4 * s->count >= 2 * width && memcmp(bytes + pos, bytes + pos + width, width)) {
            uint8_t saved[64];
            memcpy(saved, bytes + pos, 2 * width);
            memcpy(bytes + pos, saved + width, width);
            refused(pin, bytes, n);
            memcpy(bytes + pos + width, saved, width);
            refused(pin, bytes, n);
            memcpy(bytes + pos, saved, 2 * width);
        }
        pos += 4 * s->count;
        for (size_t j = 1; j <= 4; j++)
            refused(pin, bytes, pos - j);
    }
    assert(pos == n);
    memcpy(bytes + n, bytes, n);
    refused(pin, bytes, n + 1);
    refused(pin, bytes, 2 * n);
    assert(rl_fast_loop_read(pin, bytes, n, &v) == NULL);
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    FILE *wire = fopen(argv[1], "rb"), *native = fopen(argv[2], "rb");
    assert(wire && native && fseek(wire, 0, SEEK_END) == 0);
    long end = ftell(wire);
    assert(end > 0 && end <= 67108864);
    size_t n = (size_t)end;
    uint8_t *storage = malloc(2 * n + 1);
    assert(storage);
    rewind(wire);
    assert(fread(storage + 1, 1, n, wire) == n && fclose(wire) == 0);
    rl_fast_loop_pin pin = {0};
    uint32_t *arrays[RL_FL_COUNT];
    assert(fread(&pin.profile, 4, 1, native) == 1);
    for (size_t k = 0; k < RL_FL_COUNT; k++) {
        uint32_t count;
        assert(fread(&count, 4, 1, native) == 1 && count <= n / 4);
        arrays[k] = calloc(count + 1, 4);
        assert(arrays[k] && fread(arrays[k], 4, count, native) == count);
        pin.fields[k] = (rl_fast_loop_native){arrays[k], count};
    }
    exercise(&pin, storage + 1, n);
    for (size_t i = 0; i < 9; i++) {
        char expected[96] = {0};
        uint32_t len;
        assert(fread(&len, 4, 1, native) == 1 && len && len < sizeof expected);
        assert(fread(expected, 1, len, native) == len);
        assert(fread(&len, 4, 1, native) == 1 && len && len <= 2 * n);
        assert(fread(storage + 1, 1, len, native) == len);
        rl_fast_loop_view v;
        const char *reason = rl_fast_loop_read(&pin, storage + 1, len, &v);
        assert(!strcmp(expected, reason ? reason : "accepted"));
    }
    assert(fgetc(native) == EOF && !ferror(native) && fclose(native) == 0);
    for (size_t k = 0; k < RL_FL_COUNT; k++)
        free(arrays[k]);
    free(storage);
    puts("FAST loop wire fields and refusals passed");
    return 0;
}
