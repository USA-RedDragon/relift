/* Standalone Linux test linking the in-tree FlipperC static library. */
#include "../gxcopy.h"
static void observed_copy(gx_memory, const gx_source *);
#define gx_texture_copy observed_copy
#include "../gxvk.c"
#undef gx_texture_copy
#include "../run/gxresident.h"
#include <assert.h>
#include <relift/settings.h>
#include <signal.h>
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
bool rl_ports_apply_setting(const char *key, const char *value)
{
    (void)key;
    (void)value;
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
static rl_fault_hook *stamp_fault;
bool rl_fault_installed(void) { return true; }
bool rl_fault_add_hook(rl_fault_hook *h)
{
    stamp_fault = h;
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
        assert(!m->token && m->rgba);
        if (!mode) {
            memcpy(rgba, m->rgba, sizeof rgba);
            assert(memcmp(rgba, rgba + 64 * 4, 4));
        } else
            assert(!memcmp(m->rgba, rgba, sizeof rgba));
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
    if (mode == 2) {
        rl_wstamp_resolve(tracker, RL_GC_MEM1_CACHED + key.address, key.byte_len);
        rl_wstamp_wrote(tracker, RL_GC_MEM1_CACHED + key.address + key.byte_len - 1, 1);
    }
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
static void bp_write(rlfl *fl, uint8_t reg, uint32_t word)
{
    uint8_t bytes[] = {0x61, reg, word >> 16, word >> 8, word};
    assert(!rlfl_write(fl, bytes, sizeof bytes));
}

static void texture_only(void *u, const rlfl_copy *c)
{
    if (c->to_texture)
        rl_gxvk_copy(u, c);
}

/* Compare every channel, including alpha and texels not sampled by the draw. */
static void check_plane(rl_gxvk *g)
{
    assert(g->plane.w == 128 && g->plane.h == 128 && begin(g));
    rlvk_handle cmd = g->cmd_draw;
    barrier(g, cmd, g->plane.img, RLVK_IMAGE_ASPECT_COLOR_BIT, GXV_LAYOUT_SHADER_READ_ONLY,
            RLVK_IMAGE_LAYOUT_GENERAL, GXV_STAGE_FRAGMENT_SHADER | GX_STAGE_COMPUTE,
            GXV_ACCESS_SHADER_READ | GX_ACCESS_SHADER_WRITE, GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_READ);
    rlvk_buffer_image_copy region = {.imageSubresource = {RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                     .imageExtent = {128, 128, 1}};
    g->d->vkCmdCopyImageToBuffer(cmd, g->plane.img, RLVK_IMAGE_LAYOUT_GENERAL, g->rb.buffer, 1, &region);
    barrier(g, cmd, g->plane.img, RLVK_IMAGE_ASPECT_COLOR_BIT, RLVK_IMAGE_LAYOUT_GENERAL,
            GXV_LAYOUT_SHADER_READ_ONLY, GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_READ,
            GXV_STAGE_FRAGMENT_SHADER, GXV_ACCESS_SHADER_READ);
    rlvk_memory_barrier host = {.sType = RLVK_ST_MEMORY_BARRIER,
                                .srcAccessMask = GXV_ACCESS_TRANSFER_WRITE, .dstAccessMask = GXV_ACCESS_HOST_READ};
    g->d->vkCmdPipelineBarrier(cmd, GXV_STAGE_TRANSFER, GXV_STAGE_HOST, 0, 1, &host, 0, NULL, 0, NULL);
    assert(flush(g));
    assert(rl_vkdev_read_begin(g->d, &g->rb) == RLVK_SUCCESS);
    assert(!memcmp(rgba, g->rb.map, sizeof rgba) && g->snapshots->pending);
    rl_vkdev_read_end();
}

static void run_case(rl_gxvk *g, rlfl *fl, rlfl_texture_views_v1 cfg, uint8_t *fifo, size_t n,
                     unsigned src, unsigned fmt, unsigned half, unsigned intensity, bool retry)
{
    assert(!rlfl_set_texture_views_v1(fl, &cfg));
    rl_gxvk_copy_epoch(g, 0);
    key = (rlfl_view_key_v1){0};
    fifo[1587] = (fmt << 4) | 1; /* BP IMAGE0, 128x128. */
    unsigned size = 128 << half, stride = 128 * (fmt == 6 ? 16 : fmt == 1 ? 4 : 8);
    printf("efb=%u format=%u half=%u intensity=%u\n", src, fmt, half, intensity);
    const unsigned cases[] = {0, 4, 1, 2, 3};
    for (unsigned i = 0; i < (retry ? sizeof cases / sizeof *cases : 2); ++i) {
        mode = cases[i];
        attempts = 0;
        if (mode == 4) {
            gc_register_resident(fl, g);
            assert(g->copy_epoch && g->copy_epoch == rlfl_view_epoch_v1(fl));
        } else if (mode == 1) {
            assert(!rlfl_set_texture_views_v1(fl, &cfg));
            rl_gxvk_copy_epoch(g, rlfl_view_epoch_v1(fl));
        }
        /* Odd boundaries force horizontal and vertical mixing in the 2x2 box. */
        assert(begin(g));
        gxv_rect2d full = {0, 0, RL_GXVK_EFB_W, RL_GXVK_EFB_H};
        record_clear(g, &full, 0, true, true, true, 0, 0xffffff);
        gxv_rect2d all = {7, 11, size, size}, left = {7, 11, size / 2 - 1, size};
        gxv_rect2d bottom = {7, 11 + (int)size / 2 + 1, size, size / 2 - 1};
        record_clear(g, &all, src, true, true, false, 0x139deaff, 0);
        record_clear(g, &left, src, true, true, false, 0xb267356d, 0);
        record_clear(g, &bottom, src, true, true, false, 0x61be0bdb, 0);
        bp_write(fl, 0x40, 0);
        bp_write(fl, 0x41, 24);
        bp_write(fl, 0x43, src);
        bp_write(fl, 0x49, 7 | (11 << 10));
        bp_write(fl, 0x4a, (size - 1) | ((size - 1) << 10));
        bp_write(fl, 0x4b, 0x1d0c0 >> 5);
        bp_write(fl, 0x4d, stride >> 5);
        bp_write(fl, 0x4f, 0);
        bp_write(fl, 0x50, 0);
        bp_write(fl, 0x53, (32 << 12) | (32 << 18));
        bp_write(fl, 0x54, 0);
        bp_write(fl, 0x52, (1 << 11) | (fmt << 4) | (half << 9) | (intensity ? 3 << 15 : 0));
        assert(g->snapshots && g->snapshots->pending);
        if (!mode)
            rl_wstamp_resolve(tracker, RL_GC_MEM1_CACHED + 0x1d0c0, stride * 32);
        else {
            key.binding_epoch = rlfl_view_epoch_v1(fl);
            key.generation = stamp(tracker, key.address, key.byte_len);
            printf("automatic token=%lu pending=%d\n", provider.query(g, &key), g->snapshots->pending);
            assert(provider.query(g, &key) && g->snapshots->pending);
        }
        uint64_t draws = g->stats.draws;
        assert(!rlfl_write(fl, fifo, n));
        assert(key.format == fmt && key.stride == stride && key.byte_len == stride * 32);
        if (mode == 4 || mode == 1)
            assert(g->snapshots->pending); /* Still inaccessible: CPU cannot have sampled it. */
        assert(attempts == (mode == 4 ? 0u : mode > 1 ? 2u : 1u) && g->stats.draws == draws + 1 && !g->stats.dropped &&
               rl_gxvk_sync(g));
        static uint8_t pixels[RL_GXVK_EFB_W * RL_GXVK_EFB_H * 4], reference[sizeof pixels];
        assert(rl_gxvk_read_efb(g, 0, 0, RL_GXVK_EFB_W, RL_GXVK_EFB_H, pixels, NULL));
        if (!mode) {
            memcpy(reference, pixels, sizeof pixels);
            size_t coloured = 0;
            for (size_t i = 0; i < sizeof pixels; i += 4)
                coloured += pixels[i] || pixels[i + 1] || pixels[i + 2];
            printf("coloured=%zu\n", coloured);
            assert(coloured);
        } else
            assert(!memcmp(reference, pixels, sizeof pixels));
        if (mode == 4) {
            check_plane(g);
            puts("runtime registration: pending=1 exact=1 draws=1 dropped=0");
        } else
            printf("mode=%u attempts=%u draws=1 dropped=0\n", mode, attempts);
    }
}

static const rlvk_dev *real_dev;
static gx_tex watched_plane;
static bool plane_fence_done;
static unsigned retired_handles;
static void (RLVK_CALL *real_destroy_view)(rlvk_handle, rlvk_handle, const void *);

static rlvk_result RLVK_CALL observe_wait(rlvk_handle dev, uint32_t n, const rlvk_handle *fences,
                                        uint32_t all, uint64_t timeout)
{
    rlvk_result result = real_dev->checked_WaitForFences(dev, n, fences, all, timeout);
    plane_fence_done = result == RLVK_SUCCESS;
    return result;
}

static void RLVK_CALL observe_view(rlvk_handle d, rlvk_handle v, const void *a)
{
    if (v == watched_plane.view) {
        assert(plane_fence_done && retired_handles == 0);
        retired_handles = 1;
    }
    real_destroy_view(d, v, a);
}

static void RLVK_CALL observe_image(rlvk_handle d, rlvk_handle i, const void *a)
{
    if (i == watched_plane.img) {
        assert(plane_fence_done && retired_handles == 1);
        retired_handles = 2;
    }
    real_dev->vkDestroyImage(d, i, a);
}

static void RLVK_CALL observe_memory(rlvk_handle d, rlvk_handle m, const void *a)
{
    if (m == watched_plane.mem) {
        assert(plane_fence_done && retired_handles == 2);
        retired_handles = 3;
    }
    real_dev->vkFreeMemory(d, m, a);
}

static void clear_fixture(rl_gxvk *g)
{
    const gxv_rect2d full = {0, 0, RL_GXVK_EFB_W, RL_GXVK_EFB_H};
    assert(begin(g));
    record_clear(g, &full, 0, true, true, true, 0, 0xffffff);
}

static void overwrite_retires_plane(rl_gxvk *g, rlfl *fl, uint8_t *fifo, size_t n, uint64_t page)
{
    const rlfl_copy copy = {.to_texture = 1, .dest = 0x1d0c0, .src = {0, 0, 128, 128}, .stride = 1024,
                            .format = 4, .filter = {0, 64, 0}, .clamp = 3};
    const gxv_rect2d area = {0, 0, 128, 128};
    gc_register_resident(fl, g);
    assert(g->copy_epoch);
    fifo[1587] = 0x41;
    clear_fixture(g);
    record_clear(g, &area, 0, true, true, false, 0xff0000ff, 0);
    rl_gxvk_copy(g, &copy);
    const rlfl_view_key_v1 old = g->view_key;
    assert(old.address == copy.dest && provider.query(g, &old));
    assert(g->snapshots->pending);
    uint64_t address = RL_GC_MEM1_CACHED + copy.dest;
    rl_wstamp_resolve(tracker, address, old.byte_len);
    assert(!g->recording && !g->snapshots->pending);
    static uint8_t previous[RL_GXVK_EFB_W * RL_GXVK_EFB_H * 4], next[sizeof previous], cpu[sizeof previous];
    clear_fixture(g);
    assert(!rlfl_write(fl, fifo, n));
    assert(rl_gxvk_read_efb(g, 0, 0, RL_GXVK_EFB_W, RL_GXVK_EFB_H, previous, NULL));

    /* Queue another real draw using the plane, but don't submit it yet. */
    clear_fixture(g);
    uint64_t draws = g->stats.draws;
    assert(!rlfl_write(fl, fifo, n));
    assert(g->recording && g->stats.draws == draws + 1 && provider.query(g, &old));
    watched_plane = g->plane;
    assert(watched_plane.view && watched_plane.img && watched_plane.mem);
    real_dev = g->d;
    real_destroy_view = g->f.vkDestroyImageView;
    rlvk_dev observed = *real_dev;
    observed.checked_WaitForFences = observe_wait;
    observed.vkDestroyImage = observe_image;
    observed.vkFreeMemory = observe_memory;
    g->d = &observed;
    g->f.vkDestroyImageView = observe_view;

    /* Simulate the tracked guest store's faults before replacing all tiled
     * RGB565 source bytes with bright green. The registered hook is real. */
    for (uint64_t a = address & ~(page - 1); a < address + old.byte_len; a += page) {
        rl_fault f = {.in_guest = true, .guest_addr = a};
        assert(stamp_fault(&f));
    }
    for (uint32_t i = 0; i < old.byte_len; i += 2) {
        ram[copy.dest + i] = 0x07;
        ram[copy.dest + i + 1] = 0xe0;
    }
    rlfl_view_key_v1 updated = old;
    updated.generation = stamp(tracker, old.address, old.byte_len);
    assert(updated.generation != old.generation && !provider.query(g, &updated));
    assert(g->recording && !plane_fence_done && !retired_handles);
    assert(rl_gxvk_sync(g));
    assert(retired_handles == 3 && !g->plane.img && !g->plane.view && !g->plane.mem);
    g->d = real_dev;
    g->f.vkDestroyImageView = real_destroy_view;

    clear_fixture(g);
    assert(!rlfl_write(fl, fifo, n));
    assert(rl_gxvk_read_efb(g, 0, 0, RL_GXVK_EFB_W, RL_GXVK_EFB_H, next, NULL));
    assert(memcmp(previous, next, sizeof next));
    assert(!rlfl_set_texture_views_v1(fl, NULL));
    clear_fixture(g);
    assert(!rlfl_write(fl, fifo, n));
    assert(rl_gxvk_read_efb(g, 0, 0, RL_GXVK_EFB_W, RL_GXVK_EFB_H, cpu, NULL));
    assert(!memcmp(next, cpu, sizeof cpu) && g->stats.draws == draws + 3 && !g->stats.dropped);
    puts("CPU overwrite: image, view and memory freed after the fence; next EFB matches new CPU texels");
}

/* A rejected producer must still write the actual CPU tiles, not just miss a query. */
static void fallback_cases(rl_gxvk *g)
{
    const rlfl_copy base = {.to_texture = 1, .src = {0, 0, 16, 8}, .stride = 128,
                            .format = 4, .filter = {0, 64, 0}, .clamp = 3};
    gxv_rect2d area = {0, 0, 16, 8};
    assert(g->copy_epoch && begin(g));
    record_clear(g, &area, 0, true, true, true, 0x9247b1ff, 0x419726);
    uint64_t serial = g->view_serial;
    for (unsigned i = 0; i < 9; ++i) {
        rlfl_copy c = base;
        switch (i) {
        case 0: c.gamma = 1; break;
        case 1: c.filter[1] = 32; break;
        case 2: c.intensity = 1; break; /* Not an intensity target. */
        case 3: c.format = 8; c.stride = 64; break; /* Channel copy, not C8. */
        case 4: c.src[2] = 15; break;
        case 5: c.src[3] = 7; c.half_scale = 1; c.stride = 64; break;
        case 6: c.stride = 160; break;
        case 7: c.depth = 1; c.pixel_format = 3; break;
        case 8: c.format = 1; c.src[2] = 12; c.stride = 64; break; /* Partial I8 tile. */
        }
        uint32_t words[16 * 8];
        for (unsigned j = 0; j < 16 * 8; ++j)
            words[j] = c.depth ? 0x419726 : 0x9247b1;
        uint8_t expected[320] = {0};
        gx_source src = {(uint8_t *)words, c.src[2], c.src[3], 0, 0, &c};
        gx_texture_copy((gx_memory){.bytes = expected, .size = sizeof expected}, &src);
        c.dest = 0x40000 + 4096 * i;
        rl_gxvk_copy(g, &c);
        assert(g->view_serial == serial);
        rl_wstamp_resolve(tracker, RL_GC_MEM1_CACHED + c.dest, sizeof expected);
        assert(!memcmp(ram + c.dest, expected, sizeof expected));
    }
    puts("unsupported: 9 CPU tile comparisons exact, no new token");
}

/* Vulkan failure interception: return the selected error to the real renderer.
 * For an injected wait error, complete the actual llvmpipe work before returning
 * the fake result so that the test never relies on a GPU scheduling race. */
enum { TEST_VK_OOM = -1, TEST_VK_DEVICE_LOST = -4 };
static const char *failure;
static rlvk_handle upload_cmd, draw_cmd, watched_fence, watched_snapshot;
static unsigned failure_hits, fence_resets, command_resets, pool_resets, idle_calls, snapshot_frees, fallback_waits;
static bool teardown_safe, release_quarantine;
static unsigned retired_fences;
static rlvk_dev saved_dev;

static rlvk_result RLVK_CALL watch_create_submit(rlvk_handle q, uint32_t n, const rlvk_submit_info *s, rlvk_handle fence)
{
    rlvk_result result = saved_dev.checked_QueueSubmit(q, n, s, fence);
    assert(result == RLVK_SUCCESS && fence && !watched_fence);
    watched_fence = fence;
    return result;
}

static void RLVK_CALL check_destroy_fence(rlvk_handle d, rlvk_handle f, const void *a)
{
    assert(f == watched_fence && teardown_safe && "fence destroyed without completion proof");
    ++retired_fences;
    saved_dev.vkDestroyFence(d, f, a);
}
static rlvk_result (RLVK_CALL *real_reset_pool)(rlvk_handle, rlvk_handle, rlvk_flags);

static rlvk_result RLVK_CALL failing_end(rlvk_handle cmd)
{
    if ((!strcmp(failure, "--failure-end-up") && cmd == upload_cmd) ||
        (!strcmp(failure, "--failure-end-draw") && cmd == draw_cmd)) {
        ++failure_hits;
        return TEST_VK_OOM;
    }
    return real_dev->vkEndCommandBuffer(cmd);
}

static rlvk_result RLVK_CALL failing_submit(rlvk_handle q, uint32_t n, const rlvk_submit_info *s, rlvk_handle fence)
{
    if (!strcmp(failure, "--failure-submit")) {
        ++failure_hits;
        return TEST_VK_OOM;
    }
    return real_dev->checked_QueueSubmit(q, n, s, fence);
}

static rlvk_result RLVK_CALL failing_wait(rlvk_handle dev, uint32_t n, const rlvk_handle *fences,
                                        uint32_t all, uint64_t timeout)
{
    assert(n == 1 && *fences == watched_fence);
    rlvk_result result = real_dev->checked_WaitForFences(dev, n, fences, all, timeout);
    assert(result == RLVK_SUCCESS);
    if (!failure_hits) {
        ++failure_hits;
        return !strcmp(failure, "--failure-older-lost") ? TEST_VK_DEVICE_LOST : TEST_VK_OOM;
    }
    assert(idle_calls);
    ++fallback_waits;
    if ((!strcmp(failure, "--failure-idle-unconfirmed") || !strcmp(failure, "--failure-create-unconfirmed")) &&
        !release_quarantine)
        return TEST_VK_OOM;
    teardown_safe = true;
    return result;
}

static pthread_mutex_t race_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t race_cond = PTHREAD_COND_INITIALIZER;
static bool racing, publishing, published_loss;
static pthread_t writer;

static rlvk_result RLVK_CALL failing_idle(rlvk_handle dev)
{
    ++idle_calls;
    if ((!strcmp(failure, "--failure-idle-oom") || !strcmp(failure, "--failure-idle-unconfirmed") ||
         !strcmp(failure, "--failure-create-unconfirmed")) && !release_quarantine)
        return TEST_VK_OOM;
    rlvk_result result = real_dev->checked_DeviceWaitIdle(dev);
    assert(result == RLVK_SUCCESS);
    teardown_safe = true;
    if (racing) {
        pthread_mutex_lock(&race_lock);
        publishing = true;
        pthread_cond_signal(&race_cond);
        pthread_mutex_unlock(&race_lock);
    }
    return (!strcmp(failure, "--failure-idle-lost") || !strcmp(failure, "--failure-create-unconfirmed")) ?
        TEST_VK_DEVICE_LOST : result;
}

static rlvk_result RLVK_CALL count_fence_reset(rlvk_handle d, uint32_t n, const rlvk_handle *fences)
{
    ++fence_resets;
    return real_dev->vkResetFences(d, n, fences);
}

static rlvk_result RLVK_CALL count_command_reset(rlvk_handle cmd, rlvk_flags flags)
{
    ++command_resets;
    return real_dev->vkResetCommandBuffer(cmd, flags);
}

static rlvk_result RLVK_CALL count_pool_reset(rlvk_handle d, rlvk_handle pool, rlvk_flags flags)
{
    ++pool_resets;
    return real_reset_pool(d, pool, flags);
}

static void RLVK_CALL check_destroy_view(rlvk_handle d, rlvk_handle v, const void *a)
{
    if (v == watched_plane.view) {
        assert(teardown_safe && "resident plane destroyed without completion proof");
        ++retired_handles;
    }
    real_destroy_view(d, v, a);
}

static void RLVK_CALL check_destroy_buffer(rlvk_handle d, rlvk_handle b, const void *a)
{
    if (b == watched_snapshot) {
        assert(teardown_safe && "snapshot destroyed without completion proof");
        ++snapshot_frees;
    }
    real_dev->vkDestroyBuffer(d, b, a);
}

/* Installed only around the live resolve, after proving both batch outcomes. */
static void expected_copy_abort(int sig)
{
    static const char message[] = "older snapshot: fail-stop after later device loss\n";
    (void)write(STDOUT_FILENO, message, sizeof message - 1);
    _Exit(sig == SIGABRT ? 0 : 1);
}

static void create_failure(bool at_exit);

static void resolve_after_loss(uint32_t dest, uint32_t len)
{
    assert(signal(SIGABRT, expected_copy_abort) != SIG_ERR);
    rl_wstamp_resolve(tracker, RL_GC_MEM1_CACHED + dest, len);
    for (uint32_t i = 0; i < len; ++i)
        if (ram[dest + i] != 255) {
            fputs("device-lost snapshot changed guest RAM\n", stderr);
            _Exit(1);
        }
    fputs("older snapshot returned to the guest after device loss\n", stderr);
    _Exit(1);
}

static void *lose_device(void *unused)
{
    (void)unused;
    create_failure(false);
    pthread_mutex_lock(&race_lock);
    published_loss = true;
    pthread_cond_signal(&race_cond);
    pthread_mutex_unlock(&race_lock);
    return NULL;
}

/* Stop between invalidate and the first source load. A different renderer's
 * reaper attempts to publish loss. Joining here would deadlock a correct reader. */
static void observed_copy(gx_memory mem, const gx_source *src)
{
    if (racing) {
        assert(!pthread_create(&writer, NULL, lose_device, NULL));
        pthread_mutex_lock(&race_lock);
        while (!publishing)
            pthread_cond_wait(&race_cond, &race_lock);
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        ++until.tv_sec;
        while (!published_loss && !pthread_cond_timedwait(&race_cond, &race_lock, &until)) {}
        assert(!rl_vkdev_lost() && "loss published during mapped conversion");
        pthread_mutex_unlock(&race_lock);
    }
    gx_texture_copy(mem, src);
    if (racing) {
        assert(!rl_vkdev_lost());
        for (size_t i = 0; i < sizeof rgba / 2; ++i)
            assert(ram[src->copy->dest + i] == 255 && "conversion wrote guest memory before read-end");
    }
}

static void copy_failure(rl_gxvk *g, rlfl *fl, const uint8_t *fifo, size_t n)
{
    const rlfl_copy copy = {.to_texture = 1, .dest = 0x1d0c0, .src = {0, 0, 128, 128}, .stride = 1024,
                            .format = 4, .filter = {0, 64, 0}, .clamp = 3};
    gc_register_resident(fl, g);
    clear_fixture(g);
    const bool idle_failure = !strncmp(failure, "--failure-idle-", sizeof "--failure-idle-" - 1);
    if (idle_failure) {
        /* Isolate plane teardown from the deferred-copy worker: the idle
         * return must actually be reached on the unpatched renderer. */
        uint64_t gen = stamp(tracker, copy.dest, sizeof rgba / 2);
        rlfl_view_key_v1 k = {g->copy_epoch, gen, copy.dest, sizeof rgba / 2, 128, 128, 1024, 4};
        assert(rl_gxvk_publish(g, &k, rgba));
    } else {
        rl_gxvk_copy(g, &copy);
        assert(g->snapshots && g->snapshots->pending);
    }
    rlfl_view_key_v1 published = g->view_key;
    assert(published.address == copy.dest && provider.query(g, &published));
    const bool older = !strcmp(failure, "--failure-older-lost");
    const bool pair = !strcmp(failure, "--failure-pair-lost");
    const bool cached = !strcmp(failure, "--failure-cached-lost");
    const bool race = !strcmp(failure, "--failure-interleave");
    if (older || pair || cached || race) {
        if (cached) {
            const uint32_t words[] = { 123, 0, 0, 0, 456, 0 };
            rl_gxvk_feedback_write(g, 0, words, 6);
            assert(rl_gxvk_feedback_read(g, 0) == 123 && rl_gxvk_pe_read(g, 0x10) == 123 &&
                   rl_gxvk_pe_read(g, 0x18) == 114 && !g->feedback_dirty);
        }
        assert(rl_gxvk_sync(g)); /* Complete the producer but leave its CPU copy pending. */
        assert(g->snapshots->pending && g->snapshots->batch < g->batch);
        if (race) {
            racing = true;
            failure = "--failure-create-unconfirmed";
            rl_wstamp_resolve(tracker, RL_GC_MEM1_CACHED + copy.dest, published.byte_len);
            assert(!pthread_join(writer, NULL) && published_loss && rl_vkdev_lost());
            assert(!g->snapshots->pending && !rl_gxvk_sync(g));
            assert(memchr(ram + copy.dest, 0, published.byte_len) || ram[copy.dest] != 255);
            puts("reader finished before loss publication; staged bytes committed");
            _Exit(0);
        }
        if (pair || cached) {
            /* A different renderer fails creation. Only the reaper sees loss. */
            failure = "--failure-create-unconfirmed";
            create_failure(false);
            assert(retired_fences == 1 && idle_calls == 2 && g->snapshots->pending);
            if (cached) {
                assert(!rl_gxvk_feedback_read(g, 0) && !rl_gxvk_pe_read(g, 0x10) && !rl_gxvk_pe_read(g, 0x18));
                rl_gxvk_destroy(g);
                for (uint32_t i = 0; i < published.byte_len; ++i)
                    assert(ram[copy.dest + i] == 255);
                puts("device loss suppressed cached feedback and teardown copy");
                _Exit(0);
            }
            resolve_after_loss(copy.dest, published.byte_len);
        }
    }
    uint64_t draws = g->stats.draws;
    assert(!rlfl_write(fl, fifo, n) && g->stats.draws == draws + 1);
    assert(g->recording && g->vtx.used && g->sets.used);

    real_dev = g->d;
    real_reset_pool = g->f.vkResetDescriptorPool;
    real_destroy_view = g->f.vkDestroyImageView;
    watched_plane = g->plane;
    watched_snapshot = g->snapshots ? g->snapshots->buf.buffer : 0;
    upload_cmd = g->cmd_up;
    draw_cmd = g->cmd_draw;
    watched_fence = g->fence;
    const bool post_submit = older || !strcmp(failure, "--failure-wait") || idle_failure;
    rlvk_dev intercepted = *real_dev;
    intercepted.vkEndCommandBuffer = failing_end;
    intercepted.checked_QueueSubmit = failing_submit;
    if (post_submit)
        intercepted.checked_WaitForFences = failing_wait;
    intercepted.vkResetFences = count_fence_reset;
    intercepted.vkResetCommandBuffer = count_command_reset;
    intercepted.checked_DeviceWaitIdle = failing_idle;
    intercepted.vkDestroyBuffer = check_destroy_buffer;
    const bool defer = !strcmp(failure, "--failure-idle-unconfirmed");
    rlvk_dev *shared = (rlvk_dev *)real_dev; /* The test owns the singleton's dispatch for this case. */
    if (defer) {
        saved_dev = *shared;
        real_dev = &saved_dev;
        *shared = intercepted;
    } else {
        g->d = &intercepted;
    }
    g->f.vkResetDescriptorPool = count_pool_reset;
    g->f.vkDestroyImageView = check_destroy_view;

    size_t vtx_used = g->vtx.used, sets_used = g->sets.used;
    assert(!rl_gxvk_sync(g) && failure_hits == 1);
    if (older) {
        assert(g->batch_error == RLVK_ERROR_DEVICE_LOST && g->snapshots->pending &&
               g->snapshots->batch < g->batch);
        resolve_after_loss(copy.dest, published.byte_len);
    }
    if (!strcmp(failure, "--failure-wait")) {
        assert(!fence_resets && !command_resets && !pool_resets && "pending Vulkan objects reset after failed wait");
        assert(g->vtx.used == vtx_used && g->sets.used == sets_used && "pending arenas recycled after failed wait");
    }
    assert(!provider.query(g, &published) && "failed batch token is still live");
    if (!idle_failure)
        assert(!rl_gxvk_sync(g) && !begin(g) && "failed renderer accepted more GPU work");
    rl_gxvk_destroy(g);
    assert(idle_calls == 1 && "injected device idle result was not exercised");
    if (defer) {
        assert(!retired_handles && !snapshot_frees && "unknown completion must keep resources in quarantine");
        rl_vkdev_reap();
        assert(rl_vkdev() == shared && !retired_handles && idle_calls == 2 &&
               "reaper did not retain resources on a second inconclusive idle");
        release_quarantine = true;
        rl_vkdev_reap();
        assert(rl_vkdev() == shared && idle_calls == 3 && retired_handles == 1 &&
               "retry did not reclaim the destroyed renderer");
        *shared = saved_dev;
    }
    assert(!fence_resets && !command_resets && !pool_resets && "failed batch reused Vulkan synchronization or storage");
    assert(retired_handles == 1 && snapshot_frees == !idle_failure);
    assert(fallback_waits == (unsigned)(!strcmp(failure, "--failure-idle-oom") ||
                                        !strcmp(failure, "--failure-idle-unconfirmed")));
    if (!idle_failure) {
        rl_wstamp_resolve(tracker, RL_GC_MEM1_CACHED + copy.dest, published.byte_len);
        for (size_t i = 0; i < published.byte_len; ++i)
            assert(ram[copy.dest + i] == 255 && "failed batch materialized a deferred copy");
    }
    printf("%s: token revoked; batch not reused; resources destroyed after completion proof\n", failure);
}

static void check_exit_reap(void)
{
    assert(idle_calls == 2 && retired_fences == 1 && "exit did not reclaim the failed renderer");
    puts("failed create: exit reclaimed its fence without another device lookup");
}

static void create_failure(bool at_exit)
{
    if (at_exit)
        assert(!atexit(check_exit_reap)); /* Run after the later-registered device cleanup. */
    rlvk_dev *shared = (rlvk_dev *)rl_vkdev();
    assert(shared);
    saved_dev = *shared;
    real_dev = &saved_dev;
    shared->checked_QueueSubmit = watch_create_submit;
    shared->checked_WaitForFences = failing_wait;
    shared->checked_DeviceWaitIdle = failing_idle;
    shared->vkDestroyFence = check_destroy_fence;

    assert(!rl_gxvk_create() && watched_fence && failure_hits == 1 && idle_calls == 1 && fallback_waits == 1);
    assert(!retired_fences && "failed create destroyed a fence without completion proof");
    release_quarantine = true;
    if (at_exit)
        return;
    assert(!rl_gxvk_create()); /* Creation retries retirement and observes the loss. */
    assert(rl_vkdev() == shared && idle_calls == 2 && retired_fences == 1 &&
           "retry did not reclaim resources from a failed create after device loss");
    assert(rl_vkdev() == shared && idle_calls == 2 && retired_fences == 1 && "resources reclaimed twice");
    *shared = saved_dev;
    puts("failed create: device wrapper reclaimed its fence after device loss");
}

static unsigned discarded;
static void discard_entry(rlvk_retired *entry)
{
    (void)entry;
    ++discarded;
}

#include "hostlib.h"

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[2], "--public-lookup")) {
        /* Even a resolver cached before singleton creation must not expose
         * the raw completion commands via a copied instance and device. */
        rlvk_gipa_fn early = (rlvk_gipa_fn)rl_hostlib_vulkan_gipa();
        rl_gxvk_require();
        const rlvk_dev *d = rl_vkdev();
        assert(d);
        rlvk_dev copy = *d;
        rlvk_gipa_fn get = (rlvk_gipa_fn)rl_hostlib_vulkan_gipa();
        assert(early == get && rl_vkdev_same_loader((void *)get));
        rlvk_gipa_fn gdpa = (rlvk_gipa_fn)get(copy.instance, "vkGetDeviceProcAddr");
        void *idle = gdpa(copy.device, "vkDeviceWaitIdle");
        assert(idle && ((rlvk_result (*)(rlvk_handle))idle)(copy.device) == RLVK_SUCCESS);
        assert(idle == (void *)copy.checked_DeviceWaitIdle);
        void *instance_idle = early(copy.instance, "vkDeviceWaitIdle");
        assert(instance_idle == idle);
        assert(get(copy.instance, "vkGetInstanceProcAddr") == (void *)get);

        /* The same cached instance entries must also accept a second
         * logical device and its queue, without using copy's device table. */
        rlvk_result(RLVK_CALL *queue_idle)(rlvk_handle) = (void *)early(copy.instance, "vkQueueWaitIdle");
        float priority = 1.0f;
        rlvk_device_queue_create_info qi = { .sType = RLVK_ST_DEVICE_QUEUE_CREATE_INFO,
                                             .queueFamilyIndex = copy.family,
                                             .queueCount = 1,
                                             .pQueuePriorities = &priority };
        rlvk_device_create_info ci = { .sType = RLVK_ST_DEVICE_CREATE_INFO,
                                       .queueCreateInfoCount = 1,
                                       .pQueueCreateInfos = &qi };
        rlvk_handle other, queue;
        assert(copy.vkCreateDevice(copy.phys, &ci, NULL, &other) == RLVK_SUCCESS && other != copy.device);
        __typeof__(copy.vkGetDeviceQueue) get_queue = (void *)gdpa(other, "vkGetDeviceQueue");
        __typeof__(copy.vkDestroyDevice) destroy = (void *)gdpa(other, "vkDestroyDevice");
        assert(get_queue && destroy && queue_idle);
        get_queue(other, copy.family, 0, &queue);
        assert(queue_idle(queue) == RLVK_SUCCESS);
        assert(((rlvk_result(RLVK_CALL *)(rlvk_handle))instance_idle)(other) == RLVK_SUCCESS);
        destroy(other, NULL);
        assert(!rl_vkdev_lost());
        return 0;
    }
    if (argc == 3 && !strcmp(argv[2], "--failure-queue-lookup")) {
        alarm(5);
        rl_settings_declare_runtime();
        rl_gxvk_require();
        rl_gxvk *owner = rl_gxvk_create();
        assert(owner);
        rl_vkdev_guest_queue_lock();
        assert(rl_vkdev() == owner->d);
        rl_vkdev_guest_queue_unlock();
        static rlvk_retired entry;
        rl_vkdev_retire(&entry, discard_entry);
        rl_vkdev_guest_queue_lock();
        fputs("guest queue held, list nonempty, calling lookup\n", stderr);
        assert(rl_vkdev() == owner->d && !discarded);
        rl_vkdev_guest_queue_unlock();
        rl_gxvk_destroy(owner);
        assert(discarded == 1);
        alarm(0);
        puts("queue-held lookup returned; renderer destruction reaped once");
        return 0;
    }
    bool off = argc == 3 && !strcmp(argv[2], "--settings-off");
    bool gate = argc == 3 && !strcmp(argv[2], "--settings-gate");
    bool game_file = argc == 3 && !strcmp(argv[2], "--game-file");
    if (argc == 3 && (!strcmp(argv[2], "--failure-interleave") || !strcmp(argv[2], "--failure-end-up") || !strcmp(argv[2], "--failure-end-draw") ||
        !strcmp(argv[2], "--failure-submit") || !strcmp(argv[2], "--failure-wait") ||
        !strcmp(argv[2], "--failure-idle-oom") || !strcmp(argv[2], "--failure-idle-lost") ||
        !strcmp(argv[2], "--failure-idle-unconfirmed") || !strcmp(argv[2], "--failure-older-lost") ||
        !strcmp(argv[2], "--failure-pair-lost") || !strcmp(argv[2], "--failure-cached-lost")))
        failure = argv[2];
    const bool at_exit = argc == 3 && !strcmp(argv[2], "--failure-create-exit");
    const bool fail_create = at_exit || (argc == 3 && !strcmp(argv[2], "--failure-create-unconfirmed"));
    if (fail_create)
        failure = "--failure-create-unconfirmed";
    assert(argc == 2 || off || gate || game_file || failure);
    setbuf(stdout, NULL);
    if (off || gate) {
        char *args[] = {"gc-test"};
        /* The real gate never called rl_settings_args on the GC path. Its
         * Vulkan device chooser only declares runtime defaults. */
        if (off)
            gc_load_resident(1, args);
        rl_settings_declare_runtime();
        assert(!rl_setting_bool("gpu.gc_resident"));
        assert(!strcmp(rl_setting_str("vk.device"), ""));
        assert(!rl_settings_game());
        rl_gxvk_require();
        rl_gxvk *g = rl_gxvk_create();
        assert(g && g->d->instance_api == RLVK_API_VERSION_1_1);
        uint8_t dst[32768];
        rl_gxvk_set_mem1(g, dst, sizeof dst, NULL);
        const rlfl_copy copy = {.to_texture = 1, .src = {0, 0, 128, 128}, .stride = 1024,
                                .format = 4, .filter = {0, 64, 0}, .clamp = 3};
        rl_gxvk_copy(g, &copy);
        uint8_t *scratch = g->sync_rows.data;
        assert(scratch && g->sync_rows.used == sizeof dst);
        memset(dst, 0xaa, sizeof dst);
        rl_gxvk_copy(g, &copy);
        assert(!dst[0] && !dst[sizeof dst - 1] && scratch == g->sync_rows.data);
        assert(!g->copy_epoch && !g->copy_pipe && !g->copy_set && !g->plane.img);
        rl_gxvk_destroy(g);
        puts("residency off: default adapter preference, Vulkan 1.1");
        return 0;
    }
    gc_declare_resident();
    const rl_setting_def *def = rl_settings_def("gpu.gc_resident");
    assert(def && def->type == RL_SETTING_BOOL && def->scope == RL_SCOPE_GAME && !def->env &&
           def->apply == RL_APPLY_START && def->audience == RL_AUDIENCE_DEBUG && !rl_setting_bool(def->key));
    char *args[] = {"gc-test", "--relift-set", "gpu.gc_resident=true"};
    /* File variant: isolated XDG_DATA_HOME with games/gc-test/settings.json and no flags. */
    assert(gc_load_resident(game_file ? 1 : 3, args) && rl_setting_bool(def->key));
    rl_settings_declare_runtime();
    assert(!strcmp(rl_setting_str("vk.device"), "") && !rl_settings_game());
    printf("per-game setting: default off, enabled via %s\n", game_file ? "game file" : "--relift-set");
    rl_gxvk_require();
    if (fail_create) {
        create_failure(at_exit);
        return 0;
    }
    rl_gxvk *g = rl_gxvk_create();
    assert(g && g->d->instance_api == RLVK_API_VERSION_1_2);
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
    rlfl_sink sink;
    rl_gxvk_sink(g, &sink);
    sink.copy = texture_only; /* Ignore the draw fixture's unrelated display copy. */
    rlfl *fl = rlfl_new(ram, RL_GC_MEM1_SIZE, &sink);
    assert(fl && !rlfl_set_pe(fl, rl_gxvk_pe(g)) && !rlfl_set_stamps(fl, stamp, tracker));
    provider = rl_gxvk_views(g);
    rlfl_texture_views_v1 cfg = {1, sizeof cfg, g, query, draw};
    assert(rl_settings_set("gpu.gc_resident", "false") == RL_SETTING_OK);
    gc_register_resident(fl, g);
    assert(!rlfl_view_epoch_v1(fl) && !g->copy_epoch);
    uint8_t fifo[4096];
    FILE *f = fopen(argv[1], "rb");
    assert(f);
    size_t n = fread(fifo, 1, sizeof fifo, f);
    assert(feof(f) && n > 1590 && !memcmp(fifo + 1585, "\x61\x88\x41\xfc\x7f", 5));
    fclose(f);
    assert(rl_settings_load_json("{\"gpu.gc_resident\":true}", "gc-test") == 1);
    if (failure) {
        copy_failure(g, fl, fifo, n);
        rlfl_free(fl);
        rl_wstamp_free(tracker);
        assert(!munmap(ram, RL_GC_MEM1_SIZE));
        return 0;
    }
    const unsigned formats[] = {6, 5, 1, 3, 4};
    for (unsigned src = 0; src < 3; ++src)
        for (unsigned half = 0; half < 2; ++half)
            for (unsigned i = 0; i < sizeof formats / sizeof *formats; ++i) {
                unsigned fmt = formats[i];
                run_case(g, fl, cfg, fifo, n, src, fmt, half, 0, false);
                if (fmt == 1 || fmt == 3)
                    run_case(g, fl, cfg, fifo, n, src, fmt, half, 1, false);
            }
    fallback_cases(g);
    overwrite_retires_plane(g, fl, fifo, n, vm.host_page);
    run_case(g, fl, cfg, fifo, n, 0, 4, 0, 0, true);
    rlfl_free(fl);
    rl_gxvk_destroy(g);
    rl_wstamp_free(tracker);
    assert(!munmap(ram, RL_GC_MEM1_SIZE));
}
