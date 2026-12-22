#define EMBED_HEAP (UINT64_C(1) << 30)

typedef struct embed_heap_block {
    uint64_t guest;
    unsigned bin;
    int live;
    struct embed_heap_block *next, *free_next, *hash_next;
} embed_heap_block;

static size_t heap_hash(uint64_t guest, size_t capacity)
{
    return (size_t)(((guest >> 4) * UINT64_C(11400714819323198485)) & (capacity - 1));
}

static int heap_index_grow(embed_image *im)
{
    if (im->heap_capacity && im->heap_count < im->heap_capacity / 2)
        return 1;
    size_t cap = im->heap_capacity ? im->heap_capacity * 2 : 16;
    if (cap < im->heap_capacity || cap > SIZE_MAX / sizeof *im->heap_index)
        return 0;
    embed_heap_block **index = calloc(cap, sizeof *index);
    if (!index)
        return 0;
    for (embed_heap_block *b = im->heap_blocks; b; b = b->next) {
        size_t at = heap_hash(b->guest, cap);
        b->hash_next = index[at];
        index[at] = b;
    }
    free(im->heap_index);
    im->heap_index = index;
    im->heap_capacity = cap;
    return 1;
}

static uint64_t heap_aligned(embed_image *im, uint64_t n, uint64_t alignment)
{
    if (n > EMBED_HEAP / 2 || !alignment || (alignment & (alignment - 1)) || alignment > EMBED_HEAP)
        return 0;
    unsigned b = 5;
    while ((UINT64_C(1) << b) < n + 16)
        ++b;
    embed_heap_block **link = &im->bins[b];
    while (*link && ((*link)->guest & (alignment - 1)))
        link = &(*link)->free_next;
    embed_heap_block *block = *link;
    if (block) {
        *link = block->free_next;
    } else {
        uint64_t pad = -(im->heap_top + 16) & (alignment - 1);
        if (im->heap_hi - im->heap_top < pad + (UINT64_C(1) << b))
            return 0;
        if (!heap_index_grow(im))
            return 0;
        block = malloc(sizeof *block);
        if (!block)
            return 0;
        block->guest = im->heap_top + pad + 16;
        block->bin = b;
        block->next = im->heap_blocks;
        im->heap_blocks = block;
        size_t at = heap_hash(block->guest, im->heap_capacity);
        block->hash_next = im->heap_index[at];
        im->heap_index[at] = block;
        ++im->heap_count;
        im->heap_top += pad + (UINT64_C(1) << b);
    }
    block->live = 1;
    block->free_next = NULL;
    return block->guest;
}

static uint64_t heap_alloc(embed_image *im, uint64_t n) { return heap_aligned(im, n, 16); }

static embed_heap_block *heap_find(embed_image *im, uint64_t p)
{
    if (!im->heap_capacity)
        return NULL;
    for (embed_heap_block *b = im->heap_index[heap_hash(p, im->heap_capacity)]; b; b = b->hash_next)
        if (b->guest == p && b->live)
            return b;
    return NULL;
}

static int heap_block(rl_ctx *c, uint64_t p, unsigned *bin)
{
    embed_heap_block *b = heap_find(c->thread->image, p);
    if (!b) {
        embed_fault(c, MEMORY);
        return 0;
    }
    *bin = b->bin;
    return 1;
}

static int heap_release(embed_image *im, uint64_t p)
{
    embed_heap_block *b = heap_find(im, p);
    if (!b)
        return 0;
    b->live = 0;
    b->free_next = im->bins[b->bin];
    im->bins[b->bin] = b;
    return 1;
}

static void heap_free(rl_ctx *c, uint64_t p)
{
    if (p && !heap_release(c->thread->image, p))
        embed_fault(c, MEMORY);
}

static void heap_dispose(embed_image *im)
{
    free(im->heap_index);
    im->heap_index = NULL;
    im->heap_capacity = im->heap_count = 0;
    while (im->heap_blocks) {
        embed_heap_block *next = im->heap_blocks->next;
        free(im->heap_blocks);
        im->heap_blocks = next;
    }
}
