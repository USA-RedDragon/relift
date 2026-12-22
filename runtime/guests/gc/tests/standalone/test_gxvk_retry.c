#include "../../gxvk.c"
#include <assert.h>
#define TEX (0xe86u << 5)
#define BYTES (128u * 128u * 2u)
static unsigned attempts, reports, mode;
static rlfl_retry_landing_v1 reporter;
rlvk_result rl_vkdev_read_begin(const rlvk_dev *d, const rlvk_buf *b)
{
    (void)d;
    (void)b;
    return RLVK_SUCCESS;
}
void rl_vkdev_read_end(void) {}
static uint32_t inspect(void *u, uint32_t *addr)
{
    uint32_t n = reporter(u, addr);
    ++reports;
    printf("mode %u: reported %u bytes at %#x\n", mode, n, *addr);
    if (mode >= 2) assert(!n);
    else assert(*addr == TEX && n == BYTES + (mode ? 96 : 0));
    assert(!reporter(u, addr));
    return n;
}
int __real_rlfl_set_retry_landing_v1(rlfl *, rlfl_retry_landing_v1);
int __wrap_rlfl_set_retry_landing_v1(rlfl *fl, rlfl_retry_landing_v1 cb)
{
    reporter = cb;
    return __real_rlfl_set_retry_landing_v1(fl, inspect);
}
void rl_wstamp_wrote(rl_wstamp *w, uint64_t a, uint64_t n)
{
    (void)w; (void)a; (void)n; abort();
}
static uint64_t stamp(void *u, uint32_t a, uint32_t n)
{
    (void)u; assert(a == TEX && n == BYTES); return 1;
}
static uint64_t query(void *u, const rlfl_view_key_v1 *k)
{
    (void)u; assert(k->address == TEX && k->byte_len == BYTES); return 42;
}
static void pack(rl_gxvk *g, uint32_t dest, unsigned side)
{
    static uint32_t words[128 * 128];
    for (unsigned i = 0; i < side * side; i++) words[i] = 0xff0000;
    gx_snapshot s = {.owner = g, .pending = true, .span = side * side * 2,
        .copy = {.to_texture = 1, .dest = dest, .stride = side * 8, .format = 4, .filter = {0,64,0}}};
    s.src = (gx_source){(const uint8_t *)words, side, side, 0, 0, &s.copy};
    assert(stage_copy(g, &s.buf, &s.src, g->mem, &g->worker_rows));
    uint8_t *bytes = gx_ram(g->mem, dest, s.span);
    assert(bytes);
    for (size_t i = 0; i < s.span; i += 2)
        assert(bytes[i] == 0xf8 && !bytes[i+1]);
}
static int attempt(void *u, const rlfl_draw_v1 *d)
{
    rl_gxvk *g = u;
    if (!attempts++) {
        assert(d->maps[0].token == 42);
        if (mode) pack(g, TEX + BYTES + 64, 4);
        pack(g, TEX, 128);
        if (mode == 2) g->mem.mem2[0] = 1;
        if (mode == 3) {
            pack(g, RL_GC_MEM2_PHYS, 4);
            pack(g, TEX, 128);
        }
        return RLFL_DRAW_NEED_CPU;
    }
    assert(d->maps[0].kind == RLFL_MAP_CPU_RGBA);
    for (unsigned i = 0; i < BYTES * 2; i += 4)
        assert(!memcmp(d->maps[0].rgba+i, "\xff\0\0\xff", 4));
    return RLFL_DRAW_OK;
}
int main(int argc, char **argv)
{
    assert(argc == 2);
    for (mode = 0; mode < 4; ++mode) {
        attempts = reports = 0;
        uint8_t other[32] = {0};
        rl_gxvk g = {.mem = {.bytes = calloc(1, RL_GC_MEM1_SIZE), .size = RL_GC_MEM1_SIZE,
                            .mem2 = other, .mem2_size = sizeof other}};
        rlfl *fl = rlfl_new(g.mem.bytes, g.mem.size, NULL);
        assert(fl && !rlfl_set_stamps(fl, stamp, &g));
        rlfl_texture_views_v1 cfg = {1, sizeof cfg, &g, query, attempt};
        assert(!rl_gxvk_bind_views(&g, fl, &cfg, mode != 2));
        FILE *f = fopen(argv[1], "rb"); assert(f);
        uint8_t buf[32];
        for (size_t n; (n = fread(buf, 1, sizeof buf, f));) assert(!rlfl_write(fl, buf, n));
        assert(!ferror(f) && attempts == 2 && other[0] == (mode == 3 ? 0xf8 : mode == 2));
        assert(reports == 1);
        fclose(f); rlfl_free(fl); free(g.mem.bytes); free(g.worker_rows.data);
    }
    puts("GX retry: exact single and disjoint envelope; unknown/MEM2 fallback; exact tiled bytes and RGBA");
}
