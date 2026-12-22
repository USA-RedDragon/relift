/**
 * @file gpu.c
 * @brief The GPU's command side (ps1.h): GP0 (0x1F801810) gathers command
 * words into whole commands, GP1 (0x1F801814) runs display control
 * commands, and GPUSTAT reads the state they leave. Whole GP0 commands go
 * to a renderer the run layer installs (rl_ps1_set_gpu_sink); without one
 * they are counted and dropped. A VRAM upload (GP0 0xA0) goes to the
 * renderer as its three header words, then each data word on its own
 * (rl_ps1_gpu_sink.data); a VRAM download (0xC0) reads back zeros until a
 * renderer answers it. GP1(0x10) answers the draw area, offset and texture
 * window from the GP0 E2 to E5 values it keeps, and the GPU version (2)
 * for index 7. The GPU
 * is DMA channel 2's device: its port feeds GP0 and reads GPUREAD.
 *
 * GPUSTAT's ready bits reflect GP0 FIFO occupancy and the modeled busy
 * deadline. Texture and CLUT caches are not modeled.
 *
 * Facts: psx-spx "GPU", "GPU Status Register" and "GPU Render
 * Attribute Commands", and the hardware logs of ps1-tests gpu/gpustat and
 * gpu/gp0-e1 (MIT): GPUSTAT bit 25 follows the DMA direction (0 for off,
 * FIFO room for FIFO DMA, bit 28 for CPU-to-GP0, bit 27 for GPUREAD-to-CPU); E1 sets GPUSTAT bits 0
 * to 10, and bit 15 (texture disable) from bit 11 while GP1(0x09) allows
 * it; while it does not, a write can clear bit 15 but not set it. A
 * textured polygon's texpage word sets bits 0 to 8 and 15 the same way.
 */
#include "ps1_int.h"

#include <string.h>

enum {
    STAT_TEXPAGE = 0x7FFu,
    STAT_TEXDISABLE = 1u << 15,
    STAT_DMA_REQ = 1u << 25,
    STAT_READY_CMD = 1u << 26,
    STAT_READY_VRAM = 1u << 27,
    STAT_READY_DMA = 1u << 28,
    STAT_DMA_DIR_SHIFT = 29,
    STAT_DISPLAY_OFF = 1u << 23,
    STAT_INTERLACE_ODD = 1u << 31,
};

void ps1_gpu_reset(rl_ps1 *m)
{
    memset(&m->gpu, 0, sizeof m->gpu);
    m->gpu.stat = STAT_DISPLAY_OFF | 0x00002000u;
}

void rl_ps1_set_gpu_sink(rl_ps1 *m, const rl_ps1_gpu_sink *sink)
{
    m->gpu_sink = sink ? *sink : (rl_ps1_gpu_sink){0};
}

/** @brief The words of the GP0 command whose first word is w, 0 when the length depends on later words (a polyline). */
/* coverage: ps1/modes gp0.00 gp0.01 */
static uint32_t gp0_words(uint32_t w)
{
    uint32_t op = w >> 24;
    switch (op >> 5) {
    case 1: {
        bool quad = op & 8u, tex = op & 4u, shade = op & 16u;
        uint32_t v = quad ? 4u : 3u;
        uint32_t per = 1u + (tex ? 1u : 0u) + (shade ? 1u : 0u);
        return 1u + v * per - (shade ? 1u : 0u);
    }
    case 2:
        if (op & 8u)
            return 0;
        return (op & 16u) ? 4u : 3u;
    case 3: {
        uint32_t n = 2u + ((op & 4u) ? 1u : 0u);
        if (((op >> 3) & 3u) == 0)
            n++;
        return n;
    }
    case 4:
        return 4;
    case 5:
    case 6:
        return 3;
    default:
        break;
    }
    if (op == 0x02)
        return 3;
    return 1;
}

/** @brief Applies a texpage word (E1, or the high half of a textured polygon's second UV word) to GPUSTAT. */
static void texpage(rl_ps1 *m, uint32_t bits, bool from_e1)
{
    ps1_gpu *g = &m->gpu;
    uint32_t keep = from_e1 ? STAT_TEXPAGE : 0x1FFu;
    g->stat = (g->stat & ~keep) | (bits & keep);
    uint32_t dis = (bits >> 11) & 1u;
    if (g->allow_texdisable)
        g->stat = (g->stat & ~STAT_TEXDISABLE) | (dis << 15);
    else
        g->stat &= ~STAT_TEXDISABLE | (dis << 15);
}

static bool fifo_exempt(uint32_t op)
{
    return op == 0x00 || (op >= 0x04 && op <= 0x1E) || op == 0xE0 || (op >= 0xE3 && op <= 0xEF);
}

/** @brief Words waiting in the command FIFO during rendering. */
static uint32_t fifo_words(const ps1_gpu *g, uint64_t now)
{
    uint32_t words = 0;
    for (uint32_t i = 0; i < g->fifo_n; i++)
        if (g->fifo_start[i] > now)
            words += g->fifo_words[i];
    if (now < g->busy_until && g->n && !fifo_exempt(g->cmd[0] >> 24))
        words += g->n; /* words already received for the current partial packet */
    return words;
}

/**
 * @brief A command that arrives while the GPU is busy waits in the 16-word FIFO until the GPU is free (psx-spx "GPU I/O
 * Ports": 64-byte (16-word) command FIFO; "GP0(E3h..E5h) do not take up space in the FIFO"; GP0(00h), GP0(04h..1Eh),
 * GP0(E0h), GP0(E7h..EFh) "don't take up space in the FIFO"). A command is never refused: when the FIFO is full the CPU
 * is expected to wait on GPUSTAT bit 25 (inferred: the stall itself is not charged to the CPU).
 */
static void fifo_push(rl_ps1 *m, uint32_t op, uint32_t n)
{
    ps1_gpu *g = &m->gpu;
    uint64_t now = ps1_now(m);
    if (fifo_exempt(op))
        return;
    if (g->busy_until <= now)
        return;
    uint32_t keep = 0;
    for (uint32_t i = 0; i < g->fifo_n; i++)
        if (g->fifo_start[i] > now) {
            g->fifo_start[keep] = g->fifo_start[i];
            g->fifo_words[keep++] = g->fifo_words[i];
        }
    g->fifo_n = keep;
    if (g->fifo_n < 16) {
        g->fifo_start[g->fifo_n] = g->busy_until;
        g->fifo_words[g->fifo_n++] = n > 16 ? 16 : (uint8_t)n;
    }
}

/** @brief A whole GP0 command: the state it changes, then the renderer. */
static void gp0_command(rl_ps1 *m, const uint32_t *w, uint32_t n)
{
    ps1_gpu *g = &m->gpu;
    uint32_t op = w[0] >> 24;
    fifo_push(m, op, n);
    if (op >= 0xE2 && op <= 0xE5)
        /* coverage: ps1/modes gp0.E2 gp0.E3 gp0.E4 gp0.E5 */
        g->env[op - 0xE2] = w[0] & 0xFFFFFFu;
    if (op == 0xE1)
        /* coverage: ps1/modes gp0.E1 */
        texpage(m, w[0], true);
    else if ((op >> 5) == 1 && (op & 4u) && n >= 5)
        texpage(m, w[(op & 16u) ? 5 : 4] >> 16, false);
    /* coverage: ps1/modes gp0.E6 */
    else if (op == 0xE6)
        g->stat = (g->stat & ~(3u << 11)) | ((w[0] & 3u) << 11);
    else if (op == 0x1F) {
        /* coverage: ps1/modes gp0.1F */
        g->stat |= 1u << 24;
        rl_ps1_irq_raise(m, RL_PS1_IRQ_GPU);
    }
    if (op == 0xE1)
        g->flip = (w[0] >> 12) & 3u;
    if ((op >> 5) == 6) {
        /* coverage: ps1/modes gp0.A0-BF */
        ps1_gpu_upload_begin(m, w);
        g->read_left = (g->xfer_w * g->xfer_h + 1u) / 2u;
        g->stat |= STAT_READY_VRAM;
    }
    if ((op >> 5) == 5)
        ps1_gpu_upload_begin(m, w);
    else
        ps1_gpu_draw(m, w, n);
    m->stats.gpu_commands++;
    if (m->gpu_sink.command)
        m->gpu_sink.command(m->gpu_sink.user, w, n);
}

/** @brief Words an upload (GP0 0xA0) still takes after its three header words. */
static uint32_t upload_words(const uint32_t *w)
{
    uint32_t wd = w[2] & 0xFFFFu, ht = w[2] >> 16;
    if (!wd)
        wd = 0x400;
    if (!ht)
        ht = 0x200;
    return (wd * ht + 1u) / 2u;
}

/* coverage: ps1/registers 0x1F801810.W */
void rl_ps1_gp0(rl_ps1 *m, uint32_t word)
{
    ps1_gpu *g = &m->gpu;
    if (g->upload_left) {
        g->upload_left--;
        ps1_gpu_upload(m, word);
        if (m->gpu_sink.data)
            m->gpu_sink.data(m->gpu_sink.user, word);
        return;
    }
    if (g->n == 0) {
        g->need = gp0_words(word);
        /* coverage: ps1/modes gp0.48-4A gp0.58-5A */
        g->polyline = g->need == 0;
    }
    if (g->n < RL_PS1_GPU_CMD_MAX)
        g->cmd[g->n] = word;
    g->n++;
    if (g->polyline) {
        bool shade = (g->cmd[0] >> 24) & 16u;
        bool end = g->n >= (shade ? 5u : 4u) && (word & 0xF000F000u) == 0x50005000u;
        if (!end && g->n < RL_PS1_GPU_CMD_MAX)
            return;
    } else if (g->n < g->need) {
        return;
    }
    if ((g->cmd[0] >> 24) >> 5 == 5)
        g->upload_left = upload_words(g->cmd);
    gp0_command(m, g->cmd, g->n < RL_PS1_GPU_CMD_MAX ? g->n : RL_PS1_GPU_CMD_MAX);
    g->n = 0;
    g->need = 0;
    g->polyline = false;
}

/* coverage: ps1/registers 0x1F801814.W */
void rl_ps1_gp1(rl_ps1 *m, uint32_t word)
{
    ps1_gpu *g = &m->gpu;
    /* coverage: ps1/modes gp1.40-FF */
    uint32_t op = (word >> 24) & 0x3Fu;
    switch (op) {
    case 0x00: {
        /* coverage: ps1/modes gp1.00 */
        uint32_t blanks = ps1_timers_video_sync(m);
        uint32_t old = g->stat;
        ps1_gpu_reset(m);
        ps1_vblank_rephase(m, old);
        ps1_timers_video_changed(m, blanks);
        break;
    }
    /* coverage: ps1/modes gp1.01 */
    case 0x01:
        g->fifo_n = 0;
        g->n = 0;
        g->need = 0;
        g->polyline = false;
        break;
    case 0x02:
        /* coverage: ps1/modes gp1.02 */
        g->stat &= ~(1u << 24);
        break;
    case 0x03:
        /* coverage: ps1/modes gp1.03 */
        g->stat = (g->stat & ~STAT_DISPLAY_OFF) | ((word & 1u) << 23);
        break;
    case 0x04:
        /* coverage: ps1/modes gp1.04 */
        g->stat = (g->stat & ~(3u << STAT_DMA_DIR_SHIFT)) | ((word & 3u) << STAT_DMA_DIR_SHIFT);
        break;
    case 0x05:
        /* coverage: ps1/modes gp1.05 */
        g->disp_x = word & 0x3FFu;
        g->disp_y = (word >> 10) & 0x1FFu;
        break;
    case 0x06: {
        /* coverage: ps1/modes gp1.06 */
        uint32_t blanks = ps1_timers_video_sync(m);
        g->hrange = word & 0xFFFFFFu;
        g->hrange_written = true;
        ps1_timers_video_changed(m, blanks);
        break;
    }
    case 0x07: {
        /* coverage: ps1/modes gp1.07 */
        uint32_t blanks = ps1_timers_video_sync(m);
        g->vrange = word & 0xFFFFFu;
        g->vrange_written = true;
        ps1_timers_video_changed(m, blanks);
        break;
    }
    case 0x08: {
        uint32_t blanks = ps1_timers_video_sync(m);
        uint32_t old = g->stat;
        uint32_t s = old & ~(0x7Fu << 16) & ~(1u << 14);
        /* coverage: ps1/modes gp1.08 disp.ntsc disp.pal */
        s |= (word & 0x3Fu) << 17;
        s |= ((word >> 6) & 1u) << 16;
        /* coverage: ps1/modes disp.reverse */
        s |= ((word >> 7) & 1u) << 14;
        g->stat = s;
        ps1_vblank_rephase(m, old);
        ps1_timers_video_changed(m, blanks);
        break;
    }
    case 0x09:
        /* coverage: ps1/modes gp1.09 */
        g->allow_texdisable = word & 1u;
        break;
    /* coverage: ps1/modes gp1.10-1F */
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x16: case 0x17:
    case 0x18: case 0x19: case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E: case 0x1F: {
        /* GP1(10h) aliases share a four-bit index; undefined indices leave the latch alone. */
        uint32_t i = word & 0xFu;
        if (i >= 2 && i <= 5)
            g->gpuread = g->env[i - 2] & (i == 2 ? 0xFFFFFu : i == 5 ? 0x3FFFFFu : 0xFFFFFu);
        else if (i == 7)
            g->gpuread = 2u;
        else if (i == 8)
            g->gpuread = 0u;
        break;
    }
    default:
        break;
    }
    if (m->gpu_sink.display)
        m->gpu_sink.display(m->gpu_sink.user, word);
}

/* coverage: ps1/modes gp0.fifo */
/**
 * @brief GPUSTAT. Bits 26 (ready for a command) and 28 (ready for DMA
 * blocks) are clear while the GPU is busy drawing (ps1_gpu_busy).
 *
 * The FIFO occupancy drives DMA direction 1’s request (bit 25), but
 * command effects still take place on arrival; the CPU is not stalled.
 */
/* coverage: ps1/registers 0x1F801814.R */
uint32_t rl_ps1_gpustat(const rl_ps1 *m)
{
    uint32_t s = (m->gpu.stat & ~STAT_INTERLACE_ODD) | (ps1_video_field(m) << 31);
    if (ps1_now(m) >= m->gpu.busy_until)
        s |= STAT_READY_CMD | STAT_READY_DMA;
    uint32_t dir = (s >> STAT_DMA_DIR_SHIFT) & 3u;
    s &= ~STAT_DMA_REQ;
    if (dir == 2 && (s & STAT_READY_DMA))
        s |= STAT_DMA_REQ;
    else if (dir == 3 && (s & STAT_READY_VRAM))
        s |= STAT_DMA_REQ;
    else if (dir == 1 && fifo_words(&m->gpu, ps1_now(m)) < 16u)
        s |= STAT_DMA_REQ; /* GP0 write FIFO not full */
    return s;
}

/* coverage: ps1/registers 0x1F801810.R */
uint32_t rl_ps1_gpuread(rl_ps1 *m)
{
    ps1_gpu *g = &m->gpu;
    if (g->read_left) {
        g->read_left--;
        if (!g->read_left)
            g->stat &= ~STAT_READY_VRAM;
        /* coverage: ps1/modes gp0.C0-DF */
        return ps1_gpu_download(m);
    }
    return g->gpuread;
}

static void port_write(void *user, uint32_t w)
{
    rl_ps1_gp0(user, w);
}

static uint32_t port_read(void *user)
{
    return rl_ps1_gpuread(user);
}

void ps1_gpu_attach(rl_ps1 *m)
{
    rl_ps1_dma_port p = {port_write, port_read, m, NULL, NULL};
    rl_ps1_set_dma_port(m, 2, &p);
}
