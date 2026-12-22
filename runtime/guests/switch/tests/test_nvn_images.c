/**
 * @file test_nvn_images.c
 * @brief The lifetime of the layer's host images: an image whose memory pool the game removed, or whose storage a newer
 * image of the same pool took over (a texture heap reusing its memory), leaves the images a texture can find or have
 * written back over it (no host device needed: the images are only listed).
 */
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "tc.h"

#include <relift/ports.h>

#include <stdlib.h>

/** @brief nvn_vk_retire_superseded with no superseded image kept for reuse (the retire rule alone). */
static uint32_t retire_keeping_none(uint64_t idle)
{
    nvn_vk_supersede_keep_set(0);
    uint32_t n = nvn_vk_retire_superseded(NULL, idle);
    nvn_vk_supersede_keep_set(UINT64_MAX);
    return n;
}

#define RET 0x7000000ull

static uint64_t call(rl_ctx *c, nvn_proc_fn *fn, uint64_t x0)
{
    c->x[0] = x0;
    c->x[30] = RET;
    return fn(c, t_mem());
}

/** @brief An image over the pool at pool, as image_of makes one, added to the device's images. */
static void add_image(vimg *v, uint64_t pool, uint64_t storage)
{
    v->storage = storage;
    v->d.pool = pool;
    v->pool_serial = nvn_obj_serial(pool, NVN_POOL);
    if (g.nimages == g.capimages) {
        uint32_t cap = g.capimages ? 2 * g.capimages : 16;
        vimg **p = realloc(g.images, cap * sizeof *p);
        CHECK(p != NULL);
        g.images = p;
        g.capimages = cap;
    }
    g.images[g.nimages++] = v;
}

static uint32_t listed_count(void) { return g.nimages; }

static bool listed(const vimg *v)
{
    for (uint32_t i = 0; i < g.nimages; i++)
        if (g.images[i] == v)
            return true;
    return false;
}

TEST(nvn_images_of_a_finalized_pool_are_no_longer_listed)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), a = heap + 0x100, b = heap + 0x200;
    CHECK(nvn_pool_make(a, heap + 0x10000, 0x10000, 0));
    CHECK(nvn_pool_make(b, heap + 0x20000, 0x10000, 0));
    vimg in_a = { 0 }, in_b = { 0 };
    add_image(&in_a, a, heap + 0x10000);
    add_image(&in_b, b, heap + 0x20000);
    CHECK(in_a.pool_serial && in_b.pool_serial && in_a.pool_serial != in_b.pool_serial);
    nvn_vk_retire_images();
    CHECK(listed(&in_a) && listed(&in_b));
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, a), RET);
    nvn_vk_retire_images();
    CHECK(!listed(&in_a));
    CHECK(listed(&in_b));
}

TEST(nvn_images_of_a_pool_whose_address_holds_a_new_object_are_no_longer_listed)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), a = heap + 0x100, b = heap + 0x200, keep = heap + 0x300;
    CHECK(nvn_pool_make(a, heap + 0x10000, 0x10000, 0));
    CHECK(nvn_pool_make(b, heap + 0x20000, 0x10000, 0));
    CHECK(nvn_pool_make(keep, heap + 0x30000, 0x10000, 0));
    vimg in_a = { 0 }, in_b = { 0 }, in_keep = { 0 };
    add_image(&in_a, a, heap + 0x10000);
    add_image(&in_b, b, heap + 0x20000);
    add_image(&in_keep, keep, heap + 0x30000);
    nvn_tex_desc d = { .pool = keep, .width = 4, .height = 4 };
    CHECK(nvn_texture_record(a, &d, NULL));
    CHECK(nvn_pool_make(b, heap + 0x20000, 0x10000, 0));
    nvn_vk_retire_images();
    CHECK(!listed(&in_a));
    CHECK(!listed(&in_b));
    CHECK(listed(&in_keep));
}

TEST(nvn_an_image_written_back_at_its_stamp_needs_no_new_write_back)
{
    vimg u = { .storage = 0x10000, .d = { .size = 0x4000 } };
    nvn_vk_written(&u);
    CHECK(!nvn_vk_wb_current(&u));
    nvn_vk_wb_note(&u);
    CHECK(nvn_vk_wb_current(&u));
    nvn_vk_written(&u);
    CHECK(!nvn_vk_wb_current(&u));
}

TEST(nvn_a_later_write_back_of_older_bytes_over_an_image_needs_its_write_back_again)
{
    vimg older = { .storage = 0x20000, .d = { .size = 0x2000 } };
    vimg u = { .storage = 0x21000, .d = { .size = 0x4000 } };
    vimg newer = { .storage = 0x22000, .d = { .size = 0x1000 } };
    vimg apart = { .storage = 0x40000, .d = { .size = 0x1000 } };
    nvn_vk_written(&older);
    nvn_vk_written(&apart);
    nvn_vk_written(&u);
    nvn_vk_written(&newer);
    nvn_vk_wb_note(&u);
    nvn_vk_wb_note(&newer);
    nvn_vk_wb_note(&apart);
    CHECK(nvn_vk_wb_current(&u));
    nvn_vk_wb_note(&older);
    CHECK(!nvn_vk_wb_current(&u));
    CHECK(nvn_vk_wb_current(&newer));
}

TEST(nvn_an_image_written_back_too_many_write_backs_ago_is_written_back_again)
{
    vimg u = { .storage = 0x60000, .d = { .size = 0x1000 } };
    vimg other = { .storage = 0x80000, .d = { .size = 0x1000 } };
    nvn_vk_written(&u);
    nvn_vk_written(&other);
    nvn_vk_wb_note(&u);
    for (int i = 0; i < 1000; i++)
        nvn_vk_wb_note(&other);
    CHECK(!nvn_vk_wb_current(&u));
}

TEST(nvn_storage_written_again_with_the_same_bytes_needs_no_refill)
{
    vimg v = { .d = { .size = 64 } };
    uint8_t bytes[64] = { 1 };
    CHECK(nvn_vk_bytes_changed(&v, bytes));
    CHECK(!nvn_vk_bytes_changed(&v, bytes));
    bytes[63] = 2;
    CHECK(nvn_vk_bytes_changed(&v, bytes));
    CHECK(!nvn_vk_bytes_changed(&v, bytes));
}

TEST(nvn_texture_change_detection_includes_unaligned_tail_bytes)
{
    _Alignas(8) uint8_t data[72] = { 0 };
    uint8_t *bytes = data + 1;
    for (unsigned size = 63; size <= 65; ++size) {
        vimg v = { .d = { .size = size }, .hash_unknown = true };
        CHECK(nvn_vk_bytes_changed(&v, bytes));
        CHECK(!nvn_vk_bytes_changed(&v, bytes));
        ++bytes[size];
        CHECK(!nvn_vk_bytes_changed(&v, bytes));
        ++bytes[size - 1];
        CHECK(nvn_vk_bytes_changed(&v, bytes));
        CHECK(!nvn_vk_bytes_changed(&v, bytes));
    }
}

TEST(nvn_a_buffer_read_finds_the_images_over_it_the_gpu_wrote_since_their_write_back_oldest_first)
{
    vimg newer = { .d = { .size = 0x2000 } }, older = { .d = { .size = 0x1000 } }, saved = { .d = { .size = 0x400 } };
    vimg apart = { .d = { .size = 0x1000 } }, never = { .d = { .size = 0x100 } };
    add_image(&newer, 0, 0x100000);
    add_image(&older, 0, 0x101000);
    add_image(&saved, 0, 0x100800);
    add_image(&apart, 0, 0x110000);
    add_image(&never, 0, 0x100a00);
    nvn_vk_written(&older);
    nvn_vk_written(&saved);
    nvn_vk_written(&apart);
    nvn_vk_written(&newer);
    nvn_vk_wb_note(&saved);
    vimg *out[4];
    CHECK_EQ(nvn_vk_unsaved_over(0x100800, 0xc00, out, 4), 2u);
    CHECK(out[0] == &older && out[1] == &newer);
    CHECK_EQ(nvn_vk_unsaved_over(0x102000, 0xe000, out, 4), 0u);
    CHECK_EQ(nvn_vk_unsaved_over(0x100000, 0x20000, out, 1), 3u);
    CHECK(out[0] == &older);
    nvn_vk_wb_note(&older);
    CHECK_EQ(nvn_vk_unsaved_over(0x100800, 0xc00, out, 4), 1u);
    CHECK(out[0] == &newer);
}

/** @brief Frees the test's own images, listed or retired (they have no host objects), and empties both lists. */
static void forget_images(void)
{
    for (uint32_t i = 0; i < g.nimages; i++)
        free(g.images[i]);
    for (uint32_t i = 0; i < g.nretired; i++)
        free(g.retired[i]);
    g.nimages = 0;
    g.nretired = 0;
}

/** @brief A heap image made at present made, last used at present used, over size bytes at storage. */
static vimg *heap_image(uint64_t pool, uint64_t storage, uint64_t size, uint64_t made, uint64_t used)
{
    vimg *v = calloc(1, sizeof *v);
    if (!v)
        return NULL;
    add_image(v, pool, storage);
    v->d.size = size;
    v->made_present = made;
    v->used_present = used;
    return v;
}

TEST(nvn_a_heap_that_reuses_one_address_for_many_textures_keeps_only_the_newest_image)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), pool = heap + 0x100, at = heap + 0x40000;
    CHECK(nvn_pool_make(pool, heap + 0x10000, 0x100000, 0));
    g.nimages = 0;
    g.nretired = 0;
    g.presents = 1000;
    enum { N = 12 };
    vimg *v[N];
    for (uint32_t i = 0; i < N; i++)
        v[i] = heap_image(pool, at + (i % 3) * 0x800, 0x2000, 100 + i, 100 + i);
    vimg *apart = heap_image(pool, at + 0x10000, 0x2000, 50, 50);
    CHECK_EQ(listed_count(), (uint32_t)N + 1);
    uint32_t gone = retire_keeping_none(120);
    t_note("    %u textures over one reused range: %u retired, %u listed\n", N, gone, listed_count());
    CHECK_EQ(gone, (uint32_t)N - 1);
    CHECK(listed(v[N - 1]));
    CHECK(listed(apart));
    CHECK_EQ(listed_count(), 2u);
    CHECK_EQ(nvn_vk_retired_count(), (uint32_t)N - 1);
    forget_images();
}

TEST(nvn_a_superseded_image_used_lately_or_holding_gpu_bytes_stays)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), pool = heap + 0x100, at = heap + 0x40000;
    CHECK(nvn_pool_make(pool, heap + 0x10000, 0x100000, 0));
    g.nimages = 0;
    g.nretired = 0;
    g.presents = 1000;
    vimg *recent = heap_image(pool, at, 0x2000, 100, 990);
    vimg *drawn = heap_image(pool, at + 0x4000, 0x2000, 100, 100);
    nvn_vk_written(drawn);
    vimg *newer[2] = { heap_image(pool, at, 0x2000, 200, 200), heap_image(pool, at + 0x4000, 0x2000, 200, 200) };
    CHECK_EQ(retire_keeping_none(120), 0u);
    CHECK(listed(recent) && listed(drawn) && listed(newer[0]) && listed(newer[1]));
    nvn_vk_wb_note(drawn);
    g.presents = 1200;
    CHECK_EQ(retire_keeping_none(120), 2u);
    CHECK(!listed(recent) && !listed(drawn));
    CHECK(listed(newer[0]) && listed(newer[1]));
    forget_images();
}

TEST(nvn_superseded_images_within_the_keep_budget_stay_and_the_longest_idle_go_past_it)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), pool = heap + 0x100, at = heap + 0x40000;
    CHECK(nvn_pool_make(pool, heap + 0x10000, 0x100000, 0));
    g.nimages = 0;
    g.nretired = 0;
    g.presents = 1000;
    enum { N = 12 };
    vimg *v[N];
    for (uint32_t i = 0; i < N; i++) {
        v[i] = heap_image(pool, at + (i % 3) * 0x800, 0x2000, 100 + i, 100 + i);
        v[i]->memory_size = 1u << 20;
    }
    /* 11 superseded images of 1 MiB each, idle: a 5 MiB budget keeps the 5 used last and retires the 6 idle longest */
    nvn_vk_supersede_keep_set(5u << 20);
    uint32_t gone = nvn_vk_retire_superseded(NULL, 120);
    t_note("    11 superseded MiB, 5 MiB kept: %u retired, %u listed\n", gone, listed_count());
    CHECK_EQ(gone, 6u);
    for (uint32_t i = 0; i < 6; i++)
        CHECK(!listed(v[i]));
    for (uint32_t i = 6; i < N; i++)
        CHECK(listed(v[i]));
    /* within the budget, nothing more goes */
    g.presents = 2000;
    CHECK_EQ(nvn_vk_retire_superseded(NULL, 120), 0u);
    /* a budget of 0 keeps none: every superseded idle image goes, the newest stays */
    nvn_vk_supersede_keep_set(0);
    CHECK_EQ(nvn_vk_retire_superseded(NULL, 120), 5u);
    CHECK(listed(v[N - 1]));
    CHECK_EQ(listed_count(), 1u);
    nvn_vk_supersede_keep_set(UINT64_MAX);
    forget_images();
}
