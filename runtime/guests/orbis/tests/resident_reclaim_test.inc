/** @file resident_reclaim_test.inc
 * @brief Observe memory pressure and object lifetime on a real pair of fenced draws. */
typedef struct pressure_case {
    bool image, pending, premature;
    rlvk_result error;
    uint64_t size;
    uint32_t type;
    bool resumed, changed;
    unsigned failures, calls, reclaimed, waits, frees;
} pressure_case;

static pressure_case pressure;

static rlvk_result RLVK_CALL pressure_submit(rlvk_handle queue, uint32_t n, const rlvk_submit_info *info, rlvk_handle fence)
{
    rlvk_result result = pipeline_device->checked_QueueSubmit(queue, n, info, fence);
    if (!result)
        pressure.pending = true;
    return result;
}

static rlvk_result RLVK_CALL pressure_wait(rlvk_handle device, uint32_t n, const rlvk_handle *f, uint32_t all, uint64_t timeout)
{
    rlvk_result result = pipeline_device->checked_WaitForFences(device, n, f, all, timeout);
    if (!result) {
        pressure.pending = false;
        pressure.waits++;
    }
    return result;
}

static void RLVK_CALL pressure_free(rlvk_handle device, rlvk_handle memory, const void *cb)
{
    pressure.premature |= pressure.pending || !pressure.waits;
    pressure.frees++;
    pipeline_device->vkFreeMemory(device, memory, cb);
}

static rlvk_result pressure_inject(uint64_t size, uint32_t type)
{
    if (!pressure.failures || pressure.resumed)
        return RLVK_SUCCESS;
    if (++pressure.calls == 1) {
        pressure.size = size;
        pressure.type = type;
    } else {
        pressure.changed |= size != pressure.size || type != pressure.type;
        pressure.reclaimed = target_drops;
    }
    if (pressure.calls <= pressure.failures)
        return pressure.error;
    pressure.resumed = true;
    return RLVK_SUCCESS;
}

static rlvk_result RLVK_CALL pressure_buffer(rlvk_handle device, const rlvk_memory_allocate_info *ai,
                                             const void *cb, rlvk_handle *out)
{
    rlvk_result result = pressure.image ? RLVK_SUCCESS : pressure_inject(ai->allocationSize, ai->memoryTypeIndex);
    if (result) {
        *out = 0;
        return result;
    }
    return pipeline_device->vkAllocateMemory(device, ai, cb, out);
}

static VkResult RLVK_CALL pressure_image(VkDevice device, const VkMemoryAllocateInfo *ai,
                                         const VkAllocationCallbacks *cb, VkDeviceMemory *out)
{
    rlvk_result result = pressure.image ? pressure_inject(ai->allocationSize, ai->memoryTypeIndex) : RLVK_SUCCESS;
    if (result) {
        *out = 0;
        return (VkResult)result;
    }
    PFN_vkAllocateMemory allocate = (PFN_vkAllocateMemory)
        rl_vkacct_native(pipeline_device->vkGetDeviceProcAddr(pipeline_device->device, "vkAllocateMemory"));
    return allocate(device, ai, cb, out);
}

static rlvk_proc RLVK_CALL pressure_proc(rlvk_handle device, const char *name)
{
    return !strcmp(name, "vkAllocateMemory") ? (rlvk_proc)pressure_image : target_proc(device, name);
}

static void pressure_sequence(bool image, rlvk_result error, unsigned failures)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(p != NULL);
    p->read = read_tile;
    p->write = write_tile;
    p->publish = merge_tile;
    uint32_t abi[2][36] = { { 0 } };
    const float corners[][8] = {
        { -1, -1, .5f, 1, 1, 0, 0, 1 }, { 1, -1, .5f, 1, 1, 0, 0, 1 }, { -1, 1, .5f, 1, 1, 0, 0, 1 },
    };
    memcpy(abi[0], corners, sizeof corners);
    rl_orbis_draw_programs programs = { rect_vert, blend_frag, sizeof rect_vert, sizeof blend_frag, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = 7,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = 128, .height = 128,
                    .max_depth = 1, .right = 128, .bottom = 128 } };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1));
    d.color[0].image = (rl_orbis_attachment){ BASE + 65536, 128, 128, 512, 4, RL_ORBIS_64KB_R_X, 0, 128 };
    d.color[0].write_mask = 8;
    uint32_t *tile = g_mem + 16384;
    memset(tile, 0, 65536);
    tile[0] = 13;
    tile[1] = 37;
    tile[2] = 7;
    pipeline_device = rl_vkdev();
    rlvk_dev device = *pipeline_device;
    device.vkDestroyImage = drop_target_image;
    programs.device = &device;
    target_uploads = target_drops = 0;
    pressure = (pressure_case){ 0 };
    device.vkGetDeviceProcAddr = pressure_proc;
    device.vkAllocateMemory = pressure_buffer;
    device.vkFreeMemory = pressure_free;
    device.checked_QueueSubmit = pressure_submit;
    device.checked_WaitForFences = pressure_wait;
    d.raster.width = d.raster.right = d.color[0].image.width = 64;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(pressure.waits, 1);
    CHECK_EQ(target_drops, 0);
    CHECK_EQ(tile[2], 0xff000007);
    uint32_t original[16384];
    memcpy(original, tile, sizeof original);
    pressure.image = image;
    pressure.error = error;
    pressure.calls = 0;
    pressure.failures = failures;
    d.raster.width = d.raster.right = d.color[0].image.width = 128;
    d.color[0].blend = true;
    bool ok = rl_orbis_draw_execute(&programs, p, &k, &d);
    if (failures == 1 && error != RLVK_ERROR_DEVICE_LOST) {
        CHECK(ok);
        CHECK_EQ(tile[2], 7);
        CHECK_EQ(pressure.waits, 2);
    } else {
        CHECK(!ok);
        CHECK(strstr(p->error, "Vulkan draw preparation failed"));
        CHECK(!memcmp(tile, original, sizeof original));
        CHECK_EQ(pressure.waits, 1);
    }
    if (error == RLVK_ERROR_DEVICE_LOST) {
        CHECK(rl_vkdev_lost());
        CHECK_EQ(pressure.calls, 1);
    } else {
        CHECK_EQ(pressure.calls, 2);
        CHECK(!pressure.changed);
        CHECK_EQ(pressure.resumed, ok);
        CHECK_EQ(pressure.reclaimed, 1);
        CHECK(pressure.frees);
    }
    rl_orbis_pm4_free(p);
    CHECK(!pressure.pending && !pressure.premature);
}

TEST(pm4_gfx10_reclaim_image)
{
    pressure_sequence(true, RLVK_ERROR_OUT_OF_DEVICE_MEMORY, 1);
}

TEST(pm4_gfx10_reclaim_buffer)
{
    pressure_sequence(false, RLVK_ERROR_OUT_OF_HOST_MEMORY, 1);
}

TEST(pm4_gfx10_reclaim_exhausted)
{
    pressure_sequence(true, RLVK_ERROR_OUT_OF_HOST_MEMORY, 2);
}

TEST(pm4_gfx10_reclaim_loss)
{
    pressure_sequence(false, RLVK_ERROR_DEVICE_LOST, 1);
}
