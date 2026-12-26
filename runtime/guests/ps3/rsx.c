/**
 * @file rsx.c
 * @brief The RSX puller (ps3-guest.md section 6): a host thread runs the GCM command buffer from GET to PUT. A word
 * is a jump (old form 0x20000000 | offset, new form offset | 1), a call (offset | 2), a return (0x00020000) or a
 * method header: method in bits 2 to 12, subchannel in bits 13 to 15, count in bits 18 to 28 and 0x40000000 for a
 * method that does not increment (PSL1GHT librsx rsx_internal.h). The NV406E channel methods below 0x100 (reference,
 * semaphore offset, acquire and release) apply on every subchannel; the rest are the NV4097 3D class on subchannel 0,
 * whose last value per method the state keeps. The surface methods set the colour and depth targets; a clear fills
 * them on the CPU; the backend and texture semaphore releases write labels; the flip method converts the display
 * buffer for the presenter. Anything else that needs drawing stops the run with a named report.
 */
#include "rsx.h"
#include "ps3.h"

#include <relift/finish.h>
#include <relift/window.h>

#include <inttypes.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IO_PAGE 0x100000u
#define IO_PAGES 512u
#define DISPLAY_BUFFERS 8u
#define CALL_DEPTH 8u
#define NV4097_METHODS 0x10000u

enum {
    M_SET_OBJECT = 0x0000,
    M_SET_REF = 0x0050,
    M_SEM_DMA = 0x0060,
    M_SEM_OFFSET = 0x0064,
    M_SEM_ACQUIRE = 0x0068,
    M_SEM_RELEASE = 0x006c,
    M_NOP = 0x0100,
    M_DMA_COLOR1 = 0x018c,
    M_DMA_COLOR0 = 0x0194,
    M_DMA_ZETA = 0x0198,
    M_DMA_COLOR2 = 0x01b4,
    M_DMA_COLOR3 = 0x01b8,
    M_RT_HORIZ = 0x0200,
    M_RT_VERT = 0x0204,
    M_RT_FORMAT = 0x0208,
    M_COLOR0_PITCH = 0x020c,
    M_COLOR0_OFFSET = 0x0210,
    M_ZETA_OFFSET = 0x0214,
    M_RT_ENABLE = 0x0220,
    M_ZETA_PITCH = 0x022c,
    M_COLOR_MASK = 0x0324,
    M_FP_ADDRESS = 0x08e4,
    M_VP_UPLOAD_INST = 0x0b80,
    M_VP_UPLOAD_INST_END = 0x0c80,
    M_BEGIN_END = 0x1808,
    M_ELEMENT_U16 = 0x180c,
    M_ELEMENT_U32 = 0x1810,
    M_VERTEX_BATCH = 0x1814,
    M_INLINE_ARRAY = 0x1818,
    M_INDEX_OFFSET = 0x181c,
    M_INDEX_FORMAT = 0x1820,
    M_INDEX_DRAW = 0x1824,
    M_VTXFMT = 0x1740,
    M_ATTR_4F = 0x1c00,
    M_ATTR_4F_END = 0x1d00,
    M_VP_CONST_ID = 0x1efc,
    M_VP_CONST = 0x1f00,
    M_VP_CONST_END = 0x1f80,
    M_SEMAPHORE_OFFSET = 0x1d6c,
    M_BACKEND_RELEASE = 0x1d70,
    M_TEXTURE_RELEASE = 0x1d74,
    M_CLEAR_DEPTH = 0x1d8c,
    M_CLEAR_COLOR = 0x1d90,
    M_CLEAR_BUFFERS = 0x1d94,
    M_VP_UPLOAD_FROM_ID = 0x1e9c,
};

typedef struct display {
    uint32_t offset, pitch, width, height;
    bool set;
} display;

static struct {
    pthread_mutex_t lock;
    pthread_t thread;
    bool started;
    _Atomic bool quit;
    _Atomic bool up;
    _Atomic bool stopped;
    uint32_t io[IO_PAGES];
    display disp[DISPLAY_BUFFERS];
    _Atomic uint32_t flip_status;
    _Atomic uint32_t flips;
    _Atomic uint32_t flip_handler;
    _Atomic uint32_t vblank_handler;
    uint32_t reg[NV4097_METHODS / 4];
    uint32_t sem_offset;
    uint32_t stack[CALL_DEPTH];
    unsigned depth;
    uint32_t vp_slot;
    uint32_t vp_word;
    uint32_t vp[512 * 4];
    uint32_t sub[8][0x800 / 4];
    uint32_t sifc_word;
    uint8_t written[NV4097_METHODS / 4];
    float vp_consts[468][4];
    uint32_t vc_word;
    float attr[16][4];
    uint32_t prim;
    uint32_t *indices;
    uint32_t count, cap;
    uint32_t *inline_words;
    uint32_t ninline, inline_cap;
    rl_ps3_frame_fn *frame_fn;
    void *frame_user;
    struct rl_window *window;
    uint8_t *rgb;
    size_t rgb_size;
} g_rsx = {.lock = PTHREAD_MUTEX_INITIALIZER};

static uint32_t swap32(uint32_t v)
{
    return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
}

static uint32_t aload(uint32_t a)
{
    return swap32(__atomic_load_n((uint32_t *)(rl_ps3_mem() + a), __ATOMIC_ACQUIRE));
}

static void astore(uint32_t a, uint32_t v)
{
    __atomic_store_n((uint32_t *)(rl_ps3_mem() + a), swap32(v), __ATOMIC_RELEASE);
}

void rl_ps3_rsx_set_frame_hook(rl_ps3_frame_fn *fn, void *user)
{
    pthread_mutex_lock(&g_rsx.lock);
    g_rsx.frame_fn = fn;
    g_rsx.frame_user = user;
    pthread_mutex_unlock(&g_rsx.lock);
}

void rl_ps3_rsx_set_window(struct rl_window *w)
{
    pthread_mutex_lock(&g_rsx.lock);
    g_rsx.window = w;
    pthread_mutex_unlock(&g_rsx.lock);
}

bool rl_ps3_rsx_up(void) { return g_rsx.up; }

bool rl_ps3_rsx_stopped(void) { return g_rsx.stopped; }

/** @brief Stops the run with a named report and ends the process with RL_EXIT_SOFTWARE (rl_stop), so a PPU thread
 * that polls a label or the flip status in lifted code without a call cannot keep the process alive. */
static _Noreturn void stop(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static _Noreturn void stop(const char *fmt, ...)
{
    char why[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, sizeof why, fmt, ap);
    va_end(ap);
    g_rsx.stopped = true;
    rl_ps3_exit(1);
    rl_stop("ps3", "%s", why);
}

bool rl_ps3_rsx_map_io(uint32_t io, uint32_t ea, uint32_t size)
{
    if ((io | ea | size) & (IO_PAGE - 1u) || !size || io / IO_PAGE + size / IO_PAGE > IO_PAGES)
        return false;
    pthread_mutex_lock(&g_rsx.lock);
    bool ok = true;
    for (uint32_t i = 0; i < size / IO_PAGE; i++)
        ok = ok && !g_rsx.io[io / IO_PAGE + i];
    for (uint32_t i = 0; ok && i < size / IO_PAGE; i++)
        g_rsx.io[io / IO_PAGE + i] = ea + i * IO_PAGE;
    pthread_mutex_unlock(&g_rsx.lock);
    return ok;
}

void rl_ps3_rsx_unmap_io(uint32_t io, uint32_t size)
{
    pthread_mutex_lock(&g_rsx.lock);
    for (uint32_t i = io / IO_PAGE; i < IO_PAGES && i < (io + size + IO_PAGE - 1u) / IO_PAGE; i++)
        g_rsx.io[i] = 0;
    pthread_mutex_unlock(&g_rsx.lock);
}

bool rl_ps3_rsx_map_main(uint32_t ea, uint32_t size, uint32_t *offset)
{
    uint32_t pages = (size + IO_PAGE - 1u) / IO_PAGE;
    if ((ea & (IO_PAGE - 1u)) || !pages)
        return false;
    for (uint32_t at = 0; at + pages <= IO_PAGES; at++) {
        uint32_t i = 0;
        while (i < pages && !g_rsx.io[at + i])
            i++;
        if (i == pages && rl_ps3_rsx_map_io(at * IO_PAGE, ea, pages * IO_PAGE)) {
            *offset = at * IO_PAGE;
            return true;
        }
    }
    return false;
}

bool rl_ps3_rsx_io_address(uint32_t io, uint32_t *ea)
{
    if (io / IO_PAGE >= IO_PAGES)
        return false;
    uint32_t base = g_rsx.io[io / IO_PAGE];
    if (!base)
        return false;
    *ea = base + (io & (IO_PAGE - 1u));
    return true;
}

bool rl_ps3_rsx_offset(uint32_t ea, uint32_t *offset)
{
    if (ea >= RL_PS3_RSX_LOCAL_BASE && ea - RL_PS3_RSX_LOCAL_BASE < RL_PS3_RSX_LOCAL_SIZE) {
        *offset = ea - RL_PS3_RSX_LOCAL_BASE;
        return true;
    }
    for (uint32_t i = 0; i < IO_PAGES; i++)
        if (g_rsx.io[i] && ea - g_rsx.io[i] < IO_PAGE) {
            *offset = i * IO_PAGE + (ea - g_rsx.io[i]);
            return true;
        }
    return false;
}

bool rl_ps3_rsx_display_buffer(uint32_t id, uint32_t offset, uint32_t pitch, uint32_t width, uint32_t height)
{
    if (id >= DISPLAY_BUFFERS || !width || !height || pitch < width * 4u ||
        (uint64_t)offset + (uint64_t)pitch * height > RL_PS3_RSX_LOCAL_SIZE)
        return false;
    pthread_mutex_lock(&g_rsx.lock);
    g_rsx.disp[id] = (display){.offset = offset, .pitch = pitch, .width = width, .height = height, .set = true};
    pthread_mutex_unlock(&g_rsx.lock);
    return true;
}

uint32_t rl_ps3_rsx_flip_status(void) { return g_rsx.flip_status; }

void rl_ps3_rsx_reset_flip_status(void) { g_rsx.flip_status = 1; }

uint32_t rl_ps3_rsx_flips(void) { return g_rsx.flips; }

void rl_ps3_rsx_set_flip_handler(uint32_t desc) { g_rsx.flip_handler = desc; }

void rl_ps3_rsx_set_vblank_handler(uint32_t desc) { g_rsx.vblank_handler = desc; }

/** @brief The guest address of a surface offset in the location a DMA object names (0xFEED0000 local, 0xFEED0001 main). */
static bool surface_address(uint32_t dma, uint32_t offset, uint64_t bytes, uint32_t *ea)
{
    if (dma == 0xFEED0000u) {
        if ((uint64_t)offset + bytes > RL_PS3_RSX_LOCAL_SIZE)
            return false;
        *ea = RL_PS3_RSX_LOCAL_BASE + offset;
        return true;
    }
    if (dma == 0xFEED0001u && rl_ps3_rsx_io_address(offset, ea)) {
        uint32_t last = 0;
        return !bytes || rl_ps3_rsx_io_address(offset + (uint32_t)bytes - 1u, &last);
    }
    return false;
}

static uint32_t reg(uint32_t method) { return g_rsx.reg[method / 4]; }

/**
 * @brief The hook where a vertex program instruction word lands (NV4097 transform program upload): the words follow
 * one another from the load slot the last VP_UPLOAD_FROM_ID set, four per instruction.
 */
static void rsx_vp_upload(uint32_t data)
{
    uint32_t at = g_rsx.vp_slot * 4u + g_rsx.vp_word++;
    if (at < sizeof g_rsx.vp / sizeof g_rsx.vp[0])
        g_rsx.vp[at] = data;
}

/** @brief The hook where a fragment program address lands (NV4097 shader program offset and location): rsx_vk.c
 * reads the program from the address the state keeps when it draws. */
static void rsx_fp_address(uint32_t data) { (void)data; }

/** @brief Appends vertex index v to the draw's list. */
static bool push_index(uint32_t v)
{
    if (g_rsx.count == g_rsx.cap) {
        uint32_t cap = g_rsx.cap ? 2u * g_rsx.cap : 1024u;
        uint32_t *p = realloc(g_rsx.indices, 4ull * cap);
        if (!p) {
            stop("RSX draw: out of host memory for %u indices", cap);
            return false;
        }
        g_rsx.indices = p;
        g_rsx.cap = cap;
    }
    g_rsx.indices[g_rsx.count++] = v;
    return true;
}

/** @brief The indices of an index batch: count and first in data, the array at INDEX_ARRAY_ADDRESS and format. */
static bool index_batch(uint32_t data)
{
    uint32_t first = data & 0xFFFFFFu, count = (data >> 24) + 1u, fmt = reg(M_INDEX_FORMAT);
    uint32_t size = fmt & 0x10u ? 2u : 4u, ea = 0;
    if (!surface_address(fmt & 1u ? 0xFEED0001u : 0xFEED0000u, reg(M_INDEX_OFFSET) + first * size,
                         (uint64_t)count * size, &ea)) {
        stop("RSX draw: the index array (offset 0x%08x, %u indices from %u) is outside its memory", reg(M_INDEX_OFFSET),
             count, first);
        return false;
    }
    const uint8_t *p = rl_ps3_mem() + ea;
    for (uint32_t i = 0; i < count; i++, p += size)
        if (!push_index(size == 2u ? (uint32_t)p[0] << 8 | p[1]
                                   : (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]))
            return false;
    return true;
}

/** @brief Ends the primitive BEGIN_END opened: hands the draw to the Vulkan backend (rsx_vk.c). */
static bool end_draw(void)
{
    uint32_t prim = g_rsx.prim;
    g_rsx.prim = 0;
    if (!prim)
        return true;
    if (g_rsx.ninline) {
        uint32_t words = 0;
        for (uint32_t a = 0; a < 16; a++)
            words += (reg(M_VTXFMT + 4u * a) >> 4) & 0xFu;
        if (!words) {
            stop("RSX draw: an inline array with no attribute enabled");
            return false;
        }
        for (uint32_t i = 0; i < g_rsx.ninline / words; i++)
            if (!push_index(i))
                return false;
    }
    if (!(reg(M_RT_HORIZ) >> 16) || !(reg(M_RT_VERT) >> 16))
        return true;
    rl_ps3_draw d = {.reg = g_rsx.reg, .written = g_rsx.written, .vp_slots = g_rsx.vp,
                     .vp_consts = (const float(*)[4])g_rsx.vp_consts, .attr = (const float(*)[4])g_rsx.attr,
                     .prim = prim, .indices = g_rsx.indices, .count = g_rsx.count,
                     .inline_words = g_rsx.ninline ? g_rsx.inline_words : NULL, .ninline = g_rsx.ninline};
    char why[640];
    if (rl_ps3_rsx_vk_draw(&d, why, sizeof why) != 0) {
        stop("%s", why);
        return false;
    }
    return true;
}

/** @brief The hook where a draw lands: primitive begin and end, vertex or index batches and inline arrays. */
static bool rsx_draw(uint32_t method, uint32_t data)
{
    if (method == M_BEGIN_END) {
        if (!data)
            return end_draw();
        g_rsx.prim = data;
        g_rsx.count = 0;
        g_rsx.ninline = 0;
        return true;
    }
    if (!g_rsx.prim) {
        stop("RSX draw: method 0x%04x (data 0x%08x) outside BEGIN_END", method, data);
        return false;
    }
    switch (method) {
    case M_VERTEX_BATCH:
        for (uint32_t i = 0; i <= data >> 24; i++)
            if (!push_index((data & 0xFFFFFFu) + i))
                return false;
        return true;
    case M_INDEX_DRAW:
        return index_batch(data);
    case M_ELEMENT_U16:
        return push_index(data & 0xFFFFu) && push_index(data >> 16);
    case M_ELEMENT_U32:
        return push_index(data);
    default:
        if (g_rsx.ninline == g_rsx.inline_cap) {
            uint32_t cap = g_rsx.inline_cap ? 2u * g_rsx.inline_cap : 1024u;
            uint32_t *p = realloc(g_rsx.inline_words, 4ull * cap);
            if (!p) {
                stop("RSX draw: out of host memory for an inline array of %u words", cap);
                return false;
            }
            g_rsx.inline_words = p;
            g_rsx.inline_cap = cap;
        }
        g_rsx.inline_words[g_rsx.ninline++] = data;
        return true;
    }
}

/** @brief A clear of the bound colour target 0 and depth target with the clear values and the colour mask; a surface
 * clip with no width or height (the state before the first surface is set) clears nothing, and with colour target 0
 * off only the depth target is cleared. */
static bool clear(uint32_t mask)
{
    uint32_t horiz = reg(M_RT_HORIZ), vert = reg(M_RT_VERT), fmt = reg(M_RT_FORMAT);
    uint32_t x = horiz & 0xFFFFu, w = horiz >> 16, y = vert & 0xFFFFu, h = vert >> 16;
    if (!w || !h)
        return true;
    if ((mask & 0xF0u) && (reg(M_RT_ENABLE) & 1u)) {
        uint32_t color = fmt & 0x1Fu;
        if (color != 5u && color != 8u) {
            stop("RSX clear: colour format %u is not modelled (only X8R8G8B8 5 and A8R8G8B8 8)", color);
            return false;
        }
        uint32_t pitch = reg(M_COLOR0_PITCH), ea = 0;
        if (!surface_address(reg(M_DMA_COLOR0), reg(M_COLOR0_OFFSET) + y * pitch + x * 4u, (uint64_t)pitch * h, &ea)) {
            stop("RSX clear: colour target 0 (offset 0x%08x, pitch %u, %ux%u) is outside its memory",
                 reg(M_COLOR0_OFFSET), pitch, w, h);
            return false;
        }
        uint32_t keep = 0, cm = reg(M_COLOR_MASK);
        const uint32_t bits[4] = {0x40u, 0x20u, 0x10u, 0x80u};
        for (unsigned i = 0; i < 4; i++)
            if (!(mask & bits[i]) || !((cm >> (8 * i)) & 0xFFu))
                keep |= 0xFFu << (8 * i);
        uint32_t value = reg(M_CLEAR_COLOR);
        uint8_t *mem = rl_ps3_mem();
        for (uint32_t row = 0; row < h; row++)
            for (uint32_t col = 0; col < w; col++) {
                uint8_t *p = mem + ea + row * pitch + col * 4u;
                uint32_t old = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
                uint32_t v = (old & keep) | (value & ~keep);
                p[0] = (uint8_t)(v >> 24);
                p[1] = (uint8_t)(v >> 16);
                p[2] = (uint8_t)(v >> 8);
                p[3] = (uint8_t)v;
            }
    }
    if (mask & 0x3u) {
        uint32_t zeta = (fmt >> 5) & 7u, pitch = reg(M_ZETA_PITCH), ea = 0, bpp = zeta == 1u ? 2u : 4u;
        if (zeta != 1u && zeta != 2u) {
            stop("RSX clear: depth format %u is not modelled (only Z16 1 and Z24S8 2)", zeta);
            return false;
        }
        if (!surface_address(reg(M_DMA_ZETA), reg(M_ZETA_OFFSET) + y * pitch + x * bpp, (uint64_t)pitch * h, &ea)) {
            stop("RSX clear: the depth target (offset 0x%08x, pitch %u) is outside its memory", reg(M_ZETA_OFFSET),
                 pitch);
            return false;
        }
        uint32_t value = reg(M_CLEAR_DEPTH);
        uint32_t keep = zeta == 1u ? ((mask & 1u) ? 0u : 0xFFFFu) : ((mask & 1u) ? 0u : 0xFFFFFF00u) | ((mask & 2u) ? 0u : 0xFFu);
        uint8_t *mem = rl_ps3_mem();
        for (uint32_t row = 0; row < h; row++)
            for (uint32_t col = 0; col < w; col++) {
                uint8_t *p = mem + ea + row * pitch + col * bpp;
                if (bpp == 2u) {
                    uint32_t v = (((uint32_t)p[0] << 8 | p[1]) & keep) | (value & 0xFFFFu & ~keep);
                    p[0] = (uint8_t)(v >> 8);
                    p[1] = (uint8_t)v;
                } else {
                    uint32_t old = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
                    uint32_t v = (old & keep) | (value & ~keep);
                    p[0] = (uint8_t)(v >> 24);
                    p[1] = (uint8_t)(v >> 16);
                    p[2] = (uint8_t)(v >> 8);
                    p[3] = (uint8_t)v;
                }
            }
    }
    return true;
}

/** @brief A flip: converts display buffer id (X8R8G8B8 in local memory) to RGB888 for the frame hook and the window. */
static bool flip(uint32_t id)
{
    if (id >= DISPLAY_BUFFERS || !g_rsx.disp[id].set) {
        stop("RSX flip: display buffer %u was never set (cellGcmSetDisplayBuffer)", id);
        return false;
    }
    if (g_rsx.flip_handler || g_rsx.vblank_handler) {
        stop("RSX flip: a guest %s handler is set and calling guest handlers from the RSX is not yet wired",
             g_rsx.flip_handler ? "flip" : "vertical blank");
        return false;
    }
    display d = g_rsx.disp[id];
    size_t n = (size_t)d.width * d.height * 3u;
    if (n > g_rsx.rgb_size) {
        uint8_t *p = realloc(g_rsx.rgb, n);
        if (!p) {
            stop("RSX flip: out of host memory for a %ux%u frame", d.width, d.height);
            return false;
        }
        g_rsx.rgb = p;
        g_rsx.rgb_size = n;
    }
    const uint8_t *src = rl_ps3_mem() + RL_PS3_RSX_LOCAL_BASE + d.offset;
    for (uint32_t y = 0; y < d.height; y++)
        for (uint32_t x = 0; x < d.width; x++) {
            const uint8_t *p = src + (size_t)y * d.pitch + x * 4u;
            uint8_t *q = g_rsx.rgb + ((size_t)y * d.width + x) * 3u;
            q[0] = p[1];
            q[1] = p[2];
            q[2] = p[3];
        }
    uint32_t number = ++g_rsx.flips;
    pthread_mutex_lock(&g_rsx.lock);
    rl_ps3_frame_fn *fn = g_rsx.frame_fn;
    void *user = g_rsx.frame_user;
    struct rl_window *w = g_rsx.window;
    pthread_mutex_unlock(&g_rsx.lock);
    if (fn)
        fn(user, id, number, g_rsx.rgb, d.width, d.height);
    if (w)
        rl_window_present_rgb(w, g_rsx.rgb, d.width, d.height);
    g_rsx.flip_status = 0;
    return true;
}

/** @brief Waits until the label at the semaphore offset holds value (NV406E semaphore acquire). */
static bool acquire(uint32_t value)
{
    uint32_t a = RL_PS3_RSX_LABELS + (g_rsx.sem_offset & 0xFF0u);
    for (unsigned spins = 0; aload(a) != value; spins++) {
        if (g_rsx.quit || rl_ps3_exited(NULL))
            return false;
        if (spins < 64)
            rl_host_yield();
        else
            rl_sleep_ns(20000);
    }
    return true;
}

/**
 * @brief The 2D and copy classes on subchannels 1 to 7, bound as PSL1GHT librsx uses them (commands_impl.h: 1 NV0039
 * memory to memory, 3 NV3062 2D surface, 4 NV309E swizzled surface, 5 NV308A image from CPU, 6 NV3089 scaled image;
 * the binding the firmware's init state makes is inferred from that use). NV0039 BUFFER_NOTIFY copies LINE_COUNT
 * lines of LINE_LENGTH_IN bytes from OFFSET_IN to OFFSET_OUT at PITCH_IN and PITCH_OUT; each NV308A COLOR word is a
 * 32-bit pixel written at the NV3062 destination (OFFSET_DESTIN, PITCH low half) at POINT plus its index within
 * SIZE_IN, in Y32 or A8R8G8B8. NV309E and NV3089 stop with their name.
 */
static bool method_2d(uint32_t subch, uint32_t m, uint32_t data)
{
    if (m >= 0x800u) {
        stop("RSX: subchannel %u method 0x%04x (data 0x%08x) is not modelled", subch, m, data);
        return false;
    }
    uint32_t *s = g_rsx.sub[subch];
    s[m / 4] = data;
    if (m == M_NOP)
        return true;
    if (subch == 1u) {
        if (m != 0x328u)
            return true;
        uint32_t fmt = s[0x324 / 4], len = s[0x31c / 4], lines = s[0x320 / 4];
        int32_t pin = (int32_t)s[0x314 / 4], pout = (int32_t)s[0x318 / 4];
        if (fmt != 0x101u) {
            stop("RSX: memory to memory copy with format 0x%x (only byte increments 1/1)", fmt);
            return false;
        }
        uint8_t *mem = rl_ps3_mem();
        for (uint32_t l = 0; l < lines; l++) {
            uint32_t src = 0, dst = 0;
            uint32_t oin = s[0x30c / 4] + (uint32_t)((int64_t)pin * l), oout = s[0x310 / 4] + (uint32_t)((int64_t)pout * l);
            if (!surface_address(s[0x184 / 4], oin, len, &src) || !surface_address(s[0x188 / 4], oout, len, &dst)) {
                stop("RSX: memory to memory copy line %u (0x%08x to 0x%08x, %u bytes) is outside its memory", l, oin,
                     oout, len);
                return false;
            }
            memmove(mem + dst, mem + src, len);
        }
        return true;
    }
    if (subch == 3u)
        return true;
    if (subch == 5u) {
        if (m == 0x304u)
            g_rsx.sifc_word = 0;
        if (m < 0x400u)
            return true;
        uint32_t *surf = g_rsx.sub[3], fmt = surf[0x300 / 4];
        if (fmt != 0x0bu && fmt != 0x0au) {
            stop("RSX: image from CPU into a 2D surface of format 0x%x (only Y32 0xb and A8R8G8B8 0xa)", fmt);
            return false;
        }
        uint32_t w = s[0x30c / 4] & 0xFFFFu, h = s[0x30c / 4] >> 16, i = g_rsx.sifc_word++;
        if (!w)
            w = 1;
        if (i >= w * (h ? h : 1u))
            return true;
        uint32_t x = (s[0x304 / 4] & 0xFFFFu) + i % w, y = (s[0x304 / 4] >> 16) + i / w, ea = 0;
        uint32_t off = surf[0x30c / 4] + y * (surf[0x304 / 4] & 0xFFFFu) + x * 4u;
        if (!surface_address(surf[0x188 / 4], off, 4, &ea)) {
            stop("RSX: image from CPU word %u at offset 0x%08x is outside its memory", i, off);
            return false;
        }
        uint8_t *p = rl_ps3_mem() + ea;
        p[0] = (uint8_t)(data >> 24);
        p[1] = (uint8_t)(data >> 16);
        p[2] = (uint8_t)(data >> 8);
        p[3] = (uint8_t)data;
        return true;
    }
    if (subch == 4u || subch == 6u) {
        if (m < 0x200u)
            return true;
        stop("RSX: %s method 0x%04x (data 0x%08x) is not yet modelled", subch == 4u ? "NV309E swizzled surface"
                                                                                      : "NV3089 scaled image", m, data);
        return false;
    }
    stop("RSX: subchannel %u method 0x%04x (data 0x%08x) is not modelled (no class is bound there)", subch, m, data);
    return false;
}

/** @brief Runs one method with its data; false when it stopped the run. */
static bool method(uint32_t subch, uint32_t m, uint32_t data)
{
    if (m < 0x100u) {
        switch (m) {
        case M_SET_OBJECT:
            return true;
        case M_SET_REF:
            astore(RL_PS3_RSX_CTRL + 8u, data);
            return true;
        case M_SEM_DMA:
            return true;
        case M_SEM_OFFSET:
            g_rsx.sem_offset = data;
            return true;
        case M_SEM_ACQUIRE:
            return acquire(data);
        case M_SEM_RELEASE:
            astore(RL_PS3_RSX_LABELS + (g_rsx.sem_offset & 0xFF0u), data);
            return true;
        default:
            stop("RSX: channel method 0x%04x (data 0x%08x) is not modelled", m, data);
            return false;
        }
    }
    if (subch == 7u && m == (RL_PS3_RSX_FLIP_METHOD & 0x1FFCu))
        return flip(data);
    if (subch != 0)
        return method_2d(subch, m, data);
    if (g_rsx.prim && ((m >= 0x1500u && m < 0x1600u) || (m >= 0x1880u && m < 0x1a00u) ||
                       (m >= M_ATTR_4F && m < M_ATTR_4F_END) || (m >= 0x0a80u && m < 0x0b00u))) {
        stop("RSX draw: immediate vertex attribute method 0x%04x inside BEGIN_END is not yet modelled", m);
        return false;
    }
    g_rsx.reg[m / 4] = data;
    g_rsx.written[m / 4] = 1;
    switch (m) {
    case M_NOP:
        return true;
    case M_CLEAR_BUFFERS:
        return clear(data);
    case M_SEMAPHORE_OFFSET:
        g_rsx.sem_offset = data;
        return true;
    case M_BACKEND_RELEASE:
        astore(RL_PS3_RSX_LABELS + (g_rsx.sem_offset & 0xFF0u),
               (data & 0xFF00FF00u) | ((data >> 16) & 0xFFu) | ((data & 0xFFu) << 16));
        return true;
    case M_TEXTURE_RELEASE:
        astore(RL_PS3_RSX_LABELS + (g_rsx.sem_offset & 0xFF0u), data);
        return true;
    case M_VP_UPLOAD_FROM_ID:
        g_rsx.vp_slot = data;
        g_rsx.vp_word = 0;
        return true;
    case M_FP_ADDRESS:
        rsx_fp_address(data);
        return true;
    case M_BEGIN_END:
        return rsx_draw(m, data);
    case M_VP_CONST_ID:
        g_rsx.vc_word = data * 4u;
        return true;
    case M_ELEMENT_U16:
    case M_ELEMENT_U32:
    case M_VERTEX_BATCH:
    case M_INLINE_ARRAY:
    case M_INDEX_DRAW:
        return rsx_draw(m, data);
    default:
        if (m >= M_VP_UPLOAD_INST && m < M_VP_UPLOAD_INST_END)
            rsx_vp_upload(data);
        else if (m >= M_VP_CONST && m < M_VP_CONST_END) {
            if (g_rsx.vc_word < 468u * 4u)
                memcpy(&g_rsx.vp_consts[g_rsx.vc_word / 4][g_rsx.vc_word % 4], &data, 4);
            g_rsx.vc_word++;
        } else if (m >= M_ATTR_4F && m < M_ATTR_4F_END)
            memcpy(&g_rsx.attr[(m - M_ATTR_4F) / 16][(m / 4) & 3u], &data, 4);
        return true;
    }
}

/** @brief The guest address of FIFO offset io; stops the run when unmapped. */
static bool fifo_address(uint32_t io, uint32_t *ea)
{
    if (rl_ps3_rsx_io_address(io, ea))
        return true;
    stop("RSX FIFO: GET 0x%08x is not mapped in IO space", io);
    return false;
}

/** @brief Runs the command at GET; gives the next GET, or false when the run stopped. */
static bool step(uint32_t get, uint32_t *next)
{
    uint32_t ea = 0;
    if (!fifo_address(get, &ea))
        return false;
    uint32_t w = aload(ea);
    if ((w & 0xE0000003u) == 0x20000000u) {
        *next = w & 0x1FFFFFFCu;
        return true;
    }
    if ((w & 3u) == 1u) {
        *next = w & ~3u;
        return true;
    }
    if ((w & 3u) == 2u) {
        if (g_rsx.depth == CALL_DEPTH) {
            stop("RSX FIFO: calls nest deeper than %u at GET 0x%08x", CALL_DEPTH, get);
            return false;
        }
        g_rsx.stack[g_rsx.depth++] = get + 4u;
        *next = w & ~3u;
        return true;
    }
    if (w == 0x00020000u) {
        if (!g_rsx.depth) {
            stop("RSX FIFO: return without a call at GET 0x%08x", get);
            return false;
        }
        *next = g_rsx.stack[--g_rsx.depth];
        return true;
    }
    if (w & 0xA0030003u) {
        stop("RSX FIFO: word 0x%08x at GET 0x%08x is not a command", w, get);
        return false;
    }
    uint32_t m = w & 0x1FFCu, subch = (w >> 13) & 7u, count = (w >> 18) & 0x7FFu;
    bool ni = (w & 0x40000000u) != 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t at = 0;
        if (!fifo_address(get + 4u + 4u * i, &at))
            return false;
        if (!method(subch, ni ? m : m + 4u * i, aload(at)))
            return false;
    }
    *next = get + 4u + 4u * count;
    return true;
}

static void *puller(void *arg)
{
    (void)arg;
    unsigned idle = 0;
    while (!g_rsx.quit && !rl_ps3_exited(NULL)) {
        uint32_t put = aload(RL_PS3_RSX_CTRL), get = aload(RL_PS3_RSX_CTRL + 4u);
        if (get == put) {
            if (idle++ < 64)
                rl_host_yield();
            else
                rl_sleep_ns(50000);
            continue;
        }
        idle = 0;
        uint32_t next = 0;
        if (!step(get, &next))
            break;
        astore(RL_PS3_RSX_CTRL + 4u, next);
    }
    return NULL;
}

void rl_ps3_rsx_reset(void)
{
    if (g_rsx.started) {
        g_rsx.quit = true;
        pthread_join(g_rsx.thread, NULL);
        g_rsx.started = false;
    }
    g_rsx.quit = false;
    g_rsx.up = false;
    g_rsx.stopped = false;
    memset(g_rsx.io, 0, sizeof g_rsx.io);
    memset(g_rsx.disp, 0, sizeof g_rsx.disp);
    memset(g_rsx.reg, 0, sizeof g_rsx.reg);
    g_rsx.reg[M_COLOR_MASK / 4] = 0x01010101u;
    g_rsx.reg[M_RT_FORMAT / 4] = RL_PS3_RSX_RT_FORMAT_RESET;
    g_rsx.reg[M_COLOR0_PITCH / 4] = RL_PS3_RSX_PITCH_RESET;
    g_rsx.flip_status = 0;
    g_rsx.flips = 0;
    g_rsx.flip_handler = 0;
    g_rsx.vblank_handler = 0;
    g_rsx.sem_offset = 0;
    g_rsx.depth = 0;
    g_rsx.vp_slot = 0;
    g_rsx.vp_word = 0;
    memset(g_rsx.written, 0, sizeof g_rsx.written);
    memset(g_rsx.sub, 0, sizeof g_rsx.sub);
    g_rsx.sifc_word = 0;
    memset(g_rsx.vp_consts, 0, sizeof g_rsx.vp_consts);
    g_rsx.vc_word = 0;
    for (unsigned a = 0; a < 16; a++)
        memcpy(g_rsx.attr[a], (const float[4]){0, 0, 0, 1}, sizeof g_rsx.attr[a]);
    g_rsx.prim = 0;
    g_rsx.count = 0;
    g_rsx.ninline = 0;
}

bool rl_ps3_rsx_init(uint32_t ea, uint32_t io_size, uint32_t put)
{
    if (g_rsx.up)
        return false;
    if (!rl_ps3_map(RL_PS3_RSX_LOCAL_BASE, RL_PS3_RSX_LOCAL_SIZE) || !rl_ps3_map(RL_PS3_RSX_BASE, RL_PS3_RSX_SIZE) ||
        !rl_ps3_rsx_map_io(0, ea, (io_size + IO_PAGE - 1u) & ~(IO_PAGE - 1u)))
        return false;
    rl_ps3_rsx_vk_require();
    astore(RL_PS3_RSX_CTRL, put);
    astore(RL_PS3_RSX_CTRL + 4u, put);
    astore(RL_PS3_RSX_CTRL + 8u, 0xFFFFFFFFu);
    rl_ps3_st32(RL_PS3_RSX_CALLBACK_DESC, RL_PS3_RSX_CALLBACK_CODE);
    rl_ps3_st32(RL_PS3_RSX_CALLBACK_DESC + 4u, 0);
    for (unsigned a = 0; a < 16; a++)
        memcpy(g_rsx.attr[a], (const float[4]){0, 0, 0, 1}, sizeof g_rsx.attr[a]);
    g_rsx.quit = false;
    if (pthread_create(&g_rsx.thread, NULL, puller, NULL) != 0)
        return false;
    g_rsx.started = true;
    g_rsx.up = true;
    return true;
}

bool rl_ps3_rsx_wrap(uint32_t ctx)
{
    uint32_t begin = rl_ps3_ld32(ctx), current = rl_ps3_ld32(ctx + 8u), off = 0;
    if (!rl_ps3_rsx_offset(begin, &off))
        return false;
    rl_ps3_st32(current, 0x20000000u | off);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    astore(RL_PS3_RSX_CTRL, off);
    while (aload(RL_PS3_RSX_CTRL + 4u) != off) {
        if (g_rsx.stopped || rl_ps3_exited(NULL))
            return false;
        rl_sleep_ns(20000);
    }
    rl_ps3_st32(ctx + 8u, begin);
    return true;
}

bool rl_ps3_rsx_emit(uint32_t ctx, uint32_t m, uint32_t data)
{
    uint32_t current = rl_ps3_ld32(ctx + 8u), end = rl_ps3_ld32(ctx + 4u);
    if (current + 8u > end) {
        if (!rl_ps3_rsx_wrap(ctx))
            return false;
        current = rl_ps3_ld32(ctx + 8u);
    }
    rl_ps3_st32(current, (1u << 18) | m);
    rl_ps3_st32(current + 4u, data);
    rl_ps3_st32(ctx + 8u, current + 8u);
    return true;
}
