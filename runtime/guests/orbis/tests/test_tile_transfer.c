/** @file test_tile_transfer.c
 * @brief Ordered guest traffic, prefix failures and identical host buffers across tile batches.
 */
#include "tile_transfer.h"
#include "orbis_int.h"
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

static unsigned changes_seen, change_fail;
static uint8_t *published;

static const char *snapshot_publish(uint64_t address, const uint8_t *prior, const uint8_t *next, size_t n, bool locked)
{
    if (locked || !pthread_equal(caller, pthread_self()) || n != TILE || address >= STORAGE || address % TILE ||
        memcmp(published + address, prior, TILE))
        return "unexpected snapshot publication";
    if (++changes_seen == change_fail)
        return "snapshot publication stopped";
    memcpy(published + address, next, TILE);
    return NULL;
}

TEST(pm4_gfx10_clipped_snapshot)
{
    enum { W = 9 * 128 - 3, H = 5 * 128 - 9, N = W * H * 4 };
    uint8_t *data = malloc(3 * STORAGE);
    CHECK(data);
    rl_work_pool *pool = rl_work_pool_create();
    for (unsigned threaded = 0; threaded < 2; threaded++) {
        uint8_t *before = data, *after = data + STORAGE, *expected = after + STORAGE;
        memset(data, 0x52, 3 * STORAGE);
        rl_orbis_tile_changes changes = { .valid = true };
        changes.rows[0] = 1;
        changes.rows[4] = 256;
        after[0] ^= 1;
        after[N - 1] ^= 1;
        const unsigned areas[][4] = {
            { 128, 128, 256, 256 }, { 256, 0, W, H }, { 0, 0, 256, 128 }, { 0, 0, 128, 128 }, { 0, 0, W, 256 }
        };
        for (unsigned i = 0; i < sizeof areas / sizeof *areas; i++) {
            const unsigned *r = areas[i];
            for (unsigned y = r[1]; y < r[3]; y++) {
                size_t offset = 4 * (y * W + r[0]);
                memcpy(after + offset, before + offset, 4 * (r[2] - r[0]));
            }
            unsigned last = 4 * ((r[3] - 1) * W + r[2]) - 1;
            if (i != 2) {
                after[last] ^= 1;
                expected[last] ^= 1;
            }
            rl_orbis_finish_clip(threaded ? pool : NULL, W, H, before, after, &changes, r[0], r[1], r[2], r[3]);
            CHECK(!memcmp(after, expected, STORAGE));
            CHECK(changes.valid);
            for (unsigned row = 0; row < 5; row++) {
                uint64_t bits = i != 2 && row == (r[3] - 1) / 128 ? UINT64_C(1) << ((r[2] - 1) / 128) : 0;
                CHECK_EQ(changes.rows[row], bits);
            }
            uint8_t *swap = before;
            before = after;
            after = swap;
        }
    }
    rl_work_pool_free(pool);
    free(data);
}

TEST(pm4_gfx10_snapshot_changes)
{
    enum { WIDTH = 9 * 128 - 3, HEIGHT = 5 * 128 - 9, VISIBLE = WIDTH * HEIGHT * 4 };
    rl_orbis_attachment a = { .width = WIDTH, .height = HEIGHT, .mode = RL_ORBIS_64KB_R_X,
        .bytes_per_pixel = 4, .pitch = 9 * 512, .storage_rows = 5 * 128, .pipe_bank_xor = 0xcf };
    rl_orbis_gfx10_layout layout;
    CHECK(rl_orbis_gfx10_layout_init(&layout, a.mode, 4, a.pitch / 4, a.pipe_bank_xor));
    uint8_t *data = malloc(7 * STORAGE);
    CHECK(data);
    memset(data, 0x59, 7 * STORAGE);
    uint8_t *before = data, *after = data + STORAGE, *mapped = after + STORAGE;
    uint8_t *expected = mapped + STORAGE, *saved = expected + STORAGE;
    published = saved + STORAGE;
    memset(after, 0xea, VISIBLE);
    caller = pthread_self();
    rl_orbis_tile_workers workers = { 0 };
    rl_orbis_tile_changes changes = { 0 };
    rl_orbis_tile_io io = { .workers = &workers, .saved = saved, .publish = snapshot_publish, .changes = &changes };
    const unsigned pixels[][2] = { { 0, 1 }, { WIDTH - 1, HEIGHT - 1 }, { 128, 128 } };
    for (unsigned pass = 0; pass < 5; pass++) {
        memcpy(mapped, before, VISIBLE);
        for (unsigned i = 0; i < 3; i++) {
            if (!((pass == 0 && i < 2) || (pass == 1 && i > 0) || pass == 4))
                continue;
            unsigned x = pixels[i][0], y = pixels[i][1];
            uint64_t offset;
            CHECK(rl_orbis_gfx10_offset(a.mode, 4, a.pitch / 4, x, y, a.pipe_bank_xor, &offset));
            mapped[4 * (y * WIDTH + x) + 3] ^= 1;
            if (pass != 4 || !i)
                expected[offset + 3] ^= 1;
        }
        CHECK(rl_orbis_snapshot_tiles(workers.pool, &a, before, after, mapped, &changes));
        CHECK_EQ(changes.rows[4], pass < 2 || pass == 4 ? 256 : 0);
        CHECK(!memcmp(after, mapped, STORAGE));
        memset(mapped, 0x87, VISIBLE);
        changes_seen = 0;
        change_fail = pass == 4 ? 2 : 0;
        bool ok = rl_orbis_transfer_tiles(&io, &a, &layout, before, after, data + 6 * STORAGE);
        CHECK_EQ(ok, pass != 4);
        CHECK_EQ(changes_seen, pass == 2 || pass == 3 ? 0 : 2);
        CHECK(!memcmp(published, expected, STORAGE));
        CHECK(!memcmp(saved, expected, STORAGE));
        uint8_t *swap = before;
        before = after;
        after = swap;
    }
    memset(before, 0x59, STORAGE);
    memset(published, 0x59, STORAGE);
    memset(expected, 0x59, STORAGE);
    memcpy(mapped, before, VISIBLE);
    memset(mapped, 0x76, WIDTH * 4);
    for (unsigned x = 0; x < WIDTH; x++) {
        uint64_t offset;
        CHECK(rl_orbis_gfx10_offset(a.mode, 4, a.pitch / 4, x, 0, a.pipe_bank_xor, &offset));
        memset(expected + offset, 0x76, 4);
    }
    changes = (rl_orbis_tile_changes){ 0 };
    CHECK(rl_orbis_snapshot_tiles(workers.pool, &a, before, after, mapped, &changes));
    CHECK(!memcmp(after, mapped, STORAGE));
    memset(mapped, 0x87, VISIBLE);
    memcpy(saved, published, STORAGE);
    changes_seen = change_fail = 0;
    CHECK(rl_orbis_transfer_tiles(&io, &a, &layout, before, after, data + 6 * STORAGE));
    CHECK_EQ(changes_seen, 9);
    CHECK(!changes.valid);
    CHECK(!memcmp(published, expected, STORAGE));
    for (unsigned i = 0; i < 2; i++) {
        uint8_t *swap = before;
        before = after;
        after = swap;
        memcpy(mapped, before, VISIBLE);
        mapped[WIDTH * 4] ^= 1;
        mapped[VISIBLE - 1] ^= 1;
        CHECK(rl_orbis_snapshot_tiles(workers.pool, &a, before, after, mapped, &changes));
        CHECK_EQ(changes.valid, i == 1);
        CHECK(!memcmp(after, mapped, STORAGE));
        if (!i) {
            rl_orbis_tile_changes retry = changes;
            changes_seen = 0;
            change_fail = 2;
            CHECK(!rl_orbis_transfer_tiles(&io, &a, &layout, before, after, data + 6 * STORAGE));
            CHECK_EQ(changes_seen, 2);
            CHECK_EQ(changes.valid, false);
            memcpy(saved, expected, STORAGE);
            memcpy(published, expected, STORAGE);
            changes = retry;
            changes_seen = change_fail = 0;
            CHECK(rl_orbis_transfer_tiles(&io, &a, &layout, before, after, data + 6 * STORAGE));
            CHECK_EQ(changes_seen, 2);
            CHECK(changes.valid);
            CHECK_EQ(changes.rows[0], 1);
            CHECK_EQ(changes.rows[4], 256);
            for (unsigned row = 1; row < 4; row++)
                CHECK_EQ(changes.rows[row], 0);
        }
    }
    a.width = 8193;
    CHECK(!rl_orbis_snapshot_tiles(workers.pool, &a, before, after, mapped, &changes));
    rl_orbis_tile_workers_free(&workers);
    free(data);
}

#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
TEST(pm4_gfx10_mapped_input_chunks)
{
    rl_orbis_set_bits(34);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    uint64_t out = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), base = UINT64_C(0x200010000);
    CHECK(out && rl_orbis_write(out, &base, sizeof base));
    CHECK_EQ(rl_orbis_direct_allocate(RL_ORBIS_PAGE, 9 * RL_ORBIS_PAGE, TILE, RL_ORBIS_PAGE, 12, out + 8), 0);
    CHECK_EQ(rl_orbis_direct_map2_inferred(out, TILE, 0x30, RL_ORBIS_MAP_FIXED, RL_ORBIS_PAGE, RL_ORBIS_PAGE), 0);
    rl_orbis_attachment a = { .address = base, .width = 128, .height = 128, .mode = RL_ORBIS_64KB_R_X,
                              .bytes_per_pixel = 4 };
    rl_orbis_gfx10_layout layout;
    CHECK(rl_orbis_gfx10_layout_init(&layout, a.mode, 4, 128, 0));
    static uint8_t saved[TILE], guest[TILE], scratch[TILE], expected[TILE], linear[TILE];
    rl_orbis_tile_io io = { .read = rl_orbis_agc_read, .saved = saved, .kind = SH_TARGET };
    for (unsigned i = 0; i < TILE; ++i)
        guest[i] = (uint8_t)(37 * i + (i >> 9));
    CHECK(!rl_orbis_draw_publish(base, saved, guest, TILE, false));
    CHECK(rl_orbis_transfer_tiles(&io, &a, &layout, linear, NULL, scratch));
    CHECK(!memcmp(saved, guest, TILE));
    io.reuse = true;
    memset(scratch, 0x59, TILE);
    CHECK(rl_orbis_transfer_tiles(&io, &a, &layout, linear, NULL, scratch));
    CHECK(io.reuse);
    for (unsigned i = 0; i < TILE; ++i)
        CHECK_EQ(scratch[i], 0x59);
    const unsigned offsets[] = { TILE - 1, 0, 31, 32, 63, 64, 127, 128, 32775 };
    for (unsigned i = 0; i < sizeof offsets / sizeof offsets[0]; ++i) {
        guest[offsets[i]] ^= 0xa5;
        CHECK(rl_orbis_agc_write(base + offsets[i], guest + offsets[i], 1));
        io.reuse = true;
        CHECK(rl_orbis_transfer_tiles(&io, &a, &layout, linear, NULL, scratch));
        rl_orbis_gfx10_detile_rgba8(&layout, expected, 512, guest, 128, 128);
        CHECK(!memcmp(linear, expected, TILE));
        CHECK(!memcmp(saved, guest, TILE));
        CHECK(!io.reuse);
    }
    uint64_t alias = base + 2 * TILE;
    CHECK(rl_orbis_write(out, &alias, sizeof alias));
    CHECK_EQ(rl_orbis_direct_map2_inferred(out, TILE, 3, RL_ORBIS_MAP_FIXED, RL_ORBIS_PAGE, RL_ORBIS_PAGE), 0);
    guest[129] ^= 0x47;
    guest[TILE - 2] ^= 0x36;
    CHECK(rl_orbis_write(alias, guest, TILE));
    io.reuse = true;
    CHECK(rl_orbis_transfer_tiles(&io, &a, &layout, linear, NULL, scratch));
    CHECK(!io.reuse);
    CHECK(!memcmp(saved, guest, TILE));
    CHECK_EQ(rl_orbis_munmap(alias, TILE), 0);
    CHECK_EQ(rl_orbis_munmap(base, TILE), 0);
    io.reuse = true;
    CHECK(!rl_orbis_transfer_tiles(&io, &a, &layout, linear, NULL, scratch));
    CHECK(!memcmp(saved, guest, TILE));
    uint64_t middle = base + TILE / 2;
    CHECK(rl_orbis_write(out, &base, sizeof base));
    CHECK_EQ(rl_orbis_direct_map2_inferred(out, TILE / 2, 0x30, RL_ORBIS_MAP_FIXED, RL_ORBIS_PAGE, RL_ORBIS_PAGE), 0);
    CHECK(rl_orbis_write(out, &middle, sizeof middle));
    CHECK_EQ(rl_orbis_direct_map2_inferred(out, TILE / 2, 0x30, RL_ORBIS_MAP_FIXED, RL_ORBIS_PAGE + TILE / 2, RL_ORBIS_PAGE), 0);
    memset(scratch, 0, TILE);
    CHECK(rl_orbis_transfer_tiles(&io, &a, &layout, linear, NULL, scratch));
    CHECK(io.reuse);
    CHECK(!memcmp(scratch, guest, TILE));
    CHECK_EQ(rl_orbis_munmap(middle, TILE / 2), 0);
    CHECK(rl_orbis_write(out, &middle, sizeof middle));
    CHECK_EQ(rl_orbis_direct_map2_inferred(out, TILE / 2, RL_ORBIS_PROT_GPU_WRITE, RL_ORBIS_MAP_FIXED,
                                         RL_ORBIS_PAGE + TILE / 2, RL_ORBIS_PAGE), 0);
    CHECK(!rl_orbis_transfer_tiles(&io, &a, &layout, linear, NULL, scratch));
    CHECK(!memcmp(saved, guest, TILE));
}
#endif
