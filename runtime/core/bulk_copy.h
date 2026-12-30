/** @file bulk_copy.h
 * @brief Bound each libc call for large private snapshots. Some hosts lose
 * bandwidth above a size threshold when the buffers differ in page offset.
 */
#ifndef RELIFT_BULK_COPY_H
#define RELIFT_BULK_COPY_H

#include <stdint.h>
#include <string.h>

/** @brief Copy disjoint, stable storage without publishing intermediate results. */
static inline void rl_bulk_copy(void *dst, const void *src, size_t bytes)
{
    enum { CHUNK = 8 * 1024 * 1024 };
    uint8_t *out = dst;
    const uint8_t *in = src;
    while (bytes > CHUNK) {
        memcpy(out, in, CHUNK);
        out += CHUNK;
        in += CHUNK;
        bytes -= CHUNK;
    }
    memcpy(out, in, bytes);
}

#endif
