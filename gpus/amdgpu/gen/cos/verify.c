#include <assert.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SHARD_BITS = 22, SHARDS = 1024, CAPTURE_BASE = 0x37800000, CAPTURE_LIMIT = 0x3f000000 };
static uint32_t *bank, *capture;

static float f32(uint32_t x)
{
    float f;
    memcpy(&f, &x, sizeof f);
    return f;
}

static uint32_t bits(float f)
{
    uint32_t x;
    memcpy(&x, &f, sizeof x);
    return x;
}

static uint32_t shade(uint32_t x)
{
    uint32_t mag = x & 0x7fffffffu;
    if (mag >= 0x7f800000u)
        return mag == 0x7f800000u ? 0xffc00000u : x;
    if (mag < CAPTURE_BASE || mag >= 0x4b000000u)
        return 0x3f800000u;
    uint32_t expo = mag >> 23, half = 0, phase = mag;
    if (expo >= 126) {
        unsigned count = 149 - expo;
        uint32_t mant = (mag & 0x7fffffu) | 0x800000u;
        uint32_t residual = mant & ((1u << count) - 1u);
        half = ((mant >> count) & 1u) << 31;
        if (!residual)
            return 0x3f800000u ^ half;
        uint32_t high = 31 - __builtin_clz(residual);
        phase = ((expo - 23 + high) << 23) | ((residual << (23 - high)) & 0x7fffffu);
    }
    if (phase < CAPTURE_BASE)
        return 0x3f800000u ^ half;
    const uint32_t *rows = bank + 3;
    const uint32_t *headers = rows + 3 * bank[0];
    const uint32_t *data = headers + 3 * bank[1];
    const uint32_t *row = rows + 3 * ((phase >> 23) - 111);
    uint32_t index = (phase & 0x7fffffu) >> row[2];
    uint32_t element = index & ((1u << row[1]) - 1u);
    const uint32_t *header = headers + 3 * (row[0] + (index >> row[1]));
    uint32_t width = header[2] >> 27;
    uint32_t offset = header[2] & 0x7ffffffu;
    uint32_t y;
    if (width == 31) {
        y = data[(offset >> 5) + element];
    } else {
        offset += width * element;
        uint32_t shift = offset & 31u;
        uint32_t lo = data[offset >> 5];
        uint32_t hi = data[(offset >> 5) + 1];
        uint32_t merged = (lo >> shift) | (shift ? hi << (32 - shift) : 0);
        uint32_t t = merged & ((1u << width) - 1u);
        uint32_t product = header[1] * element;
        uint32_t sign = 0u - (product >> 31);
        y = header[0] + (((product ^ sign) >> row[1]) ^ sign) + t;
    }
    return y ? y ^ half : 0;
}

static uint32_t reference(uint32_t raw)
{
    uint32_t m = raw & 0x7fffffffu;
    if ((m >> 23) == 255)
        return m == 0x7f800000u ? 0xffc00000u : raw;
    float x = f32(m);
    if (x >= 8388608.0f)
        return 0x3f800000u;
    x -= (float)(uint32_t)x;
    uint32_t h = 0;
    if (x >= 0.5f) {
        h = 0x80000000u;
        x -= 0.5f;
    }
    uint32_t p = bits(x);
    uint32_t y = p >= CAPTURE_BASE ? capture[p - CAPTURE_BASE] : 0x3f800000u;
    return y ? y ^ h : 0;
}

static uint32_t *read_words(const char *path, size_t n)
{
    FILE *f = fopen(path, "rb");
    uint32_t *words = malloc(n * sizeof *words);
    assert(f && words && fread(words, sizeof *words, n, f) == n && fgetc(f) == EOF && !fclose(f));
    return words;
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    bank = read_words(argv[1], 9077744 / 4);
    assert(bank[0] == 15 && bank[1] == 39041 && bank[2] == 2152264);
    capture = read_words(argv[2], CAPTURE_LIMIT - CAPTURE_BASE);
    for (uint32_t i = 0; i < CAPTURE_LIMIT - CAPTURE_BASE; i += 1u << SHARD_BITS)
        for (unsigned j = 1; j < 1u << SHARD_BITS; ++j)
            capture[i + j] += capture[i + j - 1];
    uint64_t total = 0;
    for (uint32_t shard = 0; shard < SHARDS; ++shard) {
        for (uint32_t j = 0; j < 1u << SHARD_BITS; ++j) {
            uint32_t x = (shard << SHARD_BITS) | j;
            uint32_t got = shade(x), want = reference(x);
            if (got != want) {
                fprintf(stderr, "%08" PRIx32 " got %08" PRIx32 ", want %08" PRIx32 "\n", x, got, want);
                return 1;
            }
        }
        total += 1u << SHARD_BITS;
        if ((shard & 63) == 63)
            printf("CODEC_SHARDS %u total=%" PRIu64 "\n", shard + 1, total);
    }
    assert(total == UINT64_C(4294967296));
    printf("COS_CODEC_PASS inputs=%" PRIu64 "\n", total);
    free(bank);
    free(capture);
    return 0;
}
