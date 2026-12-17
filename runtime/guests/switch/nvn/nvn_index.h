/** @file nvn_index.h
 * @brief Little-endian reads from a validated, possibly unaligned NVN index span.
 */
#ifndef NVN_INDEX_H
#define NVN_INDEX_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Load from a prevalidated run (type 0–2, i within the run). */
static inline uint32_t nvn_index_load(const void *data, uint32_t type, uint32_t i)
{
    const uint8_t *p = data;
    if (type == 0)
        return p[i];
    if (type == 1) {
        p += 2ull * i;
        return (uint32_t)p[0] | (uint32_t)p[1] << 8;
    }
    p += 4ull * i;
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline bool nvn_index_read(const void *data, uint64_t bytes, uint32_t type, uint32_t i, uint32_t *value)
{
    if (type > 2)
        return false;
    uint32_t width = 1u << type;
    uint64_t off = (uint64_t)i * width;
    if (off > bytes || width > bytes - off)
        return false;
    *value = nvn_index_load(data, type, i);
    return true;
}

#endif
