/**
 * @file test_nvn_trace.c
 * @brief The NVN frame trace (RELIFT_NVN_TRACE): its setting, and one traced command that leaves its line and the
 * bytes of the buffer it changed, before and after, in the folder, and marks a binding outside every memory pool
 * instead of reading it; a pool the host device holds no buffer for is still a pool at its guest address. The trace
 * ring keeps each of the last presents' lines and notes in memory and writes one present's on demand.
 */
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "tc.h"

#include <ftw.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

TEST(nvn_trace_setting_names_a_folder_a_present_and_a_frame_count)
{
    char dir[64];
    uint64_t from = 0, frames = 0;
    CHECK(nvn_trace_parse("out:120", dir, sizeof dir, &from, &frames));
    CHECK(!strcmp(dir, "out"));
    CHECK_EQ(from, 120);
    CHECK_EQ(frames, 1);
    CHECK(nvn_trace_parse("/a/b:7:3", dir, sizeof dir, &from, &frames));
    CHECK(!strcmp(dir, "/a/b"));
    CHECK_EQ(from, 7);
    CHECK_EQ(frames, 3);
    CHECK(!nvn_trace_parse("out", dir, sizeof dir, &from, &frames));
    CHECK(!nvn_trace_parse("out:x", dir, sizeof dir, &from, &frames));
    CHECK(!nvn_trace_parse(":5", dir, sizeof dir, &from, &frames));
    CHECK(!nvn_trace_parse("out:5:0", dir, sizeof dir, &from, &frames));
    CHECK(!nvn_trace_parse(NULL, dir, sizeof dir, &from, &frames));
}

static char *slurp(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    char *buf = malloc(1 << 20);
    *n = buf ? fread(buf, 1, (1 << 20) - 1, f) : 0;
    fclose(f);
    if (buf)
        buf[*n] = 0;
    return buf;
}

static const char *field(const char *json, const char *key, char *out, size_t cap)
{
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\":\"", key);
    const char *p = strstr(json, pat);
    if (!p)
        return NULL;
    p += strlen(pat);
    const char *e = strchr(p, '"');
    if (!e || (size_t)(e - p) >= cap)
        return NULL;
    memcpy(out, p, (size_t)(e - p));
    out[e - p] = 0;
    return out;
}

static int remove_one(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
    (void)st;
    (void)flag;
    (void)ftw;
    return remove(path);
}

TEST(nvn_trace_instance_filter_keeps_the_original_draw_number)
{
    rl_ctx *c = t_boot(NULL);
    char dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%s/relift-trace-XXXXXX", t_tmpdir());
    CHECK(mkdtemp(dir) != NULL);
    char spec[PATH_MAX + 16];
    snprintf(spec, sizeof spec, "%s:0", dir);
    setenv("RELIFT_NVN_TRACE", spec, 1);
    setenv("RELIFT_NVN_TRACE_INSTANCES", "18", 1);
    nvn_trace_present(NULL);
    nvn_gfx st = { 0 };
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    st.inst_count = 1;
    nvn_trace_begin(&r, "draw");
    nvn_trace_end(&r, &(nvn_trace_cmd){ .count = 6 });
    st.inst_count = 18;
    nvn_trace_begin(&r, "draw");
    nvn_trace_end(&r, &(nvn_trace_cmd){ .count = 384 });
    nvn_trace_present(NULL);
    char path[PATH_MAX + 64];
    snprintf(path, sizeof path, "%s/frame-0/trace.jsonl", dir);
    size_t n = 0;
    char *line = slurp(path, &n);
    CHECK(line != NULL);
    if (line) {
        CHECK(strstr(line, "\"count\":6,") == NULL);
        CHECK(strstr(line, "\"i\":1,") != NULL);
        CHECK(strstr(line, "\"instances\":18,") != NULL);
        free(line);
    }
    unsetenv("RELIFT_NVN_TRACE_INSTANCES");
    unsetenv("RELIFT_NVN_TRACE");
    CHECK_EQ(nftw(dir, remove_one, 16, FTW_DEPTH | FTW_PHYS), 0);
}

TEST(nvn_trace_writes_the_buffers_a_command_changed_before_and_after)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), buf = heap + 0x10000;
    CHECK(nvn_pool_make(heap, buf, 0x10000, 0x18c));
    uint64_t gpu = nvn_pool_gpu(heap);
    char dir[PATH_MAX];
    const char *base = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/relift-trace-XXXXXX", base && *base ? base : "/tmp");
    CHECK(mkdtemp(dir) != NULL);
    char spec[PATH_MAX + 16];
    snprintf(spec, sizeof spec, "%s:0", dir);
    setenv("RELIFT_NVN_TRACE", spec, 1);
    nvn_trace_present(NULL);
    CHECK(nvn_trace_active);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    st.code[NVN_STAGE_COMPUTE] = 0x1000;
    st.storage[2].addr = gpu;
    st.storage[2].size = 32;
    st.storage[3].addr = gpu + 0x1000000000ull;
    st.storage[3].size = 64;
    replay r = { .c = c, .mem = t_mem(), .st = &st, .queue = 0xabc0, .submit = 9 };
    uint64_t nsub[1] = { 2 }, clear[5] = { 1, 0, 0, 0, 0 };
    CHECK_EQ(nvn_trace_order("submit", "nvnQueueSubmitCommands", 0xabc0, 9, 0, nsub, 1, 0, true), 1);
    r.pos = 1;
    r.seq = nvn_trace_order("command", "nvnCommandBufferClearDepthStencil", 0xabc0, 9, 0, clear, 5, 0, true);
    CHECK_EQ(r.seq, 2);
    /* A conditional render check (render if not equal) on two equal counter words skips, and says so. */
    uint64_t counters = buf + 0x100;
    rl_st64(t_mem(), counters, 7);
    rl_st64(t_mem(), counters + 16, 7);
    st.render_mode = NVN_RENDER_IF_NOT_EQUAL;
    st.render_addr = gpu + 0x100;
    bool run = true;
    CHECK_EQ(nvn_draw_render_enabled(&r, &run), RL_OK);
    CHECK(!run);
    st.render_mode = NVN_RENDER_ALWAYS;
    /* Each counter report written carries its time and the clock when it was written, both in 19.2 MHz ticks. */
    CHECK_EQ(nvn_counters_order_check(t_mem(), heap + 0x2000), 0);
    memset(t_mem() + buf, 0x11, 32);
    nvn_trace_begin(&r, "dispatch");
    memset(t_mem() + buf, 0x22, 32);
    nvn_trace_cmd tc = { .groups = { 4, 2, 1 } };
    tc.keys[NVN_STAGE_COMPUTE] = "feedc0de";
    nvn_trace_end(&r, &tc);
    st.vb[2].addr = gpu + 256;
    st.vb[2].size = 32;
    memset(t_mem() + buf + 256, 0x33, 32);
    nvn_trace_begin(&r, "draw");
    memset(t_mem() + buf + 256, 0x44, 32);
    nvn_trace_end(&r, &(nvn_trace_cmd){ .count = 3 });
    nvn_trace_present(NULL);
    CHECK(!nvn_trace_active);
    char path[PATH_MAX + 64];
    snprintf(path, sizeof path, "%s/frame-0/trace.jsonl", dir);
    size_t n = 0;
    char *line = slurp(path, &n);
    CHECK(line != NULL);
    if (!line)
        return;
    CHECK(strstr(line, "\"kind\":\"dispatch\"") != NULL);
    CHECK(strstr(line, "\"groups\":[4,2,1]") != NULL);
    CHECK(strstr(line, "\"queue\":\"0xabc0\",\"submit\":9,\"pos\":1,\"seq\":2") != NULL);
    CHECK(strstr(line, "\"compute\":{\"key\":\"feedc0de\"") != NULL);
    CHECK(strstr(line, "\"stage\":\"compute\",\"kind\":\"storage\",\"slot\":2") != NULL);
    const char *outside = strstr(line, "\"slot\":3");
    CHECK(outside != NULL);
    if (outside) {
        const char *end = strchr(outside, '}');
        const char *mark = strstr(outside, "\"unmapped\":1");
        CHECK(mark != NULL && end != NULL && mark < end);
        const char *pre3 = strstr(outside, "\"pre\"");
        CHECK(pre3 == NULL || pre3 > end);
    }
    char pre[64], post[64];
    CHECK(field(line, "pre", pre, sizeof pre) != NULL);
    CHECK(field(line, "post", post, sizeof post) != NULL);
    CHECK(strcmp(pre, post) != 0);
    uint8_t bytes[32];
    snprintf(path, sizeof path, "%s/frame-0/%s", dir, pre);
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (f) {
        CHECK_EQ(fread(bytes, 1, sizeof bytes, f), sizeof bytes);
        CHECK_EQ(bytes[0], 0x11);
        CHECK_EQ(bytes[31], 0x11);
        fclose(f);
    }
    snprintf(path, sizeof path, "%s/frame-0/%s", dir, post);
    f = fopen(path, "rb");
    CHECK(f != NULL);
    if (f) {
        CHECK_EQ(fread(bytes, 1, sizeof bytes, f), sizeof bytes);
        CHECK_EQ(bytes[0], 0x22);
        CHECK_EQ(bytes[31], 0x22);
        fclose(f);
    }
    const char *vb = strstr(line, "\"vertex_buffers\":[{\"slot\":2,");
    CHECK(vb != NULL);
    if (vb && field(vb, "pre", pre, sizeof pre)) {
        snprintf(path, sizeof path, "%s/frame-0/%s", dir, pre);
        f = fopen(path, "rb");
        CHECK(f != NULL);
        if (f) {
            CHECK_EQ(fread(bytes, 1, sizeof bytes, f), sizeof bytes);
            CHECK_EQ(bytes[0], 0x33);
            CHECK_EQ(bytes[31], 0x33);
            fclose(f);
        }
    }
    else
        CHECK(false);
    free(line);
    snprintf(path, sizeof path, "%s/frame-0/order.jsonl", dir);
    char *order = slurp(path, &n);
    CHECK(order != NULL);
    if (order) {
        CHECK(strstr(order, "{\"seq\":1,\"frame\":") != NULL);
        CHECK(strstr(order, "\"kind\":\"submit\",\"name\":\"nvnQueueSubmitCommands\",\"queue\":\"0xabc0\",\"submit\":9,"
                            "\"args\":[\"0x2\"]}") != NULL);
        CHECK(strstr(order, "\"seq\":2,") != NULL);
        char want[160];
        snprintf(want, sizeof want, "\"kind\":\"render\",\"name\":\"conditional render\",\"queue\":\"0xabc0\",\"submit\":9,"
                 "\"args\":[\"0x%llx\",\"0x7\",\"0x7\"],\"pos\":1,\"runs\":0}", (unsigned long long)(gpu + 0x100));
        CHECK(strstr(order, want) != NULL);
        snprintf(want, sizeof want, "\"kind\":\"report\",\"name\":\"counter report written\",\"queue\":\"0x0\",\"submit\":0,"
                 "\"args\":[\"0x%llx\",\"0x0\",\"0x0\",\"0x0\",\"0x%llx\",\"0x%llx\"]}",
                 (unsigned long long)(heap + 0x2000), (unsigned long long)nvn_gpu_ticks(77000000),
                 (unsigned long long)nvn_gpu_ticks(77000000));
        CHECK(strstr(order, want) != NULL);
        CHECK(strstr(order, "\"kind\":\"command\",\"name\":\"nvnCommandBufferClearDepthStencil\",\"queue\":\"0xabc0\","
                            "\"submit\":9,\"pos\":0,\"args\":[\"0x1\",\"0x0\",\"0x0\",\"0x0\",\"0x0\"]}") != NULL);
        free(order);
    }
    CHECK_EQ(nvn_trace_order("command", "nvnCommandBufferBarrier", 1, 1, 0, NULL, 0, 0, true), 0);
    c->x[0] = heap;
    c->x[30] = 0x7000000ull;
    nvnh_nvnMemoryPoolFinalize(c, t_mem());
    CHECK_EQ(nftw(dir, remove_one, 16, FTW_DEPTH | FTW_PHYS), 0);
    unsetenv("RELIFT_NVN_TRACE");
}

TEST(nvn_trace_ring_keeps_the_last_presents_lines_until_asked)
{
    rl_ctx *c = t_boot(NULL);
    char dir[PATH_MAX];
    const char *base = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/relift-ring-XXXXXX", base && *base ? base : "/tmp");
    CHECK(mkdtemp(dir) != NULL);
    g.presents = 40;
    nvn_trace_ring_start();
    CHECK(nvn_trace_active && nvn_trace_ring_on);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    st.code[NVN_STAGE_COMPUTE] = 0x1000;
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    for (uint32_t p = 0; p < NVN_TRACE_RING + 1; p++) {
        nvn_trace_note("image", "\"storage\":\"0x%x\"", 0x5000 + p);
        nvn_trace_begin(&r, "dispatch");
        nvn_trace_cmd tc = { .groups = { p + 1, 1, 1 } };
        tc.keys[NVN_STAGE_COMPUTE] = "feedc0de";
        nvn_trace_end(&r, &tc);
        CHECK_EQ(nvn_trace_cmds(), 1);
        g.presents++;
        nvn_trace_present(NULL);
        CHECK_EQ(nvn_trace_cmds(), 0);
    }
    char path[PATH_MAX + 64];
    snprintf(path, sizeof path, "%s/trace-40.jsonl", dir);
    CHECK(!nvn_trace_ring_write(40, path));
    snprintf(path, sizeof path, "%s/trace-42.jsonl", dir);
    CHECK(nvn_trace_ring_write(42, path));
    size_t n = 0;
    char *text = slurp(path, &n);
    CHECK(text != NULL);
    if (text) {
        CHECK(strstr(text, "{\"i\":0,\"frame\":42,\"kind\":\"image\",\"storage\":\"0x5002\"}\n") != NULL);
        const char *line = strstr(text, "\"kind\":\"dispatch\",\"queue\":\"0x");
        CHECK(line != NULL);
        unsigned long long submit, seq;
        unsigned pos;
        int used = 0;
        if (line) {
            const char *q = strchr(line + 28, '"');
            CHECK(q != NULL);
            CHECK(q && sscanf(q, "\",\"submit\":%llu,\"pos\":%u,\"seq\":%llu,\"groups\":[3,1,1]%n", &submit, &pos, &seq,
                              &used) == 3 && used > 0);
        }
        CHECK(strstr(text, "[2,1,1]") == NULL && strstr(text, "[4,1,1]") == NULL);
        free(text);
    }
    CHECK(nvn_trace_ring_write(44, path));
    text = slurp(path, &n);
    CHECK(text != NULL && strstr(text, "[5,1,1]") != NULL);
    free(text);
    CHECK_EQ(nftw(dir, remove_one, 16, FTW_DEPTH | FTW_PHYS), 0);
}

TEST(nvn_pool_without_a_device_child)
{
    if (!T_PREREQUISITE("RL_NODEV_CHILD is set", getenv("RL_NODEV_CHILD") != NULL))
        return;
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), memory = heap + 0x10000;
    CHECK(nvn_pool_make(heap, memory, 0x10000, 0x18c));
    CHECK_EQ(nvn_pool_gpu(heap), memory);
    CHECK(nvn_gpu_mapped(memory, 32));
    CHECK(nvn_gpu_mapped(memory + 0xffff, 1));
    CHECK(!nvn_gpu_mapped(memory + 0x10000, 1));
    CHECK(!nvn_gpu_mapped(memory + 0xfff0, 0x20));
    CHECK_EQ(nvn_gpu_guest(memory + 0x40), memory + 0x40);
    uint64_t reads = nvn_gpu_mapped_reads();
    CHECK(nvn_gpu_mapped(memory + 0x100, 0xff00));
    CHECK(nvn_gpu_mapped(memory + 0xffff, 0));
    CHECK_EQ(nvn_gpu_mapped_reads(), reads);
    CHECK(!nvn_gpu_mapped(memory + 0x10000, 0));
    CHECK(!nvn_gpu_mapped(memory + 0xfff0, 0x20));
    CHECK(!nvn_gpu_mapped(memory + 1, UINT64_MAX));
    CHECK(!nvn_gpu_mapped(memory - 1, 1));
    CHECK(nvn_gpu_mapped_reads() > reads);
    c->x[0] = heap;
    nvnh_nvnMemoryPoolFinalize(c, t_mem());
    CHECK(!nvn_gpu_mapped(memory, 32));
}

TEST(nvn_a_pool_without_a_host_device_is_mapped_at_its_guest_address)
{
    char exe[PATH_MAX], none[PATH_MAX + 32];
    CHECK(rl_exe_self(exe, sizeof exe));
    const char *base = getenv("TMPDIR");
    snprintf(none, sizeof none, "%s/relift-no-icd.json", base && *base ? base : "/tmp");
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        setenv("VK_ICD_FILENAMES", none, 1);
        setenv("VK_DRIVER_FILES", none, 1);
        setenv("RELIFT_VULKAN_LIBRARY", none, 1);
        unsetenv("RELIFT_VK_REQUIRE");
        setenv("RL_NODEV_CHILD", "1", 1);
        setenv("RELIFT_TEST_ONE", "nvn_pool_without_a_device_child", 1);
        char *argv[] = { exe, NULL };
        execv(exe, argv);
        _exit(126);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

/**
 * @brief A texture registered as a texture but bound as a storage image by a dispatch is traced as an image: the
 * trace never reuses its cached "pre" dump for "post", so what the dispatch wrote shows as different bytes.
 */
static void trace_written_storage_image(bool count_nonfinite)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_texset());
    uint64_t heap = t_heap(c, 0x1000000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, 0x1000 + hp, 0));
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = m, .st = &st };
    nvn_tex_desc d = { .target = 1, .format = count_nonfinite ? 10 : 37, .width = 8, .height = 8, .depth = 1,
                       .levels = 1, .flags = 1u << 4, .stride = 64, .swizzle = { 2, 3, 4, 5 }, .pool = pool };
    if (count_nonfinite) {
        rl_st32(m, at, 0x7fc00001);
        rl_st32(m, at + 64 + 4, 0xff800000);
    }
    CHECK(nvn_tex_layout(&d));
    uint64_t tex = heap + 0x800000;
    CHECK(nvn_texture_record(tex, &d, NULL));
    c->x[1] = 7;
    c->x[2] = tex;
    c->x[3] = 0;
    nvnh_nvnTexturePoolRegisterTexture(c, m);
    char dir[PATH_MAX];
    CHECK(t_mkdtemp(dir, sizeof dir, "relift-trace-XXXXXX"));
    char spec[PATH_MAX + 16];
    snprintf(spec, sizeof spec, "%s:0", dir);
    CHECK_EQ(setenv("RELIFT_NVN_TRACE", spec, 1), 0);
    CHECK_EQ(setenv("RELIFT_NVN_TRACE_IMAGES", count_nonfinite ? "nonfinite" : "", 1), 0);
    nvn_trace_present(NULL);
    CHECK(nvn_trace_active);
    nvn_trace_begin(&r, "dispatch");
    uint32_t slot = 0, kind = 0, dim = 0;
    CHECK_EQ(nvn_texset_image(&r, 7, &slot, &kind, &dim), RL_OK);
    vimg *v = nvn_vk_image(&r, tex);
    CHECK(v != NULL);
    if (v && count_nonfinite)
        CHECK_EQ(v->format, VK_FORMAT_R32_SFLOAT);
    if (v && !count_nonfinite) {
        /* What a dispatch's storage store does: the device image changes. */
        nvn_vk_begin(&r);
        nvn_vk_barrier(g.cb);
        VkClearColorValue red = { .float32 = { 1.0f, 0.0f, 0.0f, 1.0f } };
        VkImageSubresourceRange all = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1 };
        VK(vkCmdClearColorImage)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, &red, 1, &all);
        nvn_vk_barrier(g.cb);
        CHECK(nvn_vk_flush(&r));
    }
    nvn_trace_cmd tc = { .groups = { 1, 1, 1 } };
    tc.keys[NVN_STAGE_COMPUTE] = "feedc0de";
    nvn_trace_end(&r, &tc);
    if (count_nonfinite) {
        nvn_trace_begin(&r, "dispatch");
        CHECK_EQ(nvn_texset_image(&r, 7, &slot, &kind, &dim), RL_OK);
        nvn_trace_end(&r, &tc);
    }
    nvn_trace_present(NULL);
    char path[PATH_MAX + 64];
    snprintf(path, sizeof path, "%s/frame-0/trace.jsonl", dir);
    size_t n = 0;
    char *line = slurp(path, &n);
    CHECK(line != NULL);
    if (line) {
        char *second = strchr(line, '\n');
        if (second)
            *second++ = 0;
        CHECK(strstr(line, "\"image\":1") != NULL);
        const char *t = strstr(line, "\"textures\"");
        char pre[64], post[64];
        if (count_nonfinite) {
            CHECK(t != NULL && strstr(t, "\"nonfinite\":2") != NULL);
            CHECK(t != NULL && field(t, "pre", pre, sizeof pre) == NULL);
            CHECK(t != NULL && field(t, "post", post, sizeof post) != NULL);
            CHECK(second != NULL && strstr(second, "\"nonfinite\":2") != NULL);
            CHECK(second != NULL && field(second, "post", post, sizeof post) == NULL);
        } else {
            CHECK(t != NULL && strstr(t, "\"nonfinite\"") == NULL);
            CHECK(t != NULL && field(t, "pre", pre, sizeof pre) != NULL && field(t, "post", post, sizeof post) != NULL);
            CHECK(strcmp(pre, post) != 0);
        }
        free(line);
    }
    CHECK_EQ(nftw(dir, remove_one, 16, FTW_DEPTH | FTW_PHYS), 0);
    unsetenv("RELIFT_NVN_TRACE_IMAGES");
    unsetenv("RELIFT_NVN_TRACE");
}

TEST(nvn_trace_dumps_a_storage_image_bound_from_a_texture_descriptor_again_after)
{
    trace_written_storage_image(false);
}

TEST(nvn_trace_counts_nonfinite_storage_texels_in_the_trace)
{
    trace_written_storage_image(true);
}

TEST(nvn_trace_counts_each_float16_and_packed_texel_only_once)
{
    uint16_t h[8] = { 0x8000, 0x7bff, 0, 0x3c00, 0x7c00, 0x7e01, 0xfc00, 0 };
    CHECK_EQ(nvn_trace_nonfinite(VK_FORMAT_R16G16B16A16_SFLOAT, h, sizeof h), 1);
    uint32_t packed[3] = { 0, 31u << 6, (31u << 27) | (31u << 17) | (1u << 22) };
    CHECK_EQ(nvn_trace_nonfinite(VK_FORMAT_B10G11R11_UFLOAT_PACK32, packed, sizeof packed), 2);
    CHECK_EQ(nvn_trace_nonfinite(VK_FORMAT_R8G8B8A8_UNORM, packed, sizeof packed), UINT64_MAX);
    CHECK_EQ(nvn_trace_nonfinite(VK_FORMAT_R16_SFLOAT, h, sizeof h), 3);
}

TEST(nvn_trace_counts_float32_texels_not_components)
{
    const uint32_t pixels[] = { 0x3f800000u, 0x7f800000u, 0x7fc00001u, 0xff800000u, 0x7f7fffffu, 0x80000000u };
    CHECK_EQ(nvn_trace_nonfinite(VK_FORMAT_R32_SFLOAT, pixels, sizeof pixels), 3);
    CHECK_EQ(nvn_trace_nonfinite(VK_FORMAT_R32G32_SFLOAT, pixels, sizeof pixels), 2);
    CHECK_EQ(nvn_trace_nonfinite(VK_FORMAT_R32G32_SFLOAT, pixels, 3 * sizeof pixels[0]), 1);
}

/**
 * @brief A texture a draw binds with a sampler is traced with the host sampler it got: its id, filters, wraps, LOD bias,
 * LOD clamp and anisotropy. A sampler id the game never registered gets the layer's fallback (repeat, nearest, max LOD
 * 0.25), so that is what the entry must say.
 */
TEST(nvn_trace_texture_entry_carries_its_sampler_state)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_texset());
    uint64_t heap = t_heap(c, 0x1000000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, 0x1000 + hp, 0));
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = m, .st = &st };
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 8, .height = 8, .depth = 1, .levels = 1,
                       .stride = 64, .swizzle = { 2, 3, 4, 5 }, .pool = pool, .offset = 0 };
    CHECK(nvn_tex_layout(&d));
    uint64_t tex = heap + 0x800000;
    CHECK(nvn_texture_record(tex, &d, NULL));
    c->x[1] = 11;
    c->x[2] = tex;
    c->x[3] = 0;
    nvnh_nvnTexturePoolRegisterTexture(c, m);
    char dir[PATH_MAX];
    const char *base = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/relift-trace-XXXXXX", base && *base ? base : "/tmp");
    CHECK(mkdtemp(dir) != NULL);
    char spec[PATH_MAX + 16];
    snprintf(spec, sizeof spec, "%s:0", dir);
    setenv("RELIFT_NVN_TRACE", spec, 1);
    nvn_trace_present(NULL);
    CHECK(nvn_trace_active);
    nvn_trace_begin(&r, "dispatch");
    uint32_t slot = 0, kind = 0, dim = 0;
    CHECK_EQ(nvn_texset_bind(&r, 11u | 9u << 20, &kind, &dim, &slot), RL_OK);
    nvn_trace_cmd tc = { .groups = { 1, 1, 1 } };
    tc.keys[NVN_STAGE_COMPUTE] = "feedc0de";
    nvn_trace_end(&r, &tc);
    nvn_trace_present(NULL);
    char path[PATH_MAX + 64];
    snprintf(path, sizeof path, "%s/frame-0/trace.jsonl", dir);
    size_t n = 0;
    char *line = slurp(path, &n);
    CHECK(line != NULL);
    if (line) {
        const char *t = strstr(line, "\"textures\"");
        CHECK(t != NULL);
        const char *s = t ? strstr(t, "\"sampler\":{\"id\":9,") : NULL;
        CHECK(s != NULL);
        if (s) {
            CHECK(strstr(s, "\"wrap\":[0,0,0]") != NULL);
            CHECK(strstr(s, "\"lod_bias\":0,") != NULL);
            CHECK(strstr(s, "\"aniso\":0,") != NULL);
            CHECK(strstr(s, "\"max_lod\":0.25,") != NULL);
        }
        free(line);
    }
    CHECK_EQ(nftw(dir, remove_one, 16, FTW_DEPTH | FTW_PHYS), 0);
    unsetenv("RELIFT_NVN_TRACE");
}
