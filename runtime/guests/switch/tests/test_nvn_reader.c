/**
 * @file test_nvn_reader.c
 * @brief The replay's reads of guest memory against its take: nvn_track_since says which pages the guest wrote after a
 * take (from later captures and dirty flags), and RELIFT_NVN_READ_STATS counts, per
 * read site, the reads that would differ from reading as the take had them.
 */
#include "nvn/nvn_capture.h"
#include "nvn/nvn_priv.h"
#include "nvn/nvn_watch.h"
#include "tc.h"

#include <string.h>

/** @brief A guest store of n bytes of src at guest a, by faulting writes as the guest makes them. */
static void store(uint64_t a, const void *src, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        (void)t_write(a + i, ((const uint8_t *)src)[i]);
}

/** @brief 32 host pages of a fresh heap, every byte 0xa1, tracked by faults, captures on; first take in *t1. */
static uint64_t rd_setup(uint64_t *t1)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000), hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    nvn_capture_force(1);
    if (!nvn_track_add(at, 32 * hp))
        return 0;
    memset(hos.vm.base + at, 0xa1, 32 * hp);
    nvn_track_dirty_all(at, 32 * hp);
    *t1 = nvn_capture_take(hos.vm.base);
    return at;
}

static void rd_done(uint64_t at)
{
    nvn_track_remove(at, 32 * hos.vm.host_page);
    nvn_capture_replay_begin(0);
    nvn_rd_stats_force(-1);
    nvn_capture_force(0);
}

TEST(nvn_reader_since_sees_dirty_pages_and_later_captures_against_a_take)
{
    uint64_t t1 = 0, at = rd_setup(&t1), hp = hos.vm.host_page, p = at + 4 * hp;
    CHECK(at != 0);
    if (!at)
        return;
    CHECK_EQ(nvn_track_since(at, 32 * hp, t1), 0u);
    uint8_t v = 0x5b;
    /* a guest store dirties the page: written after t1 */
    store(p + 7, &v, 1);
    CHECK_EQ(nvn_track_since(p, hp, t1), NVN_SINCE_WRITTEN);
    CHECK_EQ(nvn_track_since(p + hp, hp, t1), 0u);
    CHECK_EQ(nvn_track_since(p - hp, 3 * hp, t1), NVN_SINCE_WRITTEN);
    /* harvested and copied by take t2: written after t1, not after t2 */
    uint64_t t2 = nvn_capture_take(hos.vm.base);
    CHECK_EQ(nvn_track_since(p, hp, t1), NVN_SINCE_WRITTEN);
    CHECK_EQ(nvn_track_since(p, hp, t2), 0u);
    /* a page dirtied by the tracker (a map change) is written since every take */
    nvn_track_dirty_all(at + 20 * hp, hp);
    CHECK_EQ(nvn_track_since(at + 20 * hp, 8, t2), NVN_SINCE_WRITTEN);
    uint64_t t3 = nvn_capture_take(hos.vm.base);
    CHECK_EQ(nvn_track_since(at, 32 * hp, t3), 0u);
    CHECK_EQ(nvn_track_since(at + 20 * hp, 8, t2), NVN_SINCE_WRITTEN);
    /* past the tracked range: unknown */
    CHECK_EQ(nvn_track_since(at + 31 * hp, 2 * hp, t3), NVN_SINCE_UNTRACKED);
    rd_done(at);
}

TEST(nvn_reader_stats_count_reads_newer_than_their_take_kept_differing_and_late)
{
    uint64_t t1 = 0, at = rd_setup(&t1), hp = hos.vm.host_page;
    CHECK(at != 0);
    if (!at)
        return;
    const char *site = NVN_RD_SITE("reader test");
    uint64_t c0[8] = { 0 }, c1[8];
    nvn_rd_stats_force(1);
    nvn_rd_site_counts(site, c0);
    uint8_t v = 0x5b;
    store(at + 2 * hp, &v, 1);
    uint64_t t2 = nvn_capture_take(hos.vm.base);
    v = 0x6c;
    store(at + 2 * hp, &v, 1);
    store(at + 9 * hp + 3, &v, 1);
    /* the replay of t2: page 2 was copied by t2 (kept, its byte differs from live); page 9 was last copied by t1
     * (kept, differs); page 5 is unwritten since (reads live) */
    nvn_capture_replay_begin(t2);
    CHECK_EQ(*nvn_rd_at(site, hos.vm.base, at + 2 * hp, 1), 0x6cu);
    (void)nvn_rd_at(site, hos.vm.base, at + 9 * hp, 16);
    (void)nvn_rd_at(site, hos.vm.base, at + 5 * hp, hp);
    CHECK(nvn_rd_site_counts(site, c1));
    CHECK_EQ(c1[0] - c0[0], 3u);
    CHECK_EQ(c1[1] - c0[1], 17u + hp);
    CHECK_EQ(c1[2] - c0[2], 2u);
    CHECK_EQ(c1[3] - c0[3], 2u);
    CHECK_EQ(c1[4] - c0[4], 0u);
    CHECK_EQ(c1[7] - c0[7], 2u);
    /* the ring moves past t1 and t2: a page written after the newest take whose last copy left the ring is late */
    uint64_t k = 0;
    for (unsigned i = 0; i < NVN_CAPTURE_KEEP; i++)
        k = nvn_capture_take(hos.vm.base);
    store(at + 11 * hp, &v, 1);
    nvn_capture_replay_begin(k);
    (void)nvn_rd_at(site, hos.vm.base, at + 11 * hp, 1);
    CHECK(nvn_rd_site_counts(site, c1));
    CHECK_EQ(c1[2] - c0[2], 3u);
    CHECK_EQ(c1[4] - c0[4], 1u);
    /* inline replay (take 0) reads live and is counted as such */
    nvn_capture_replay_begin(0);
    (void)nvn_rd_at(site, hos.vm.base, at, 4);
    CHECK(nvn_rd_site_counts(site, c1));
    CHECK_EQ(c1[6] - c0[6], 1u);
    rd_done(at);
}
