/** @file submit_spare_test.inc
 * @brief Fresh GFX10 processors share only the completed resources of queue zero.
 */
static rlvk_dev submit_device;
static bool submit_ok;
static const uint64_t submit_target = UINT64_C(0x100000000);

static uint64_t frame_address;
static unsigned frame_buffers, frame_frees, frame_requirements;
static uint32_t frame_raw;
static rlvk_size frame_range;

static void RLVK_CALL frame_req(rlvk_handle dev, rlvk_handle buffer, rlvk_memory_requirements *out)
{
    frame_requirements++;
    pipeline_device->vkGetBufferMemoryRequirements(dev, buffer, out);
}

static void RLVK_CALL frame_update(rlvk_handle dev, uint32_t count, const rlvk_write_descriptor_set *writes,
                                   uint32_t copies, const void *copy)
{
    if (count == 1 && writes->dstBinding == 1 && writes->pBufferInfo && !frame_range)
        frame_range = writes->pBufferInfo->range;
    pipeline_device->vkUpdateDescriptorSets(dev, count, writes, copies, copy);
}

static unsigned fence_creates, fence_resets, fence_drops;
static rlvk_result reset_error;

static rlvk_result RLVK_CALL frame_fence(rlvk_handle dev, const rlvk_fence_create_info *info,
                                         const void *alloc, rlvk_handle *out)
{
    fence_creates++;
    return pipeline_device->vkCreateFence(dev, info, alloc, out);
}

static rlvk_result RLVK_CALL reset_frame_fence(rlvk_handle dev, uint32_t count, const rlvk_handle *fences)
{
    fence_resets++;
    return reset_error ? reset_error : pipeline_device->vkResetFences(dev, count, fences);
}

static void RLVK_CALL drop_frame_fence(rlvk_handle dev, rlvk_handle fence, const void *alloc)
{
    fence_drops++;
    pipeline_device->vkDestroyFence(dev, fence, alloc);
}

static rlvk_result RLVK_CALL fail_submit(rlvk_handle queue, uint32_t count, const rlvk_submit_info *info, rlvk_handle fence);

static rlvk_result RLVK_CALL frame_buffer(rlvk_handle device, const rlvk_buffer_create_info *info,
                                          const void *alloc, rlvk_handle *out)
{
    frame_buffers++;
    return count_stage(device, info, alloc, out);
}

static void RLVK_CALL frame_free(rlvk_handle device, rlvk_handle buffer, const void *alloc)
{
    frame_frees++;
    pipeline_device->vkDestroyBuffer(device, buffer, alloc);
}

static bool map_submit_target(void)
{
    uint64_t addr = 0;
    int flags = RL_ORBIS_MAP_FIXED | RL_ORBIS_MAP_PRIVATE | RL_ORBIS_MAP_ANON;
    int prot = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    return !rl_orbis_mmap(submit_target, 65536, prot, flags, -1, 0, &addr) && addr == submit_target;
}

static bool mapped_read(uint64_t addr, void *dst, size_t n)
{
    return addr < 0x400000 ? read_mem(addr, dst, n) : rl_orbis_agc_read(addr, dst, n);
}

static void *RLVK_CALL submit_proc(rlvk_handle device, const char *name)
{
    if (!strcmp(name, "vkCreateGraphicsPipelines"))
        return (void *)(uintptr_t)count_pipeline;
    return target_proc(device, name);
}

static bool submit_draw(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *decoded)
{
    (void)user;
    uint32_t abi[2][36] = { { 0 } };
    const float corners[][8] = {
        { -1, -1, .5f, 1, 1, 0, 0, 1 }, { 1, -1, .5f, 1, 1, 0, 0, 1 }, { -1, 1, .5f, 1, 1, 0, 0, 1 },
    };
    memcpy(abi[0], corners, sizeof corners);
    frame_range = 0;
    if (frame_raw)
        abi[0][34] = BASE + 65536;
    rl_orbis_draw_programs programs = { rect_vert, blend_frag, sizeof rect_vert, sizeof blend_frag, &submit_device, .abi = abi };
    programs.raw_bytes = frame_raw;
    rl_orbis_pm4_draw d = { .opcode = decoded->opcode, .count = decoded->count, .instances = 1, .primitive = 7,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = 128, .height = 128,
                    .max_depth = 1, .right = 128, .bottom = 128 },
        .color[0] = { .image = { frame_address, 128, 128, 512, 4, RL_ORBIS_64KB_R_X, 0, 128 },
                      .format = RL_ORBIS_RGBA8, .write_mask = 8 } };
    submit_ok = rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1) &&
                rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1) &&
                rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2) &&
                rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1) &&
                rl_orbis_draw_execute(&programs, p, k, &d);
    return true;
}

static bool submit_setup(void)
{
    pipeline_device = rl_vkdev();
    submit_device = *pipeline_device;
    submit_device.vkGetDeviceProcAddr = submit_proc;
    submit_device.vkDestroyImage = drop_target_image;
    frame_address = submit_target;
    frame_buffers = frame_frees = frame_requirements = frame_raw = 0;
    submit_device.vkGetBufferMemoryRequirements = frame_req;
    submit_device.vkUpdateDescriptorSets = frame_update;
    fence_creates = fence_resets = fence_drops = 0;
    reset_error = RLVK_SUCCESS;
    submit_device.vkCreateFence = frame_fence;
    submit_device.vkResetFences = reset_frame_fence;
    submit_device.vkDestroyFence = drop_frame_fence;
    submit_device.vkCreateBuffer = frame_buffer;
    submit_device.vkDestroyBuffer = frame_free;
    submit_device.vkDestroyPipeline = count_destroy_pipeline;
    target_uploads = target_drops = pipeline_creates = pipeline_destroys = tile_stages = 0;
    memset(g_mem, 0, sizeof g_mem);
    return !rl_orbis_init(NULL) && map_submit_target();
}

static bool submit_frame(const char *failure)
{
    const uint32_t words[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x81, 0x80000000, 0x40004000,
        hdr(0x2F, 1), 1, hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    memcpy(g_mem + 4096, words, sizeof words);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ .draw = submit_draw });
    if (!p)
        return false;
    p->read = mapped_read;
    p->write = rl_orbis_agc_write;
    p->publish = rl_orbis_compute_publish;
    submit_ok = false;
    rl_orbis_draw_submit(p, BASE + 16384, sizeof words / 4);
    bool ok = failure ? !submit_ok && strstr(p->error, failure) : submit_ok && !p->error[0];
    if (!ok)
        fprintf(stderr, "draw submit: %s\n", p->error);
    rl_orbis_pm4_free(p);
    return ok;
}

static void *submit_acb(void *arg)
{
    rl_orbis_pm4 *p = arg;
    for (unsigned i = 0; i < 32; i++)
        rl_orbis_draw_submit(p, BASE + 32768, 5);
    return NULL;
}

TEST(pm4_gfx10_submit_spare)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK(submit_setup());
    uint32_t tile[16384];
    for (unsigned i = 0; i < 16384; i++)
        tile[i] = i;
    CHECK(rl_orbis_write(submit_target, tile, sizeof tile));
    CHECK(submit_frame(NULL));
    CHECK_EQ(target_uploads, 1);
    const uint32_t label[] = { 0xc0033700, 0x00100200, BASE + 49152, 0, 99 };
    memcpy(g_mem + 8192, label, sizeof label);
    rl_orbis_pm4 *acb = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(acb != NULL);
    acb->acb = true;
    acb->read = read_mem;
    acb->write = rectangle_write;
    pthread_t thread;
    CHECK(!pthread_create(&thread, NULL, submit_acb, acb));
    bool ok = submit_frame(NULL);
    CHECK(!pthread_join(thread, NULL));
    CHECK(!acb->draw_spare);
    rl_orbis_pm4_free(acb);
    CHECK_EQ(g_mem[12288], 99);
    CHECK(ok);
    CHECK_EQ(pipeline_creates, 1);
    CHECK_EQ(tile_stages, 1);
    CHECK_EQ(target_uploads, 1);
    CHECK(rl_orbis_read(submit_target, tile, sizeof tile));
    for (unsigned i = 0; i < 16384; i++)
        CHECK_EQ(tile[i], 0xff000000u | i);
    CHECK(rl_orbis_write(submit_target, &(uint32_t){ 0x123456 }, 4));
    CHECK(submit_frame(NULL));
    CHECK_EQ(target_uploads, 2);
    CHECK(rl_orbis_read(submit_target, tile, 4));
    CHECK_EQ(tile[0], 0xff123456);
    rl_orbis_draw_reset();
    CHECK_EQ(pipeline_destroys, 1);
    CHECK_EQ(target_drops, 1);
    CHECK(submit_frame(NULL));
    CHECK_EQ(pipeline_creates, 2);
    CHECK_EQ(rl_orbis_munmap(submit_target, 65536), 0);
    CHECK(submit_frame("guest color target read failed"));
    CHECK_EQ(pipeline_destroys, 2);
    CHECK_EQ(target_drops, 2);
    rl_orbis_draw_reset();
}

static bool submit_store(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_dispatch *d)
{
    return rl_orbis_compute_dispatch(user, p, k, d);
}

TEST(pm4_gfx10_submit_spare_compute)
{
    static const uint32_t code[] = { 0x7e080202, 0xdc708000, 0x00000400, 0xbf810000 };
    static const uint32_t spv[] = {
#include "compute_spv.inc"
    };
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK(submit_setup());
    uint64_t center = submit_target + 8;
    uint32_t pixel;
    CHECK(rl_orbis_write(center, &(uint32_t){ 0x112233 }, 4));
    CHECK(submit_frame(NULL));
    CHECK(rl_orbis_read(center, &pixel, 4));
    CHECK_EQ(pixel, 0xff112233);
    CHECK(submit_frame(NULL));
    CHECK_EQ(target_uploads, 1);
    rl_orbis_compute kernel = {
        .code = code, .code_bytes = sizeof code, .spv = spv, .spv_bytes = sizeof spv,
        .rsrc2 = 6, .threads = { 1, 1, 1 }, .rsrc1_mode = 0x8f0000, .base = center, .bytes = 16,
    };
    const uint32_t commands[] = {
        hdr(RL_PM4_SET_SH_REG, 4) | 2, 0x207, 1, 1, 1,
        hdr(RL_PM4_SET_SH_REG, 3) | 2, 0x20c, (BASE + 2048) >> 8, 0,
        hdr(RL_PM4_SET_SH_REG, 3) | 2, 0x212, 0x8f0000, 6,
        hdr(RL_PM4_SET_SH_REG, 4) | 2, 0x240, (uint32_t)center, (uint32_t)(center >> 32), 0x76543210,
        0xc0031502, 1, 1, 1, 0x8001,
    };
    memcpy(g_mem + 512, code, sizeof code);
    memcpy(g_mem + 2048, commands, sizeof commands);
    rl_orbis_pm4_callbacks cb = { .user = &kernel, .dispatch = submit_store };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
    CHECK(p);
    p->read = mapped_read;
    p->write = rl_orbis_agc_write;
    rl_orbis_draw_submit(p, BASE + 8192, sizeof commands / 4);
    rl_orbis_pm4_free(p);
    CHECK(rl_orbis_read(center, &pixel, 4));
    CHECK_EQ(pixel, 0x76543210);
    CHECK(submit_frame(NULL));
    CHECK_EQ(target_uploads, 2);
    CHECK(rl_orbis_read(center, &pixel, 4));
    CHECK_EQ(pixel, 0xff543210);
    CHECK_EQ(rl_orbis_munmap(submit_target, 65536), 0);
    CHECK(!rl_orbis_agc_read(center, &pixel, 4));
    CHECK(map_submit_target());
    CHECK(rl_orbis_read(center, &pixel, 4));
    CHECK_EQ(pixel, 0);
    CHECK(rl_orbis_write(center, &(uint32_t){ 0xabcdef }, 4));
    CHECK(submit_frame(NULL));
    CHECK_EQ(target_uploads, 3);
    CHECK(rl_orbis_read(center, &pixel, 4));
    CHECK_EQ(pixel, 0xffabcdef);
    CHECK_EQ(pipeline_creates, 1);
    rl_orbis_draw_reset();
    rl_orbis_compute_reset();
    CHECK_EQ(target_drops, 1);
    CHECK_EQ(rl_orbis_munmap(submit_target, 65536), 0);
}

TEST(pm4_gfx10_submit_spare_idle_loss)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK(submit_setup());
    CHECK(submit_frame(NULL));
    CHECK_EQ(target_drops, 0);
    CHECK_EQ(frame_frees, 0);
    rl_vkdev_result(RLVK_ERROR_DEVICE_LOST);
    CHECK(submit_frame("device unavailable or lost"));
    CHECK_EQ(target_drops, 1);
    CHECK_EQ(pipeline_destroys, 1);
    CHECK_EQ(frame_frees, frame_buffers);
    rl_orbis_draw_reset();
}

static bool frame_timeout;

static rlvk_result RLVK_CALL unwaited_fence(rlvk_handle device, uint32_t count, const rlvk_handle *fences,
                                           uint32_t all, uint64_t timeout)
{
    (void)device;
    (void)count;
    (void)fences;
    (void)all;
    (void)timeout;
    return frame_timeout ? RLVK_TIMEOUT : VK_ERROR_OUT_OF_HOST_MEMORY;
}

static void submit_retirement(bool loss, bool timeout)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK(submit_setup());
    CHECK(submit_frame(NULL));
    frame_timeout = timeout;
    submit_device.checked_WaitForFences = loss ? lose_pipeline_fence : unwaited_fence;
    CHECK(submit_frame("vkWaitForFences failed"));
    CHECK_EQ(rl_vkdev_lost(), loss);
    CHECK_EQ(fence_creates, 1);
    CHECK_EQ(fence_resets, 1);
    CHECK_EQ(fence_drops, 0);
    rl_orbis_draw_reset();
    CHECK_EQ(pipeline_destroys, 0);
    CHECK_EQ(target_drops, 0);
    CHECK_EQ(frame_frees, 0);
    rl_vkdev_reap();
    CHECK_EQ(fence_drops, 1);
    CHECK_EQ(frame_frees, frame_buffers);
    CHECK_EQ(pipeline_destroys, 1);
    CHECK_EQ(target_drops, 1);
    if (timeout) {
        submit_device.checked_WaitForFences = pipeline_device->checked_WaitForFences;
        CHECK(submit_frame(NULL));
        CHECK_EQ(fence_creates, 2);
        CHECK_EQ(fence_resets, 1);
        rl_orbis_draw_reset();
        CHECK_EQ(fence_drops, 2);
    }
}

TEST(pm4_gfx10_submit_spare_loss)
{
    submit_retirement(true, false);
}

TEST(pm4_gfx10_submit_spare_pending)
{
    submit_retirement(false, false);
}

TEST(pm4_gfx10_submit_spare_timeout)
{
    submit_retirement(false, true);
}

TEST(pm4_gfx10_submit_spare_fence)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK(submit_setup());
    CHECK(submit_frame(NULL));
    CHECK(submit_frame(NULL));
    CHECK_EQ(fence_creates, 1);
    CHECK_EQ(fence_resets, 1);
    CHECK_EQ(fence_drops, 0);
    reset_error = RLVK_ERROR_OUT_OF_DEVICE_MEMORY;
    CHECK(submit_frame(NULL));
    CHECK_EQ(fence_creates, 2);
    CHECK_EQ(fence_drops, 1);
    reset_error = RLVK_SUCCESS;
    submit_device.checked_QueueSubmit = fail_submit;
    CHECK(submit_frame("vkQueueSubmit failed"));
    CHECK_EQ(fence_drops, 2);
    submit_device.checked_QueueSubmit = pipeline_device->checked_QueueSubmit;
    CHECK(submit_frame(NULL));
    CHECK_EQ(fence_creates, 3);
    CHECK_EQ(fence_resets, 3);
    rl_orbis_draw_reset();
    CHECK_EQ(fence_drops, 3);
    CHECK(submit_frame(NULL));
    CHECK_EQ(fence_creates, 4);
    reset_error = RLVK_ERROR_DEVICE_LOST;
    CHECK(submit_frame("Vulkan draw preparation failed"));
    CHECK(rl_vkdev_lost());
    CHECK_EQ(fence_creates, 4);
    CHECK_EQ(fence_drops, 4);
}
TEST(pm4_gfx10_submit_spare_capacity)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK(submit_setup());
    unsigned cold = 0;
    for (unsigned frame = 0; frame < 2; frame++) {
        for (unsigned i = 0; i < 33; i++) {
            frame_raw = 4096 - 64 * i;
            CHECK(rl_orbis_write(submit_target, &frame_raw, 4));
            CHECK(submit_frame(NULL));
            CHECK_EQ(frame_range, frame_raw);
            uint32_t pixel;
            CHECK(rl_orbis_read(submit_target, &pixel, 4));
            CHECK_EQ(pixel, 0xff000000u | frame_raw);
        }
        if (!frame)
            cold = frame_buffers;
        CHECK_EQ(frame_buffers, cold);
    }
    CHECK_EQ(frame_requirements, cold);
    CHECK_EQ(frame_frees, 0);
    frame_raw = 4100;
    CHECK(submit_frame(NULL));
    CHECK_EQ(frame_range, frame_raw);
    CHECK_EQ(frame_buffers, cold + 1);
    rl_orbis_draw_reset();
    CHECK_EQ(frame_frees, frame_buffers);
}

TEST(pm4_gfx10_submit_spare_pool)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK(submit_setup());
    CHECK_EQ(rl_orbis_map_fixed(submit_target + 65536, 3 * 65536, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const unsigned sequence[] = { 0, 1, 1, 1, 2, 1, 0 };
    unsigned initial = 0;
    for (unsigned i = 0; i < 7; i++) {
        frame_address = submit_target + sequence[i] * 65536;
        if (!i || i == 1 || i == 4)
            CHECK(rl_orbis_write(frame_address, &(uint32_t){ 11 + sequence[i] }, 4));
        CHECK(submit_frame(NULL));
        if (!i)
            initial = frame_buffers;
        CHECK(initial >= 4);
        CHECK_EQ(frame_buffers, initial);
        CHECK_EQ(frame_frees, 0);
        uint32_t value;
        CHECK(rl_orbis_read(frame_address, &value, 4));
        CHECK_EQ(value, 0xff00000bu + sequence[i]);
    }
    CHECK_EQ(target_uploads, 3);
    CHECK_EQ(target_drops, 0);
    frame_address = submit_target + 3 * 65536;
    CHECK(submit_frame(NULL));
    CHECK_EQ(target_drops, 1);
    frame_address = submit_target + 2 * 65536;
    CHECK(submit_frame(NULL));
    CHECK_EQ(target_uploads, 5);
    CHECK_EQ(target_drops, 2);
    rl_orbis_draw_reset();
    CHECK_EQ(target_drops, 5);
    CHECK_EQ(frame_frees, frame_buffers);
}
