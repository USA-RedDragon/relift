#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
#include <pthread.h>

enum { MAT_PAGE = 65536, MAT_SIZE = 4 * MAT_PAGE };
static const uint64_t mat_src = UINT64_C(0x200010000);
static _Thread_local unsigned mat_copies, mat_destroyed, mat_views;

static void RLVK_CALL mat_copy(VkCommandBuffer cmd, VkBuffer buffer, VkImage image, VkImageLayout layout,
                               uint32_t count, const VkBufferImageCopy *regions)
{
    PFN_vkCmdCopyBufferToImage copy = (PFN_vkCmdCopyBufferToImage)(uintptr_t)
        pipeline_device->vkGetDeviceProcAddr(pipeline_device->device, "vkCmdCopyBufferToImage");
    if (regions[0].imageExtent.width != 32)
        ++mat_copies;
    copy(cmd, buffer, image, layout, count, regions);
}

static void RLVK_CALL mat_destroy(rlvk_handle device, rlvk_handle image, const void *alloc)
{
    ++mat_destroyed;
    pipeline_device->vkDestroyImage(device, image, alloc);
}

static void RLVK_CALL mat_destroy_view(VkDevice device, VkImageView view, const VkAllocationCallbacks *alloc)
{
    PFN_vkDestroyImageView drop = (PFN_vkDestroyImageView)(uintptr_t)
        pipeline_device->vkGetDeviceProcAddr(pipeline_device->device, "vkDestroyImageView");
    ++mat_views;
    drop(device, view, alloc);
}

static rlvk_proc RLVK_CALL mat_proc(rlvk_handle device, const char *name)
{
    if (!strcmp(name, "vkCmdCopyBufferToImage"))
        return (rlvk_proc)mat_copy;
    if (!strcmp(name, "vkDestroyImageView"))
        return (rlvk_proc)mat_destroy_view;
    return pipeline_device->vkGetDeviceProcAddr(device, name);
}

static void mat_setup(rlvk_dev *device, uint64_t *io, size_t bytes, const uint32_t *data, const uint32_t *zero, bool enabled)
{
    unsigned rw = RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    rl_orbis_set_bits(34);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    *io = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    CHECK(*io);
    CHECK_EQ(rl_orbis_direct_allocate(bytes, 2 * bytes, bytes, RL_ORBIS_PAGE, 12, *io), 0);
    CHECK_EQ(rl_orbis_direct_allocate(2 * bytes, 3 * bytes, bytes, RL_ORBIS_PAGE, 12, *io), 0);
    CHECK(texture_map(*io, mat_src, bytes, bytes, rw));
    CHECK(texture_map(*io, mat_src + bytes, 2 * bytes, bytes, rw));
    CHECK(!rl_orbis_draw_publish(mat_src, (const uint8_t *)zero, (const uint8_t *)data, bytes, false));
    CHECK_EQ(rl_orbis_munmap(mat_src, bytes), 0);
    CHECK(texture_map(*io, mat_src, bytes, bytes, RL_ORBIS_PROT_GPU_READ));
    pipeline_device = rl_vkdev();
    *device = *pipeline_device;
    device->vkGetDeviceProcAddr = mat_proc;
    device->vkDestroyImage = mat_destroy;
    CHECK_EQ(setenv("RELIFT_ORBIS_VERSIONS", enabled ? "1" : "0", 1), 0);
    CHECK_EQ(rl_orbis_versions_start(), enabled);
    CHECK_EQ(unsetenv("RELIFT_ORBIS_VERSIONS"), 0);
}

static rl_orbis_pm4 *mat_pm4(void)
{
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    if (!p || !rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1))
        return NULL;
    p->read = rl_orbis_agc_read;
    p->write = rl_orbis_agc_write;
    p->publish = rl_orbis_compute_publish;
    p->ordered_memory = true;
    p->versioned_input = true;
    return p;
}

static rl_orbis_pm4_draw mat_draw(uint64_t dst)
{
    return (rl_orbis_pm4_draw){ .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 },
        .color[0] = { .image = { dst, 32, 32, 128, 4, 0, 0, 32 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
}

static bool mat_pixels(uint64_t dst, uint32_t expected)
{
    uint32_t result[1024];
    if (!rl_orbis_agc_read(dst, result, sizeof result))
        return false;
    for (unsigned y = 0; y < 32; y++)
        for (unsigned x = 0; x < 32; x++)
            if (result[32 * y + x] != (x >= 8 && x < 24 && y >= 8 && y < 24 ? expected : 0))
                return false;
    return true;
}

typedef struct mat_walk {
    rl_orbis_pm4 *p;
    const rlvk_dev *device;
    uint64_t dst;
    rl_orbis_texture views[2];
} mat_walk;

static mat_walk mat_make(const rlvk_dev *device, unsigned index)
{
    mat_walk w = { .p = mat_pm4(), .device = device, .dst = mat_src + MAT_SIZE + index * MAT_PAGE };
    for (unsigned i = 0; i < 2; i++)
        w.views[i] = (rl_orbis_texture){ .image = { mat_src + 2 * i * MAT_PAGE, 128, 128, 512, 4, 0, 0, 128 },
            .combined = true, .depth = 1, .mip_levels = 1, .clamp_x = 2, .clamp_y = 2, .sampled_format = VK_FORMAT_R8G8B8A8_UNORM };
    w.views[1].extra_mips[0] = (rl_orbis_attachment){ mat_src + 3 * MAT_PAGE, 64, 64, 256, 4, 0, 0, 64 };
    w.views[1].mip_levels = 2;
    w.views[1].min_lod = w.views[1].max_lod = 1;
    return w;
}

static bool mat_run(mat_walk *w, unsigned slot)
{
    uint32_t zero[1024] = { 0 }, abi[2][36] = { { 0 } }, shadow[128] = { 0 };
    uint32_t frag[sizeof mip_smooth_frag / 4 + 13];
    size_t n = 5;
    memcpy(frag, mip_smooth_frag, n * sizeof *frag);
    bool layer = w->views[slot].array;
    for (size_t i = 5; i < sizeof mip_smooth_frag / 4;) {
        unsigned words = mip_smooth_frag[i] >> 16, op = mip_smooth_frag[i] & 65535;
        if (layer && op == 54) {
            uint32_t types[] = { 0x40017, 24, 6, 3, 0x4002b, 6, 25, 0x3f800000 };
            memcpy(frag + n, types, sizeof types);
            n += 8;
            frag[3] = 27;
        }
        if (layer && op == 87) {
            uint32_t coord[] = { 0x50050, 24, 26, 21, 25 };
            memcpy(frag + n, coord, sizeof coord);
            n += 5;
        }
        memcpy(frag + n, mip_smooth_frag + i, words * sizeof *frag);
        if (layer && op == 25)
            frag[n + 5] = 1;
        if (layer && op == 87)
            frag[n + 4] = 26;
        n += words;
        i += words;
    }
    frag[63] = 3 + slot;
    rl_orbis_draw_programs programs = { mip_diagonal_vert, frag, sizeof mip_diagonal_vert, n * sizeof *frag,
        w->device, .abi = abi, .texture = w->views, .texture_count = 2, .texture_version = 7, .fragment_shadow = shadow };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw draw = mat_draw(w->dst);
    mat_copies = 0;
    return rl_orbis_agc_write(w->dst, zero, sizeof zero) && rl_orbis_draw_execute(&programs, w->p, &k, &draw);
}

/** @brief A version miss may refill a spare, never create a view in either worker. */
static VkResult RLVK_CALL mat_unexpected_view(VkDevice device, const VkImageViewCreateInfo *info,
                                               const VkAllocationCallbacks *alloc, VkImageView *view)
{
    (void)device;
    (void)info;
    (void)alloc;
    (void)view;
    return VK_ERROR_INITIALIZATION_FAILED;
}

static rlvk_proc RLVK_CALL mat_warm_proc(rlvk_handle device, const char *name)
{
    if (!strcmp(name, "vkCreateImageView"))
        return (rlvk_proc)mat_unexpected_view;
    return mat_proc(device, name);
}

typedef struct mat_queue {
    mat_walk *walk;
    pthread_barrier_t *ready;
    uint64_t invalidate;
} mat_queue;

static bool mat_sync(pthread_barrier_t *ready)
{
    int rc = pthread_barrier_wait(ready);
    return !rc || rc == PTHREAD_BARRIER_SERIAL_THREAD;
}

static void *mat_worker(void *arg)
{
    mat_queue *q = arg;
    mat_walk *w = q->walk;
    bool ok = mat_sync(q->ready) && rl_ps_versions_lock();
    if (ok) {
        rl_versions_write_locked(q->invalidate, 1);
        rl_ps_versions_unlock();
    }
    /** @brief Both shared witnesses are stale. Race fresh records before any
     * target writes or Vulkan submissions can order the two workers. */
    ok = mat_sync(q->ready) && ok && rl_orbis_texture_version(mat_src, MAT_PAGE, 0);
    if (!mat_sync(q->ready) || !ok)
        return arg;
    for (unsigned i = 0; i < 12; ++i)
        if (!mat_run(w, i % 2) || !mat_pixels(w->dst, i % 2 ? 0xff332244 : 0xff332211) || mat_copies != (i ? 0u : 2u))
            return arg;
    return NULL;
}

/** @brief Add independent combined bindings to the smooth UV fixture,
 * skipping the shadow binding. Sum all samples without the vertex tint. */
static size_t mat_fragment(uint32_t *out, unsigned count)
{
    if (!count || count > 32 || mip_smooth_frag[3] != 24)
        return 0;
    size_t n = 5;
    memcpy(out, mip_smooth_frag, n * sizeof *out);
    out[3] += 4 * (count - 1);
    for (size_t i = 5; i < sizeof mip_smooth_frag / 4;) {
        unsigned words = mip_smooth_frag[i] >> 16, op = mip_smooth_frag[i] & 65535;
        unsigned acc = 22;
        for (unsigned slot = 1; slot < count; ++slot) {
            unsigned v = 24 + 4 * (slot - 1);
            if (op == 19) {
                uint32_t decor[] = { 0x40047, v, 33, 3 + slot + (slot >= 4), 0x40047, v, 34, 1 };
                memcpy(out + n, decor, sizeof decor);
                n += 8;
            } else if (op == 54) {
                uint32_t var[] = { 0x4003b, 15, v, 0 };
                memcpy(out + n, var, sizeof var);
                n += 4;
            } else if (op == 62) {
                uint32_t sum[] = { 0x4003d, 14, v + 1, v, 0x50057, 7, v + 2, v + 1, 21,
                                   0x50081, 7, v + 3, acc, v + 2 };
                memcpy(out + n, sum, sizeof sum);
                n += 14;
                acc = v + 3;
            }
        }
        memcpy(out + n, mip_smooth_frag + i, words * sizeof *out);
        if (op == 15)
            out[n] += (count - 1) << 16;
        n += words;
        if (op == 15)
            for (unsigned slot = 1; slot < count; ++slot)
                out[n++] = 24 + 4 * (slot - 1);
        if (op == 62)
            out[n - 1] = acc;
        i += words;
    }
    return n * sizeof *out;
}

static void mat_mixed(const rlvk_dev *device)
{
    mat_walk w = mat_make(device, 0);
    CHECK(w.p);
    uint32_t frag[sizeof mip_smooth_frag / 4 + 27 * 4], abi[2][36] = { { 0 } }, shadow[128] = { 0 }, zero[1024] = { 0 };
    rl_orbis_texture views[5];
    rl_orbis_draw_programs programs = { mip_diagonal_vert, frag, sizeof mip_diagonal_vert, mat_fragment(frag, 5),
        device, .abi = abi, .texture = views, .texture_count = 5, .texture_version = 8,
        .fragment_shadow = shadow, .shadow_words = 128 };
    CHECK_EQ(programs.pixel_bytes, sizeof frag);
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw draw = mat_draw(w.dst);
    /** @brief Slots one and three move twice, then reseed and hit. The
     * other three slots hit throughout even though they share some inputs. */
    for (unsigned step = 0; step < 6; ++step) {
        unsigned green = step == 2 ? 2 : 1, alpha = step == 2 ? 0 : 3;
        unsigned pages[] = { 0, green, 2, alpha, 0 };
        for (unsigned i = 0; i < 5; ++i) {
            views[i] = w.views[0];
            views[i].image.width = step ? 128 : 80;
            views[i].image.address += pages[i] * MAT_PAGE;
            views[i].remap = true;
            views[i].selectors = 4u << (3 * (i % 4));
        }
        CHECK(rl_orbis_agc_write(w.dst, zero, sizeof zero));
        mat_copies = 0;
        CHECK(rl_orbis_draw_execute(&programs, w.p, &k, &draw));
        CHECK(mat_pixels(w.dst, step == 2 ? 0x11333322u : 0x44332222u));
        if (step == 4) {
            unsigned moved_uploads = mat_copies;
            CHECK_EQ(moved_uploads, 2);
        } else {
            CHECK_EQ(mat_copies, step < 2 ? 5 : step < 4 ? 2 : 0);
        }
    }
    /** @brief A miss after borrowed slots must leave all five in the spare. */
    uint64_t saved = views[4].image.address;
    views[4].image.address = mat_src + 2 * MAT_SIZE;
    CHECK(!rl_orbis_draw_execute(&programs, w.p, &k, &draw));
    CHECK(strstr(w.p->error, "guest texture read failed"));
    views[4].image.address = saved;
    w.p->error[0] = 0;
    mat_copies = 0;
    CHECK(rl_orbis_draw_execute(&programs, w.p, &k, &draw));
    CHECK(mat_pixels(w.dst, 0x44332222u));
    CHECK_EQ(mat_copies, 0);
    /** @brief Fail before prepare loads the Vulkan procs, after detachment. */
    programs.raw_bytes = 4;
    programs.raw_appendix_bytes = 4;
    mat_destroyed = mat_views = 0;
    CHECK(!rl_orbis_draw_execute(&programs, w.p, &k, &draw));
    CHECK(strstr(w.p->error, "missing raw appendix"));
    CHECK_EQ(mat_destroyed, 5);
    CHECK_EQ(mat_views, 5);
    rl_orbis_pm4_free(w.p);
}

/** @brief Alternate mip values across remaps. Two consecutive changes
 * suppress recording until the first stable draw; isolated edits rearm at once. */
static void mat_remaps(const rlvk_dev *device, uint64_t io)
{
    mat_walk w = mat_make(device, 0);
    CHECK(w.p);
    uint64_t alias = mat_src + 2 * MAT_SIZE;
    const unsigned edits[] = { 0, 0, 1, 1, 1, 0, 0, 1, 0, 1, 0 };
    const unsigned uploads[] = { 2, 0, 2, 2, 2, 2, 0, 2, 0, 2, 0 };
    uint8_t value = 0x77;
    for (unsigned i = 0; i < sizeof edits / sizeof *edits; ++i) {
        if (edits[i]) {
            value ^= 1;
            CHECK(texture_map(io, alias, MAT_SIZE, MAT_SIZE, RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE));
            CHECK(rl_orbis_agc_write(alias + 3 * MAT_PAGE, &value, 1));
            CHECK_EQ(rl_orbis_munmap(alias, MAT_SIZE), 0);
        }
        CHECK(mat_run(&w, 1));
        CHECK(mat_pixels(w.dst, 0xff332200u | value));
        CHECK_EQ(mat_copies, uploads[i]);
    }
    rl_orbis_pm4_free(w.p);
}

static void mat_test(bool parallel)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    static uint32_t data[MAT_SIZE / 4], zero[MAT_SIZE / 4];
    for (unsigned i = 0; i < MAT_SIZE / 4; i++)
        data[i] = 0xff332211 + 0x11 * (i / (MAT_PAGE / 4));
    rlvk_dev device = { 0 };
    uint64_t io = 0;
    mat_setup(&device, &io, MAT_SIZE, data, zero, true);
    CHECK(device.device);
    mat_walk w = mat_make(&device, 0);
    CHECK(w.p);
    if (parallel) {
        mat_walk other = mat_make(&device, 1);
        CHECK(other.p);
        pthread_barrier_t ready;
        mat_queue queues[] = { { &w, &ready, mat_src }, { &other, &ready, mat_src + 3 * MAT_PAGE } };
        for (unsigned i = 0; i < 2; ++i) {
            mat_walk *walk = queues[i].walk;
            CHECK(mat_run(walk, 0));
            CHECK(mat_pixels(walk->dst, 0xff332211));
            CHECK_EQ(mat_copies, 2);
            CHECK(mat_run(walk, 1));
            CHECK(mat_pixels(walk->dst, 0xff332244));
            CHECK_EQ(mat_copies, 0);
        }
        device.vkGetDeviceProcAddr = mat_warm_proc;
        CHECK_EQ(pthread_barrier_init(&ready, NULL, 2), 0);
        pthread_t thread;
        void *result;
        CHECK_EQ(pthread_create(&thread, NULL, mat_worker, &queues[1]), 0);
        void *first = mat_worker(&queues[0]);
        CHECK_EQ(pthread_join(thread, &result), 0);
        CHECK_EQ(pthread_barrier_destroy(&ready), 0);
        CHECK(!first && !result);
        rl_orbis_pm4_free(other.p);
    } else {
        mat_mixed(&device);
        CHECK(mat_run(&w, 1));
        CHECK(mat_pixels(w.dst, 0xff332244));
        CHECK_EQ(mat_copies, 2);
        CHECK(mat_run(&w, 0));
        CHECK(mat_pixels(w.dst, 0xff332211));
        CHECK_EQ(mat_copies, 0);
        uint64_t alias = mat_src + 2 * MAT_SIZE;
        CHECK(texture_map(io, alias, MAT_SIZE, MAT_SIZE, RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE));
        CHECK(rl_orbis_agc_write(alias + 3 * MAT_PAGE, (uint8_t[]){ 0x77 }, 1));
        CHECK_EQ(rl_orbis_munmap(alias, MAT_SIZE), 0);
        CHECK(mat_run(&w, 1));
        CHECK(mat_pixels(w.dst, 0xff332277));
        CHECK_EQ(mat_copies, 2);
        w.views[0].array = true;
        w.views[0].depth = 2;
        w.views[0].image.storage_rows = 256;
        CHECK(mat_run(&w, 0));
        CHECK(mat_pixels(w.dst, 0xff332222));
        CHECK_EQ(mat_copies, 1);
        CHECK(mat_run(&w, 0));
        CHECK(mat_pixels(w.dst, 0xff332222));
        CHECK_EQ(mat_copies, 0);
        CHECK(texture_map(io, alias, MAT_SIZE, MAT_SIZE, RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE));
        CHECK(rl_orbis_agc_write(alias + MAT_PAGE, (uint8_t[]){ 0x88 }, 1));
        CHECK(mat_run(&w, 0));
        CHECK(mat_pixels(w.dst, 0xff332288));
        CHECK_EQ(mat_copies, 2);
        CHECK_EQ(rl_orbis_munmap(alias, MAT_SIZE), 0);
        CHECK(mat_run(&w, 1));
        CHECK_EQ(mat_copies, 2);
        CHECK(mat_run(&w, 1));
        CHECK(mat_pixels(w.dst, 0xff332277));
        unsigned reseed_uploads = mat_copies;
        CHECK_EQ(reseed_uploads, 2);
        CHECK(mat_run(&w, 1));
        CHECK_EQ(mat_copies, 0);
        for (unsigned i = 0; i < 4096; ++i)
            CHECK(rl_orbis_texture_version(mat_src, MAT_PAGE, 0));
        CHECK(mat_run(&w, 1));
        CHECK(mat_pixels(w.dst, 0xff332277));
        CHECK_EQ(mat_copies, 2);
        mat_destroyed = 0;
        for (unsigned i = 0; i < 130; ++i) {
            w.views[0].image.width = 64 + i % 64;
            w.views[0].image.height = 126 + i / 64;
            CHECK(mat_run(&w, 1));
            CHECK(mat_pixels(w.dst, 0xff332277));
            CHECK_EQ(mat_copies, 1);
        }
        CHECK(mat_destroyed > 0);
        w.views[0].image.width = 128;
        CHECK(mat_run(&w, 0));
        CHECK(mat_pixels(w.dst, 0xff332288));
        CHECK_EQ(mat_copies, 1);
        w.views[1].extra_mips[0].address = alias;
        CHECK(!mat_run(&w, 1));
        CHECK(strstr(w.p->error, "guest texture mip read failed"));
        mat_remaps(&device, io);
    }
    rl_orbis_pm4_free(w.p);
    rl_orbis_versions_enable(false);
}

TEST(orbis_material_versions)
{
    mat_test(false);
}

/** @brief Keep one descriptor pair through a two-slot hit, a stream of
 * replacement views that evicts the original, and a return to that shape. */
TEST(orbis_material_stage_pair)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    static uint32_t data[MAT_SIZE / 4], zero[MAT_SIZE / 4];
    for (unsigned i = 0; i < MAT_SIZE / 4; ++i)
        data[i] = 0xff332211 + 0x11 * (i / (MAT_PAGE / 4));
    rlvk_dev device = { 0 };
    uint64_t io = 0;
    mat_setup(&device, &io, MAT_SIZE, data, zero, true);
    CHECK(device.device);
    device.vkAllocateDescriptorSets = allocate_stages;
    device.vkUpdateDescriptorSets = write_stages;
    device.vkDestroyDescriptorPool = drop_stage_pool;
    stage_allocations = stage_pool_drops = mat_views = 0;
    mat_walk w = mat_make(&device, 0);
    CHECK(w.p);
    for (unsigned i = 0; i < 135; ++i) {
        bool rotate = i >= 2 && i < 132;
        w.views[0].image.address = mat_src + (rotate ? MAT_PAGE : 0);
        w.views[0].image.width = rotate ? 64 + (i - 2) % 64 : 128;
        w.views[0].image.height = rotate ? 126 + (i - 2) / 64 : 128;
        stage_writes = 0;
        CHECK(mat_run(&w, 0));
        CHECK_EQ(stage_allocations, 1);
        CHECK_EQ(stage_pool_drops, 0);
        CHECK_EQ(stage_writes, 7);
        CHECK(mat_pixels(w.dst, rotate ? 0xff332222u : 0xff332211u));
        CHECK_EQ(mat_copies, !i ? 2 : i == 1 || i == 134 ? 0 : 1);
        if (i == 131)
            CHECK(mat_views > 0);
    }
    rl_orbis_pm4_free(w.p);
    CHECK_EQ(stage_pool_drops, 1);
    rl_orbis_versions_enable(false);
}

TEST(orbis_material_queues)
{
    mat_test(true);
}
#endif
