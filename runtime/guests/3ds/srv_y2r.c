#include "ctrsvc.h"
#include "services.h"

#include <stdlib.h>
#include <string.h>

static const uint32_t presets[][4] = {
    { 0x01660100u, 0x005800B6u, 0xE99101C5u, 0xE3A510EEu },
    { 0x01930100u, 0x002F0077u, 0xE6CD01DBu, 0xE2AF0A7Cu },
    { 0x0198012Au, 0x006400D0u, 0xE4220204u, 0xDD6510F2u },
    { 0x01CA012Au, 0x00360088u, 0xE0FC021Cu, 0xDBDF099Cu },
};

static const uint32_t invalid_enum = 0xE0E053EDu;

static const uint8_t format_counts[] = { 5, 4, 4, 2 };

static int format_register(ctr_call *k)
{
    unsigned reg = (k->r.id - 1u) / 2u;
    unsigned mask = 1u << reg;
    if (k->r.id & 1u) {
        if (k->cmd[1] >= format_counts[reg])
            return ctr_unsupported(k, "undocumented selector 0x%08x", k->cmd[1]);
        ctr_p.y2r_done = 0;
        ctr_p.y2r_formats[reg] = (uint8_t)k->cmd[1];
        ctr_p.y2r_format_written |= (uint8_t)mask;
        return ctr_reply(k, CTR_OK, 1);
    }
    if (!(ctr_p.y2r_format_written & mask))
        return ctr_unsupported(k, "format register has not been configured");
    k->cmd[2] = ctr_p.y2r_formats[reg];
    return ctr_reply(k, CTR_OK, 2);
}

static int geometry_register(ctr_call *k)
{
    uint32_t id = k->r.id;
    bool alpha = id >= 0x0022, width = id <= 0x001B;
    uint16_t *reg = alpha ? &ctr_p.y2r_alpha : width ? &ctr_p.y2r_width : &ctr_p.y2r_lines;
    if (k->r.normal) {
        uint32_t value = k->cmd[1];
        if (alpha) {
            if (value > UINT8_MAX)
                return ctr_unsupported(k, "alpha outside the supported eight-bit range");
            ctr_p.y2r_alpha_written = true;
        } else {
            if (value > UINT16_MAX)
                return ctr_unsupported(k, "dimension with nonzero upper bits");
            if (!value || value > 1024 || (width && value % 8))
                return ctr_reply(k, 0xE0E053FDu, 1);
            if (!width && value == 1024)
                return ctr_unsupported(k, "1024-line hardware register behavior");
        }
        ctr_p.y2r_done = 0;
        *reg = (uint16_t)value;
        return ctr_reply(k, CTR_OK, 1);
    }
    if (alpha ? !ctr_p.y2r_alpha_written : !*reg)
        return ctr_unsupported(k, "register has not been configured");
    k->cmd[2] = *reg;
    return ctr_reply(k, CTR_OK, 2);
}

static int transfer_register(ctr_call *k)
{
    if (k->cmd[5] || k->r.handle_count != 1 || k->r.handles[0] != ctr_handle_get(k->t, CTR_CUR_PROCESS))
        return ctr_unsupported(k, "expected a copied handle for the current process");
    uint32_t addr = k->cmd[1], size = k->cmd[2], unit = k->cmd[3], gap = k->cmd[4];
    if (!addr || !unit || unit > INT16_MAX || gap > INT16_MAX || !size || size % unit)
        return ctr_unsupported(k, "unsupported transfer unit, gap or length");
    if ((uint64_t)addr + size + (uint64_t)(size / unit - 1u) * gap > UINT64_C(0x100000000))
        return ctr_unsupported(k, "strided transfer exceeds the guest address space");
    unsigned slot = k->r.id == 0x0018 ? 4 : k->r.id - 0x0010u;
    ctr_p.y2r_done = 0;
    ctr_p.y2r_dma[slot] = (struct ctr_y2r_dma){ addr, size, (uint16_t)unit, (uint16_t)gap };
    return ctr_reply(k, CTR_OK, 1);
}

static uint32_t dma_offset(const struct ctr_y2r_dma *d, uint32_t pos)
{
    return pos + pos / d->unit * d->gap;
}

static bool dma_ready(const struct ctr_y2r_dma *d, uint32_t size, bool write)
{
    if (d->size != size || !d->unit)
        return false;
    for (uint32_t pos = 0; pos < size; pos += d->unit) {
        if (!ctr_mem_ok(d->addr + dma_offset(d, pos), d->unit, write))
            return false;
    }
    return true;
}

static bool dma_overlap(const struct ctr_y2r_dma *a, const struct ctr_y2r_dma *b)
{
    uint64_t end_a = (uint64_t)a->addr + dma_offset(a, a->size - 1u) + 1u;
    uint64_t end_b = (uint64_t)b->addr + dma_offset(b, b->size - 1u) + 1u;
    return a->addr < end_b && b->addr < end_a;
}

static bool dma_read(const struct ctr_y2r_dma *d, uint8_t *p)
{
    for (uint32_t pos = 0; pos < d->size; pos += d->unit) {
        if (!ctr_read(d->addr + dma_offset(d, pos), p + pos, d->unit))
            return false;
    }
    return true;
}

static bool dma_write(const struct ctr_y2r_dma *d, const uint8_t *p)
{
    for (uint32_t pos = 0; pos < d->size; pos += d->unit) {
        if (!ctr_write(d->addr + dma_offset(d, pos), p + pos, d->unit))
            return false;
    }
    return true;
}

static int32_t y2r_signed16(uint32_t bits)
{
    return (int32_t)(bits & 0x7FFFu) - (int32_t)(bits & 0x8000u);
}

static int32_t floor_shift_3(int32_t value)
{
    return value >= 0 ? value / 8 : -((-value + 7) / 8);
}

static uint8_t color_component(int32_t sum, int32_t offset)
{
    int32_t value = floor_shift_3(sum) + offset + 24;
    return (uint8_t)(value < 0 ? 0 : value > 8191 ? 255 : value / 32);
}

static void pack_rgb(uint8_t *p, unsigned fmt, uint8_t alpha, uint8_t red, uint8_t green, uint8_t blue)
{
    if (fmt < 2) {
        if (fmt == 0)
            *p++ = alpha;
        p[0] = blue;
        p[1] = green;
        p[2] = red;
    } else {
        uint32_t rgb = (uint32_t)(red >> 3) << 11;
        if (fmt == 2)
            rgb |= (uint32_t)(green >> 3) << 6 | (uint32_t)(blue >> 3) << 1 | (uint32_t)(alpha >> 7);
        else
            rgb |= (uint32_t)(green >> 2) << 5 | (uint32_t)(blue >> 3);
        p[0] = (uint8_t)rgb;
        p[1] = (uint8_t)(rgb >> 8);
    }
}

static uint32_t pixel_address(uint32_t width, uint32_t lines, uint32_t x, uint32_t y, unsigned rotation, bool tiled)
{
    uint32_t strip = y / 8u * width * 8u;
    uint32_t line = y % 8u;
    uint32_t height = lines - (y - line);
    if (height > 8u)
        height = 8u;
    uint32_t col, row;
    switch (rotation) {
    case 0: col = x; row = line; break;
    case 1: col = height - 1u - line; row = x; break;
    case 2: col = width - 1u - x; row = height - 1u - line; break;
    default: col = line; row = width - 1u - x; break;
    }
    if (!tiled)
        return strip + row * (rotation & 1u ? height : width) + col;
    uint32_t tile = rotation & 1u ? row / 8u : col / 8u;
    uint32_t morton = 0;
    for (unsigned bit = 0; bit < 3; bit++) {
        unsigned shift = bit * 2u;
        morton |= ((col >> bit) & 1u) << shift;
        morton |= ((row >> bit) & 1u) << (shift + 1u);
    }
    return strip + tile * 64u + morton;
}

enum { Y2R_DONE_PLANAR = 0x07u, Y2R_DONE_PACKED = 0x08u, Y2R_DONE_RECEIVE = 0x10u };

static int start_conversion(ctr_call *k)
{
    ctr_p.y2r_done = 0;
    uint32_t width = ctr_p.y2r_width, lines = ctr_p.y2r_lines;
    if (ctr_p.y2r_format_written != 0xFu || !width || !lines || !ctr_p.y2r_alpha_written ||
        !ctr_p.y2r_coefficients_written)
        return ctr_unsupported(k, "conversion registers are not configured");
    if ((ctr_p.y2r_coefficients[0] | ctr_p.y2r_coefficients[1]) & 0x80008000u ||
        ctr_p.y2r_coefficients[2] & 0x8000u)
        return ctr_unsupported(k, "multiplier signedness is not documented consistently");
    unsigned input = ctr_p.y2r_formats[0], output = ctr_p.y2r_formats[1];
    unsigned rotation = ctr_p.y2r_formats[2];
    bool tiled = ctr_p.y2r_formats[3] != 0;
    if (lines % 8u && tiled)
        return ctr_unsupported(k, "partial tiled strip has undocumented output and completion");
    if ((lines & 1u) && (rotation & 1u))
        return ctr_unsupported(k, "odd-height linear quarter-turn has undocumented hardware alignment");
    if ((lines & 1u) && (input & 1u))
        return ctr_unsupported(k, "odd-height 4:2:0 chroma tail");
    static const uint8_t sizes[] = { 4, 3, 2, 2 };
    unsigned bytes = sizes[output];
    bool packed = input == 4;
    uint32_t sample_bytes = input == 2 || input == 3 ? 2u : 1u;
    uint32_t pixels = width * lines;
    uint32_t luma = pixels * (packed ? 2u : sample_bytes);
    uint32_t chroma = packed ? 0 : luma / (input & 1u ? 4u : 2u);
    uint32_t out_size = pixels * bytes;
    const struct ctr_y2r_dma *dst = &ctr_p.y2r_dma[4];
    const struct ctr_y2r_dma *src = &ctr_p.y2r_dma[packed ? 3 : 0];
    if (!dma_ready(dst, out_size, true) || dst->unit % bytes ||
        !dma_ready(src, luma, false) || src->unit % sample_bytes || dma_overlap(src, dst))
        return ctr_unsupported(k, "invalid or overlapping image transfer buffers");
    for (unsigned i = 1; !packed && i < 3; i++) {
        if (!dma_ready(src + i, chroma, false) || src[i].unit % sample_bytes || dma_overlap(src + i, dst))
            return ctr_unsupported(k, "invalid or overlapping chroma transfer buffers");
    }
    uint8_t *buffer = malloc(luma + 2u * chroma + out_size);
    if (!buffer)
        return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
    uint8_t *u = buffer + luma, *v = u + chroma, *rgb = v + chroma;
    if (!dma_read(src, buffer) || (!packed && (!dma_read(src + 1, u) || !dma_read(src + 2, v)))) {
        free(buffer);
        return ctr_unsupported(k, "image transfer buffer became unreadable");
    }
    int32_t coefficients[8];
    for (unsigned i = 0; i < 8; i++) {
        uint32_t word = ctr_p.y2r_coefficients[i / 2u] >> (i % 2u * 16u);
        coefficients[i] = i < 5 ? (int32_t)(word & UINT16_MAX) : y2r_signed16(word);
    }
    for (uint32_t y = 0; y < lines; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t at = y * width + x;
            uint32_t c = (y / (input & 1u ? 2u : 1u) * width + x) / 2u * sample_bytes;
            int32_t yy = buffer[at * (packed ? 2u : sample_bytes)];
            int32_t uu = packed ? buffer[(at & ~1u) * 2u + 1u] : u[c];
            int32_t vv = packed ? buffer[(at & ~1u) * 2u + 3u] : v[c];
            int32_t y_fixed = coefficients[0] * yy;
            uint8_t red = color_component(y_fixed + coefficients[1] * vv, coefficients[5]);
            uint8_t green = color_component(y_fixed - coefficients[2] * vv - coefficients[3] * uu, coefficients[6]);
            uint8_t blue = color_component(y_fixed + coefficients[4] * uu, coefficients[7]);
            pack_rgb(rgb + pixel_address(width, lines, x, y, rotation, tiled) * bytes, output,
                     (uint8_t)ctr_p.y2r_alpha, red, green, blue);
        }
    }
    bool written = dma_write(dst, rgb);
    free(buffer);
    if (!written)
        return ctr_unsupported(k, "image transfer buffer became unwritable");
    ctr_p.y2r_done = Y2R_DONE_RECEIVE | (packed ? Y2R_DONE_PACKED : Y2R_DONE_PLANAR);
    return ctr_reply(k, CTR_OK, 1);
}

/// coverage: 3ds/ipc y2r:u:0x0014 y2r:u:0x0015 y2r:u:0x0016 y2r:u:0x0017 y2r:u:0x0019
static int transfer_finished(ctr_call *k)
{
    unsigned bit = k->r.id == 0x0014 ? 3 : k->r.id == 0x0019 ? 4 : k->r.id - 0x0015u;
    if (!(ctr_p.y2r_done & (1u << bit)))
        return ctr_unsupported(k, "transfer is not known to have completed");
    k->cmd[2] = 1;
    return ctr_reply(k, CTR_OK, 2);
}

static int set_coefficients(ctr_call *k)
{
    ctr_p.y2r_done = 0;
    memcpy(ctr_p.y2r_coefficients, k->cmd + 1, sizeof ctr_p.y2r_coefficients);
    ctr_p.y2r_coefficients_written = true;
    return ctr_reply(k, CTR_OK, 1);
}

static int coefficients_reply(ctr_call *k, const uint32_t *words)
{
    memcpy(k->cmd + 2, words, sizeof ctr_p.y2r_coefficients);
    return ctr_reply(k, CTR_OK, 5);
}

static int get_coefficients(ctr_call *k)
{
    return coefficients_reply(k, ctr_p.y2r_coefficients);
}

static int set_standard(ctr_call *k)
{
    uint32_t index = k->cmd[1];
    if (index > UINT8_MAX)
        return ctr_unsupported(k, "selector 0x%08x with nonzero upper bits", index);
    if (index >= sizeof presets / sizeof presets[0])
        return ctr_reply(k, invalid_enum, 1);
    ctr_p.y2r_done = 0;
    memcpy(ctr_p.y2r_coefficients, presets[index], sizeof ctr_p.y2r_coefficients);
    ctr_p.y2r_coefficients_written = true;
    return ctr_reply(k, CTR_OK, 1);
}

static int get_standard(ctr_call *k)
{
    uint32_t index = k->cmd[1];
    if (index >= sizeof presets / sizeof presets[0])
        return ctr_reply(k, invalid_enum, 1);
    return coefficients_reply(k, presets[index]);
}

/// coverage: 3ds/ipc y2r:u:0x0024 y2r:u:0x0025
static int dithering_weights(ctr_call *k)
{
    if (k->r.id == 0x0024) {
        memcpy(ctr_p.y2r_dithering_weights, k->cmd + 1, sizeof ctr_p.y2r_dithering_weights);
        ctr_p.y2r_dithering_weights_written = true;
        return ctr_reply(k, CTR_OK, 1);
    }
    if (!ctr_p.y2r_dithering_weights_written)
        return ctr_unsupported(k, "default dithering weights");
    memcpy(k->cmd + 2, ctr_p.y2r_dithering_weights, sizeof ctr_p.y2r_dithering_weights);
    return ctr_reply(k, CTR_OK, 9);
}

static int set_package(ctr_call *k)
{
    uint32_t formats = k->cmd[1], dims = k->cmd[2], preset_alpha = k->cmd[3];
    uint8_t selectors[sizeof format_counts];
    for (unsigned i = 0; i < sizeof selectors; i++) {
        selectors[i] = (uint8_t)(formats >> (i * 8u));
        if (selectors[i] >= format_counts[i])
            return ctr_unsupported(k, "undocumented package format selector");
    }
    uint16_t width = (uint16_t)dims, lines = (uint16_t)(dims >> 16);
    uint32_t preset = preset_alpha & 0xFFu, alpha = preset_alpha >> 16;
    if (!width || width > 1024 || width % 8 || !lines || lines >= 1024 ||
        preset >= sizeof presets / sizeof presets[0] || alpha > UINT8_MAX ||
        ((preset_alpha & 0xFF00u) | k->cmd[4] | k->cmd[5] | k->cmd[6] | k->cmd[7]))
        return ctr_unsupported(k, "undocumented package parameters");
    ctr_p.y2r_done = 0;
    memcpy(ctr_p.y2r_formats, selectors, sizeof selectors);
    ctr_p.y2r_format_written = 0xFu;
    ctr_p.y2r_width = width;
    ctr_p.y2r_lines = lines;
    ctr_p.y2r_alpha = (uint16_t)alpha;
    ctr_p.y2r_alpha_written = true;
    memcpy(ctr_p.y2r_coefficients, presets[preset], sizeof ctr_p.y2r_coefficients);
    ctr_p.y2r_coefficients_written = true;
    return ctr_reply(k, CTR_OK, 1);
}

/// coverage: 3ds/ipc y2r:u:0x0029
/// coverage: 3ds/ipc y2r:u:0x0001 y2r:u:0x0002 y2r:u:0x0003 y2r:u:0x0004 y2r:u:0x0005 y2r:u:0x0006 y2r:u:0x0007 y2r:u:0x0008 y2r:u:0x0010 y2r:u:0x0011 y2r:u:0x0012 y2r:u:0x0013 y2r:u:0x0018 y2r:u:0x001A y2r:u:0x001B y2r:u:0x001C y2r:u:0x001D y2r:u:0x001E y2r:u:0x001F y2r:u:0x0020 y2r:u:0x0021 y2r:u:0x0022 y2r:u:0x0023 y2r:u:0x0026
static const ctr_cmd commands[] = {
    { 0x0001, "SetInputFormat", format_register },
    { 0x0002, "GetInputFormat", format_register },
    { 0x0003, "SetOutputFormat", format_register },
    { 0x0004, "GetOutputFormat", format_register },
    { 0x0005, "SetRotation", format_register },
    { 0x0006, "GetRotation", format_register },
    { 0x0007, "SetBlockAlignment", format_register },
    { 0x0008, "GetBlockAlignment", format_register },
    { 0x0010, "SetSendingY", transfer_register },
    { 0x0011, "SetSendingU", transfer_register },
    { 0x0012, "SetSendingV", transfer_register },
    { 0x0013, "SetSendingYuv", transfer_register },
    { 0x0014, "IsFinishedSendingYuv", transfer_finished },
    { 0x0015, "IsFinishedSendingY", transfer_finished },
    { 0x0016, "IsFinishedSendingU", transfer_finished },
    { 0x0017, "IsFinishedSendingV", transfer_finished },
    { 0x0018, "SetReceiving", transfer_register },
    { 0x0019, "IsFinishedReceiving", transfer_finished },
    { 0x001A, "SetInputLineWidth", geometry_register },
    { 0x001B, "GetInputLineWidth", geometry_register },
    { 0x001C, "SetInputLines", geometry_register },
    { 0x001D, "GetInputLines", geometry_register },
    { 0x001E, "SetCoefficientParams", set_coefficients },
    { 0x001F, "GetCoefficientParams", get_coefficients },
    { 0x0020, "SetStandardCoefficient", set_standard },
    { 0x0021, "GetStandardCoefficientParams", get_standard },
    { 0x0022, "SetAlpha", geometry_register },
    { 0x0023, "GetAlpha", geometry_register },
    { 0x0024, "SetDitheringWeightParams", dithering_weights },
    { 0x0025, "GetDitheringWeightParams", dithering_weights },
    { 0x0026, "StartConversion", start_conversion },
    { 0x0029, "SetPackageParameter", set_package },
};

static int y2r_handle(rl_ctx *c, ctr_session *s, uint32_t *cmd)
{
    switch (cmd[0]) {
    case 0x00010040u:
    case 0x00020000u:
    case 0x00030040u:
    case 0x00040000u:
    case 0x00050040u:
    case 0x00060000u:
    case 0x00070040u:
    case 0x00080000u:
    case 0x00100102u:
    case 0x00110102u:
    case 0x00120102u:
    case 0x00130102u:
    case 0x00140000u:
    case 0x00150000u:
    case 0x00160000u:
    case 0x00170000u:
    case 0x00180102u:
    case 0x00190000u:
    case 0x001A0040u:
    case 0x001B0000u:
    case 0x001C0040u:
    case 0x001D0000u:
    case 0x001E0100u:
    case 0x001F0000u:
    case 0x00200040u:
    case 0x00210040u:
    case 0x00220040u:
    case 0x00230000u:
    case 0x00240200u:
    case 0x00250000u:
    case 0x00260000u:
    case 0x002901C0u:
        return ctr_dispatch(c, s, cmd, commands, sizeof commands / sizeof commands[0]);
    default:
        return ctr_ipc_unknown(c, s, cmd[0]);
    }
}

static const char *y2r_name(uint32_t id)
{
    return ctr_cmd_name(commands, sizeof commands / sizeof commands[0], id);
}

const ctr_service ctr_srv_y2r_u = { "y2r:u", y2r_handle, y2r_name };
