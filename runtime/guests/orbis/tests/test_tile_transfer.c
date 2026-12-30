/** @file test_tile_transfer.c
 * @brief Ordered guest traffic, prefix failures and identical host buffers across tile batches.
 */
#include "tile_transfer.h"
#include "runner.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

enum { TILE = 65536, COUNT = 45, STORAGE = COUNT * TILE };
static pthread_t caller;
static uint8_t *source, *result;
static unsigned calls, fail_at;
static bool bad;

static bool visit(uint64_t addr, size_t n)
{
    bad |= !pthread_equal(caller, pthread_self()) || addr != calls * TILE || n != TILE;
    return ++calls != fail_at && !bad;
}

static bool read_tile(uint64_t addr, void *dst, size_t n)
{
    if (!visit(addr, n))
        return false;
    memcpy(dst, source + addr, n);
    return true;
}

static const char *publish_tile(uint64_t addr, const uint8_t *prior, const uint8_t *next, size_t n, bool locked)
{
    if (!visit(addr, n) || !locked)
        return "write failure";
    memcpy(result + addr, prior, n);
    memcpy(result + STORAGE + addr, next, n);
    return NULL;
}

TEST(pm4_gfx10_ordered_tile_batches)
{
    caller = pthread_self();
    uint8_t *data = malloc(12 * STORAGE);
    CHECK(data);
    source = data;
    for (size_t i = 0; i < STORAGE; i++)
        source[i] = (uint8_t)((i * 37) ^ (i >> 13));
    rl_orbis_tile_workers workers = { 0 };
    for (unsigned mode = 24; mode <= 27; mode += 3) {
        rl_orbis_attachment a = { .width = 9 * 128 - 3, .height = 5 * 128 - 9, .mode = mode, .bytes_per_pixel = 4 };
        rl_orbis_gfx10_layout layout;
        CHECK(rl_orbis_gfx10_layout_init(&layout, mode, 4, 9 * 128, 0xcf));
        for (unsigned cached = 0; cached <= 1; cached++) {
            for (unsigned pass = 0; pass < 2; pass++) {
                uint8_t *linear = data + (1 + pass * 4) * STORAGE;
                result = linear + 2 * STORAGE;
                memset(linear, 0x59, 4 * STORAGE);
                rl_orbis_tile_io io = { .read = read_tile, .publish = publish_tile, .locked = true,
                    .saved = cached ? linear + STORAGE : NULL, .workers = pass ? &workers : NULL };
                calls = 0;
                fail_at = 36;
                CHECK(!rl_orbis_transfer_tiles(&io, &a, &layout, linear, NULL, data + 9 * STORAGE));
                CHECK_EQ(calls, fail_at);
                CHECK(!bad);
                if (pass)
                    CHECK(!memcmp(data + 10 * STORAGE, linear, 2 * STORAGE));
                else
                    memcpy(data + 10 * STORAGE, linear, 2 * STORAGE);
                calls = fail_at = 0;
                CHECK(rl_orbis_transfer_tiles(&io, &a, &layout, linear, NULL, data + 9 * STORAGE));
                CHECK_EQ(calls, COUNT);
                if (cached) {
                    CHECK(!memcmp(io.saved, source, STORAGE));
                    io.reuse = true;
                    calls = 0;
                    CHECK(rl_orbis_transfer_tiles(&io, &a, &layout, linear, NULL, data + 9 * STORAGE));
                    CHECK(io.reuse);
                    source[7 * TILE] ^= 1;
                    calls = 0;
                    CHECK(rl_orbis_transfer_tiles(&io, &a, &layout, linear, NULL, data + 9 * STORAGE));
                    CHECK(!io.reuse);
                    CHECK(!memcmp(io.saved, source, STORAGE));
                    source[7 * TILE] ^= 1;
                }
                calls = 0;
                CHECK(rl_orbis_transfer_tiles(&io, &a, &layout, linear, linear, data + 9 * STORAGE));
                CHECK_EQ(calls, 0);
                uint8_t *after = malloc(STORAGE);
                CHECK(after);
                for (size_t i = 0; i < STORAGE; i++)
                    after[i] = linear[i] ^ 0xaa;
                calls = 0;
                fail_at = 37;
                CHECK(!rl_orbis_transfer_tiles(&io, &a, &layout, linear, after, data + 9 * STORAGE));
                CHECK_EQ(calls, fail_at);
                CHECK(!bad);
                CHECK_EQ(result[STORAGE + 36 * TILE], 0x59);
                if (pass)
                    CHECK(!memcmp(data + STORAGE, linear, 4 * STORAGE));
                free(after);
            }
        }
    }
    rl_orbis_tile_workers_free(&workers);
    free(data);
}
