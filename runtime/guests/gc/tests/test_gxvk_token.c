/* Standalone Linux test with the optional typed FlipperC archive. */
#include "../gxvk.c"
#include <assert.h>
#include <sys/mman.h>
#include "relift/window.h"
/* No window, input, capture UI or process-wide fault handler in this test. */
const rl_window_backend *rl_window_backend_current(void) { return NULL; }
const rl_window_backend *rl_offscreen_backend(void) { return NULL; }
void rl_offscreen_wsi(rlvk_dev *d) { (void)d; }
void rl_input_declare(void) {}
void rl_input_measure_watch(void) {}
void rl_mouse_declare(void) {}
void rl_presets_start(void) {}
void rl_pipeline_list_start(void) {}
void rl_driver_cache_setup(void) {}
bool rl_dlss_installed(char *s, size_t n)
{
    (void)s;
    (void)n;
    return false;
}
bool rl_ports_valid_binding(const char *s)
{
    (void)s;
    return false;
}
const char *rl_upscale_name(uint32_t choice)
{
    (void)choice;
    return "off";
}
void rl_sleep_ns(uint64_t ns)
{
    (void)ns;
    abort();
}
bool rl_fault_installed(void) { return true; }
bool rl_fault_add_hook(rl_fault_hook *h)
{
    (void)h;
    return true;
}
int rl_vm_host_access(rl_vm *v, uint64_t a, uint64_t n, bool on)
{
    return mprotect(v->base + a, n, on ? PROT_READ | PROT_WRITE : PROT_NONE);
}
int rl_vm_host_watch(rl_vm *v, uint64_t a, uint64_t n, bool watch)
{
    return mprotect(v->base + a, n, watch ? PROT_READ : PROT_READ | PROT_WRITE);
}
static uint64_t stamp(void *u, uint32_t a, uint32_t n) { return rl_wstamp_arm(u, RL_GC_MEM1_CACHED + a, n); }
static rlfl_view_key_v1 key;
static rlfl_texture_views_v1 provider;
static unsigned mode, attempts;
static uint8_t rgba[128 * 128 * 4];
static uint8_t *ram;
static rl_wstamp *tracker;
static const void *vertices, *regs;
static uint64_t query(void *u, const rlfl_view_key_v1 *k)
{
    key = *k;
    return provider.query(u, k);
}
static int draw(void *u, const rlfl_draw_v1 *d)
{
    rl_gxvk *g = u;
    const rlfl_map_v1 *m = d->maps;
    ++attempts;
    if (m->kind == RLFL_MAP_CPU_RGBA) {
        assert(!m->token && !memcmp(m->rgba, rgba, sizeof rgba));
        if (mode)
            assert(attempts == 2 && vertices == d->vertices && regs == d->regs);
        return provider.draw(u, d);
    }
    assert(attempts == 1 && m->token && !m->rgba);
    vertices = d->vertices;
    regs = d->regs;
    if (mode == 1) {
        rlfl_draw_v1 bad = *d;
        bad.maps[7] = *m;
        ++bad.maps[7].token;
        assert(provider.draw(u, &bad) == RLFL_DRAW_NEED_CPU);
        bad = *d;
        ++bad.binding_epoch;
        assert(provider.draw(u, &bad) == RLFL_DRAW_NEED_CPU);
        return provider.draw(u, d);
    }
    if (mode == 2)
        rl_wstamp_wrote(tracker, RL_GC_MEM1_CACHED + key.address + key.byte_len - 1, 1);
    if (mode == 3) {
        /* A revoked token must not even inspect the replacement tracker. */
        rl_gxvk_set_mem1(g, ram, RL_GC_MEM1_SIZE, (rl_wstamp *)ram);
        assert(!mprotect(ram, RL_GC_MEM1_SIZE, PROT_NONE));
    }
    rl_gxvk_stats before = g->stats;
    int rc = provider.draw(u, d);
    uint64_t hit = provider.query(u, &key);
    printf("mode=%u stale status=%d query=%lu\n", mode, rc, hit);
    assert(rc == RLFL_DRAW_NEED_CPU && !hit && !memcmp(&before, &g->stats, sizeof before));
    if (mode == 3) {
        rl_gxvk_set_mem1(g, NULL, 0, NULL);
        assert(!mprotect(ram, RL_GC_MEM1_SIZE, PROT_READ));
    }
    return rc;
}
int main(int argc, char **argv)
{
    assert(argc == 2);
    setbuf(stdout, NULL);
    rl_vkdev_require("typed shader test", (1u << 22) | (2u << 12), RLVK_QUEUE_GRAPHICS_BIT, NULL, NULL);
    rl_gxvk_require();
    rl_gxvk *g = rl_gxvk_create();
    assert(g);
    ram = mmap(NULL, RL_GC_MEM1_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(ram != MAP_FAILED);
    rl_vm vm = {.host_page = sysconf(_SC_PAGESIZE),
                .base = (uint8_t *)((uintptr_t)ram - RL_GC_MEM1_CACHED),
                .size = RL_GC_MEM1_CACHED + RL_GC_MEM1_SIZE};
    tracker = rl_wstamp_new(&vm, RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE);
    assert(tracker);
    rl_gxvk_set_mem1(g, ram, RL_GC_MEM1_SIZE, tracker);
    memset(ram + 0x1d0c0, 255, sizeof rgba / 2);
    memset(rgba, 255, sizeof rgba);
    rlfl *fl = rlfl_new(ram, RL_GC_MEM1_SIZE, NULL);
    assert(fl && !rlfl_set_pe(fl, rl_gxvk_pe(g)) && !rlfl_set_stamps(fl, stamp, tracker));
    provider = rl_gxvk_views(g);
    rlfl_texture_views_v1 cfg = {1, sizeof cfg, g, query, draw};
    assert(!rlfl_set_texture_views_v1(fl, &cfg));
    for (mode = 0; mode < 4; ++mode) {

        attempts = 0;
        if (mode) {
            key.generation = stamp(tracker, key.address, key.byte_len);
            assert(rl_gxvk_publish(g, &key, rgba));
        }
        uint64_t draws = g->stats.draws;
        FILE *f = fopen(argv[1], "rb");
        assert(f);
        uint8_t buf[32];
        for (size_t n; (n = fread(buf, 1, sizeof buf, f));)
            assert(!rlfl_write(fl, buf, n));
        assert(!ferror(f));
        fclose(f);
        assert(attempts == (mode > 1 ? 2u : 1u) && g->stats.draws == draws + 1 && !g->stats.dropped &&
               rl_gxvk_sync(g));
        static uint8_t pixels[RL_GXVK_EFB_W * RL_GXVK_EFB_H * 4], reference[sizeof pixels];
        assert(rl_gxvk_read_efb(g, 0, 0, RL_GXVK_EFB_W, RL_GXVK_EFB_H, pixels, NULL));
        if (!mode)
            memcpy(reference, pixels, sizeof pixels);
        else
            assert(!memcmp(reference, pixels, sizeof pixels));
        printf("mode=%u attempts=%u draws=1 dropped=0\n", mode, attempts);
    }
    rlfl_free(fl);
    rl_gxvk_destroy(g);
    rl_wstamp_free(tracker);
    assert(!munmap(ram, RL_GC_MEM1_SIZE));
}