#ifndef RELIFT_DATA_SHA256_H
#define RELIFT_DATA_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct rl_data_sha256_state {
    uint32_t h[8];
    uint8_t buf[64];
    uint64_t len;
    size_t fill;
} rl_data_sha256_state;

void rl_data_sha256_init(rl_data_sha256_state *s);
void rl_data_sha256_add(rl_data_sha256_state *s, const uint8_t *bytes, size_t n);
void rl_data_sha256_final(rl_data_sha256_state *s, uint8_t out[32]);

int rl_data_sha256_stream(const char *path, uint8_t out[32], uint64_t *size);

#endif
