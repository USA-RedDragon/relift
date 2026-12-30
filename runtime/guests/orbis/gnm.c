/** @file gnm.c
 * @brief CI direct graphics submission. Mesa d31140da src/amd/registers/gfx7.json
 * gives byte addresses; register numbers below are dword offsets.
 */
#include "compute.h"
#include "pm4_shadow.h"
#include "draw.h"
#include "orbis_int.h"
#include "vkdev.h"
#include "vkg_types.h"

bool rl_orbis_ci_require(void)
{
    static bool registered;
    if (!registered) {
        if (rl_vkdev_made())
            return false;
        rl_vkdev_require("Orbis CI graphics", RLVK_API_VERSION_1_2, RLVK_QUEUE_GRAPHICS_BIT, NULL, NULL);
        registered = true;
    }
    return true;
}

static const rl_orbis_graphics *shader(const rl_orbis_program *program, uint64_t addr, unsigned stage)
{
    uint32_t words[64];
    for (size_t i = 0; i < program->graphics_count; ++i) {
        const rl_orbis_graphics *s = program->graphics + i;
        if (s->stage == stage && s->source == addr && s->code_bytes && s->code_bytes <= sizeof words &&
            rl_orbis_guest_accessible(addr, s->code_bytes, RL_VM_R) && rl_orbis_read(addr, words, s->code_bytes) &&
            !memcmp(words, s->code, s->code_bytes))
            return s;
    }
    return NULL;
}

typedef struct ci_submit {
    const rl_orbis_program *program;
    uint32_t stride;
    unsigned compute_sets;
} ci_submit;

static bool compute_registers(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    ci_submit *state = p->cb.user;
    unsigned bit;
    if (k->header == 0xc0037602 && k->body[0] == 0x207)
        bit = 1;
    else if (k->header == 0xc0027602 && k->body[0] == 0x20c)
        bit = 2;
    else if (k->header == 0xc0027602 && k->body[0] == 0x212)
        bit = 4;
    else if (k->header == 0xc0077602 && k->body[0] == 0x240)
        bit = 8;
    else
        return rl_orbis_pm4_fail(p, k, "unsupported CI compute register packet %#x offset %#x", k->header, k->body[0]);
    state->compute_sets |= bit;
    return rl_orbis_pm4_set(p, RL_PM4_SH, 0x2c00 + k->body[0], k->body + 1, k->count - 1);
}

static bool compute_dimensions(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    uint32_t threads = rl_orbis_pm4_reg(p, 0x2e07);
    if (!threads || threads > 64 || rl_orbis_pm4_reg(p, 0x2e08) != 1 || rl_orbis_pm4_reg(p, 0x2e09) != 1)
        return rl_orbis_pm4_fail(p, k, "unsupported CI COMPUTE_NUM_THREAD dimensions");
    return true;
}

static bool compute(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_dispatch *d)
{
    const ci_submit *state = user;
    if (k->header != 0xc0031502 || d->initiator != 1 || d->x != 1 || d->y != 1 || d->z != 1)
        return rl_orbis_pm4_fail(p, k, "unsupported CI DISPATCH_DIRECT grid or initiator");
    if (state->compute_sets != 15)
        return rl_orbis_pm4_fail(p, k, "missing CI compute launch registers");
    if (!compute_dimensions(p, k))
        return false;
    uint32_t r2 = rl_orbis_pm4_reg(p, 0x2e13);
    if (r2 & 0x40)
        return rl_orbis_pm4_fail(p, k, "unsupported CI COMPUTE_PGM_RSRC2.TRAP_PRESENT");
    if (r2 & 0x7f006000u)
        return rl_orbis_pm4_fail(p, k, "unsupported CI COMPUTE_PGM_RSRC2.EXCP_EN");
    if ((r2 & ~0xff8000u) != 14 || rl_orbis_pm4_reg(p, 0x2e12) != 0x30041)
        return rl_orbis_pm4_fail(p, k, "unsupported CI COMPUTE_PGM_RSRC1/2");
    uint32_t hi = rl_orbis_pm4_reg(p, 0x2e41);
    uint64_t base = rl_orbis_pm4_reg(p, 0x2e40) | ((uint64_t)(hi & 65535) << 32);
    if (hi >> 16 != 16 || rl_orbis_pm4_reg(p, 0x2e42) != 64 || rl_orbis_pm4_reg(p, 0x2e43) != 0x77fac ||
        base % 16 || base > (UINT64_C(1) << 48) - 1024 || !rl_orbis_guest_accessible(base, 1024, RL_VM_RW) ||
        !rl_orbis_image_gpu_access(base, 1024, RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE))
        return rl_orbis_pm4_fail(p, k, "unsupported CI compute output descriptor or mapping");
    uint64_t pc = rl_orbis_pm4_reg(p, 0x2e0c) | ((uint64_t)rl_orbis_pm4_reg(p, 0x2e0d) << 32);
    if (pc >= (UINT64_C(1) << 40))
        return rl_orbis_pm4_fail(p, k, "unsupported CI compute shader address");
    pc <<= 8;
    const rl_orbis_program *program = state->program;
    for (size_t i = 0; i < program->kernel_count; ++i) {
        rl_orbis_compute kernel = program->kernels[i];
        uint32_t words[64];
        if (kernel.source != pc || !kernel.code_bytes || kernel.code_bytes > sizeof words ||
            !rl_orbis_guest_accessible(pc, kernel.code_bytes, RL_VM_R) ||
            !rl_orbis_image_gpu_access(pc, kernel.code_bytes, RL_ORBIS_PROT_GPU_READ) ||
            !rl_orbis_read(pc, words, kernel.code_bytes) || memcmp(words, kernel.code, kernel.code_bytes))
            continue;
        if (kernel.rsrc2 != r2)
            return rl_orbis_pm4_fail(p, k, "unsupported CI COMPUTE_PGM_RSRC2.LDS_SIZE");
        if (pc < base + 1024 && base < pc + kernel.code_bytes)
            return rl_orbis_pm4_fail(p, k, "CI compute shader overlaps output");
        kernel.base = base;
        return rl_orbis_ci_compute_dispatch(&kernel, p, k, d);
    }
    return rl_orbis_pm4_fail(p, k, "CI compute shader mismatch");
}

/** @brief AMD cikd.h PACKET3_INDEX_TYPE and gfx_7_2_enum.h VGT_INDEX_16. */
static bool index_type(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    ci_submit *state = p->cb.user;
    if (k->header != 0xc0002a00 || k->body[0] != 0)
        return rl_orbis_pm4_fail(p, k, "expected CI 16-bit little-endian indices");
    state->stride = 2;
    return true;
}

/** @brief Sea Islands tables 8.11 and 8.12. AMD CI AddrLib selects tile
 * index 8 for linear aligned. Zero S# selects normalized point and wrap.
 */
static bool texture_2d(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, rl_orbis_texture *texture)
{
    uint32_t base = rl_orbis_pm4_reg(p, 0x2c0c), size = rl_orbis_pm4_reg(p, 0x2c0e);
    uint32_t shape = rl_orbis_pm4_reg(p, 0x2c10), view = rl_orbis_pm4_reg(p, 0x2c0f);
    uint32_t wrap = rl_orbis_pm4_reg(p, 0x2c14), filter = rl_orbis_pm4_reg(p, 0x2c16);
    uint32_t width = 1 + (size & 0x3fff), height = 1 + ((size >> 14) & 0x3fff);
    uint32_t pitch = 1 + ((shape >> 13) & 0x3fff);
    if (!base || rl_orbis_pm4_reg(p, 0x2c0d) != (10u << 20) || (size >> 28) ||
        (view != 0x90800fac && view != 0x90800f2e) || (shape & 0xf8001fff) || pitch < width || pitch % 64)
        return rl_orbis_pm4_fail(p, k, "CI requires linear aligned 2D RGBA8 UNORM level zero");
    uint64_t addr = (uint64_t)base << 8;
    if (!rl_orbis_guest_accessible(addr, (uint64_t)pitch * height * 4, RL_VM_R))
        return rl_orbis_pm4_fail(p, k, "unreadable CI texture");
    *texture = (rl_orbis_texture){ .combined = true, .sampled_format = VK_FORMAT_R8G8B8A8_UNORM, .depth = 1,
        .remap = view != 0x90800fac, .selectors = view & 0xfff, .clamp_x = wrap & 7, .clamp_y = wrap >> 3,
        .mag_linear = filter != 0, .min_linear = filter != 0,
        .image = { .address = addr, .width = width, .height = height, .pitch = pitch * 4,
                   .bytes_per_pixel = 4, .storage_rows = height } };
    return true;
}

/** @brief Mesa gfx7.json DB_DEPTH_* and DB_Z_*; AMD ciaddrlib.cpp
 * assigns depth sample order, 1D thin to tile index 5.
 */
static bool depth_target(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, rl_orbis_pm4_draw *d)
{
    uint32_t ctrl = rl_orbis_pm4_reg(p, 0xa200);
    if (!ctrl)
        return true;
    uint32_t size = rl_orbis_pm4_reg(p, 0xa016), pitch = ((size & 2047) + 1) * 8;
    const rl_orbis_attachment *color = &d->color[0].image;
    uint32_t base = rl_orbis_pm4_reg(p, 0xa012);
    /** @brief Mesa gfx7.json DB_DEPTH_CONTROL: Z_ENABLE, Z_WRITE_ENABLE
     * and ZFUNC. CompareFrag values match VkCompareOp in order. */
    if (!(ctrl & 2) || (ctrl & ~0x76u))
        return rl_orbis_pm4_fail(p, k, "unsupported CI DB_DEPTH_CONTROL %#x", ctrl);
    if (rl_orbis_pm4_reg(p, 0xa00f) != 0x20 || rl_orbis_pm4_reg(p, 0xa010) != 0x500003)
        return rl_orbis_pm4_fail(p, k, "CI requires single-sample 1D D32");
    if (!base || base != rl_orbis_pm4_reg(p, 0xa014) || pitch < color->width ||
        (size >> 11) != color->height / 8 - 1 || rl_orbis_pm4_reg(p, 0xa017) != pitch * color->height / 64 - 1)
        return rl_orbis_pm4_fail(p, k, "unsupported CI depth base, size or slice");
    uint64_t address = (uint64_t)base << 8;
    if (!rl_orbis_guest_accessible(address, pitch * color->height * 4u, RL_VM_R | RL_VM_W))
        return rl_orbis_pm4_fail(p, k, "unmapped CI depth target");
    d->depth = (rl_orbis_depth){ .test = true, .write = (ctrl & 4) != 0, .compare = ctrl >> 4,
        .image = { .address = address, .width = color->width, .height = color->height, .pitch = pitch * 4,
                   .bytes_per_pixel = 4, .storage_rows = color->height, .mode = RL_ORBIS_CI_DEPTH_1D } };
    return true;
}

static bool input_alias(uint64_t base, uint64_t bytes, const rl_orbis_attachment *image)
{
    return base < image->address + (uint64_t)image->pitch * image->storage_rows && image->address < base + bytes;
}

static bool draw(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *input)
{
    ci_submit *state = user;
    const rl_orbis_program *program = state->program;
    rl_orbis_pm4_draw d = *input;
    if (!d.count || d.count % 3)
        return rl_orbis_pm4_fail(p, k, "CI requires nonempty triangle lists");
    if (k->header == 0xc0042700 && d.initiator == 0) {
        if (!state->stride)
            return rl_orbis_pm4_fail(p, k, "missing CI INDEX_TYPE");
        if (k->body[2] > 255)
            return rl_orbis_pm4_fail(p, k, "unsupported CI index high address bits");
        if (d.index_addr & 1)
            return rl_orbis_pm4_fail(p, k, "misaligned CI index address");
        if (d.count > d.index_max)
            return rl_orbis_pm4_fail(p, k, "CI index count exceeds MAX_SIZE");
        if (!rl_orbis_guest_accessible(d.index_addr, (uint64_t)d.count * state->stride, RL_VM_R))
            return rl_orbis_pm4_fail(p, k, "unreadable CI index range");
        d.index_stride = state->stride;
    } else if (k->header == 0xc0012d00 && d.initiator == 2) {
        state->stride = 0;
    } else {
        return rl_orbis_pm4_fail(p, k, "unsupported CI draw packet or source select");
    }
    static const struct { unsigned reg, value; } required[] = {
        {0xc242, 4}, {0xa08f, 15}, {0xa1c3, 4}, {0xa1c5, 9}, {0xa202, 0xcc0010},
        {0xa204, 1u << 19}, {0xa206, 0x43f}, {0xa31c, 0xea8}, {0x2c4a, 1}, {0xa113, 0x3f800000},
    };
    for (size_t i = 0; i < sizeof required / sizeof required[0]; ++i)
        if (rl_orbis_pm4_reg(p, required[i].reg) != required[i].value)
            return rl_orbis_pm4_fail(p, k, "unsupported CI register %#x", required[i].reg);
    /** @brief Mesa gfx7.json PA_SC_SCREEN_SCISSOR_TL/BR bound rasterization,
     * not storage. Require a full-target viewport, cross-checked against the slice. */
    uint32_t mask = rl_orbis_pm4_reg(p, 0xa08e);
    if (!mask || mask > 15)
        return rl_orbis_pm4_fail(p, k, "unsupported CI CB_TARGET_MASK %#x", mask);
    uint32_t scale[] = { rl_orbis_pm4_reg(p, 0xa10f), rl_orbis_pm4_reg(p, 0xa111) };
    float half[2];
    memcpy(half, scale, sizeof half);
    if (!(half[0] >= 0.5f && half[0] <= 8192 && half[1] >= 0.5f && half[1] <= 8192))
        return rl_orbis_pm4_fail(p, k, "unsupported CI viewport scale");
    uint32_t width = (uint32_t)(half[0] * 2), height = (uint32_t)(half[1] * 2);
    uint32_t tl = rl_orbis_pm4_reg(p, 0xa00c), br = rl_orbis_pm4_reg(p, 0xa00d);
    uint32_t left = tl & 0xffff, top = tl >> 16, right = br & 0xffff, bottom = br >> 16;
    if (left >= right || top >= bottom || right > width || bottom > height)
        return rl_orbis_pm4_fail(p, k, "unsupported CI screen scissor %#x..%#x", tl, br);
    uint32_t tiles = rl_orbis_pm4_reg(p, 0xa319);
    uint32_t pitch = (tiles + 1) * 8;
    if (tiles > 2047 || width > pitch || (height & 7) ||
        rl_orbis_pm4_reg(p, 0xa31a) != pitch * height / 64 - 1)
        return rl_orbis_pm4_fail(p, k, "unsupported CI linear pitch, scissor or slice");
    float extents[] = {width * 0.5f, height * 0.5f};
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t value = rl_orbis_pm4_reg(p, 0xa10f + i);
        if (memcmp(&value, &extents[i / 2], 4))
            return rl_orbis_pm4_fail(p, k, "unsupported CI viewport");
    }
    uint64_t addr = (uint64_t)rl_orbis_pm4_reg(p, 0xa318) << 8;
    if (!addr || !rl_orbis_guest_accessible(addr, pitch * height * 4u, RL_VM_R | RL_VM_W))
        return rl_orbis_pm4_fail(p, k, "unmapped CI target");
    const rl_orbis_graphics *vs = shader(program, (uint64_t)rl_orbis_pm4_reg(p, 0x2c48) << 8, 3);
    const rl_orbis_graphics *ps = shader(program, (uint64_t)rl_orbis_pm4_reg(p, 0x2c08) << 8, 1);
    if (!vs || !ps)
        return rl_orbis_pm4_fail(p, k, "CI %s absent from build-time catalog or modified", vs ? "PS" : "VS");
    rl_orbis_draw_programs pair = { .vertex = vs->spv, .vertex_bytes = vs->spv_bytes, .pixel = ps->spv,
                                    .pixel_bytes = ps->spv_bytes, .device = rl_vkdev() };
    uint32_t abi[2][36] = { 0 };
    uint64_t input_base = d.index_addr, input_bytes = (uint64_t)d.count * d.index_stride;
    if (rl_orbis_pm4_reg(p, 0x2c4b) != vs->user_sgprs << 1)
        return rl_orbis_pm4_fail(p, k, "CI VS user SGPR count or control");
    if (vs->user_sgprs) {
        uint32_t raw = rl_orbis_pm4_reg(p, 0x2c4c), desc = rl_orbis_pm4_reg(p, 0x2c4d);
        uint32_t records = rl_orbis_pm4_reg(p, 0x2c4e), format = rl_orbis_pm4_reg(p, 0x2c4f);
        uint64_t target = rl_orbis_pm4_reg(p, 0x2c50) | ((uint64_t)rl_orbis_pm4_reg(p, 0x2c51) << 32);
        if (vs->user_sgprs != 6 || vs->code_bytes < 16 || target != vs->source + vs->code_bytes - 16)
            return rl_orbis_pm4_fail(p, k, "CI fetch shader not linked at immutable target");
        if (d.index_stride || desc >> 16 != 16 || format != 0x77fac || (raw & 3) || d.count > records || d.count > UINT32_MAX / 16)
            return rl_orbis_pm4_fail(p, k, "CI fetch requires auto indices and linear XYZW float records");
        input_base = raw | ((uint64_t)(desc & 0xffff) << 32);
        pair.raw_bytes = d.count * 16;
        input_bytes = pair.raw_bytes;
        if (!rl_orbis_guest_accessible(input_base, pair.raw_bytes, RL_VM_R))
            return rl_orbis_pm4_fail(p, k, "unreadable CI vertex buffer");
        abi[0][34] = raw;
        abi[0][35] = desc & 0xffff;
        pair.abi = abi;
    }
    rl_orbis_texture texture;
    if (rl_orbis_pm4_reg(p, 0x2c0b) != ps->user_sgprs << 1 ||
        rl_orbis_pm4_reg(p, 0x2c0a) != (ps->user_sgprs ? 0x41u : 0u))
        return rl_orbis_pm4_fail(p, k, "unsupported CI PS resource registers");
    if (ps->user_sgprs) {
        if (!texture_2d(p, k, &texture))
            return false;
        pair.texture = &texture;
        pair.abi = abi;
    }
    d.instances = 1;
    d.primitive = RL_ORBIS_PRIM_TRIANGLES;
    /** @brief Mesa gfx7.json PA_SU_SC_MODE_CNTL and radeonsi si_state.c:
     * FACE is the inverse of front_ccw for this positive-height viewport. */
    uint32_t mode = rl_orbis_pm4_reg(p, 0xa205);
    d.raster = (rl_orbis_raster){ .cull_front = (mode & 1) != 0, .cull_back = (mode & 2) != 0,
                                    .clockwise = (mode & 4) != 0,
                                    .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = width,
                                    .height = height, .max_depth = 1, .left = left, .top = top,
                                    .right = right, .bottom = bottom };
    d.color[0] = (rl_orbis_color){ .write_mask = mask, .srgb = true, .swap_rb = true,
        .image = { .address = addr, .width = width, .height = height, .pitch = pitch * 4,
                   .bytes_per_pixel = 4, .storage_rows = height } };
    /** @brief Mesa gfx7.json CB_BLEND0_CONTROL: ONE plus ONE, shared alpha. */
    if (rl_orbis_pm4_reg(p, 0xa1e0)) {
        d.color[0].blend = true;
        d.color[0].rgb = d.color[0].alpha = (rl_orbis_equation){ .source = 1, .destination = 1 };
    }
    if (!depth_target(p, k, &d))
        return false;
    if (d.depth.test && (pair.texture || (input_bytes &&
        (input_alias(input_base, input_bytes, &d.color[0].image) || input_alias(input_base, input_bytes, &d.depth.image)))))
        return rl_orbis_pm4_fail(p, k, "unsupported CI depth draw with additional resources");
    return rl_orbis_draw_linear_ci(&pair, p, k, &d);
}

static bool registers(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (k->opcode == RL_PM4_SET_SH_REG && (k->header & 255) == 2)
        return compute_registers(p, k);
    rl_orbis_pm4_space space = k->opcode == RL_PM4_SET_SH_REG ? RL_PM4_SH :
                               k->opcode == RL_PM4_SET_CONTEXT_REG ? RL_PM4_CONTEXT : RL_PM4_UCONFIG;
    if (k->count < 2 || (k->header & 255) || k->body[0] >= p->profile->ranges[space].count)
        return rl_orbis_pm4_fail(p, k, "invalid CI register packet");
    unsigned first = p->profile->ranges[space].first + k->body[0];
    for (unsigned i = 1; i < k->count; ++i) {
        unsigned reg = first + i - 1;
        switch (reg) {
        case 0xa00f: case 0xa010: case 0xa012: case 0xa014: case 0xa016: case 0xa017: case 0xa200:
        case 0x2c0a: case 0x2c0b: case 0x2c0c: case 0x2c0d: case 0x2c0e: case 0x2c0f: case 0x2c10:
        case 0x2c4b: case 0x2c4c: case 0x2c4d: case 0x2c4e: case 0x2c4f: case 0x2c50: case 0x2c51:
        case 0x2c08: case 0x2c48: case 0x2c4a: case 0xc242: case 0xa00c: case 0xa00d: case 0xa08e: case 0xa08f:
        case 0xa10f: case 0xa110: case 0xa111: case 0xa112: case 0xa113: case 0xa1c3: case 0xa1c5:
        case 0xa202: case 0xa204: case 0xa206: case 0xa318: case 0xa319: case 0xa31a: case 0xa31c:
            continue;
        case 0xa205:
            if (k->body[i] & ~7u)
                return rl_orbis_pm4_fail(p, k, "unsupported CI PA_SU_SC_MODE_CNTL %#x", k->body[i]);
            continue;
        case 0xa1e0:
            if (k->body[i] && k->body[i] != 0x40000101)
                return rl_orbis_pm4_fail(p, k, "unsupported CI CB_BLEND0_CONTROL %#x", k->body[i]);
            continue;
        case 0x2c14:
            if ((k->body[i] & 7) > 2 || (k->body[i] >> 3) > 2)
                return rl_orbis_pm4_fail(p, k, "unsupported CI sampler address mode %#x", k->body[i]);
            continue;
        case 0x2c16:
            if (k->body[i] && k->body[i] != (5u << 20))
                return rl_orbis_pm4_fail(p, k, "unsupported CI sampler filter %#x", k->body[i]);
            continue;
        case 0xa011: case 0xa013: case 0xa015:
        case 0x2c11: case 0x2c12: case 0x2c13: case 0x2c15: case 0x2c17:
        case 0x2c09: case 0x2c49: case 0xa114:
        case 0xa31b: case 0xa31d:
            if (!k->body[i])
                continue;
            break;
        default: break;
        }
        return rl_orbis_pm4_fail(p, k, "unsupported CI register %#x value %#x", reg, k->body[i]);
    }
    return rl_orbis_pm4_set(p, space, first, k->body + 1, k->count - 1);
}

uint64_t rl_orbis_gnm_submit(const rl_orbis_program *program, rl_orbis_call *k)
{
    rl_shadow_stop(SH_UNKNOWN);
    uint64_t base;
    uint32_t bytes;
    if (!program || (uint32_t)k->a[0] != 1 || k->a[3] || k->a[4])
        rl_orbis_stop("orbis-gnm", "expected one direct command buffer without CCB");
    if (!rl_orbis_guest_accessible(k->a[1], sizeof base, RL_VM_R) || !rl_orbis_guest_accessible(k->a[2], sizeof bytes, RL_VM_R) ||
        !rl_orbis_read(k->a[1], &base, sizeof base) || !rl_orbis_read(k->a[2], &bytes, sizeof bytes))
        rl_orbis_stop("orbis-gnm", "unreadable submit array");
    if (!bytes || ((bytes | base) & 3) || !rl_orbis_guest_accessible(base, bytes, RL_VM_R))
        rl_orbis_stop("orbis-gnm", "expected one mapped direct command buffer without CCB");
    rl_orbis_pm4_profile profile = rl_orbis_pm4_gfx7;
    memset(profile.handlers, 0, sizeof profile.handlers);
    profile.handlers[RL_PM4_SET_SH_REG] = registers;
    profile.handlers[RL_PM4_DISPATCH_DIRECT] = rl_orbis_pm4_dispatch_direct;
    profile.handlers[RL_PM4_SET_CONTEXT_REG] = registers;
    profile.handlers[RL_PM4_SET_UCONFIG_REG] = registers;
    profile.handlers[RL_PM4_DRAW_INDEX_AUTO] = rl_orbis_pm4_draw_index_auto;
    profile.handlers[0x2a] = index_type;
    profile.handlers[RL_PM4_DRAW_INDEX_2] = rl_orbis_pm4_draw_index_2;
    ci_submit state = { .program = program };
    rl_orbis_pm4_callbacks cb = { .user = &state, .draw = draw, .dispatch = compute };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&profile, cb);
    if (!p)
        rl_orbis_stop("orbis-gnm", "cannot allocate CI register state");
    p->publish = rl_orbis_compute_publish;
    rl_orbis_pm4_submit(p, base, bytes / 4);
    rl_orbis_pm4_free(p);
    return 0;
}
