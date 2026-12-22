#include "arm64.h"
#include "../nvn_begin_check.h"
#include "nvn_test_vm.h"
#include "runner.h"

#include <setjmp.h>
#include <stdlib.h>

#ifdef RL_NVN_BEGIN_TEST
static _Thread_local jmp_buf begin_failed;
static _Thread_local const char *unexpected_work;

static void unexpected(unsigned cmd)
{
    unexpected_work = vkg_cmds[cmd].name;
    longjmp(begin_failed, 1);
}

static void expect_failed_begin(void (*operation)(void), unsigned nth)
{
    unexpected_work = NULL;
    if (setjmp(begin_failed) == 0) {
        nvn_vk_test_fail_begin(nth, unexpected);
        operation();
    }
    CHECK(nvn_vk_test_fail_begin(0, NULL));
    if (unexpected_work)
        t_fail(__FILE__, __LINE__, unexpected_work, 0, 0, 0);
}

static void flash_present(void)
{
    replay r = { 0 };
    nvn_flash_present_record(&r, NULL, (uint32_t[]){ 0, 0, 16, 16 }, 1);
}

TEST(nvn_begin_failure_does_not_initialize_a_flash_image)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p))
        return;
    setenv("RELIFT_NVN_FLASH", ".", 1);
    CHECK(nvn_flash_on());
    expect_failed_begin(flash_present, 1);
}

TEST(nvn_begin_failure_does_not_capture_a_flash_present)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p))
        return;
    setenv("RELIFT_NVN_FLASH", ".", 1);
    CHECK(nvn_flash_on());
    expect_failed_begin(flash_present, 3);
}

static void flash_thumbs(void)
{
    replay r = { 0 };
    vimg v = { .d.width = 16, .d.height = 16, .aspect = VK_IMAGE_ASPECT_COLOR_BIT,
               .format = VK_FORMAT_R8G8B8A8_UNORM };
    nvn_flash_wrote(&v, 0, 0);
    nvn_flash_thumbs(&r, "test");
}

TEST(nvn_begin_failure_does_not_capture_flash_thumbnails)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p))
        return;
    setenv("RELIFT_NVN_FLASH", ".", 1);
    CHECK(nvn_flash_on());
    expect_failed_begin(flash_thumbs, 1);
}

static void flash_png(void)
{
    replay r = { 0 };
    nvn_flash_test_save_png(&r);
}

TEST(nvn_begin_failure_does_not_read_flash_png_pixels)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p))
        return;
    expect_failed_begin(flash_png, 1);
}

static void diff_input(void)
{
    replay r = { 0 };
    const uint8_t c0 = 0;
    const nvn_diff_dispatch d = { .key = "begin_failure", .c0 = &c0, .ibuf = (VkBuffer)(uintptr_t)1 };
    nvn_diff_dispatch_begin(&r, &d);
}

static bool diff_on(const char *dir)
{
    return setenv("RELIFT_NVN_DIFF", dir, 1) == 0 && setenv("RELIFT_NVN_DIFF_MIB", "1", 1) == 0 && nvn_diff_on();
}

static void diff_start(void)
{
    replay r = { 0 };
    const uint8_t c0 = 0;
    const nvn_diff_dispatch d = { .key = "begin_failure", .c0 = &c0 };
    nvn_diff_dispatch_begin(&r, &d);
}

static void diff_end(void)
{
    replay r = { 0 };
    nvn_diff_dispatch_end(&r);
}

static void diff_present(void)
{
    replay r = { 0 };
    nvn_diff_present_record(&r, NULL, (uint32_t[]){ 0, 0, 16, 16 }, 1);
}

static void diff_save(void)
{
    replay r = { 0 };
    nvn_diff_test_save(&r);
}

TEST(nvn_begin_failure_does_not_capture_dispatch_inputs)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p))
        return;
    CHECK(diff_on("."));
    expect_failed_begin(diff_input, 1);
}

TEST(nvn_begin_failure_does_not_capture_dispatch_outputs)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p))
        return;
    CHECK(diff_on("."));
    diff_start();
    CHECK(nvn_vk_flush(NULL));
    expect_failed_begin(diff_end, 1);
}

TEST(nvn_begin_failure_does_not_initialize_a_diff_image)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p))
        return;
    CHECK(diff_on("."));
    expect_failed_begin(diff_present, 1);
}

TEST(nvn_begin_failure_does_not_sample_a_diff_present)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p))
        return;
    CHECK(diff_on("."));
    expect_failed_begin(diff_present, 2);
}

TEST(nvn_begin_failure_does_not_read_back_a_diff_capture)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p))
        return;
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "nvn-begin-diff.XXXXXX"));
    CHECK(diff_on(dir.path));
    expect_failed_begin(diff_save, 1);
}

static void trace_draw(void)
{
    nvn_gfx st = { 0 };
    replay r = { .st = &st };
    vimg img = { .d = { .format = 38, .target = 1, .width = 16, .height = 16, .depth = 1, .levels = 1 },
                 .aspect = VK_IMAGE_ASPECT_COLOR_BIT, .format = VK_FORMAT_R8G8B8A8_UNORM };
    st.ncolor = 1;
    st.color[0].v = &img;
    nvn_trace_begin(&r, "draw");
}

TEST(nvn_begin_failure_does_not_dump_a_trace_image)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p))
        return;
    expect_failed_begin(trace_draw, 1);
}

static struct {
    rl_ctx c;
    replay r;
    nvn_gfx state;
    vimg image;
    vimg *ms;
    nvn_tex_desc desc;
    nvn_cmd command;
    int command_rc;
    nvn_region region;
    nvn_begin_vk_case which;
    _Alignas(65536) uint8_t mem[0x20000];
} gpu;
static nvn_cmdset command_bytes;

enum { POOL = 0x100, SRC = 0x200, DST = 0x300, POOL_BASE = 0x10000, DATA = 0x8000 };

static bool begin_gpu_fixture(bool imported)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return false;
    if (imported && !T_NEED_FEATURE("guest host-pointer import", g.host_import))
        return false;
    if (!T_CHECK_SETUP(nvn_vk_ready()))
        return false;
    static const rl_guest_desc guest = { .name = "nvn-begin", .page_size = 4096, .address_bits = 36,
                                         .tick_hz = 19200000 };
    if (!T_CHECK_SETUP(rl_core_init(&guest, rl_arm64_cpu()) == 0))
        return false;
    nvn_test_guest_memory(gpu.mem, sizeof gpu.mem);
    rl_set_mem_base(gpu.mem);
    gpu.r = (replay){ .c = &gpu.c, .mem = gpu.mem, .st = &gpu.state, .s = &command_bytes };
    gpu.desc = (nvn_tex_desc){ .target = 1, .format = 37, .width = 16, .height = 16, .depth = 1, .levels = 1,
                                .swizzle = { 2, 3, 4, 5 }, .pool = POOL, .offset = 0x1000 };
    gpu.region = (nvn_region){ 0, 0, 0, 16, 16, 1 };
    command_bytes.bytes = (uint8_t *)&gpu.region;
    command_bytes.nbytes = sizeof gpu.region;
    nvn_vk_gpu_moves_force(0);
    return T_CHECK_SETUP(nvn_pool_make(POOL, POOL_BASE, sizeof gpu.mem - POOL_BASE, imported ? 0xa1 : 0x2a1));
}

static VkResult reject_present_submit(VkQueue queue, uint32_t count, const VkSubmitInfo *info, VkFence fence)
{
    (void)queue;
    (void)count;
    (void)info;
    (void)fence;
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

static void present_timeline_fixture(bool from_host)
{
    CHECK_EQ(setenv("RELIFT_NVN_TIMELINE_SIGNAL", from_host ? "host" : "gpu", 1), 0);
    CHECK_EQ(setenv("RELIFT_NVN_SUBMIT_THREAD", "1", 1), 0);
    CHECK_EQ(setenv("RELIFT_NVN_PRESENT_WAIT", "0", 1), 0);
    if (!T_FIXTURE(begin_gpu_fixture(false)) || !T_NEED_FEATURE("timeline signals", g.timeline_ok))
        return;
    CHECK(nvn_tex_layout(&gpu.desc));
    vimg *source = nvn_vk_image_desc(&gpu.r, &gpu.desc, SRC);
    gpu.desc.offset = 0x4000;
    vimg *target = nvn_vk_image_desc(&gpu.r, &gpu.desc, DST);
    CHECK(source && target);
    CHECK(nvn_vk_flush(&gpu.r));
    uint64_t after = 0;
    bool host = !from_host;
    CHECK(nvn_vk_test_present_slot(&gpu.r, source, target->image, &after, &host));
    CHECK(after != 0 && after == g.timeline_value && nvn_vk_test_handed(after));
    CHECK_EQ(host, from_host);
    CHECK(nvn_vk_settle());
    nvn_lock();
    g.fns.f[VKG_vkQueueSubmit] = (void (*)(void))reject_present_submit;
    nvn_unlock();
    uint64_t rejected_token = after + 1;
    CHECK(!nvn_vk_test_present_slot(&gpu.r, source, target->image, &after, &host));
    CHECK_EQ(after, 0);
    CHECK(!host);
    CHECK(!nvn_vk_test_handed(rejected_token));
}

TEST(nvn_present_publishes_only_handed_off_host_timeline_tokens) { present_timeline_fixture(true); }
TEST(nvn_present_publishes_only_handed_off_device_timeline_tokens) { present_timeline_fixture(false); }

static unsigned dispatch_kind;

static void dispatch_begin(void)
{
    gpu.command_rc = nvn_draw_test_dispatch_begin(&gpu.r, dispatch_kind);
}

static void check_dispatch(unsigned kind)
{
    if (!T_FIXTURE(begin_gpu_fixture(false)))
        return;
    dispatch_kind = kind;
    expect_failed_begin(dispatch_begin, 1);
    CHECK_EQ(gpu.command_rc, RL_PENDING);
    CHECK_EQ(rl_common(&gpu.c)->pend.code, RL_EXIT_SOFTWARE);
}

TEST(nvn_begin_failure_stops_a_direct_dispatch) { check_dispatch(0); }
TEST(nvn_begin_failure_stops_an_indirect_dispatch) { check_dispatch(1); }
TEST(nvn_begin_failure_stops_a_cuda_dispatch) { check_dispatch(2); }

static void reject_test_dispatch(unsigned cmd)
{
    if (cmd == VKG_vkCmdDispatch)
        unexpected(cmd);
}

TEST(nvn_dispatch_begin_fixture_does_not_emit_a_dispatch)
{
    if (!T_FIXTURE(begin_gpu_fixture(false)))
        return;
    unexpected_work = NULL;
    if (setjmp(begin_failed) == 0) {
        nvn_vk_test_failed_begin = reject_test_dispatch;
        for (unsigned kind = 0; kind < 3; ++kind) {
            gpu.command_rc = nvn_draw_test_dispatch_begin(&gpu.r, kind);
            if (gpu.command_rc != RL_OK)
                break;
        }
    }
    nvn_vk_test_failed_begin = NULL;
    CHECK(unexpected_work == NULL);
    CHECK_EQ(gpu.command_rc, RL_OK);
}

static void begin_pass(void)
{
    VkRect2D area;
    CHECK(!nvn_vk_begin_rendering(&gpu.r, &area));
}

TEST(nvn_begin_failure_stops_a_draw_pass)
{
    if (!T_FIXTURE(begin_gpu_fixture(false)))
        return;
    gpu.image.d.width = gpu.image.d.height = 16;
    gpu.state.ncolor = 1;
    gpu.state.color[0] = (rt){ .v = &gpu.image, .view = (VkImageView)(uintptr_t)1 };
    expect_failed_begin(begin_pass, 1);
}

static bool set_image_desc(nvn_tex_desc d)
{
    gpu.image.d = d;
    gpu.image.storage = POOL_BASE + d.offset;
    gpu.image.format = nvn_vk_format(d.format, &gpu.image.aspect);
    return nvn_tex_layout(&gpu.image.d);
}

static void vk_begin_case(void) { nvn_vk_test_begin_case(&gpu.r, &gpu.image, gpu.which); }
static void fill_plain(void) { (void)nvn_vk_fill_plain(&gpu.r, &gpu.image); }
static void store_plain(void) { (void)nvn_vk_store_plain(&gpu.r, &gpu.image); }
static void image_desc(void) { (void)nvn_vk_image_desc(&gpu.r, &gpu.image.d, SRC); }
static void read_rgba8(void) { free(nvn_vk_read_rgba8(&gpu.r, &gpu.image)); }
static void replay_command(void) { gpu.command_rc = nvn_vk_test_begin_command(&gpu.r, &gpu.command); }

static void untile_begin(void) { CHECK(nvn_untile_test_begin(BEGIN_UNTILE)); }
static void packed_begin(void) { CHECK(nvn_untile_test_begin(BEGIN_PACKED)); }
static void depth_twin_begin(void) { CHECK(nvn_untile_test_begin(BEGIN_DEPTH_TWIN_UPLOAD)); }

TEST(nvn_begin_failure_does_not_dispatch_an_untile)
{
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_vk_begin(NULL));
    expect_failed_begin(untile_begin, 1);
}

TEST(nvn_begin_failure_does_not_dispatch_a_packed_upload)
{
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_vk_begin(NULL));
    expect_failed_begin(packed_begin, 1);
}

TEST(nvn_begin_failure_does_not_copy_the_depth_twin_to_the_destination)
{
    if (!T_NEED_NVN_READY())
        return;
    for (unsigned nth = 1; nth <= 4; nth++)
        expect_failed_begin(depth_twin_begin, nth);
}

static bool msaa_fixture(void)
{
    if (!T_FIXTURE(begin_gpu_fixture(false)))
        return false;
    VkImageFormatProperties fp;
    if (!T_NEED_FEATURE("four-sample RGBA8 with sample-rate shading and formatless storage writes",
                        g.sample_shading && g.formatless_write &&
                        VK(vkGetPhysicalDeviceImageFormatProperties)(g.phys, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D,
                            VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                            0, &fp) == VK_SUCCESS && (fp.sampleCounts & VK_SAMPLE_COUNT_4_BIT)))
        return false;
    gpu.desc.target = NVN_TARGET_2D_MULTISAMPLE;
    gpu.desc.samples = 4;
    if (!T_CHECK_SETUP(nvn_tex_layout(&gpu.desc)))
        return false;
    gpu.ms = nvn_vk_image_desc(&gpu.r, &gpu.desc, SRC);
    return T_CHECK_SETUP(gpu.ms != NULL && gpu.ms->msaa == NULL && !nvn_vk_recording());
}

static void msaa_upload(void)
{
    const char *why;
    (void)nvn_msaa_upload(&gpu.r, gpu.ms, &why);
}

static void msaa_store(void) { (void)nvn_msaa_write_back(&gpu.r, gpu.ms); }
static void msaa_resolve(void)
{
    const char *why;
    (void)nvn_msaa_resolve(&gpu.r, gpu.ms, 0, NULL, VK_FORMAT_R8G8B8A8_UNORM, 16, 16, &why);
}

TEST(nvn_begin_failure_does_not_initialize_a_multisample_twin)
{
    if (!T_FIXTURE(msaa_fixture()))
        return;
    expect_failed_begin(msaa_upload, 1);
    CHECK(gpu.ms->msaa == NULL);
}

TEST(nvn_begin_failure_does_not_scatter_multisample_texels)
{
    if (!T_FIXTURE(msaa_fixture()))
        return;
    expect_failed_begin(msaa_upload, 3);
}

TEST(nvn_begin_failure_does_not_gather_multisample_texels)
{
    if (!T_FIXTURE(msaa_fixture()))
        return;
    expect_failed_begin(msaa_store, 2);
}

TEST(nvn_begin_failure_does_not_draw_a_multisample_resolve)
{
    if (!T_FIXTURE(msaa_fixture()))
        return;
    expect_failed_begin(msaa_resolve, 2);
}

#define BEGIN_IMAGE_TEST(name, operation, setup) \
    TEST(nvn_begin_failure_##name) \
    { \
        if (!T_FIXTURE(begin_gpu_fixture(false))) \
            return; \
        setup; \
        CHECK(set_image_desc(gpu.desc)); \
        expect_failed_begin(operation, 1); \
    }

BEGIN_IMAGE_TEST(does_not_decode_astc, vk_begin_case,
                 gpu.desc.format = 123; gpu.which = BEGIN_ASTC_GPU; CHECK(nvn_vk_begin(&gpu.r)))
BEGIN_IMAGE_TEST(does_not_transcode_astc_to_bc3, vk_begin_case, gpu.desc.format = 123; gpu.which = BEGIN_ASTC_BC)
BEGIN_IMAGE_TEST(does_not_clear_a_zero_multisample_image, vk_begin_case,
                 gpu.desc.target = NVN_TARGET_2D_MULTISAMPLE; gpu.desc.samples = 4; gpu.which = BEGIN_CLEAR_MSAA)
BEGIN_IMAGE_TEST(does_not_upload_a_buffer_texture, fill_plain, gpu.desc.target = NVN_TARGET_BUFFER; gpu.desc.height = 1)
BEGIN_IMAGE_TEST(does_not_upload_a_staged_image, fill_plain, (void)0)
BEGIN_IMAGE_TEST(does_not_read_back_a_guest_image, store_plain, (void)0)
BEGIN_IMAGE_TEST(does_not_copy_an_alias, vk_begin_case, gpu.which = BEGIN_ALIAS_COPY)
BEGIN_IMAGE_TEST(does_not_transition_new_image_backing, image_desc, (void)0)
BEGIN_IMAGE_TEST(does_not_blit_a_converted_present, vk_begin_case, gpu.desc.format = 63; gpu.which = BEGIN_PRESENT_READBACK)
BEGIN_IMAGE_TEST(does_not_read_back_a_diagnostic_image, read_rgba8, (void)0)
BEGIN_IMAGE_TEST(does_not_read_back_a_present, vk_begin_case, gpu.which = BEGIN_PRESENT_READBACK)
BEGIN_IMAGE_TEST(does_not_record_into_a_present_slot, vk_begin_case, gpu.which = BEGIN_PRESENT_SLOT)

static bool record_texture(uint64_t handle, uint64_t offset)
{
    nvn_tex_desc d = gpu.desc;
    d.offset = offset;
    return nvn_tex_layout(&d) && nvn_texture_record(handle, &d, NULL) && nvn_vk_image(&gpu.r, handle) && nvn_vk_flush(&gpu.r);
}

static void expect_command_failure(nvn_cmd command)
{
    gpu.command = command;
    expect_failed_begin(replay_command, 1);
    if (!t_stopped()) {
        CHECK_EQ(gpu.command_rc, RL_PENDING);
        CHECK_EQ(rl_common(&gpu.c)->pend.code, RL_EXIT_SOFTWARE);
    }
}

TEST(nvn_begin_failure_does_not_clear_a_gpu_buffer)
{
    if (!T_FIXTURE(begin_gpu_fixture(true)))
        return;
    expect_command_failure((nvn_cmd){ .op = NVN_CMD_CLEAR_BUFFER, .x = { 0, nvn_pool_gpu(POOL) + DATA, 4, 1 } });
}

TEST(nvn_begin_failure_does_not_update_a_uniform_buffer)
{
    if (!T_FIXTURE(begin_gpu_fixture(true)))
        return;
    expect_command_failure((nvn_cmd){ .op = NVN_CMD_UPDATE_UNIFORM_BUFFER,
                                       .x = { 0, nvn_pool_gpu(POOL) + DATA, 16, 0, 4, NVN_SNAP } });
}

TEST(nvn_begin_failure_does_not_copy_between_textures)
{
    if (!T_FIXTURE(begin_gpu_fixture(false)))
        return;
    CHECK(record_texture(SRC, 0x1000));
    CHECK(record_texture(DST, 0x3000));
    expect_command_failure((nvn_cmd){ .op = NVN_CMD_COPY_TEXTURE_TO_TEXTURE,
                                       .x = { 0, SRC, 0, NVN_SNAP, DST, 0, NVN_SNAP } });
}

TEST(nvn_begin_failure_does_not_copy_a_buffer_to_a_texture)
{
    if (!T_FIXTURE(begin_gpu_fixture(false)))
        return;
    CHECK(record_texture(DST, 0x3000));
    expect_command_failure((nvn_cmd){ .op = NVN_CMD_COPY_BUFFER_TO_TEXTURE,
                                       .x = { 0, nvn_pool_gpu(POOL) + DATA, DST, 0, NVN_SNAP } });
}

TEST(nvn_begin_failure_does_not_copy_a_texture_to_an_imported_buffer)
{
    if (!T_FIXTURE(begin_gpu_fixture(true)))
        return;
    CHECK(record_texture(SRC, 0x1000));
    expect_command_failure((nvn_cmd){ .op = NVN_CMD_COPY_TEXTURE_TO_BUFFER,
                                       .x = { 0, SRC, 0, NVN_SNAP, nvn_pool_gpu(POOL) + DATA } });
}

TEST(nvn_begin_failure_does_not_copy_a_texture_to_a_staging_buffer)
{
    if (!T_FIXTURE(begin_gpu_fixture(false)))
        return;
    CHECK(record_texture(SRC, 0x1000));
    expect_command_failure((nvn_cmd){ .op = NVN_CMD_COPY_TEXTURE_TO_BUFFER,
                                       .x = { 0, SRC, 0, NVN_SNAP, nvn_pool_gpu(POOL) + DATA, NVN_COPY_MIRROR_X } });
}
#endif
