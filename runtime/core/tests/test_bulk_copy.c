/** @file test_bulk_copy.c
 * @brief Exercise private snapshots across chunk and page boundaries.
 */
#include "bulk_copy.h"
#include "runner.h"
#include <stdlib.h>
#include <string.h>

TEST(bulk_copy_snapshot)
{
    enum { CHUNK = 8 * 1024 * 1024, SIZE = 3 * CHUNK + 157 };
    uint8_t *data = malloc(2 * SIZE + 128);
    CHECK(data);
    uint8_t *src = data + 1, *dst = data + SIZE + 65;
    for (size_t i = 0; i < SIZE; i++)
        src[i] = (uint8_t)(i * 37 ^ (i >> 13) ^ (i >> 23));
    const size_t lengths[] = { 0, 1, CHUNK - 1, CHUNK, CHUNK + 1, 2 * CHUNK, SIZE };
    for (size_t i = 0; i < sizeof lengths / sizeof lengths[0]; i++) {
        size_t n = lengths[i];
        memset(dst - 1, 0xa5, n + 2);
        rl_bulk_copy(dst, src, n);
        CHECK(!memcmp(dst, src, n));
        CHECK_EQ(dst[-1], 0xa5);
        CHECK_EQ(dst[n], 0xa5);
    }
    free(data);
}
