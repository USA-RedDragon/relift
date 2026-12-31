/** @file test_pix1_vk.c
 * @brief Authored, isolated PM4, compiler rows and guest allocation. */
#include "runner.h"
#ifdef RL_TEST_PIXVK
#include "pix1_vk.h"
#include "pix1_issue.h"
#include "surface_gfx10.h"
#include "compute.h"
#include "draw.h"
#include "vkdev.h"
#include <stdlib.h>
#include <time.h>

static const uint64_t base = UINT64_C(0x200010000);
static const uint32_t vertex[] = { 13 };
static const uint32_t packet_words[] = { 3, 2 };
static uint32_t vert[512], fragment[131072], meta[128];
static uint32_t seed[4096], seen[4096], data[64];
static rl_pix1_row row, candidate;
static rl_pix1_site sites[3];
static rl_pix1_use use;
static rl_pix1_span spans[4];
static rl_pix1_request request;
static rl_orbis_pm4 *p;
static rl_orbis_pm4_packet packet;
static rl_orbis_pm4_draw draw;
static rl_orbis_graphics vs;
static rl_orbis_program program;
static rl_pix1_inputs inputs;
static rl_ps_draw_owner owner;
static bool half_target, pair_depth;
static uint32_t zseed[4096], zseen[4096];

static size_t load(const char *file, uint32_t *dst, size_t bytes)
{
    const char *dir = getenv("PIXVK_DIR");
    char path[1024];
    if (!dir || snprintf(path, sizeof path, "%s/%s", dir, file) >= (int)sizeof path)
        return 0;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return 0;
    size_t n = fread(dst, 1, bytes, fp);
    bool ok = !ferror(fp) && feof(fp) && n % 4 == 0;
    fclose(fp);
    return ok ? n / 4 : 0;
}

static bool read_code(uint64_t addr, void *dst, size_t size)
{
    if (addr != 0x20000 || size != sizeof vertex)
        return false;
    memcpy(dst, vertex, size);
    return true;
}

static bool prepare(bool texture)
{
    uint32_t addr = pair_depth ? 2 : half_target ? 0x402 : 0x302;
    uint32_t end = half_target ? 0x200030 : 0x400040;
    uint32_t sx = half_target ? 0x41c00000 : 0x42000000;
    uint32_t sy = half_target ? 0x41800000 : 0x42000000;
    size_t n = load(pair_depth ? "depth.meta" : half_target ? "position.meta" : texture ? "material.meta" : "column.meta", meta, sizeof meta);
    size_t fs = load(pair_depth ? "depth.spv" : half_target ? "position.spv" : texture ? "material.spv" : "column.spv", fragment, sizeof fragment);
    size_t v = load("triangle.spv", vert, sizeof vert);
    if (!fs || !v || n < 7 || meta[0] != (texture ? 3u : 2u) || meta[1] != (texture ? 7u : 3u) ||
        meta[2] != (unsigned)!half_target || meta[3] != (texture ? 2u : 0u) || meta[4] != 8 ||
        meta[5] != (half_target ? 0u : texture ? 3u : 1u) || meta[6] != (unsigned)texture ||
        n <= 7 + meta[5] * 4 + meta[6] * 6)
        return false;
    size_t pos = 7;
    for (unsigned i = 0; i < meta[5]; i++, pos += 4)
        sites[i] = (rl_pix1_site){ .id = meta[pos], .kind = meta[pos + 1], .node = meta[pos + 2], .dwords = meta[pos + 3] };
    if (texture) {
        use = (rl_pix1_use){ meta[pos], meta[pos + 1], meta[pos + 2], meta[pos + 3], meta[pos + 4], meta[pos + 5] };
        pos += 6;
    }
    row = (rl_pix1_row){
        .key = { .stage = 1, .original = { meta + pos, n - pos }, .sh_count = 4, .context_count = 6,
            .sh = { { 8, 0 }, { 9, 0 }, { 10, 0xC0000 }, { 11, meta[0] * 2 } },
            .context = { { 0x1B3, addr }, { 0x1B4, addr }, { 0x1B6, 0 }, { 0x1B8, 0 }, { 0x1C4, pair_depth }, { 0x1C5, 4 } },
            .user_mask = meta[1], .controls = { meta[0], 0, addr, 4, 15, 64, 0xC0000 },
            .layout_version = 1, .limits = { meta[2], meta[3], meta[4] } },
        .requirements = { .shader_mask = 15, .sites = sites, .site_count = meta[5],
            .uses = texture ? &use : NULL, .use_count = meta[6] }, .fragment = { fragment, fs }
    };
    candidate = row;
    spans[0] = (rl_pix1_span){ 0x10000, (n - pos) * 4, 1, 0 };
    spans[1] = (rl_pix1_span){ 0x20000, sizeof vertex, 2, 0 };
    spans[2] = (rl_pix1_span){ 0x30000, texture ? 48 : sizeof data, 3, 0 };
    spans[3] = (rl_pix1_span){ 0x50000, 256, 5, 0 };
    request = (rl_pix1_request){ .pin = &row, .rows = &candidate, .count = 1, .bytes = sizeof candidate,
        .code = row.key.original, .inputs = spans, .input_count = half_target ? 2 : texture ? 4 : 3,
        .target = { base, sizeof seed, 4, 0 }, .proof = RL_PIX1_REQUIRED };
    if (pair_depth) {
        request.depth = (rl_pix1_span){ base + sizeof seed, sizeof zseed / 2, 4, sizeof seed };
        request.proof |= RL_PIX1_NO_DISCARD;
    }
    vs = (rl_orbis_graphics){ .stage = 3, .code = vertex, .code_bytes = sizeof vertex, .spv = vert,
        .spv_bytes = v * 4, .wave_size = 64, .requirements = 0x100, .rsrc1_mode = 0xC0000 };
    program = (rl_orbis_program){ .gfx10 = true, .graphics = &vs, .graphics_count = 1 };
    p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    if (!p)
        return false;
    p->read = read_code;
    const rl_pix1_reg regs[] = {
        { 0x2C08, 0x100 }, { 0x2C0A, 0xC0000 }, { 0x2C0B, meta[0] * 2 }, { 0x2C0C, 0x30000 },
        { 0x2C48, 0x200 }, { 0x2C4A, 0xC0000 }, { 0xC242, 4 }, { 0xC24D, 1 },
        { 0xA007, pair_depth ? (31 << 16) | 47 : 0 }, { 0xA010, pair_depth ? 3 : 0 },
        { 0xA012, (uint32_t)(request.depth.address >> 8) }, { 0xA014, (uint32_t)(request.depth.address >> 8) },
        { 0xA200, pair_depth ? 0x76 : 0 }, { 0xA203, pair_depth }, { 0xA1C4, pair_depth },
        { 0xA00D, end }, { 0xA082, end }, { 0xA091, end },
        { 0xA08E, 15 }, { 0xA08F, 15 }, { 0xA1B1, 0x80 }, { 0xA1B3, addr }, { 0xA1B4, addr },
        { 0xA1C3, 4 }, { 0xA1C5, 4 }, { 0xA202, 0xCC0010 }, { 0xA204, 0x80000 }, { 0xA206, 63 },
        { 0xA10F, sx }, { 0xA110, sx }, { 0xA111, sy }, { 0xA112, sy },
        { 0xA113, 0x3F800000 }, { 0xA318, (uint32_t)(base >> 8) }, { 0xA31C, half_target ? 0x730 : 0x8028 },
        { 0xA3B0, half_target ? (47 << 14) | 31 : (63 << 14) | 63 }, { 0xA3B8, 1 << 24 },
    };
    for (unsigned i = RL_PM4_SH; i < RL_PM4_SPACES; i++)
        memset(p->written[i], 1, p->profile->ranges[i].count);
    for (size_t i = 0; i < sizeof regs / sizeof *regs; i++) {
        uint32_t reg = regs[i].index;
        rl_orbis_pm4_space space = reg < 0xA000 ? RL_PM4_SH : reg < 0xC000 ? RL_PM4_CONTEXT : RL_PM4_UCONFIG;
        if (!rl_orbis_pm4_set(p, space, reg, &regs[i].value, 1))
            return false;
    }
    packet = (rl_orbis_pm4_packet){ .addr = 0x80000, .header = 0xC0012D00, .opcode = RL_PM4_DRAW_INDEX_AUTO,
        .count = 2, .body = packet_words };
    draw = (rl_orbis_pm4_draw){ .addr = packet.addr, .opcode = packet.opcode, .count = 3, .initiator = 2 };
    if (!p->profile->prepare_draw(p, &packet, &draw))
        return false;
    inputs = (rl_pix1_inputs){ .required = meta[1], .source = { .users = { 0x30000 }, .written = meta[1],
        .range_capacity = meta[2], .slot_capacity = meta[3], .use_count = meta[6], .range_count = meta[2],
        .pair_count = meta[6], .max_storage_bytes = UINT32_MAX }, .ranges = { { 0x30000, spans[2].bytes, 1, data } } };
    for (unsigned i = 0; i < 64; i++)
        data[i] = i % 2 ? 0x3c000000 : 0x00003c00;
    if (texture) {
        rl_pix1_pair *pair = &inputs.pairs[0];
        *pair = (rl_pix1_pair){ .use_id = 1, .view = 7, .version = 11,
            .image = { 0x500, 56u << 20, 0x80000000, 0x90000fac }, .sampler = { 0x08000092 } };
        memcpy(data, pair->image, sizeof pair->image);
        memcpy(data + 8, pair->sampler, sizeof pair->sampler);
    }
    return true;
}

static bool memory(void)
{
    rl_orbis_set_bits(34);
    if (rl_orbis_init_ps5_space(NULL, false, 0))
        return false;
    uint64_t io = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    uint32_t rights = RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    if (!io || rl_orbis_direct_allocate(65536, 131072, 65536, 65536, 12, io) ||
        !rl_orbis_write(io, &base, sizeof base) ||
        rl_orbis_direct_map2_inferred(io, pair_depth ? 2 * RL_ORBIS_PAGE : RL_ORBIS_PAGE, rights, RL_ORBIS_MAP_FIXED, 65536, RL_ORBIS_PAGE))
        return false;
    for (unsigned i = 0; i < 4096; i++)
        seed[i] = 0x65430000 | i;
    if (!rl_orbis_agc_write(base, seed, sizeof seed))
        return false;
    if (pair_depth) {
        for (unsigned i = 0; i < 4096; ++i)
            zseed[i] = 0x3d000000 | i;
        if (!rl_orbis_agc_write(base + sizeof seed, zseed, sizeof zseed))
            return false;
    }
    uint32_t before = seed[0];
    seed[0] ^= 8;
    if (rl_orbis_draw_publish(base, (const uint8_t *)&before, (const uint8_t *)seed, 4, false))
        return false;
    rl_orbis_versions_enable(true);
    return true;
}

static bool unchanged(void)
{
    return rl_orbis_agc_read(base, seen, sizeof seen) && !memcmp(seed, seen, sizeof seed) &&
           (!pair_depth || (rl_orbis_agc_read(base + sizeof seed, zseen, sizeof zseen) && !memcmp(zseed, zseen, sizeof zseed)));
}

static bool witness(void)
{
    if (!rl_ps_versions_lock())
        return false;
    rl_ps_draw_range ranges[] = { { base, sizeof seed, true }, { base + sizeof seed, sizeof zseed / 2, true } };
    const char *why = rl_ps_draw_own_locked(&owner, ranges, pair_depth ? 2 : 1);
    rl_ps_versions_unlock();
    return !why;
}

#ifndef RL_ORBIS_PIX1_DIAGNOSTIC
TEST(orbis_pixvk_off)
{
    CHECK(prepare(false) && memory() && witness());
    for (unsigned i = 0; i <= 7; i++) {
        clock_t start = clock();
        unsigned misses = 0;
        for (unsigned j = 0; j < 4096; j++) {
            rl_orbis_graphics_pair pair;
            const char *reason = rl_orbis_graphics_select_draw(&program, p, draw.primitive, &pair);
            misses += reason && !pair.diagnostic_pixel && pair.diagnostic_vertex == &vs;
        }
        clock_t end = clock();
        CHECK(start != (clock_t)-1 && end > start && misses == 4096 && unchanged());
        if (i)
            fprintf(stderr, "PIXVK_CPU off-miss %u %.3f\n", i, (double)(end - start) * 1e9 / CLOCKS_PER_SEC / 4096);
    }
    rl_orbis_pm4_free(p);
}
#else
void orbis_ci_test_device(const rlvk_dev *v);
static atomic_bool cancelled;
static const rlvk_dev *real;
static rlvk_dev device;
static unsigned submits, waits, invalidations, flushes;
static bool changed, current_before_loss;
static enum {
    CLEAN, MISSING, CANCEL, STALE, WAIT_FAIL, LOSS, FAULT_READ, COLOR_READ, FLUSH, SUBMIT,
    TICKET, VIEW, LIMIT, NO_COLOR, EXTRA_COLOR, DEPTH, BACKING, Z_STALE,
} injection;

static rlvk_result RLVK_CALL wait_for_draw(rlvk_handle d, uint32_t n, const rlvk_handle *fences,
                                           uint32_t all, uint64_t timeout)
{
    waits++;
    rl_vkdev_guest_queue_lock();
    rl_vkdev_guest_queue_unlock();
    if (injection == STALE) {
        changed = rl_orbis_agc_write(base + sizeof seed - 4, &seed[4095], 4) &&
                  !rl_orbis_unchanged(base, sizeof seed, owner.ranges[0].token);
    }
    if (injection == Z_STALE) {
        uint64_t addr = base + sizeof seed;
        changed = rl_orbis_agc_write(addr + sizeof zseed / 2 - 4, &zseed[2047], 4) &&
                  !rl_orbis_unchanged(addr, sizeof zseed / 2, owner.ranges[1].token);
    }
    if (injection == CANCEL)
        atomic_store(&cancelled, true);
    rlvk_result result = real->checked_WaitForFences(d, n, fences, all, timeout);
    if (!result && injection == WAIT_FAIL)
        return 2;
    if (!result && injection == LOSS) {
        current_before_loss = rl_orbis_unchanged(base, sizeof seed, owner.ranges[0].token);
        return RLVK_ERROR_DEVICE_LOST;
    }
    return result;
}

static rlvk_result RLVK_CALL submit_draw(rlvk_handle queue, uint32_t count, const rlvk_submit_info *info, rlvk_handle fence)
{
    submits++;
    if (injection == SUBMIT)
        return RLVK_ERROR_OUT_OF_HOST_MEMORY;
    return real->checked_QueueSubmit(queue, count, info, fence);
}

static rlvk_result RLVK_CALL invalidate(rlvk_handle d, uint32_t n, const rlvk_mapped_memory_range *ranges)
{
    invalidations++;
    if ((injection == FAULT_READ && invalidations == 1) || (injection == COLOR_READ && invalidations == 2))
        return RLVK_ERROR_OUT_OF_HOST_MEMORY;
    return real->vkInvalidateMappedMemoryRanges(d, n, ranges);
}

static rlvk_result RLVK_CALL flush_upload(rlvk_handle d, uint32_t n, const rlvk_mapped_memory_range *ranges)
{
    flushes++;
    return injection == FLUSH ? RLVK_ERROR_OUT_OF_HOST_MEMORY : real->vkFlushMappedMemoryRanges(d, n, ranges);
}

static bool fixture(bool texture)
{
    if (!prepare(texture) || !memory() || !witness() || !unchanged() || !rl_orbis_compute_require() || !rl_orbis_draw_require())
        return false;
    real = rl_vkdev();
    if (!real || !strstr(real->name, "llvmpipe"))
        return false;
    fprintf(stderr, "PIXVK_DEVICE %s\n", real->name);
    device = *real;
    for (unsigned i = 0; i < device.mem.memoryTypeCount; i++)
        device.mem.memoryTypes[i].propertyFlags &= ~RLVK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    device.checked_WaitForFences = wait_for_draw;
    device.checked_QueueSubmit = submit_draw;
    device.vkInvalidateMappedMemoryRanges = invalidate;
    device.vkFlushMappedMemoryRanges = flush_upload;
    orbis_ci_test_device(&device);
    return true;
}

static const char *run(void)
{
    request.ticket++;
    rl_pix1_link link;
    /** @brief Exercise the authored D32 leaf in isolation. Ordinary selection
     * refuses this fixture, as checked separately by orbis_pix1_z_precedence. */
    const char *why = pair_depth ? rl_pix1_match(p, &packet, &draw, &vs, &request, &link) :
                                   rl_orbis_graphics_pix1(&program, p, &packet, &draw, &request, &link);
    if (why)
        return why;
    if (injection == BACKING) {
        draw.color[0].format = RL_ORBIS_RGBA8;
        draw.color[0].image.bytes_per_pixel = 4;
    }
    inputs.ticket = link.ticket + (injection == TICKET);
    if (injection == LIMIT)
        inputs.source.max_storage_bytes = 8;
    rl_pix1_row bad = row;
    if (injection == NO_COLOR || injection == EXTRA_COLOR || injection == DEPTH) {
        if (injection == DEPTH)
            bad.key.context[4].value = 1;
        else
            bad.key.controls.colour = injection == NO_COLOR ? 0 : 0x44;
        link.row = &bad;
    }
    static const uint8_t texels[256] = { 255, 0, 0, 255 };
    rl_pix1_fixture f = { .link = &link, .inputs = &inputs, .owner = &owner, .draw = &draw, .cancelled = &cancelled,
        .copies = { { 7, injection == VIEW ? 12 : 11, texels, 4, 1, 1 } } };
    why = rl_pix1_vk(&f);
    if (why) {
        const char *second = rl_pix1_vk(&f);
        if (!second || strcmp(second, "PIX1 consumed"))
            return "PIX1 retry";
    }
    return why;
}

static bool exact(bool material)
{
    if (!rl_orbis_agc_read(base, seen, sizeof seen))
        return false;
    for (unsigned y = 0; y < 64; y++) {
        for (unsigned x = 0; x < 64; x++) {
            unsigned i = 64 * y + x;
            uint32_t color = material ? 0xff0000ff : x % 2 ? 0xff00ff00 : 0x00ff00ff;
            if (seen[i] != (x + y < 63 ? color : seed[i]))
                return false;
        }
    }
    return true;
}

static void success(bool texture)
{
    CHECK(fixture(texture));
    unsigned repeats = texture ? 1 : 8;
    for (unsigned i = 0; i < repeats; i++) {
        if (i)
            CHECK(rl_orbis_agc_write(base, seed, sizeof seed) && witness());
        clock_t start = clock();
        const char *why = run();
        clock_t end = clock();
        if (why)
            fprintf(stderr, "PIXVK_STOP %s\n", why);
        CHECK(!why && exact(texture));
        CHECK(submits == i + 1 && waits == submits && invalidations == 2 * submits && flushes >= 4 * submits);
        CHECK(start != (clock_t)-1 && end > start);
        if (i)
            fprintf(stderr, "PIXVK_CPU on-commit %u %.3f\n", i, (double)(end - start) * 1e9 / CLOCKS_PER_SEC);
    }
    fprintf(stderr, "PIXVK_EXACT %s 4096\n", texture ? "material" : "column");
    orbis_ci_test_device(NULL);
    rl_orbis_pm4_free(p);
}

static void failure(bool texture, const char *expected, unsigned queues, unsigned fences, unsigned reads)
{
    CHECK(fixture(texture));
    if (injection == MISSING) {
        if (texture)
            data[11] ^= 1;
        else
            spans[2].bytes = inputs.ranges[0].bytes = 62 * 4;
    }
    const char *why = run();
    bool intact = unchanged();
    fprintf(stderr, "PIXVK_CASE %s submits=%u waits=%u reads=%u intact=%d\n",
            why ? why : "published", submits, waits, invalidations, intact);
    bool fault_blocked = injection != MISSING || (why && !strcmp(why, expected) && intact);
    CHECK(fault_blocked);
    bool both_untouched = injection != Z_STALE || intact;
    CHECK(both_untouched);
    CHECK(why && !strcmp(why, expected) && intact);
    CHECK(submits == queues && waits == fences && invalidations == reads);
    CHECK(changed == (injection == STALE || injection == Z_STALE));
    CHECK(rl_vkdev_lost() == (injection == LOSS));
    if (injection == LOSS) {
        CHECK(current_before_loss);
        CHECK(!rl_orbis_unchanged(base, sizeof seed, owner.ranges[0].token));
    } else if (injection != STALE) {
        CHECK(rl_orbis_unchanged(base, sizeof seed, owner.ranges[0].token));
    }
    if (injection == WAIT_FAIL)
        rl_vkdev_reap();
    orbis_ci_test_device(NULL);
    rl_orbis_pm4_free(p);
}

#ifdef RL_ORBIS_TEST_PIX1_INPUTSET
#include "pix1_issue_test.h"
#endif

#include "pix1_limits_test.h"

TEST(orbis_pixvk_column) { success(false); }
TEST(orbis_pixvk_material) { success(true); }
TEST(orbis_pixvk_late_fault) { injection = MISSING; failure(false, "PIX1 fragment fault", 1, 1, 1); }
TEST(orbis_pixvk_missing_tuple) { injection = MISSING; failure(true, "PIX1 fragment fault", 1, 1, 1); }
TEST(orbis_pixvk_cancel) { injection = CANCEL; failure(false, "PIX1 cancelled", 1, 1, 2); }
TEST(orbis_pixvk_stale) { injection = STALE; failure(false, "PIX1 stale version", 1, 1, 2); }
TEST(orbis_pixvk_wait) { injection = WAIT_FAIL; failure(false, "PIX1 fence", 1, 1, 0); }
TEST(orbis_pixvk_lost) { injection = LOSS; failure(false, "PIX1 device lost", 1, 1, 0); }
TEST(orbis_pixvk_fault_read) { injection = FAULT_READ; failure(false, "PIX1 fault invalidate", 1, 1, 1); }
TEST(orbis_pixvk_color_read) { injection = COLOR_READ; failure(false, "PIX1 color invalidate", 1, 1, 2); }
TEST(orbis_pixvk_flush) { injection = FLUSH; failure(false, "PIX1 flush", 0, 0, 0); }
TEST(orbis_pixvk_submit) { injection = SUBMIT; failure(false, "PIX1 submit", 1, 0, 0); }
TEST(orbis_pixvk_ticket) { injection = TICKET; failure(false, "PIX1 input ticket", 0, 0, 0); }
TEST(orbis_pixvk_view) { injection = VIEW; failure(true, "PIX1 RGBA8 copy", 0, 0, 0); }
TEST(orbis_pixvk_limit) { injection = LIMIT; failure(false, "PIX1 maxStorageBufferRange", 0, 0, 0); }
TEST(orbis_pixvk_zero) { injection = NO_COLOR; failure(false, "PIX1 color_format", 0, 0, 0); }
TEST(orbis_pixvk_mrt) { injection = EXTRA_COLOR; failure(false, "PIX1 color_format", 0, 0, 0); }
TEST(orbis_pixvk_depth) { injection = DEPTH; failure(false, "PIX1 depth_format", 0, 0, 0); }

TEST(orbis_pix1_z_precedence)
{
    pair_depth = half_target = true;
    CHECK(prepare(false));
    request.ticket = 1;
    CHECK(rl_orbis_pm4_reg(p, 0xA1C4) == 1);
    rl_orbis_graphics_pair pair;
    const char *why = rl_orbis_graphics_select_draw(&program, p, draw.primitive, &pair);
    static const char prefix[] = "SPI_SHADER_Z_FORMAT; no AOT code match: pixel;";
    CHECK(why && !strncmp(why, prefix, sizeof prefix - 1));
    CHECK(!pair.diagnostic_pixel && pair.diagnostic_vertex == &vs);
    rl_pix1_link link = { .ticket = 49 };
    why = rl_orbis_graphics_pix1(&program, p, &packet, &draw, &request, &link);
    CHECK(why && !strcmp(why, "PIX1 ordinary refusal"));
    CHECK(link.ticket == 49 && !link.row && !submits && !waits);
    rl_orbis_pm4_free(p);
}

TEST(orbis_pixvk_d32_pixels)
{
    pair_depth = half_target = true;
    CHECK(fixture(false));
    CHECK(draw.depth.image.pitch == 256 && draw.depth.compare == 7);
    const char *why = run();
    if (why)
        fprintf(stderr, "PIXD32_STOP %s\n", why);
    CHECK(!why && submits == 1 && waits == 1 && invalidations == 2);
    CHECK(rl_orbis_agc_read(base, seen, sizeof seen));
    CHECK(rl_orbis_agc_read(base + sizeof seed, zseen, sizeof zseen));
    unsigned covered = 0;
    for (unsigned i = 0; i < 4096; ++i) {
        unsigned x = i % 64, y = i / 64;
        bool hit = x < 48 && y < 32 && 2 * (2 * x + 1) + 3 * (2 * y + 1) <= 190;
        CHECK(zseen[i] == (hit ? 0x3e800000 : zseed[i]));
        if (y < 32) {
            CHECK(seen[2 * i] == (hit ? 0x3c003800 : seed[2 * i]));
            CHECK(seen[2 * i + 1] == (hit ? 0x34000000 : seed[2 * i + 1]));
            covered += hit;
        }
    }
    CHECK(covered == 752);
    CHECK(!rl_orbis_unchanged(base, sizeof seed, owner.ranges[0].token));
    CHECK(!rl_orbis_unchanged(base + sizeof seed, sizeof zseed / 2, owner.ranges[1].token));
    fprintf(stderr, "PIXVK_EXACT d32 %u color=%zu depth=%zu\n", covered, sizeof seen, sizeof zseen);
    orbis_ci_test_device(NULL);
    rl_orbis_pm4_free(p);
}

TEST(orbis_pixvk_d32_stale)
{
    pair_depth = half_target = true;
    injection = Z_STALE;
    failure(false, "PIX1 stale version", 1, 1, 2);
}

TEST(orbis_pixvk_d32_color_stale)
{
    pair_depth = half_target = true;
    injection = STALE;
    failure(false, "PIX1 stale version", 1, 1, 2);
    CHECK(rl_orbis_unchanged(base + sizeof seed, sizeof zseed / 2, owner.ranges[1].token));
}

TEST(orbis_pixvk_d32_read)
{
    pair_depth = half_target = true;
    injection = COLOR_READ;
    failure(false, "PIX1 color invalidate", 1, 1, 2);
}

TEST(orbis_pixvk_d32_cancel)
{
    pair_depth = half_target = true;
    injection = CANCEL;
    failure(false, "PIX1 cancelled", 1, 1, 2);
}

static bool pair_stop(const char *expected)
{
    const char *why = run();
    if (!why || strcmp(why, expected)) {
        fprintf(stderr, "PIXD32 expected=%s actual=%s\n", expected, why ? why : "published");
        return false;
    }
    return !submits && unchanged() && rl_orbis_unchanged(base, sizeof seed, owner.ranges[0].token) &&
           rl_orbis_unchanged(base + sizeof seed, sizeof zseed / 2, owner.ranges[1].token);
}

TEST(orbis_pixvk_d32_refusals)
{
    pair_depth = half_target = true;
    CHECK(fixture(false));
    size_t mode = 5;
    while (mode < row.fragment.count) {
        unsigned n = fragment[mode] >> 16;
        CHECK(n && n <= row.fragment.count - mode);
        if ((fragment[mode] & 65535) == 16 && n == 3 && fragment[mode + 2] == 12)
            break;
        mode += n;
    }
    CHECK(mode < row.fragment.count);
    fragment[mode + 2] = 9;
    CHECK(pair_stop("PIX1 depth early or discard"));
    fragment[mode + 2] = 7;
    CHECK(pair_stop("PIX1 depth module"));
    fragment[mode + 2] = 12;
    draw.depth.image.bytes_per_pixel = 2;
    CHECK(pair_stop("PIX1 depth extent"));
    draw.depth.image.bytes_per_pixel = 4;
    draw.depth.stencil_test = true;
    CHECK(pair_stop("PIX1 depth stencil"));
    draw.depth.stencil_test = false;
    draw.depth.image.mode = RL_ORBIS_64KB_Z_X;
    CHECK(pair_stop("PIX1 tiled depth"));
    draw.depth.image.mode = 0;
    draw.depth.htile.pitch = 32768;
    CHECK(pair_stop("PIX1 depth metadata"));
    draw.depth.htile.pitch = 0;
    draw.depth.compare = 2;
    CHECK(pair_stop("PIX1 depth compare"));
    draw.depth.compare = 7;
    draw.depth.write = false;
    CHECK(pair_stop("PIX1 depth write"));
    draw.depth.write = true;
    request.depth.offset--;
    CHECK(pair_stop("PIX1 depth alias"));
    request.depth.offset++;
    request.depth.bytes--;
    CHECK(pair_stop("PIX1 depth extent"));
    request.depth.bytes++;
    request.proof ^= RL_PIX1_NO_DISCARD;
    CHECK(pair_stop("PIX1 depth discard"));
    request.proof ^= RL_PIX1_NO_DISCARD;
    owner.count = 1;
    CHECK(pair_stop("PIX1 missing target"));
    owner.count = 2;
    const uint32_t state[] = { 0x11, 0x41, 0x1001 };
    for (size_t i = 0; i < sizeof state / sizeof *state; ++i) {
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA203, &state[i], 1));
        CHECK(pair_stop("PIX1 depth early or discard"));
    }
    orbis_ci_test_device(NULL);
    rl_orbis_pm4_free(p);
}

TEST(orbis_pixvk_half_pixels)
{
    half_target = true;
    CHECK(fixture(false));
    CHECK(draw.color[0].format == RL_ORBIS_RGBA16F && draw.color[0].image.pitch == 512);
    const char *why = run();
    if (why)
        fprintf(stderr, "PIXF16_STOP %s\n", why);
    bool published_half = !why;
    CHECK(published_half);
    CHECK(submits == 1 && waits == 1 && invalidations == 2);
    CHECK(rl_orbis_agc_read(base, seen, sizeof seen));
    /** @brief Upper edge in NDC is 0.984375. At pixel centers the triangle
     * satisfies 2(2x + 1) + 3(2y + 1) < 190.5. Each row ends in 128 pad bytes. */
    unsigned covered = 0;
    for (unsigned y = 0; y < 32; y++) {
        for (unsigned x = 0; x < 64; x++) {
            unsigned i = 128 * y + 2 * x;
            if (x < 48 && 2 * (2 * x + 1) + 3 * (2 * y + 1) <= 190) {
                CHECK(seen[i] == 0x80003800 && seen[i + 1] == 0x7e357c00);
                covered++;
            } else {
                CHECK(seen[i] == seed[i] && seen[i + 1] == seed[i + 1]);
            }
        }
    }
    CHECK(covered == 752);
    fprintf(stderr, "PIXVK_EXACT half %u bytes=%zu\n", covered, sizeof seen);
    orbis_ci_test_device(NULL);
    rl_orbis_pm4_free(p);
}

TEST(orbis_pixvk_half_version)
{
    half_target = true;
    injection = STALE;
    failure(false, "PIX1 stale version", 1, 1, 2);
}

TEST(orbis_pixvk_half_backing)
{
    half_target = true;
    injection = BACKING;
    failure(false, "PIX1 backing format", 0, 0, 0);
}
#endif
#endif
