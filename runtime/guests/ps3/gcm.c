/**
 * @file gcm.c
 * @brief The firmware side of the RSX (ps3-guest.md section 6): the cellGcmSys functions a program imports and the
 * cellSysutil video-out ones, by FNID (each the fnid of its name, which PSL1GHT's sprx/libgcm_sys/exports.h and
 * sprx/libsysutil/exports.h list). The command-buffer writer (PSL1GHT librsx) is guest code and is lifted; only these
 * firmware calls are the runtime's, with the firmware's buffer-full callback and the sys_rsx system calls under them.
 * Structures follow PSL1GHT's rsx/gcm_sys.h and sysutil/video.h.
 */
#include "rsx.h"
#include "ps3.h"
#include "ppc.h"

#include <string.h>

/** @brief The RSX core clock cellGcmGetConfiguration reports, inferred: the RSX's published 500 MHz. */
#define CORE_HZ 500000000u
/** @brief The RSX memory clock cellGcmGetConfiguration reports, inferred: the GDDR3's published 650 MHz. */
#define MEMORY_HZ 650000000u
/** @brief The display the video-out functions describe: 1280x720 (VIDEO_RESOLUTION_720). */
#define RESOLUTION_720 2u

typedef uint64_t import_fn(rl_ctx *c);

static struct {
    uint32_t io_address, io_size;
    uint32_t flip_mode;
    uint8_t video_config[16];
    bool configured;
} g_gcm;

static uint32_t arg(rl_ctx *c, unsigned i) { return (uint32_t)c->r[3 + i]; }

/**
 * @brief _cellGcmInitBody(ctx**, cmdSize, ioSize, ioAddress): IO offset 0 is ioAddress; the command buffer runs from
 * RL_PS3_RSX_FIFO_START to cmdSize (PSL1GHT rsxSetupContextData's end: the last word kept for the wrap's jump), with
 * the firmware's buffer-full callback; GET and PUT start at its first word.
 */
static uint64_t init_body(rl_ctx *c)
{
    uint32_t ctxp = arg(c, 0), cmd = arg(c, 1), io_size = arg(c, 2), io = arg(c, 3);
    if (!ctxp || (io & 0xFFFFFu) || !io_size || (io_size & 0xFFFFFu) || cmd <= RL_PS3_RSX_FIFO_START + 8u ||
        cmd > io_size)
        return RL_PS3_GCM_INVALID_VALUE;
    if (!rl_ps3_rsx_init(io, io_size, RL_PS3_RSX_FIFO_START))
        return RL_PS3_GCM_FAILURE;
    g_gcm.io_address = io;
    g_gcm.io_size = io_size;
    uint32_t ctx = RL_PS3_RSX_CONTEXT;
    rl_ps3_st32(ctx, io + RL_PS3_RSX_FIFO_START);
    rl_ps3_st32(ctx + 4u, io + (cmd & ~3u) - 4u);
    rl_ps3_st32(ctx + 8u, io + RL_PS3_RSX_FIFO_START);
    rl_ps3_st32(ctx + 12u, RL_PS3_RSX_CALLBACK_DESC);
    rl_ps3_st32(ctxp, ctx);
    return RL_PS3_OK;
}

/**
 * @brief cellGcmGetConfiguration(config*): localAddress (0xC0000000, ps3-guest.md section 9), ioAddress and ioSize
 * (what _cellGcmInitBody mapped), localSize (inferred: all 256 MiB, no firmware use of local memory is modelled),
 * memoryFrequency and coreFrequency (inferred, MEMORY_HZ and CORE_HZ), in gcmConfiguration's order.
 */
static uint64_t get_configuration(rl_ctx *c)
{
    uint32_t p = arg(c, 0);
    rl_ps3_st32(p, RL_PS3_RSX_LOCAL_BASE);
    rl_ps3_st32(p + 4u, g_gcm.io_address);
    rl_ps3_st32(p + 8u, RL_PS3_RSX_LOCAL_SIZE);
    rl_ps3_st32(p + 12u, g_gcm.io_size);
    rl_ps3_st32(p + 16u, MEMORY_HZ);
    rl_ps3_st32(p + 20u, CORE_HZ);
    return RL_PS3_OK;
}

/** @brief cellGcmAddressToOffset(address, offset*). */
static uint64_t address_to_offset(rl_ctx *c)
{
    uint32_t off = 0;
    if (!rl_ps3_rsx_offset(arg(c, 0), &off))
        return RL_PS3_GCM_FAILURE;
    rl_ps3_st32(arg(c, 1), off);
    return RL_PS3_OK;
}

/** @brief cellGcmIoOffsetToAddress(offset, address*). */
static uint64_t io_offset_to_address(rl_ctx *c)
{
    uint32_t ea = 0;
    if (!rl_ps3_rsx_io_address(arg(c, 0), &ea))
        return RL_PS3_GCM_FAILURE;
    rl_ps3_st32(arg(c, 1), ea);
    return RL_PS3_OK;
}

/** @brief cellGcmMapMainMemory(address, size, offset*): 1 MiB aligned. */
static uint64_t map_main_memory(rl_ctx *c)
{
    uint32_t off = 0;
    if (!rl_ps3_rsx_map_main(arg(c, 0), arg(c, 1), &off))
        return RL_PS3_GCM_FAILURE;
    rl_ps3_st32(arg(c, 2), off);
    return RL_PS3_OK;
}

/** @brief cellGcmMapEaIoAddress(address, io, size). */
static uint64_t map_ea_io(rl_ctx *c)
{
    return rl_ps3_rsx_map_io(arg(c, 1), arg(c, 0), arg(c, 2)) ? RL_PS3_OK : RL_PS3_GCM_FAILURE;
}

/** @brief cellGcmSetDisplayBuffer(id, offset, pitch, width, height). */
static uint64_t set_display_buffer(rl_ctx *c)
{
    return rl_ps3_rsx_display_buffer(arg(c, 0) & 0xFFu, arg(c, 1), arg(c, 2), arg(c, 3), arg(c, 4))
               ? RL_PS3_OK
               : RL_PS3_GCM_INVALID_VALUE;
}

/** @brief cellGcmGetLabelAddress(index): 16 bytes per label. */
static uint64_t get_label_address(rl_ctx *c) { return RL_PS3_RSX_LABELS + 16u * (arg(c, 0) & 0xFFu); }

/** @brief cellGcmGetControlRegister(). */
static uint64_t get_control_register(rl_ctx *c)
{
    (void)c;
    return RL_PS3_RSX_CTRL;
}

static uint64_t set_flip_mode(rl_ctx *c)
{
    g_gcm.flip_mode = arg(c, 0);
    return RL_PS3_OK;
}

static uint64_t get_flip_status(rl_ctx *c)
{
    (void)c;
    return rl_ps3_rsx_flip_status();
}

static uint64_t reset_flip_status(rl_ctx *c)
{
    (void)c;
    rl_ps3_rsx_reset_flip_status();
    return RL_PS3_OK;
}

/** @brief cellGcmSetFlip and _cellGcmSetFlipCommand(ctx, id): the flip method into the command buffer. */
static uint64_t set_flip(rl_ctx *c)
{
    return rl_ps3_rsx_emit(arg(c, 0), RL_PS3_RSX_FLIP_METHOD, arg(c, 1) & 0xFFu) ? RL_PS3_OK : RL_PS3_GCM_FAILURE;
}

/** @brief cellGcmSetPrepareFlip(ctx, id): a flip as cellGcmSetFlip; gives queue id 0. */
static uint64_t set_prepare_flip(rl_ctx *c)
{
    return rl_ps3_rsx_emit(arg(c, 0), RL_PS3_RSX_FLIP_METHOD, arg(c, 1) & 0xFFu) ? 0u : (uint64_t)-1;
}

/** @brief cellGcmSetWaitFlip(ctx): flips run in order on the puller, so nothing is left to wait for. */
static uint64_t set_wait_flip(rl_ctx *c)
{
    (void)c;
    return RL_PS3_OK;
}

static uint64_t set_flip_handler(rl_ctx *c)
{
    rl_ps3_rsx_set_flip_handler(arg(c, 0));
    return RL_PS3_OK;
}

static uint64_t set_vblank_handler(rl_ctx *c)
{
    rl_ps3_rsx_set_vblank_handler(arg(c, 0));
    return RL_PS3_OK;
}

/**
 * @brief cellGcmGetTiledPitchSize(size): the smallest pitch of the tiled pitch table at least size, 0 above it
 * (inferred: the pitches tile regions accept; PSL1GHT gives only the prototype, so this table is not checked).
 */
static uint64_t get_tiled_pitch_size(rl_ctx *c)
{
    static const uint32_t pitches[] = {0x200,  0x300,  0x400,  0x500,  0x600,  0x700,  0x800,  0xA00,
                                       0xC00,  0xD00,  0xE00,  0x1000, 0x1400, 0x1800, 0x1A00, 0x1C00,
                                       0x2000, 0x2800, 0x3000, 0x3400, 0x3800, 0x4000, 0x5000, 0x6000,
                                       0x6800, 0x7000, 0x8000, 0xA000, 0xC000, 0xD000, 0xE000, 0x10000};
    uint32_t size = arg(c, 0);
    for (size_t i = 0; i < sizeof pitches / sizeof pitches[0]; i++)
        if (pitches[i] >= size)
            return pitches[i];
    return 0;
}

static uint64_t ok(rl_ctx *c)
{
    (void)c;
    return RL_PS3_OK;
}

/** @brief cellVideoOutGetState(videoOut, device, state*): enabled, RGB, 1280x720 progressive 16:9 at 59.94 Hz. */
static uint64_t video_get_state(rl_ctx *c)
{
    uint32_t p = arg(c, 2);
    if (arg(c, 0) != 0u)
        return RL_PS3_EINVAL;
    memset(rl_ps3_mem() + p, 0, 20);
    rl_ps3_mem()[p] = 1u;
    rl_ps3_mem()[p + 1u] = 1u;
    rl_ps3_mem()[p + 8u] = RESOLUTION_720;
    rl_ps3_mem()[p + 9u] = 1u;
    rl_ps3_mem()[p + 11u] = 2u;
    rl_ps3_mem()[p + 15u] = 1u;
    return RL_PS3_OK;
}

static bool resolution(uint32_t id, uint32_t *w, uint32_t *h)
{
    static const struct {
        uint32_t id, w, h;
    } table[] = {{1, 1920, 1080}, {2, 1280, 720},   {4, 720, 480},    {5, 720, 576},
                 {10, 1600, 1080}, {11, 1440, 1080}, {12, 1280, 1080}, {13, 960, 1080}};
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++)
        if (table[i].id == id) {
            *w = table[i].w;
            *h = table[i].h;
            return true;
        }
    return false;
}

/** @brief cellVideoOutGetResolution(id, resolution*): u16 width, u16 height. */
static uint64_t video_get_resolution(rl_ctx *c)
{
    uint32_t w = 0, h = 0, p = arg(c, 1);
    if (!resolution(arg(c, 0), &w, &h))
        return RL_PS3_EINVAL;
    rl_ps3_mem()[p] = (uint8_t)(w >> 8);
    rl_ps3_mem()[p + 1u] = (uint8_t)w;
    rl_ps3_mem()[p + 2u] = (uint8_t)(h >> 8);
    rl_ps3_mem()[p + 3u] = (uint8_t)h;
    return RL_PS3_OK;
}

/** @brief cellVideoOutConfigure(videoOut, config*, option*, wait): kept for cellVideoOutGetConfiguration. */
static uint64_t video_configure(rl_ctx *c)
{
    if (arg(c, 0) != 0u)
        return RL_PS3_EINVAL;
    memcpy(g_gcm.video_config, rl_ps3_mem() + arg(c, 1), sizeof g_gcm.video_config);
    g_gcm.configured = true;
    return RL_PS3_OK;
}

/** @brief cellVideoOutGetConfiguration(videoOut, config*, option*): the last configuration, else 720p XRGB. */
static uint64_t video_get_configuration(rl_ctx *c)
{
    uint8_t *p = rl_ps3_mem() + arg(c, 1);
    if (g_gcm.configured) {
        memcpy(p, g_gcm.video_config, sizeof g_gcm.video_config);
        return RL_PS3_OK;
    }
    memset(p, 0, 16);
    p[0] = RESOLUTION_720;
    p[2] = 2u;
    rl_ps3_st32(arg(c, 1) + 12u, 1280u * 4u);
    return RL_PS3_OK;
}

static uint64_t video_get_number_of_device(rl_ctx *c) { return arg(c, 0) == 0u ? 1u : 0u; }

/** @brief cellVideoOutGetResolutionAvailability(videoOut, id, aspect, option): 1 for 720p, 480p and 576p only. */
static uint64_t video_get_resolution_availability(rl_ctx *c)
{
    uint32_t id = arg(c, 1);
    return arg(c, 0) == 0u && (id == RESOLUTION_720 || id == 4u || id == 5u);
}

static const struct {
    const char *library;
    uint32_t nid;
    const char *name;
    import_fn *fn;
} g_table[] = {
    {"cellGcmSys", 0x15bae46bu, "_cellGcmInitBody", init_body},
    {"cellGcmSys", 0xe315a0b2u, "cellGcmGetConfiguration", get_configuration},
    {"cellGcmSys", 0x21ac3697u, "cellGcmAddressToOffset", address_to_offset},
    {"cellGcmSys", 0x2a6fba9cu, "cellGcmIoOffsetToAddress", io_offset_to_address},
    {"cellGcmSys", 0xa114ec67u, "cellGcmMapMainMemory", map_main_memory},
    {"cellGcmSys", 0x63441cb4u, "cellGcmMapEaIoAddress", map_ea_io},
    {"cellGcmSys", 0xa53d12aeu, "cellGcmSetDisplayBuffer", set_display_buffer},
    {"cellGcmSys", 0xf80196c1u, "cellGcmGetLabelAddress", get_label_address},
    {"cellGcmSys", 0xa547addeu, "cellGcmGetControlRegister", get_control_register},
    {"cellGcmSys", 0x4ae8d215u, "cellGcmSetFlipMode", set_flip_mode},
    {"cellGcmSys", 0x72a577ceu, "cellGcmGetFlipStatus", get_flip_status},
    {"cellGcmSys", 0xb2e761d4u, "cellGcmResetFlipStatus", reset_flip_status},
    {"cellGcmSys", 0xdc09357eu, "cellGcmSetFlip", set_flip},
    {"cellGcmSys", 0x21397818u, "_cellGcmSetFlipCommand", set_flip},
    {"cellGcmSys", 0x0b4b62d5u, "cellGcmSetPrepareFlip", set_prepare_flip},
    {"cellGcmSys", 0x983fb9aau, "cellGcmSetWaitFlip", set_wait_flip},
    {"cellGcmSys", 0xa41ef7e8u, "cellGcmSetFlipHandler", set_flip_handler},
    {"cellGcmSys", 0xa91b0402u, "cellGcmSetVBlankHandler", set_vblank_handler},
    {"cellGcmSys", 0x055bd74du, "cellGcmGetTiledPitchSize", get_tiled_pitch_size},
    {"cellGcmSys", 0xd0b1d189u, "cellGcmSetTile", ok},
    {"cellGcmSys", 0xbd100dbcu, "cellGcmSetTileInfo", ok},
    {"cellGcmSys", 0x4524cccdu, "cellGcmBindTile", ok},
    {"cellGcmSys", 0xd9b7653eu, "cellGcmUnbindTile", ok},
    {"cellGcmSys", 0xd34a420du, "cellGcmSetZcull", ok},
    {"cellGcmSys", 0x9dc04436u, "cellGcmBindZcull", ok},
    {"cellGcmSys", 0xa75640e8u, "cellGcmUnbindZcull", ok},
    {"cellGcmSys", 0x51c9d62bu, "cellGcmSetDebugOutputLevel", ok},
    {"cellGcmSys", 0xcaabd992u, "cellGcmInitDefaultFifoMode", ok},
    {"cellSysutil", 0x887572d5u, "cellVideoOutGetState", video_get_state},
    {"cellSysutil", 0xe558748du, "cellVideoOutGetResolution", video_get_resolution},
    {"cellSysutil", 0x0bae8772u, "cellVideoOutConfigure", video_configure},
    {"cellSysutil", 0x15b0b0cdu, "cellVideoOutGetConfiguration", video_get_configuration},
    {"cellSysutil", 0x75bbb672u, "cellVideoOutGetNumberOfDevice", video_get_number_of_device},
    {"cellSysutil", 0xa322db75u, "cellVideoOutGetResolutionAvailability", video_get_resolution_availability},
};

uint64_t rl_ps3_rsx_callback(rl_ctx *c) { return rl_ps3_rsx_wrap((uint32_t)c->r[3]) ? RL_PS3_OK : RL_PS3_GCM_FAILURE; }

/**
 * @brief The sys_rsx system calls (psdevwiki, LV2 syscalls): 668 memory_allocate(handle*, addr*, size, flags, ...)
 * gives local memory, 669 memory_free, 670 context_allocate(id*, dma_control*, driver_info*, reports*, mem_ctx, mode)
 * gives the control and label block, 671 context_free, 672 context_iomap(id, io, ea, size, flags), 673
 * context_iounmap(id, io, size), 674 context_attribute(id, package, ...) accepts every package as done, 675
 * device_map(addr*, a2, dev_id) gives the RSX block, 676 device_unmap, 677 attribute.
 */
bool rl_ps3_rsx_call(rl_ctx *c, uint64_t n, uint64_t *ret)
{
    uint32_t a0 = (uint32_t)c->r[3], a1 = (uint32_t)c->r[4], a2 = (uint32_t)c->r[5], a3 = (uint32_t)c->r[6];
    switch (n) {
    case 668:
        if (!rl_ps3_map(RL_PS3_RSX_LOCAL_BASE, RL_PS3_RSX_LOCAL_SIZE)) {
            *ret = RL_PS3_ENOMEM;
            return true;
        }
        rl_ps3_st32(a0, rl_ps3_new_id());
        rl_ps3_st64(a1, RL_PS3_RSX_LOCAL_BASE);
        *ret = RL_PS3_OK;
        return true;
    case 669:
    case 671:
    case 673:
    case 674:
    case 676:
    case 677:
        if (n == 673)
            rl_ps3_rsx_unmap_io(a1, a2);
        *ret = RL_PS3_OK;
        return true;
    case 670:
        if (!rl_ps3_map(RL_PS3_RSX_BASE, RL_PS3_RSX_SIZE)) {
            *ret = RL_PS3_ENOMEM;
            return true;
        }
        rl_ps3_st32(a0, rl_ps3_new_id());
        rl_ps3_st64(a1, RL_PS3_RSX_CTRL);
        rl_ps3_st64(a2, RL_PS3_RSX_CONTEXT);
        rl_ps3_st64(a3, RL_PS3_RSX_LABELS);
        *ret = RL_PS3_OK;
        return true;
    case 672:
        *ret = rl_ps3_rsx_map_io(a1, a2, a3) ? RL_PS3_OK : RL_PS3_EINVAL;
        return true;
    case 675:
        if (!rl_ps3_map(RL_PS3_RSX_BASE, RL_PS3_RSX_SIZE)) {
            *ret = RL_PS3_ENOMEM;
            return true;
        }
        rl_ps3_st64(a0, RL_PS3_RSX_BASE);
        *ret = RL_PS3_OK;
        return true;
    default:
        return false;
    }
}

uint64_t (*rl_ps3_gcm_import(const char *library, uint32_t nid, const char **name))(rl_ctx *c)
{
    for (size_t i = 0; i < sizeof g_table / sizeof g_table[0]; i++)
        if (g_table[i].nid == nid && !strcmp(g_table[i].library, library)) {
            if (name)
                *name = g_table[i].name;
            return g_table[i].fn;
        }
    return NULL;
}