#include "runner.h"

#include <relift/memory_le.h>
#include <stdlib.h>

#define rl_thread heap_thread
#include "../embed/instance.h"
#undef rl_thread

typedef struct heap_context {
    struct heap_thread *thread;
    int fault;
} heap_context;

static void embed_fault(heap_context *c, int status) { c->fault = status; }

#define rl_ctx heap_context
#include "../embed/heap.h"
#undef rl_ctx

#define GATES 1
#define INSTANCE struct heap_test_instance
static const uint8_t tls_template[] = { 0 };
static const uint32_t tp_relative[] = { UINT32_MAX };
#undef TLS_STRIDE
#include "../embed/registry.h"
#undef INSTANCE
#undef GATES

static embed_owner *heap_owner(void)
{
    (void)save_host;
    (void)restore_host;
    (void)map_image;
    (void)publish;
    (void)acquire;
    (void)leave;
    embed_owner *owner = calloc(1, sizeof *owner);
    if (!owner)
        return NULL;
    owner->image.mem = calloc(1, 8192);
    if (!owner->image.mem) {
        release_image(owner);
        return NULL;
    }
    owner->image.heap_lo = owner->image.heap_top = 16;
    owner->image.heap_hi = 8192;
    return owner;
}

TEST(embed_heap_bookkeeping_never_writes_guest_bytes)
{
    embed_owner *owner = heap_owner();
    CHECK(owner);
    embed_image *im = &owner->image;
    struct heap_thread thread = { .image = im };
    heap_context ctx = { .thread = &thread };
    uint64_t block = heap_alloc(im, 8);
    CHECK(block != 0);
    uint64_t prefix = rl_ld64(im->mem, block - 16);
    rl_st64(im->mem, block, UINT64_C(0x1a2b3c4d));
    heap_free(&ctx, block);
    uint64_t payload = rl_ld64(im->mem, block);
    uint64_t reused = heap_alloc(im, 8);
    release_image(owner);
    CHECK_EQ(ctx.fault, 0);
    CHECK_EQ(prefix, 0);
    CHECK_EQ(payload, UINT64_C(0x1a2b3c4d));
    CHECK_EQ(reused, block);
}

TEST(embed_heap_keeps_live_blocks_across_index_growth)
{
    embed_owner *owner = heap_owner();
    CHECK(owner);
    embed_image *im = &owner->image;
    struct heap_thread thread = { .image = im };
    heap_context ctx = { .thread = &thread };
    uint64_t blocks[80];
    for (size_t i = 0; i < 80; ++i) {
        blocks[i] = heap_aligned(im, 8, 64);
        CHECK(blocks[i] != 0 && !(blocks[i] & 63));
    }
    for (size_t i = 0; i < 80; ++i) {
        unsigned bin;
        CHECK(heap_block(&ctx, blocks[i], &bin));
        CHECK_EQ(bin, 5);
        heap_free(&ctx, blocks[i]);
    }
    unsigned bin;
    CHECK(!heap_block(&ctx, blocks[0], &bin));
    CHECK_EQ(ctx.fault, MEMORY);
    CHECK_EQ(heap_aligned(im, 8, 64), blocks[79]);
    release_image(owner);
}
