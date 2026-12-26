/**
 * @file ticalcce_sha.c
 * @brief The TI-84 Plus CE SHA-256 unit; see ticalcce_sha.h.
 */
#include "ticalcce_sha.h"

#include "ticalcce_reg.h"

#include <string.h>

static const uint32_t iv[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};

static const uint32_t k[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

static uint32_t rotr(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32 - n));
}

void ticalcce_sha_compress(uint32_t state[8], const uint32_t block[16])
{
    uint32_t w[64];
    for (unsigned t = 0; t < 16; t++)
        w[t] = block[t];
    for (unsigned t = 16; t < 64; t++) {
        uint32_t s0 = rotr(w[t - 15], 7) ^ rotr(w[t - 15], 18) ^ (w[t - 15] >> 3);
        uint32_t s1 = rotr(w[t - 2], 17) ^ rotr(w[t - 2], 19) ^ (w[t - 2] >> 10);
        w[t] = s1 + w[t - 7] + s0 + w[t - 16];
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4], f = state[5], g = state[6], h = state[7];
    for (unsigned t = 0; t < 64; t++) {
        uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[t] + w[t];
        uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

void ticalcce_sha_init(ticalcce_sha *s)
{
    memset(s, 0, sizeof *s);
}

/// coverage: ticalc/ce-registers 0x2000
uint8_t ticalcce_sha_read(const ticalcce_sha *s, unsigned offset)
{
    offset &= 0x7F;
    if (offset == 0)
        return s->control;
    if (offset >= 0x0C && offset < 0x10)
        return ticalcce_get8(s->state[7], offset);
    if (offset >= 0x10 && offset < 0x50)
        return s->block[offset - 0x10];
    if (offset >= 0x60)
        return ticalcce_get8(s->state[(offset - 0x60) >> 2], offset);
    return 0;
}

void ticalcce_sha_write(ticalcce_sha *s, unsigned offset, uint8_t value, bool functional)
{
    offset &= 0x7F;
    if (offset == 0) {
        s->control = value;
        if (!functional)
            return;
        if (value & TICALCCE_SHA_INIT)
            memcpy(s->state, iv, sizeof iv);
        if (value & TICALCCE_SHA_HASH) {
            if (!(value & TICALCCE_SHA_CONTINUE))
                memcpy(s->state, iv, sizeof iv);
            uint32_t words[16];
            for (unsigned i = 0; i < 16; i++)
                words[i] = (uint32_t)s->block[4 * i] | (uint32_t)s->block[4 * i + 1] << 8 | (uint32_t)s->block[4 * i + 2] << 16 | (uint32_t)s->block[4 * i + 3] << 24;
            ticalcce_sha_compress(s->state, words);
        }
    } else if (offset >= 0x10 && offset < 0x50) {
        s->block[offset - 0x10] = value;
    }
}
