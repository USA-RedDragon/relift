/** @file nvn_index.h
 * @brief Little-endian reads from a validated, possibly unaligned NVN index span.
 */
#ifndef NVN_INDEX_H
#define NVN_INDEX_H

#include <stdbool.h>
#include <stdint.h>

static inline bool nvn_index_read(const void *data, uint64_t bytes, uint32_t type, uint32_t i, uint32_t *value)
{
    if (type > 2)
        return false;
    uint32_t width = 1u << type;
    uint64_t off = (uint64_t)i * width;
    if (off > bytes || width > bytes - off)
        return false;
    const uint8_t *p = (const uint8_t *)data + off;
    uint32_t x = p[0];
    if (width >= 2)
        x |= (uint32_t)p[1] << 8;
    if (width == 4)
        x |= (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    *value = x;
    return true;
}

#endif
