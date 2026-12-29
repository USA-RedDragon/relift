/**
 * @file srv_gsp.c
 * @brief gsp::Gpu (3dbrew, GSP Services and GSP Shared Memory): the GPU's
 * external registers as WriteHWRegs and ReadHWRegs see them, the memory
 * fill, display transfer, texture copy and command list engines they start,
 * the shared memory block of RegisterInterruptRelayQueue (an interrupt queue
 * per registered thread at 0x40 bytes each, framebuffer info at 0x200, the
 * GX command queue at 0x800), SetBufferSwap and the LCDs' framebuffer setup.
 *
 * Every engine finishes at once on the host, so its interrupt is queued
 * before the request that started it returns. Interrupts go to every
 * registered queue; a queue that holds 0x34 entries drops the new one and
 * sets its error byte. Command lists go to the hook the PICA200 layer sets.
 */
#include "gsp.h"
#include "services.h"

#include <string.h>

#define SHM_SIZE 0x1000u
#define QUEUES 4u
#define IRQ_SLOTS 0x34u
#define CMD_SLOTS 15u
#define FIRST_REGISTER 0x2A07u

enum {
    GPU_WRITE_HW_REGS = 0x01,
    GPU_WRITE_HW_REGS_MASK = 0x02,
    GPU_WRITE_HW_REG_REPEAT = 0x03,
    GPU_READ_HW_REGS = 0x04,
    GPU_SET_BUFFER_SWAP = 0x05,
    GPU_SET_COMMAND_LIST = 0x06,
    GPU_REQUEST_DMA = 0x07,
    GPU_FLUSH_DATA_CACHE = 0x08,
    GPU_INVALIDATE_DATA_CACHE = 0x09,
    GPU_SET_LCD_FORCE_BLACK = 0x0B,
    GPU_TRIGGER_CMD_REQ_QUEUE = 0x0C,
    GPU_SET_AXI_CONFIG_QOS_MODE = 0x10,
    GPU_SET_PERF_LOG_MODE = 0x11,
    GPU_GET_PERF_LOG = 0x12,
    GPU_REGISTER_IRQ_QUEUE = 0x13,
    GPU_UNREGISTER_IRQ_QUEUE = 0x14,
    GPU_TRY_ACQUIRE_RIGHT = 0x15,
    GPU_ACQUIRE_RIGHT = 0x16,
    GPU_RELEASE_RIGHT = 0x17,
    GPU_IMPORT_CAPTURE_INFO = 0x18,
    GPU_SAVE_VRAM_SYS_AREA = 0x19,
    GPU_RESTORE_VRAM_SYS_AREA = 0x1A,
    GPU_RESET_GPU_CORE = 0x1B,
    GPU_SET_LED_FORCE_OFF = 0x1C,
    GPU_SET_INTERNAL_PRIORITIES = 0x1E,
    GPU_STORE_DATA_CACHE = 0x1F,
};

typedef struct gsp_queue {
    bool used;
    ctr_event *ev;
    ctr_session *owner;
    uint32_t flags;
} gsp_queue;

enum {
    PICA_IRQ_ACK = 0x1000, PICA_IRQ_REQ = 0x1040, PICA_IRQ_CMP = 0x1080,
    PICA_IRQ_MASK = 0x10C0, PICA_IRQ_STAT = 0x10C8, PICA_IRQ_AUTOSTOP = 0x10D0,
    PICA_IRQ_WORDS = 16,
};

typedef struct {
    uint64_t start, width, pixels;
} pdc_scan;

static uint8_t saved_vram[CTR_VRAM_SIZE];

static struct {
    uint32_t gx[CTR_GX_REGS_SIZE / 4u];
    uint32_t colour[2][256];
    uint8_t index[2];
    uint64_t remaining[2];
    pdc_scan scan[2];
    ctr_memblock *shm;
    gsp_queue q[QUEUES];
    bool registered_once, priorities_notice, pica_irq_asserted, pica_list_executed;
    ctr_session *right;
    ctr_gsp_cmdlist_fn *hook;
    void *hook_user;
    ctr_gsp_cmdlist last;
    uint64_t lists;
    ctr_thread *snapshot_waiter;
    uint32_t snapshot_original[2][7], snapshot_flip[2][7];
    uint32_t snapshot_screens, snapshot_pending;
    int32_t snapshot_slot;
    bool snapshot_saved, snapshot_showing;
} G;

uint32_t ctr_gsp_to_phys(uint32_t va)
{
    if (va >= CTR_VRAM && va - CTR_VRAM < CTR_VRAM_SIZE)
        return va - CTR_VRAM + CTR_VRAM_PHYS;
    return ctr_linear_to_phys(va);
}

uint32_t ctr_gsp_to_virt(uint32_t pa)
{
    if (pa >= CTR_VRAM_PHYS && pa - CTR_VRAM_PHYS < CTR_VRAM_SIZE)
        return pa - CTR_VRAM_PHYS + CTR_VRAM;
    return ctr_linear_from_phys(pa, 1);
}

int ctr_gsp_init(void)
{
    if (G.shm)
        ctr_obj_unref(&G.shm->o);
    memset(&G, 0, sizeof G);
    G.gx[PICA_IRQ_CMP / 4u] = 0x12345678u;
    G.gx[PICA_IRQ_MASK / 4u] = 0xFFFFFFF0u;
    G.gx[(PICA_IRQ_MASK + 4u) / 4u] = UINT32_MAX;
    G.gx[PICA_IRQ_AUTOSTOP / 4u] = 1u;
    G.gx[0x400u / 4u] = G.gx[0x500u / 4u] = 450;
    G.gx[0x424u / 4u] = G.gx[0x524u / 4u] = 413;
    G.gx[0x474u / 4u] = G.gx[0x574u / 4u] = 0x10501u;
    for (uint32_t i = 0; i < 256; i++)
        G.colour[0][i] = G.colour[1][i] = i * 0x010101u;
    ctr_lcd_reset();
    return rl_vm_set(&ctr_p.vm, CTR_VRAM, CTR_VRAM_SIZE, RL_VM_RW, ctr_tag(CTR_MS_IO, CTR_PERM_R | CTR_PERM_W),
                     RL_VM_FRESH);
}

void ctr_gsp_set_cmdlist_hook(ctr_gsp_cmdlist_fn *fn, void *user)
{
    G.hook = fn;
    G.hook_user = user;
}

uint64_t ctr_gsp_cmdlists(ctr_gsp_cmdlist *last)
{
    if (last)
        *last = G.last;
    return G.lists;
}

/** @brief The host bytes of guest [va, va + size) when the process may access them so, else NULL. */
static uint8_t *span(uint32_t va, uint64_t size, bool write)
{
    if (!va || size > 0xFFFFFFFFull - va || !ctr_mem_ok(va, (uint32_t)size, write))
        return NULL;
    return (uint8_t *)ctr_p.vm.base + va;
}

static uint32_t *reg(uint32_t gx_off) { return &G.gx[(gx_off & (CTR_GX_REGS_SIZE - 1u)) >> 2]; }

static bool pica_irq_extended(void)
{
    return (*reg(PICA_IRQ_MASK) | 0xFu) != UINT32_MAX || *reg(PICA_IRQ_MASK + 4u) != UINT32_MAX;
}

static uint32_t pica_irq_matches(uint32_t bank)
{
    uint32_t matches = 0;
    for (uint32_t word = 0; word < 8u; word++) {
        uint32_t off = 32u * bank + 4u * word;
        uint32_t delta = *reg(PICA_IRQ_REQ + off) ^ *reg(PICA_IRQ_CMP + off);
        for (uint32_t byte = 0; byte < 4u; byte++)
            if (((delta >> (8u * byte)) & 0xFFu) == 0)
                matches |= 1u << (4u * word + byte);
    }
    return matches;
}

static bool pica_irq_edge(void)
{
    bool asserted = (pica_irq_matches(0) & ~*reg(PICA_IRQ_MASK)) ||
                    (pica_irq_matches(1) & ~*reg(PICA_IRQ_MASK + 4u));
    bool edge = asserted && !G.pica_irq_asserted;
    G.pica_irq_asserted = asserted;
    return edge;
}

bool ctr_gsp_pica_request(uint16_t word, uint32_t value, uint32_t mask, bool *stop)
{
    if (word >= PICA_IRQ_WORDS)
        return false;
    uint32_t bytes = 0;
    for (uint32_t byte = 0; byte < 4u; byte++)
        if (mask & (1u << byte))
            bytes |= 0xFFu << (8u * byte);
    uint32_t *request = reg(PICA_IRQ_REQ + 4u * word);
    *request = (*request & ~bytes) | (value & bytes);
    bool edge = pica_irq_edge() && pica_irq_extended();
    *stop = edge && (*reg(PICA_IRQ_AUTOSTOP) & 1u);
    return edge;
}

static uint64_t pdc_pixel(const pdc_scan *scan, uint64_t now)
{
    uint64_t pixel = (now - scan->start) / 24u;
    return pixel < scan->pixels ? pixel : scan->pixels - 1u;
}

/// coverage: 3ds/gpu gpuext:0x10400034
static uint32_t gpu_irq_flags(void)
{
    return ((*reg(0x1Cu) & 2u) << 25) | ((*reg(0x2Cu) & 2u) << 26) |
           ((*reg(0xC18u) & 0x100u) << 22) | ((uint32_t)G.pica_irq_asserted << 31);
}

uint32_t ctr_gsp_reg_read(uint32_t off)
{
    if (off == CTR_TOP_FILL || off == CTR_BOTTOM_FILL) {
        return ctr_lcd_fill_read(off);
    }
    if (off < CTR_GX_REGS || off - CTR_GX_REGS >= CTR_GX_REGS_SIZE)
        return 0;
    uint32_t gx_off = (off - CTR_GX_REGS) & ~3u;
    /// coverage: 3ds/gpu gpuext:0x10400000
    if (gx_off == 0)
        return 0x00010002u | (ctr_p.profile->model == RL_3DS_MODEL_NEW ? 4u : 0u);
    if (gx_off == 0x034u)
        return gpu_irq_flags();
    /// coverage: 3ds/gpu gpuext:0x10400450 gpuext:0x10400454 gpuext:0x10400550 gpuext:0x10400554
    if (gx_off == 0x450u || gx_off == 0x454u || gx_off == 0x550u || gx_off == 0x554u) {
        const pdc_scan *scan = &G.scan[gx_off >= 0x500u];
        if (!scan->pixels)
            return 0;
        uint64_t pixel = pdc_pixel(scan, ctr_ticks());
        uint64_t pos = (gx_off & 4u) ? pixel % scan->width : pixel / scan->width;
        return (uint32_t)pos & 0xFFFu;
    }
    if (gx_off == 0x484u || gx_off == 0x584u) {
        uint32_t screen = gx_off == 0x584u;
        return G.colour[screen][G.index[screen]++];
    }
    if (gx_off >= PICA_IRQ_ACK && gx_off < PICA_IRQ_REQ)
        gx_off += PICA_IRQ_REQ - PICA_IRQ_ACK;
    if (gx_off == PICA_IRQ_STAT || gx_off == PICA_IRQ_STAT + 4u)
        return pica_irq_matches((gx_off - PICA_IRQ_STAT) / 4u);
    return *reg(gx_off);
}

/** @brief The shared memory's bytes, NULL when there is none or the process mapped its private copy without write access. */
static uint8_t *shm(void)
{
    if (!G.shm)
        return NULL;
    if (G.shm->private_map && !ctr_mem_ok(G.shm->mapped, G.shm->size, true))
        return NULL;
    return ctr_memblock_host(G.shm);
}

static uint32_t load32(const uint8_t *p) { return rl_guest_order32(__atomic_load_n((const uint32_t *)(const void *)p, __ATOMIC_ACQUIRE)); }

static bool cas32(uint8_t *p, uint32_t old, uint32_t v)
{
    uint32_t e = rl_guest_order32(old);
    return __atomic_compare_exchange_n((uint32_t *)(void *)p, &e, rl_guest_order32(v), false, __ATOMIC_SEQ_CST,
                                       __ATOMIC_SEQ_CST);
}

void ctr_gsp_irq(uint32_t irq)
{
    uint8_t *m = shm();
    if (!m)
        return;
    for (uint32_t i = 0; i < QUEUES; i++) {
        if (!G.q[i].used)
            continue;
        uint8_t *h = m + 0x40u * i;
        for (;;) {
            uint32_t old = load32(h), cur = old & 0xFFu, count = old >> 8 & 0xFFu, v;
            if (count >= IRQ_SLOTS) {
                v = old | 1u << 16;
            } else {
                h[0xC + (cur + count) % IRQ_SLOTS] = (uint8_t)irq;
                v = (old & ~0xFF00u) | (count + 1u) << 8;
            }
            if (cas32(h, old, v))
                break;
        }
        ctr_event *e = G.q[i].ev;
        if (e) {
            e->signaled = true;
            ctr_obj_signaled(&e->o);
        }
    }
}

static uint64_t dim_bytes(uint32_t dim, uint32_t fmt) { return (uint64_t)(dim & 0xFFFFu) * (dim >> 16) * ctr_px_bytes(fmt); }

/** @brief 3dbrew GPU/External Registers: downscaled transfers program the dimensions before the box filter. */
static void display_transfer(uint32_t in_va, uint32_t out_va, uint32_t in_dim, uint32_t out_dim, uint32_t flags)
{
    ctr_xfer x = { in_dim & 0xFFFFu, in_dim >> 16, out_dim & 0xFFFFu, out_dim >> 16, flags };
    uint32_t scale = flags >> 24 & 3u;
    if (scale == CTR_XF_SCALE_X || scale == CTR_XF_SCALE_XY)
        x.out_w /= 2;
    if (scale == CTR_XF_SCALE_XY)
        x.out_h /= 2;
    uint64_t in_size = dim_bytes(in_dim, flags >> 8), out_size = dim_bytes(x.out_w | x.out_h << 16, flags >> 12);
    const uint8_t *in = span(in_va, in_size, false);
    uint8_t *out = span(out_va, out_size, true);
    if (!in || !out || !ctr_display_transfer(in, (size_t)in_size, out, (size_t)out_size, &x))
        rl_log(RL_LOG_WARN, "3ds", "gsp: display transfer 0x%08x -> 0x%08x (%ux%u -> %ux%u, flags 0x%08x) skipped: "
               "a buffer is not mapped", in_va, out_va, x.in_w, x.in_h, x.out_w, x.out_h, flags);
}

/** @brief The bytes a texture copy side of size bytes in lines of line spans. */
static uint64_t copy_extent(uint32_t size, uint32_t line)
{
    uint64_t w = (line & 0xFFFFu) * 16ull, g = (line >> 16) * 16ull;
    if (!w)
        return size;
    uint64_t full = size / w, rest = size % w;
    return full * (w + g) + rest - (rest || !full ? 0 : g);
}

static void texture_copy(uint32_t in_va, uint32_t out_va, uint32_t size, uint32_t in_line, uint32_t out_line)
{
    uint64_t in_size = copy_extent(size, in_line), out_size = copy_extent(size, out_line);
    const uint8_t *in = span(in_va, in_size, false);
    uint8_t *out = span(out_va, out_size, true);
    if (!in || !out || !ctr_texture_copy(in, (size_t)in_size, out, (size_t)out_size, size, in_line, out_line))
        rl_log(RL_LOG_WARN, "3ds", "gsp: texture copy 0x%08x -> 0x%08x of %u bytes skipped: a buffer is not mapped",
               in_va, out_va, size);
}

static void memory_fill(uint32_t start, uint32_t end, uint32_t value, uint32_t control)
{
    if (!start || end <= start)
        return;
    uint8_t *p = span(start, end - start, true);
    if (p)
        ctr_memory_fill(p, end - start, value, control >> 8 & 3u);
    else
        rl_log(RL_LOG_WARN, "3ds", "gsp: memory fill 0x%08x..0x%08x skipped: not mapped", start, end);
}

void ctr_gsp_pica_list_executed(void) { G.pica_list_executed = true; }

static bool command_list(uint32_t addr, uint32_t size, uint32_t flags)
{
    G.last = (ctr_gsp_cmdlist){ addr, size, flags };
    G.lists++;
    G.pica_list_executed = false;
    if (G.hook)
        G.hook(&G.last, G.hook_user);
    return !G.pica_list_executed || !pica_irq_extended();
}

static void dma(uint32_t src, uint32_t dst, uint32_t size)
{
    const uint8_t *in = span(src, size, false);
    uint8_t *out = span(dst, size, true);
    if (in && out)
        memmove(out, in, size);
    else
        rl_log(RL_LOG_WARN, "3ds", "gsp: DMA 0x%08x -> 0x%08x of %u bytes skipped: not mapped", src, dst, size);
}

/// coverage: 3ds/gpu gpuext:0x10400010 gpuext:0x10400014 gpuext:0x10400018 gpuext:0x1040001C gpuext:0x10400020 gpuext:0x10400024 gpuext:0x10400028 gpuext:0x1040002C gpuext:0x10400C00 gpuext:0x10400C04 gpuext:0x10400C08 gpuext:0x10400C0C gpuext:0x10400C10 gpuext:0x10400C18 gpuext:0x10400C20 gpuext:0x10400C24 gpuext:0x10400C28 gpuext:0x104018E0 gpuext:0x104018E8 gpuext:0x104018F0
/** @brief A register write started the engine it controls. */
static void started(uint32_t gx_off, uint32_t v)
{
    if ((gx_off == 0x1Cu || gx_off == 0x2Cu) && (v & 1u)) {
        uint32_t base = gx_off - 0xCu;
        uint32_t end = *reg(base + 4u) << 3;
        uint32_t last = end ? ctr_gsp_to_virt(end - 1u) : 0;
        memory_fill(ctr_gsp_to_virt(*reg(base) << 3), last ? last + 1u : 0, *reg(base + 8u), v);
        *reg(gx_off) = (v & ~1u) | 2u;
        ctr_gsp_irq(gx_off == 0x1Cu ? CTR_IRQ_PSC0 : CTR_IRQ_PSC1);
    } else if (gx_off == 0xC18u && (v & 1u)) {
        uint32_t in = ctr_gsp_to_virt(*reg(0xC00u) << 3), out = ctr_gsp_to_virt(*reg(0xC04u) << 3), flags = *reg(0xC10u);
        if (flags & CTR_XF_RAW_COPY)
            texture_copy(in, out, *reg(0xC20u), *reg(0xC24u), *reg(0xC28u));
        else
            display_transfer(in, out, *reg(0xC0Cu), *reg(0xC08u), flags);
        *reg(gx_off) = (v & ~1u) | 1u << 8;
        ctr_gsp_irq(CTR_IRQ_PPF);
    } else if (gx_off == 0x18F0u && (v & 1u)) {
        bool relay_completion = command_list(ctr_gsp_to_virt(*reg(0x18E8u) << 3), *reg(0x18E0u) << 3, 0);
        *reg(gx_off) = 0;
        if (relay_completion)
            ctr_gsp_irq(CTR_IRQ_P3D);
    }
}

void ctr_gsp_reg_write(uint32_t off, uint32_t v)
{
    if (off == CTR_TOP_FILL || off == CTR_BOTTOM_FILL) {
        ctr_lcd_fill_write(off, v);
        return;
    }
    if (off < CTR_GX_REGS || off - CTR_GX_REGS >= CTR_GX_REGS_SIZE)
        return;
    uint32_t gx_off = (off - CTR_GX_REGS) & ~3u;
    /// coverage: 3ds/gpu gpuext:0x10400480 gpuext:0x10400484 gpuext:0x10400580 gpuext:0x10400584
    if (gx_off == 0x480u || gx_off == 0x580u) {
        G.index[gx_off == 0x580u] = (uint8_t)v;
        return;
    }
    if (gx_off == 0x484u || gx_off == 0x584u) {
        uint32_t screen = gx_off == 0x584u;
        G.colour[screen][G.index[screen]++] = v & 0xFFFFFFu;
        return;
    }
    if (gx_off >= PICA_IRQ_ACK && gx_off <= PICA_IRQ_AUTOSTOP) {
        if (gx_off == PICA_IRQ_STAT || gx_off == PICA_IRQ_STAT + 4u)
            return;
        if (gx_off < PICA_IRQ_REQ)
            gx_off += PICA_IRQ_REQ - PICA_IRQ_ACK;
        if (gx_off == PICA_IRQ_AUTOSTOP)
            v &= 1u;
        *reg(gx_off) = v;
        if (pica_irq_edge())
            ctr_gsp_irq(CTR_IRQ_P3D);
        return;
    }
    if (gx_off == 0 || gx_off == 0x034u || gx_off == 0x450u || gx_off == 0x454u || gx_off == 0x550u || gx_off == 0x554u)
        return;
    if (gx_off == 0x478u || gx_off == 0x578u)
        v = (v & ~0x20000u) | (*reg(gx_off) & ~v & 0x20000u);
    *reg(gx_off) = v;
    started(gx_off, v);
}

/** @brief A framebuffer info (GSPGPU_FramebufferInfo's seven words) for screen takes effect. */
static void buffer_swap(uint32_t screen, const uint32_t info[7])
{
    uint32_t base = screen ? 0x500u : 0x400u, b = info[0] & 1u;
    *reg(base + (b ? 0x6Cu : 0x68u)) = ctr_gsp_to_phys(info[1]);
    *reg(base + (b ? 0x98u : 0x94u)) = ctr_gsp_to_phys(info[2]);
    *reg(base + 0x70u) = (*reg(base + 0x70u) & 0xFFFF0000u) | (info[4] & 0xFFFFu);
    *reg(base + 0x90u) = info[3];
    ctr_gsp_reg_write(CTR_GX_REGS + base + 0x78u, info[5] & 1u);
}

/// coverage: 3ds/gpu gpuext:0x10400468 gpuext:0x1040046C gpuext:0x10400470 gpuext:0x10400478 gpuext:0x10400490 gpuext:0x10400494 gpuext:0x10400498 gpuext:0x10400568 gpuext:0x1040056C gpuext:0x10400570 gpuext:0x10400578 gpuext:0x10400590 gpuext:0x10400594 gpuext:0x10400598
void ctr_gsp_screen_get(uint32_t screen, ctr_gsp_screen *out)
{
    uint32_t base = screen ? 0x500u : 0x400u, b = *reg(base + 0x78u) & 1u, fmt = *reg(base + 0x70u);
    out->format = fmt & 7u;
    out->colour = G.colour[screen != 0];
    out->enabled = (*reg(base + 0x74u) & 1u) != 0;
    /// coverage: 3ds/gpu gpuext:0x104000C0
    out->force_backlight = (*reg(0xC0u) & 0x20000000u) != 0;
    out->stride = *reg(base + 0x90u);
    out->select = b;
    out->left = *reg(base + (b ? 0x6Cu : 0x68u));
    out->right = *reg(base + (b ? 0x98u : 0x94u));
    out->stereo = !screen && (fmt & 1u << 5);
    out->wide = !screen && !(fmt & 0x70u);
}

/// coverage: 3ds/gpu gpuext:0x10400474 gpuext:0x10400574
/** @brief 3dbrew GPU/External Registers, PDC control: bit 0 enables the controller and bit 9 masks VBlank.
 * Both start with libctru gspHardwareInit's control word so a client using only SetBufferSwap gets refresh events. */
static bool pdc_vblank_enabled(uint32_t base) { return (*reg(base + 0x74u) & 0x201u) == 1u; }

static void pdc_latch(uint32_t s, uint64_t now)
{
    uint32_t base = s ? 0x500u : 0x400u;
    uint64_t width = *reg(base + 0x24u) + 1ull, height = *reg(base) + 1ull;
    uint64_t pixels = width > UINT64_MAX / 1000000000ull / 24u / height ? 0 : width * height;
    G.scan[s] = (pdc_scan){ now, width, pixels };
}

/// coverage: 3ds/gpu gpuext:0x10400400 gpuext:0x10400424 gpuext:0x10400500 gpuext:0x10400524
/** @brief 3dbrew GPU/External Registers: VClock = (ARM11 / 24) / (HTotal + 1) / (VTotal + 1).
 * Sample each divider at the beginning of its own frame. The initial totals match libctru gspHardwareInit. */
uint64_t ctr_gsp_next_vblank(bool *top)
{
    uint64_t now = ctr_ticks();
    for (uint32_t s = 0; s < 2; s++) {
        if (G.remaining[s])
            continue;
        if (!G.scan[s].width)
            pdc_latch(s, now);
        if (!G.scan[s].pixels)
            return 0;
        G.remaining[s] = G.scan[s].pixels * 24u;
    }
    *top = G.remaining[0] <= G.remaining[1];
    uint64_t ticks = G.remaining[*top ? 0 : 1];
    G.remaining[0] -= ticks;
    G.remaining[1] -= ticks;
    return ticks;
}

void ctr_gsp_vblank(void)
{
    uint8_t *m = shm();
    if (m)
        for (uint32_t i = 0; i < QUEUES; i++) {
            if (!G.q[i].used)
                continue;
            for (uint32_t s = 0; s < 2; s++) {
                if (G.remaining[s])
                    continue;
                uint8_t *h = m + 0x200u + 0x80u * i + 0x40u * s;
                uint32_t old = load32(h);
                if (!(old >> 8 & 0xFFu))
                    continue;
                uint32_t info[7];
                for (uint32_t k = 0; k < 7; k++)
                    info[k] = load32(h + 4u + 0x1Cu * (old & 1u) + 4u * k);
                buffer_swap(s, info);
                while (!cas32(h, old, old & ~0xFF00u))
                    old = load32(h);
            }
        }
    for (uint32_t s = 0; s < 2; s++) {
        if (G.remaining[s] || !(G.snapshot_pending & (1u << s)))
            continue;
        buffer_swap(s, G.snapshot_flip[s]);
        G.snapshot_pending &= ~(1u << s);
    }
    uint64_t now = ctr_ticks();
    for (uint32_t s = 0; s < 2; s++)
        if (!G.remaining[s])
            pdc_latch(s, now);
    if (!G.remaining[0] && pdc_vblank_enabled(0x400u)) {
        *reg(0x478u) |= 1u << 17;
        ctr_gsp_irq(CTR_IRQ_VBLANK0);
    }
    if (!G.remaining[1] && pdc_vblank_enabled(0x500u)) {
        *reg(0x578u) |= 1u << 17;
        ctr_gsp_irq(CTR_IRQ_VBLANK1);
        if (G.snapshot_waiter) {
            ctr_wake(G.snapshot_waiter, CTR_OK, -1);
            G.snapshot_waiter = NULL;
        }
    }
}

/** @brief Runs one GX command (gx.c's eight words). A dual fill relays only PSC0 (3dbrew GSP Shared Memory). */
static void gx_command(const uint32_t *c)
{
    switch (c[0] & 0xFFu) {
    case 0:
        dma(c[1], c[2], c[3]);
        ctr_gsp_irq(CTR_IRQ_DMA);
        break;
    case 1: {
        *reg(PICA_IRQ_REQ) = 0;
        bool ack_edge = pica_irq_edge() && pica_irq_extended();
        if (ack_edge)
            ctr_gsp_irq(CTR_IRQ_P3D);
        if (command_list(c[1], c[2], c[3]) && !ack_edge)
            ctr_gsp_irq(CTR_IRQ_P3D);
        break;
    }
    case 2:
        if (c[1])
            memory_fill(c[1], c[3], c[2], c[7] & 0xFFFFu);
        if (c[4])
            memory_fill(c[4], c[6], c[5], c[7] >> 16);
        if (c[1] || c[4])
            ctr_gsp_irq(c[1] ? CTR_IRQ_PSC0 : CTR_IRQ_PSC1);
        break;
    case 3:
        display_transfer(c[1], c[2], c[3], c[4], c[5]);
        ctr_gsp_irq(CTR_IRQ_PPF);
        break;
    case 4:
        texture_copy(c[1], c[2], c[3], c[4], c[5]);
        ctr_gsp_irq(CTR_IRQ_PPF);
        break;
    case 5:
        break;
    default:
        rl_log(RL_LOG_WARN, "3ds", "gsp: GX command 0x%02x skipped (unknown)", c[0] & 0xFFu);
        break;
    }
}

/** @brief Runs every command in thread i's GX command queue. */
static void run_queue(uint8_t *m, uint32_t i)
{
    uint8_t *q = m + 0x800u + 0x200u * i;
    for (;;) {
        uint32_t old = load32(q), idx = old & 0xFFu, total = old >> 8 & 0xFFu;
        if (!total || idx >= CMD_SLOTS)
            return;
        uint32_t c[8];
        for (uint32_t k = 0; k < 8; k++)
            c[k] = load32(q + 0x20u * (1u + idx) + 4u * k);
        gx_command(c);
        for (;;) {
            total = old >> 8 & 0xFFu;
            uint32_t v = (old & 0xFFFF0000u) | (idx + 1u) % CMD_SLOTS | (total - 1u) << 8;
            if (cas32(q, old, v))
                break;
            old = load32(q);
        }
    }
}

static const char *gpu_command(uint32_t id)
{
    static const char *const names[] = { NULL,
                                         "WriteHWRegs",
                                         "WriteHWRegsWithMask",
                                         "WriteHWRegRepeat",
                                         "ReadHWRegs",
                                         "SetBufferSwap",
                                         "SetCommandList",
                                         "RequestDma",
                                         "FlushDataCache",
                                         "InvalidateDataCache",
                                         "RegisterInterruptEvents",
                                         "SetLcdForceBlack",
                                         "TriggerCmdReqQueue",
                                         "SetDisplayTransfer",
                                         "SetTextureCopy",
                                         "SetMemoryFill",
                                         "SetAxiConfigQoSMode",
                                         "SetPerfLogMode",
                                         "GetPerfLog",
                                         "RegisterInterruptRelayQueue",
                                         "UnregisterInterruptRelayQueue",
                                         "TryAcquireRight",
                                         "AcquireRight",
                                         "ReleaseRight",
                                         "ImportDisplayCaptureInfo",
                                         "SaveVramSysArea",
                                         "RestoreVramSysArea",
                                         "ResetGpuCore",
                                         "SetLedForceOff",
                                         "SetTestCommand",
                                         "SetInternalPriorities",
                                         "StoreDataCache" };
    return id < sizeof names / sizeof names[0] ? names[id] : NULL;
}

static void reply(uint32_t *cmd, uint32_t id, uint32_t res)
{
    cmd[1] = res;
    ctr_ipc_reply(cmd, id, 1, NULL, 0);
}

/** @brief The static buffer of index in the request, NULL when it has none. */
static const uint32_t *static_of(const ctr_ipc_req *r, uint32_t index, uint32_t *addr, uint32_t *size)
{
    for (uint32_t i = 0; i < r->static_count; i++)
        if (r->statics[i].index == index) {
            *addr = r->statics[i].addr;
            *size = r->statics[i].size;
            return addr;
        }
    return NULL;
}

static uint32_t write_regs(const ctr_ipc_req *r, uint32_t base, uint32_t size, uint32_t mode)
{
    uint32_t da, ds, ma = 0, ms = 0;
    if ((base | size) & 3u || size > 0x80u || !static_of(r, 0, &da, &ds) || ds < size)
        return CTR_WRONG_ARG;
    if (mode == 1 && (!static_of(r, 1, &ma, &ms) || ms < size))
        return CTR_WRONG_ARG;
    for (uint32_t i = 0; i < size; i += 4u) {
        uint32_t off = mode == 2 ? base : base + i, v = ctr_read32(da + i);
        if (mode == 1) {
            uint32_t mask = ctr_read32(ma + i);
            v = (ctr_gsp_reg_read(off) & ~mask) | (v & mask);
        }
        ctr_gsp_reg_write(off, v);
    }
    return CTR_OK;
}

static uint32_t read_regs(ctr_thread *t, uint32_t *cmd, uint32_t base, uint32_t size)
{
    if ((base | size) & 3u || size > 0x80u)
        return CTR_WRONG_ARG;
    uint32_t words[0x20], addr = 0;
    for (uint32_t i = 0; i < size; i += 4u)
        words[i / 4u] = rl_guest_order32(ctr_gsp_reg_read(base + i));
    if (!ctr_ipc_static_out(t, 0, words, size, &addr))
        return CTR_WRONG_ARG;
    cmd[2] = size << 14 | 2u;
    cmd[3] = addr;
    return CTR_OK;
}

static int32_t queue_of(const ctr_session *s)
{
    for (uint32_t i = 0; i < QUEUES; i++)
        if (G.q[i].used && G.q[i].owner == s)
            return (int32_t)i;
    return -1;
}

static void drop_queue(uint32_t i)
{
    if (G.snapshot_saved && G.snapshot_slot == (int32_t)i) {
        G.snapshot_saved = false;
        G.snapshot_showing = false;
    }
    if (G.q[i].ev)
        ctr_obj_unref(&G.q[i].ev->o);
    G.q[i] = (gsp_queue){ 0 };
}

static int register_queue(ctr_thread *t, ctr_session *s, uint32_t *cmd, ctr_ipc_req *r)
{
    ctr_event *ev = r->handle_count && r->handles[0]->kind == CTR_K_EVENT ? (ctr_event *)r->handles[0] : NULL;
    int32_t slot = -1;
    for (uint32_t i = 0; i < QUEUES && slot < 0; i++)
        if (!G.q[i].used)
            slot = (int32_t)i;
    if (!ev || slot < 0) {
        ctr_ipc_req_free(r);
        reply(cmd, GPU_REGISTER_IRQ_QUEUE, ev ? CTR_OUT_OF_RANGE : CTR_INVALID_HANDLE);
        return 0;
    }
    if (!G.shm) {
        uint32_t h;
        if (ctr_memblock_create(0, SHM_SIZE, CTR_PERM_R | CTR_PERM_W, CTR_PERM_R | CTR_PERM_W, &h) != CTR_OK) {
            ctr_ipc_req_free(r);
            reply(cmd, GPU_REGISTER_IRQ_QUEUE, CTR_OUT_OF_MEMORY);
            return 0;
        }
        G.shm = ctr_handle_kind(t, h, CTR_K_MEMBLOCK);
        ctr_obj_ref(&G.shm->o);
        ctr_handle_close(h);
    }
    ctr_obj_ref(&ev->o);
    G.q[slot] = (gsp_queue){ .used = true, .ev = ev, .owner = s, .flags = cmd[1] };
    ctr_ipc_req_free(r);
    uint8_t *m = shm();
    memset(m + 0x40u * (uint32_t)slot, 0, 0x40u);
    memset(m + 0x200u + 0x80u * (uint32_t)slot, 0, 0x80u);
    memset(m + 0x800u + 0x200u * (uint32_t)slot, 0, 0x200u);
    cmd[1] = G.registered_once ? CTR_OK : FIRST_REGISTER;
    cmd[2] = (uint32_t)slot;
    G.registered_once = true;
    ctr_obj *o = &G.shm->o;
    ctr_ipc_reply(cmd, GPU_REGISTER_IRQ_QUEUE, 2, &o, 1);
    return 0;
}

static void capture_info(uint32_t *cmd)
{
    for (uint32_t s = 0; s < 2; s++) {
        ctr_gsp_screen sc;
        ctr_gsp_screen_get(s, &sc);
        uint32_t base = s ? 0x500u : 0x400u;
        cmd[2 + 4 * s] = ctr_gsp_to_virt(sc.left);
        cmd[3 + 4 * s] = ctr_gsp_to_virt(sc.right);
        cmd[4 + 4 * s] = *reg(base + 0x70u) & 0xFFFFu;
        cmd[5 + 4 * s] = sc.stride;
    }
    cmd[1] = CTR_OK;
    ctr_ipc_reply(cmd, GPU_IMPORT_CAPTURE_INFO, 9, NULL, 0);
}

static int gpu_cache_request(rl_ctx *c, ctr_session *s, uint32_t *cmd, bool own_process)
{
    uint32_t id = ctr_ipc_id(cmd[0]), addr = cmd[1], size = cmd[2];
    if (cmd[0] != ctr_ipc_header(id, 2, 2) || cmd[3] || !own_process)
        return ctr_ipc_unknown(c, s, cmd[0]);
    bool linear = ctr_linear_range(addr, size ? size : 1);
    bool vram = addr >= CTR_VRAM && addr - CTR_VRAM < CTR_VRAM_SIZE;
    if (!linear && (id != GPU_INVALIDATE_DATA_CACHE || !vram)) {
        reply(cmd, id, 0xE0E02BF5u);
        return 0;
    }
    if (!size || (vram && size > CTR_VRAM_SIZE - (addr - CTR_VRAM)) || !ctr_mem_ok(addr, size, false))
        return ctr_ipc_unknown(c, s, cmd[0]);
    reply(cmd, id, CTR_OK);
    return 0;
}

typedef struct snapshot_plane {
    uint8_t *src, *dst;
    uint32_t source_stride, row_bytes, lines;
} snapshot_plane;

static bool prepare_snapshot_plane(snapshot_plane *plane, uint32_t addr, uint32_t dst,
                                   uint32_t stride, uint32_t row_bytes, uint32_t lines)
{
    uint64_t from_bytes = (uint64_t)stride * (lines - 1u) + row_bytes;
    uint8_t *source = addr ? span(addr, from_bytes, false) : NULL;
    uint8_t *target = span(dst, (uint64_t)row_bytes * lines, true);
    if (!target || (addr && (!source || stride < row_bytes)))
        return false;
    if (source && addr >= CTR_VRAM && addr - CTR_VRAM < CTR_VRAM_SIZE) {
        if (from_bytes > CTR_VRAM_SIZE - (addr - CTR_VRAM))
            return false;
        source = saved_vram + (addr - CTR_VRAM);
    }
    *plane = (snapshot_plane){ source, target, stride, row_bytes, lines };
    return true;
}

static bool prepare_snapshot(void)
{
    static const uint32_t dest[3] = { CTR_VRAM + 0x273000u, CTR_VRAM + 0x2B9800u, CTR_VRAM + 0x4C7800u };
    static const uint8_t bytes[5] = { 4, 3, 2, 2, 2 };
    snapshot_plane planes[3] = { 0 };
    uint32_t original[2][7] = { 0 }, flip[2][7] = { 0 };
    uint32_t screens = 0;
    uint8_t *vram = span(CTR_VRAM, CTR_VRAM_SIZE, true);
    if (!vram)
        return false;
    for (uint32_t s = 0; s < 2; s++) {
        uint32_t base = s ? 0x500u : 0x400u;
        uint32_t active = *reg(base + 0x78u) & 1u;
        uint32_t left = *reg(base + (active ? 0x6Cu : 0x68u));
        uint32_t right = *reg(base + (active ? 0x98u : 0x94u));
        uint32_t stride = *reg(base + 0x90u), mode = *reg(base + 0x70u) & 0xFFFFu;
        if (!left && !right && !stride)
            continue;
        uint32_t fmt = mode & 7u;
        if ((left && !ctr_gsp_to_virt(left)) || (right && !ctr_gsp_to_virt(right)) ||
            fmt == 0 || fmt >= sizeof bytes || !pdc_vblank_enabled(base))
            return false;
        bool wide = !s && !(mode & 0x70u);
        if (wide && stride > UINT32_MAX / 2u)
            return false;
        uint32_t src_stride = wide ? stride * 2u : stride;
        uint32_t row = 240u * bytes[fmt], lines = s ? 320u : 400u, i = s ? 2u : 0u;
        original[s][0] = original[s][5] = flip[s][0] = flip[s][5] = active;
        original[s][1] = ctr_gsp_to_virt(left);
        original[s][2] = ctr_gsp_to_virt(right);
        original[s][3] = stride;
        original[s][4] = mode;
        if (!prepare_snapshot_plane(&planes[i], original[s][1], dest[i], src_stride, row, lines) ||
            (!s && !prepare_snapshot_plane(&planes[1], original[s][2], dest[1], src_stride, row, lines)))
            return false;
        flip[s][1] = dest[i];
        flip[s][2] = s ? original[s][2] : dest[1];
        flip[s][3] = row;
        flip[s][4] = wide ? (mode & ~0x70u) | 0x40u : mode;
        screens |= 1u << s;
    }
    memcpy(saved_vram, vram, sizeof saved_vram);
    for (uint32_t i = 0; i < 3; i++) {
        snapshot_plane *p = &planes[i];
        for (uint32_t y = 0; y < p->lines; y++) {
            uint8_t *dst = p->dst + (size_t)y * p->row_bytes;
            if (p->src)
                memcpy(dst, p->src + (size_t)y * p->source_stride, p->row_bytes);
            else
                memset(dst, 0, p->row_bytes);
        }
    }
    memcpy(G.snapshot_original, original, sizeof original);
    memcpy(G.snapshot_flip, flip, sizeof flip);
    G.snapshot_pending = G.snapshot_screens = screens;
    return true;
}

static int gpu_snapshot_request(rl_ctx *c, ctr_thread *t, ctr_session *s, uint32_t *cmd, int32_t slot)
{
    uint32_t id = ctr_ipc_id(cmd[0]);
    if (id == GPU_RESTORE_VRAM_SYS_AREA && !G.snapshot_saved) {
        reply(cmd, id, CTR_OK);
        return 0;
    }
    if (G.right != s || G.snapshot_waiter || G.snapshot_pending ||
        !pdc_vblank_enabled(0x500u) || (G.snapshot_saved && G.snapshot_slot != slot))
        return ctr_ipc_unknown(c, s, cmd[0]);
    if (id == GPU_SAVE_VRAM_SYS_AREA) {
        if (G.snapshot_showing || !prepare_snapshot())
            return ctr_ipc_unknown(c, s, cmd[0]);
        G.snapshot_saved = G.snapshot_showing = true;
        G.snapshot_slot = slot;
    } else {
        uint8_t *vram = span(CTR_VRAM, CTR_VRAM_SIZE, true);
        if (!vram || ((G.snapshot_screens & 1u) && !pdc_vblank_enabled(0x400u)))
            return ctr_ipc_unknown(c, s, cmd[0]);
        memcpy(vram, saved_vram, sizeof saved_vram);
        memcpy(G.snapshot_flip, G.snapshot_original, sizeof G.snapshot_flip);
        G.snapshot_pending = G.snapshot_screens;
        G.snapshot_showing = false;
    }
    t->wn = 0;
    t->wdone = false;
    G.snapshot_waiter = t;
    ctr_block(t, 0);
    reply(cmd, id, CTR_OK);
    return 0;
}

/// coverage:region 3ds/ipc kind=cases prefix=gsp::Gpu:
static int gpu_handle(rl_ctx *c, ctr_session *s, uint32_t *cmd)
{
    ctr_thread *t = ctr_self(c);
    uint32_t id = ctr_ipc_id(cmd[0]);
    ctr_ipc_req r;
    const char *why;
    uint32_t res = ctr_ipc_parse(t, cmd, &r, &why);
    if (res != CTR_OK) {
        reply(cmd, id, res);
        return 0;
    }
    switch (id) {
    case GPU_WRITE_HW_REGS:
    case GPU_WRITE_HW_REGS_MASK:
    case GPU_WRITE_HW_REG_REPEAT: {
        uint32_t base = cmd[1], size = cmd[2];
        res = write_regs(&r, base, size, id == GPU_WRITE_HW_REGS ? 0 : id == GPU_WRITE_HW_REGS_MASK ? 1 : 2);
        ctr_ipc_req_free(&r);
        reply(cmd, id, res);
        return 0;
    }
    case GPU_READ_HW_REGS:
        ctr_ipc_req_free(&r);
        res = read_regs(t, cmd, cmd[1], cmd[2]);
        cmd[1] = res;
        cmd[0] = ctr_ipc_header(id, 1, res == CTR_OK ? 2 : 0);
        return 0;
    case GPU_SET_BUFFER_SWAP: {
        ctr_ipc_req_free(&r);
        uint32_t screen = cmd[1];
        if (screen > 1) {
            reply(cmd, id, CTR_OUT_OF_RANGE);
            return 0;
        }
        buffer_swap(screen, cmd + 2);
        reply(cmd, id, CTR_OK);
        return 0;
    }
    case GPU_SET_COMMAND_LIST:
    case GPU_REQUEST_DMA: {
        uint32_t expected = id == GPU_SET_COMMAND_LIST ? 0x00060082u : 0x000700C2u;
        ctr_ipc_req_free(&r);
        if (cmd[0] != expected)
            return ctr_ipc_unknown(c, s, cmd[0]);
        reply(cmd, id, CTR_OK);
        return 0;
    }
    case GPU_SET_LCD_FORCE_BLACK:
        ctr_ipc_req_free(&r);
        ctr_lcd_force_black((cmd[1] & 0xFFu) != 0);
        reply(cmd, id, CTR_OK);
        return 0;
    case GPU_TRIGGER_CMD_REQ_QUEUE: {
        ctr_ipc_req_free(&r);
        uint8_t *m = shm();
        if (m)
            for (uint32_t i = 0; i < QUEUES; i++)
                if (G.q[i].used)
                    run_queue(m, i);
        reply(cmd, id, CTR_OK);
        return 0;
    }
    case GPU_REGISTER_IRQ_QUEUE:
        return register_queue(t, s, cmd, &r);
    case GPU_UNREGISTER_IRQ_QUEUE: {
        ctr_ipc_req_free(&r);
        int32_t q = queue_of(s);
        if (q >= 0)
            drop_queue((uint32_t)q);
        reply(cmd, id, CTR_OK);
        return 0;
    }
    case GPU_TRY_ACQUIRE_RIGHT:
    case GPU_ACQUIRE_RIGHT:
        ctr_ipc_req_free(&r);
        if (!G.right)
            G.right = s;
        reply(cmd, id, G.right == s ? CTR_OK : CTR_NOT_OWNER);
        return 0;
    case GPU_RELEASE_RIGHT:
        ctr_ipc_req_free(&r);
        if (G.right == s)
            G.right = NULL;
        reply(cmd, id, CTR_OK);
        return 0;
    case GPU_IMPORT_CAPTURE_INFO:
        ctr_ipc_req_free(&r);
        capture_info(cmd);
        return 0;
    case GPU_GET_PERF_LOG:
        ctr_ipc_req_free(&r);
        memset(cmd + 2, 0, 0x38u);
        cmd[1] = CTR_OK;
        ctr_ipc_reply(cmd, id, 15, NULL, 0);
        return 0;
    /** @brief 3dbrew GSPGPU:StoreDataCache restricts the request to LINEAR memory.
     * The current-process mapping is already coherent; there is no host cache flush. */
    case GPU_STORE_DATA_CACHE: {
        uint32_t at = cmd[1], size = cmd[2];
        bool packet = cmd[0] == 0x001F0082u && cmd[3] == 0;
        bool process = r.handle_count == 1 && r.handles[0]->kind == CTR_K_PROCESS;
        ctr_ipc_req_free(&r);
        if (!packet || !size || !ctr_linear_range(at, size) || !ctr_mem_ok(at, size, false))
            return ctr_ipc_unknown(c, s, cmd[0]);
        reply(cmd, id, process ? CTR_OK : CTR_INVALID_HANDLE);
        return 0;
    }
    case GPU_FLUSH_DATA_CACHE:
    case GPU_INVALIDATE_DATA_CACHE: {
        bool own_process = r.handle_count == 1 && r.handles[0] == ctr_handle_get(t, CTR_CUR_PROCESS);
        ctr_ipc_req_free(&r);
        return gpu_cache_request(c, s, cmd, own_process);
    }
    case GPU_SAVE_VRAM_SYS_AREA:
    case GPU_RESTORE_VRAM_SYS_AREA: {
        ctr_ipc_req_free(&r);
        if (cmd[0] != ctr_ipc_header(id, 0, 0))
            return ctr_ipc_unknown(c, s, cmd[0]);
        int32_t slot = queue_of(s);
        if (slot < 0 || !(G.q[slot].flags & 1u)) {
            reply(cmd, id, 0xD8202A06u);
            return 0;
        }
        return gpu_snapshot_request(c, t, s, cmd, slot);
    }
    case GPU_RESET_GPU_CORE:
        ctr_ipc_req_free(&r);
        if (cmd[0] != 0x001B0000u || G.right == s)
            return ctr_ipc_unknown(c, s, cmd[0]);
        reply(cmd, id, 0xD8202A06u);
        return 0;
    case GPU_SET_INTERNAL_PRIORITIES:
        ctr_ipc_req_free(&r);
        if (cmd[0] != 0x001E0080u)
            return ctr_ipc_unknown(c, s, cmd[0]);
        if (cmd[1] >= 0x40u || cmd[2] >= 0x40u) {
            reply(cmd, id, 0xE0E02BE8u);
            return 0;
        }
        if (cmd[1] < 0x10u || cmd[2] < 0x11u)
            return ctr_ipc_unknown(c, s, cmd[0]);
        if (!G.priorities_notice) {
            G.priorities_notice = true;
            rl_log(RL_LOG_WARN, "3ds", "GSP SetInternalPriorities: accepted; synchronous dispatch has no worker priorities");
        }
        reply(cmd, id, CTR_OK);
        return 0;
    case GPU_SET_AXI_CONFIG_QOS_MODE:
    case GPU_SET_PERF_LOG_MODE:
    case GPU_SET_LED_FORCE_OFF:
        ctr_ipc_req_free(&r);
        reply(cmd, id, CTR_OK);
        return 0;
    default:
        ctr_ipc_req_free(&r);
        return ctr_ipc_unknown(c, s, cmd[0]);
    }
}

/// coverage:end
const ctr_service ctr_srv_gsp_gpu = { "gsp::Gpu", gpu_handle, gpu_command };
