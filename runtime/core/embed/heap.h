#define EMBED_HEAP (UINT64_C(1) << 30)
#define HEAP_MAGIC UINT64_C(0x6c6966746865617)

/* Size classes of 2^4 to 2^30 bytes, 16-byte header, no splitting. */
static uint64_t heap_aligned(embed_image *im, uint64_t n, uint64_t alignment)
{
    if (n > EMBED_HEAP / 2 || alignment > EMBED_HEAP)
        return 0;
    unsigned b = 5;
    while ((UINT64_C(1) << b) < n + 16)
        ++b;
    uint64_t blk = im->bins[b];
    if (blk && !((blk + 16) & (alignment - 1)))
        im->bins[b] = rl_ld64(im->mem, blk + 16);
    else {
        uint64_t pad = -(im->heap_top + 16) & (alignment - 1);
        if (im->heap_hi - im->heap_top < pad + (UINT64_C(1) << b))
            return 0;
        blk = im->heap_top + pad;
        im->heap_top = blk + (UINT64_C(1) << b);
    }
    rl_st64(im->mem, blk, b);
    rl_st64(im->mem, blk + 8, HEAP_MAGIC);
    return blk + 16;
}

static uint64_t heap_alloc(embed_image *im, uint64_t n) { return heap_aligned(im, n, 16); }

static int heap_block(rl_ctx *c, uint64_t p, unsigned *bin)
{
    embed_image *im = c->thread->image;
    if (p < im->heap_lo + 16 || p >= im->heap_top || (p & 15) || rl_ld64(im->mem, p - 8) != HEAP_MAGIC) {
        embed_fault(c, MEMORY);
        return 0;
    }
    *bin = (unsigned)rl_ld64(im->mem, p - 16);
    return 1;
}

static void heap_free(rl_ctx *c, uint64_t p)
{
    unsigned b;
    if (!p || !heap_block(c, p, &b))
        return;
    embed_image *im = c->thread->image;
    rl_st64(im->mem, p - 8, 0);
    rl_st64(im->mem, p, im->bins[b]);
    im->bins[b] = p - 16;
}
