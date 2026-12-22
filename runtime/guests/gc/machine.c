/**
 * @file machine.c
 * @brief The GameCube machine: MEM1, the address map of CPU device
 * accesses, the UART buffer and the high-level boot of a DOL.
 */
#include "gc_int.h"
#include "relift/audio.h"
#include "relift/ports.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

/** @brief The real-time clock's start: RELIFT_GC_RTC (Unix seconds, for repeatable runs), else the host's clock; the RTC counts from 2000-01-01. */
static uint64_t rtc_start(void)
{
    const char *e = getenv("RELIFT_GC_RTC");
    uint64_t unix_s = e && *e ? strtoull(e, NULL, 10) : (uint64_t)time(NULL);
    return unix_s > 946684800u ? unix_s - 946684800u : 0;
}

rl_gc *rl_gc_create(void) { return rl_gc_create_model(RL_GC_GAMECUBE); }

rl_gc *rl_gc_create_model(rl_gc_model model)
{
    uint8_t *mem1 = calloc(1, RL_GC_MEM1_SIZE);
    if (!mem1)
        return NULL;
    rl_gc *m = rl_gc_create_model_on(model, mem1, NULL);
    if (!m) {
        free(mem1);
        return NULL;
    }
    m->owns_mem1 = true;
    return m;
}

rl_gc *rl_gc_create_on(uint8_t *mem1) { return rl_gc_create_model_on(RL_GC_GAMECUBE, mem1, NULL); }

rl_gc *rl_gc_create_model_on(rl_gc_model model, uint8_t *mem1, uint8_t *mem2)
{
    rl_gc *m = calloc(1, sizeof *m);
    if (m) {
        m->model = model;
        if (model == RL_GC_WII) {
            m->owns_mem2 = !mem2;
            m->mem2 = mem2 ? mem2 : calloc(1, RL_GC_MEM2_SIZE);
            if (!m->mem2) {
                free(m);
                return NULL;
            }
            m->stored[0x206f] = 1; /* Component cable connected. */
            m->hw.reg[0x34 / 4] = 0x40000000;
            m->hw.reg[0x194 / 4] = UINT32_MAX;
            m->hw.reg[0xe4 / 4] = 0xffdf3f;
            /* DICFG as Dolphin answers it (bootrom descrambler off): libogc's stdio UART writes on a Wii only then. */
            m->di.reg[9] = 1;
        }
        m->mem1 = mem1;
        m->rtc_base = rtc_start();
        /* IPL SRAM audio mode. A blank settings area is mono; the SDK
         * uses this bit to pan voices before sending them to the DSP.
         * Checksums sum the four BE words at 12..19 and their inverses. */
        m->sram[19] = 4;
        m->sram[1] = m->sram[19];
        m->sram[2] = 0xff;
        m->sram[3] = (uint8_t)(0xfc - m->sram[19]);
        m->stored[0x5017] = 1; /* ARAM controller ready */
        m->stored[0x501b] = 156;
        m->stored[0x6c03] = 0x42; /* AIS 48 kHz, AID 32 kHz */
        m->aid_next = rl_gc_ticks(m, 10116); /* AID clocks silent blocks even before DMA starts. */
    }
    return m;
}

void rl_gc_destroy(rl_gc *m)
{
    if (!m)
        return;
    rl_audio_close(m->audio);
    if (m->card.file)
        fclose(m->card.file);
    if (m->di.file)
        fclose(m->di.file);
    free(m->uart);
    if (m->owns_mem2)
        free(m->mem2);
    if (m->owns_mem1)
        free(m->mem1);
    free(m);
}

uint8_t *rl_gc_mem1(rl_gc *m) { return m->mem1; }

int64_t rl_gc_mem1_offset(uint32_t a, uint32_t n)
{
    uint32_t phys;
    switch (a >> 28) {
    case 0x0:
        /* The physical window: code running with translation off (the
         * exception vectors) reaches MEM1 here. relift does not model
         * translation, so it is memory in every mode. */
        phys = a;
        break;
    case 0x8:
        phys = a - RL_GC_MEM1_CACHED;
        break;
    case 0xC:
        phys = a - RL_GC_MEM1_UNCACHED;
        break;
    default:
        return -1;
    }
    if ((uint64_t)phys + n > RL_GC_MEM1_SIZE)
        return -1;
    return phys;
}

uint8_t *rl_gc_ram(rl_gc *m, uint32_t addr, size_t size)
{
    if (size > RL_GC_MEM2_SIZE || addr >> 30 == 1)
        return NULL;
    uint32_t phys = addr & 0x3fffffffu;
    if (phys < RL_GC_MEM1_SIZE && size <= RL_GC_MEM1_SIZE - phys)
        return m->mem1 + phys;
    uint32_t off = phys - 0x10000000u;
    if (m->mem2 && off < RL_GC_MEM2_SIZE && size <= RL_GC_MEM2_SIZE - off)
        return m->mem2 + off;
    return NULL;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

rl_gc_boot_err rl_gc_boot_dol(rl_gc *m, const uint8_t *dol, size_t len, uint32_t *entry)
{
    enum { HEADER = 0x100, SECTIONS = 18, TEXT = 7 };
    if (len < HEADER)
        return RL_GC_BOOT_SHORT;
    uint32_t e = be32(dol + 0xE0);
    bool entry_in_text = false;
    for (int i = 0; i < SECTIONS; i++) {
        uint32_t off = be32(dol + 4 * i), addr = be32(dol + 0x48 + 4 * i), size = be32(dol + 0x90 + 4 * i);
        if (size == 0)
            continue;
        if (off < HEADER || (uint64_t)off + size > len)
            return RL_GC_BOOT_SECTION_OUTSIDE_FILE;
        if (!rl_gc_ram(m, addr, size))
            return RL_GC_BOOT_OUTSIDE_MEM1;
        if (i < TEXT && e >= addr && e - addr < size)
            entry_in_text = true;
    }
    if (!entry_in_text)
        return RL_GC_BOOT_ENTRY;
    uint32_t bss = be32(dol + 0xD8), bss_size = be32(dol + 0xDC);
    if (bss_size && !rl_gc_ram(m, bss, bss_size))
        return RL_GC_BOOT_OUTSIDE_MEM1;
    memset(m->mem1, 0, RL_GC_MEM1_SIZE);
    if (m->mem2)
        memset(m->mem2, 0, RL_GC_MEM2_SIZE);
    for (int i = 0; i < SECTIONS; i++) {
        uint32_t off = be32(dol + 4 * i), addr = be32(dol + 0x48 + 4 * i), size = be32(dol + 0x90 + 4 * i);
        if (size)
            memcpy(rl_gc_ram(m, addr, size), dol + off, size);
    }
    /* Low-memory globals (YAGCD): boot magic, version, memory size, console
     * type (retail), arena top, simulated memory size, the clocks. */
    put_be32(m->mem1 + 0x20, 0x0D15EA5Eu);
    put_be32(m->mem1 + 0x24, 1);
    put_be32(m->mem1 + 0x28, RL_GC_MEM1_SIZE);
    put_be32(m->mem1 + 0x2C, 1);
    put_be32(m->mem1 + 0x34, 0x81700000u);
    put_be32(m->mem1 + 0xF0, RL_GC_MEM1_SIZE);
    rl_gc_boot_globals(m);
    *entry = e;
    return RL_GC_BOOT_OK;
}

void rl_gc_boot_globals(rl_gc *m)
{
    bool wii = m->model == RL_GC_WII;
    put_be32(m->mem1 + 0xf8, wii ? RL_WII_BUS_HZ : RL_GC_BUS_HZ);
    put_be32(m->mem1 + 0xfc, wii ? RL_WII_CPU_HZ : RL_GC_CPU_HZ);
    if (!wii)
        return;
    put_be32(m->mem1 + 0x2c, 0x21);
    put_be32(m->mem1 + 0x3100, RL_GC_MEM1_SIZE);
    put_be32(m->mem1 + 0x3104, RL_GC_MEM1_SIZE);
    put_be32(m->mem1 + 0x3108, 0x81800000);
    put_be32(m->mem1 + 0x3110, 0x817e0000);
    put_be32(m->mem1 + 0x3118, RL_GC_MEM2_SIZE);
    put_be32(m->mem1 + 0x311c, RL_GC_MEM2_SIZE);
    put_be32(m->mem1 + 0x3120, 0x93400000);
    put_be32(m->mem1 + 0x3124, 0x90000800);
    put_be32(m->mem1 + 0x3128, 0x933e0000);
    put_be32(m->mem1 + 0x3130, 0x933e0000);
    put_be32(m->mem1 + 0x3134, 0x93400000);
}

uint8_t *rl_gc_lc(rl_gc *m) { return m->lc; }

static bool in_lc(uint32_t a, unsigned n) { return a >= RL_GC_LC_BASE && a - RL_GC_LC_BASE + n <= RL_GC_LC_SIZE; }

int rl_gc_lc_dma(rl_gc *m, uint32_t dmau, uint32_t dmal)
{
    if (!(dmal & 2u))
        return 0;
    uint32_t lines = (dmau & 0x1Fu) << 2 | (dmal >> 2 & 3u);
    if (lines == 0)
        lines = 128;
    uint32_t n = lines * 32u, mem = dmau & ~31u, lc = (dmal & ~31u) & (RL_GC_LC_SIZE - 1u);
    /* MEM_ADDR is a physical address; accept the cached and uncached views too. */
    uint8_t *ram = rl_gc_ram(m, mem, n);
    if (!ram)
        return -1;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = (lc + i) & (RL_GC_LC_SIZE - 1u);
        if (dmal & 0x10u)
            m->lc[k] = ram[i];
        else
            ram[i] = m->lc[k];
    }
    return 0;
}

void rl_gc_set_rtc(rl_gc *m, uint64_t unix_s) { m->rtc_base = unix_s > 946684800u ? unix_s - 946684800u : 0; }

void rl_gc_set_scanout(rl_gc *m, rl_gc_scanout_fn *fn, void *user)
{
    m->due = 0;
    m->scanout = fn;
    m->scanout_user = user;
}

static uint16_t stored_u16(const rl_gc *m, uint32_t a)
{
    return (uint16_t)(m->stored[a & 0xFFFFu] << 8 | m->stored[(a + 1u) & 0xFFFFu]);
}

/* When VI display interrupt n next asserts after the guest last wrote its high half (UINT64_MAX when disabled). As
 * the hardware's beam counter does (Dolphin VideoInterface.cpp Update: IR_INT when 1 + half_line / 2 == VCT and the
 * half line's parity is HCT > HLW), it fires once a frame, at half line 2 * (VCT - 1) + (HCT > HLW): libogc's DI0
 * (VCT 263, HCT 430) at half line 525 and DI1 (VCT 1, HCT 1) at 0, one interrupt per field between them. */
static uint64_t vi_due(const rl_gc *m, unsigned n)
{
    uint16_t hi = stored_u16(m, RL_GC_VI_DI0 + 4u * n), lo = stored_u16(m, RL_GC_VI_DI0 + 4u * n + 2u);
    unsigned vct = hi & 0x7FFu, hct = lo & 0x7FFu, hlw = stored_u16(m, RL_GC_VI_HTR0_LO) & 0x3FFu;
    if (!(hi & (1u << 12)) || vct == 0)
        return UINT64_MAX;
    if (hlw == 0)
        hlw = 429u; /* the reset value (Dolphin VideoInterface.cpp Preset) */
    uint64_t hl = 2u * (uint64_t)(vct - 1u) + (hct > hlw ? 1u : 0u);
    if (hl >= RL_GC_VI_FRAME_HALF_LINES)
        return UINT64_MAX;
    unsigned divisor = rl_gc_progressive(m) ? 2 : 1;
    const uint64_t frame = rl_gc_ticks(m, (uint64_t)RL_GC_VI_FRAME_HALF_LINES * RL_GC_VI_HALF_LINE) / divisor;
    uint64_t since = m->vi_ack[n];
    uint64_t t = since / frame * frame + rl_gc_ticks(m, hl * RL_GC_VI_HALF_LINE) / divisor;
    if (t <= since)
        t += frame;
    return t;
}

/* The beam position registers at 0xCC00202C: VCT is 1 + the frame's half line / 2 and HCT runs 1 .. 2 HLW over the
 * line (Dolphin VideoInterface.cpp: the vertical beam position is 1 + half_line_count / 2). libogc reads them back as
 * the half line 2 (VCT - 1) + (HCT - 1) / HLW, and its __VISetRegs waits for the first field before a mode change. */
static uint32_t vi_beam(const rl_gc *m)
{
    unsigned hlw = stored_u16(m, RL_GC_VI_HTR0_LO) & 0x3FFu;
    if (hlw == 0)
        hlw = 429u;
    unsigned divisor = rl_gc_progressive(m) ? 2 : 1;
    const uint64_t half = rl_gc_ticks(m, RL_GC_VI_HALF_LINE) / divisor;
    const uint64_t at = m->now % (half * RL_GC_VI_FRAME_HALF_LINES);
    const uint64_t line = at / half;
    uint32_t vct = (uint32_t)(1u + line / 2u);
    uint32_t hct = (uint32_t)(1u + (line & 1u) * hlw + (at % half) * hlw / half);
    return vct << 16 | hct;
}

/* Whether VI display interrupt n is raised: its time passed since the guest last wrote it. */
static bool vi_di(const rl_gc *m, unsigned n) { return vi_due(m, n) <= m->now; }

uint64_t rl_gc_vi_next(const rl_gc *m)
{
    uint64_t next = UINT64_MAX;
    for (unsigned n = 0; n < 4; n++) {
        uint64_t t = vi_due(m, n);
        if (t > m->now && t < next)
            next = t;
    }
    return next;
}

/* CP FIFO registers are pairs of big-endian halfwords, low half first. */
#define CP_STATUS 0xCC000000u
#define CP_CONTROL (CP_STATUS + 2u)
#define CP_CLEAR (CP_STATUS + 4u)
#define CP_BASE (CP_STATUS + 0x20u)
#define CP_END (CP_STATUS + 0x24u)
#define CP_HIGH (CP_STATUS + 0x28u)
#define CP_LOW (CP_STATUS + 0x2Cu)
#define CP_DISTANCE (CP_STATUS + 0x30u)
#define CP_WP (CP_STATUS + 0x34u)
#define CP_RP (CP_STATUS + 0x38u)
#define CP_BREAK (CP_STATUS + 0x3Cu)

enum {
    CP_READ = 1, CP_BREAK_ENABLE = 2, CP_HIGH_IRQ = 4, CP_LOW_IRQ = 8, CP_BREAK_IRQ = 32,
    CP_OVERFLOW = 1, CP_UNDERFLOW = 2, CP_READ_IDLE = 4, CP_COMMAND_IDLE = 8, CP_BREAK_HIT = 16
};

static uint32_t cp_pair(const rl_gc *m, uint32_t a)
{
    return stored_u16(m, a) | (uint32_t)stored_u16(m, a + 2u) << 16;
}

static void cp_set_pair(rl_gc *m, uint32_t a, uint32_t v)
{
    put_be32(m->stored + (a & 0xFFFFu), (v << 16) | (v >> 16));
}

static uint32_t fifo_mask(const rl_gc *m) { return m->model == RL_GC_WII ? 0x1fffffe0u : 0x03ffffe0u; }

static uint32_t cp_next(const rl_gc *m, uint32_t at)
{
    return at == cp_pair(m, CP_END) ? cp_pair(m, CP_BASE) : (at + 32u) & fifo_mask(m);
}

static bool cp_stopped(const rl_gc *m)
{
    return (stored_u16(m, CP_CONTROL) & CP_BREAK_ENABLE) && cp_pair(m, CP_RP) == cp_pair(m, CP_BREAK);
}

static uint8_t cp_status(const rl_gc *m)
{
    bool empty = cp_pair(m, CP_DISTANCE) == 0;
    uint8_t status = m->cp_watermarks;
    if (empty || cp_pair(m, CP_RP) == cp_pair(m, CP_WP))
        status |= CP_READ_IDLE;
    bool stopped = cp_stopped(m);
    if (empty || stopped || !(stored_u16(m, CP_CONTROL) & CP_READ))
        status |= CP_COMMAND_IDLE;
    if (stopped)
        status |= CP_BREAK_HIT;
    return status;
}

static bool cp_interrupt(const rl_gc *m)
{
    uint16_t cr = stored_u16(m, CP_CONTROL);
    return (cr & CP_READ) && (((cr & CP_HIGH_IRQ) && (m->cp_watermarks & CP_OVERFLOW)) ||
                             ((cr & CP_LOW_IRQ) && (m->cp_watermarks & CP_UNDERFLOW)) ||
                             ((cr & CP_BREAK_IRQ) && cp_stopped(m)));
}

/* Clear acknowledges each comparator until the distance or threshold changes. */
static void cp_watermarks(rl_gc *m)
{
    uint32_t n = cp_pair(m, CP_DISTANCE);
    m->cp_watermarks = (n > cp_pair(m, CP_HIGH) ? CP_OVERFLOW : 0) | (n < cp_pair(m, CP_LOW) ? CP_UNDERFLOW : 0);
}

/* No speculative reads past a breakpoint. The sink may write MEM1, so it gets
 * a snapshot of just this burst, not an alias into the ring. */
static void cp_drain(rl_gc *m)
{
    while ((stored_u16(m, CP_CONTROL) & CP_READ) && cp_pair(m, CP_DISTANCE) && !cp_stopped(m)) {
        uint32_t at = cp_pair(m, CP_RP), base = cp_pair(m, CP_BASE), last = cp_pair(m, CP_END);
        uint32_t n = cp_pair(m, CP_DISTANCE);
        uint8_t *src = rl_gc_ram(m, at, 32);
        if (!src || at < base || at > last || !rl_gc_ram(m, base, last - base + 32u) || n > last - base + 32u) {
            m->unmapped++;
            return;
        }
        if (m->gx_fn) {
            uint8_t burst[32];
            memcpy(burst, src, sizeof burst);
            m->gx_fn(m->gx_user, burst, sizeof burst);
        }
        cp_set_pair(m, CP_RP, cp_next(m, at));
        cp_set_pair(m, CP_DISTANCE, n - 32u);
        cp_watermarks(m);
    }
}

/* Apply byte masks before the side effects of the whole MMIO store. */
static void cp_write(rl_gc *m, uint32_t a, unsigned n, uint32_t v)
{
    static const uint8_t mask[] = {0xFF, 0xE0, 0x03, 0xFF};
    bool compare = false, drain = false;
    for (unsigned i = 0; i < n; i++) {
        uint32_t k = a + i;
        uint8_t b = (uint8_t)(v >> (8 * (n - 1 - i)));
        if (k == RL_GC_CP_CR_LO) {
            m->stored[k & 0xFFFFu] = b & 0x3Fu;
            drain = true;
        } else if (k == CP_CLEAR + 1u) {
            m->cp_watermarks &= (uint8_t)~b;
        } else if (k >= CP_BASE && k < CP_BREAK + 4u) {
            uint32_t reg = k & ~3u;
            m->stored[k & 0xFFFFu] = b & ((k & 3u) == 2 ? (fifo_mask(m) >> 24) : mask[k & 3u]);
            compare |= reg == CP_DISTANCE || reg == CP_LOW || reg == CP_HIGH;
            drain |= reg == CP_DISTANCE || reg == CP_BREAK || reg == CP_RP;
        } else if (k >= CP_CLEAR + 2u) {
            m->stored[k & 0xFFFFu] = b;
        }
    }
    if (compare)
        cp_watermarks(m);
    if (drain)
        cp_drain(m);
}

static uint32_t intsr_now(const rl_gc *m)
{
    uint32_t v = m->intsr;
    if (m->hw.reg[0x30 / 4] & m->hw.reg[0x34 / 4])
        v |= RL_GC_PI_IPC;
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t csr = m->exi.ch[i].csr;
        if (csr & (csr >> 1) & 0x405u)
            v |= 16; /* EXI device, transfer or insertion interrupt. */
    }
    if (m->si.reg[13] & (m->si.reg[13] >> 1) & 0x48000000)
        v |= 8; /* SI transfer complete or unread poll. */
    if ((m->di.reg[0] & (m->di.reg[0] >> 1) & 0x2a) || (m->di.reg[1] & 6) == 6)
        v |= 4; /* DI: error, transfer, break, or cover. */
    if (m->dsp_control & (m->dsp_control >> 1) & 0xa8u)
        v |= 0x40u; /* PI DSP: each enable immediately follows its pending bit. */
    if ((m->stored[0x6c03] & 12) == 12)
        v |= 0x20; /* PI AI */
    if (cp_interrupt(m))
        v |= RL_GC_PI_CP;
    for (unsigned n = 0; n < 4; n++)
        if (vi_di(m, n))
            v |= RL_GC_PI_VI;
    uint16_t ctrl = stored_u16(m, RL_GC_PE_CTRL);
    if ((m->pe_status & 4u) && (ctrl & 1u))
        v |= RL_GC_PI_PE_TOKEN;
    if ((m->pe_status & 8u) && (ctrl & 2u))
        v |= RL_GC_PI_PE_FINISH;
    return v;
}

bool rl_gc_external(const rl_gc *m) { return (intsr_now(m) & m->intmr) != 0; }

/* The register blocks of devices not modelled yet, whose writes are stored
 * and read back (CP except the FIFO, PE, VI but its display interrupts' status bits, MI,
 * DSP, DI, SI, AI). DICFG (0xCC006024) reads 0
 * (inferred: YAGCD 5.7 documents only that bit 0 latches the DIDD bus at
 * reset). */
static bool stored_regs(uint32_t a, unsigned n)
{
    static const uint32_t blocks[][2] = {
        {0xCC000000u, 0x80u},  {0xCC001000u, 0x100u}, {0xCC002000u, 0x100u},
        {0xCC003008u, 0x38u},  {0xCC004000u, 0x80u},  {0xCC005000u, 0x200u},
        {0xCC006000u, 0x40u},  {0xCC006400u, 0x100u}, {0xCC006C00u, 0x20u},
    };
    for (size_t i = 0; i < sizeof blocks / sizeof blocks[0]; i++)
        if (a >= blocks[i][0] && (uint64_t)a + n <= (uint64_t)blocks[i][0] + blocks[i][1])
            return true;
    return false;
}

#define DSP_MAIL_HI 0xCC005004u
#define DSP_MAIL_LO 0xCC005006u

void rl_gc_set_efb(rl_gc *m, rl_gc_efb_fn *fn, void *user)
{
    m->efb_fn = fn;
    m->efb_user = user;
}

/* The colour and depth windows are each 1024 rows of 1024 words. Bit 23 selects a separate combined access. */
static bool efb_word(uint32_t a, unsigned n)
{
    uint32_t base = a & 0xFF800003u;
    return n == 4 && (base == 0xC8000000u || base == 0x08000000u || base == 0x88000000u);
}

static uint32_t efb_access(rl_gc *m, uint32_t a, bool write, uint32_t v)
{
    if (!m->efb_fn)
        return 0;
    rl_gc_efb op = { .x = a >> 2 & 1023u, .y = a >> 12 & 1023u, .value = v,
                     .depth = (a & 0x400000u) != 0, .write = write,
                     .zmode = stored_u16(m, 0xCC001000u), .blend = stored_u16(m, 0xCC001002u),
                     .dst_alpha = stored_u16(m, 0xCC001004u), .alpha_test = stored_u16(m, 0xCC001006u),
                     .alpha_read = stored_u16(m, 0xCC001008u) };
    return m->efb_fn(m->efb_user, &op);
}

void rl_gc_set_pe_feedback(rl_gc *m, rl_gc_pe_feedback_fn *fn, void *user)
{
    m->pe_feedback = fn;
    m->pe_user = user;
}

/* A Wii's Flipper devices (PI at 0xCC003000 stays) are also at 0xCD00 + their offset from 0xCC00 (libogc's EXI at
 * 0xCD006800, SI, DI and AI likewise); the Hollywood block below 0x200 and above 0x800000 is not an alias. */
static uint32_t mirror(const rl_gc *m, uint32_t a)
{
    if (m->model == RL_GC_WII && (a >> 16) == 0xcd00 && (a & 0xffff) >= 0x2000 && (a & 0xffff) < 0x8000)
        return 0xcc000000u | (a & 0xffffu);
    return a;
}

uint32_t rl_gc_read(rl_gc *m, uint32_t a, unsigned n)
{
    m->due = 0;
    a = mirror(m, a);
    if (m->model == RL_GC_WII && n == 4 && (a & 0x3f7ffe03) == 0x0d000000 && (a >> 30 == 0 || a >> 30 == 3)) {
        return rl_gc_hw_read(m, a & 511);
    }
    if (n == 4 && !(a & 3) && a >= 0xcc006400 && a < 0xcc006500)
        return rl_gc_si_read(m, (a - 0xcc006400) / 4);
    if (n == 4 && !(a & 3) && a >= 0xcc006000 && a < 0xcc006028)
        return m->di.reg[(a - 0xcc006000) / 4];
    if (efb_word(a, n))
        return efb_access(m, a, false, 0);
    if (a >= 0xCC001010u && a < RL_GC_PE_PERF + 6 * 4 && n == 2 && !(a & 1))
        return m->pe_feedback ? m->pe_feedback(m->pe_user, a & 0xFFu) : 0;
    if (n == 4 && (a == RL_GC_PI_INTSR || a == RL_GC_PI_INTMR))
        return a == RL_GC_PI_INTSR ? intsr_now(m) | RL_GC_PI_RSWST : m->intmr;
    if ((a == 0xcc00202cu && (n == 2 || n == 4)) || (a == 0xcc00202eu && n == 2)) {
        uint32_t beam = vi_beam(m);
        return n == 4 ? beam : a == 0xcc00202cu ? beam >> 16 : beam & 0xFFFFu;
    }
    if ((a == DSP_MAIL_HI && (n == 2 || n == 4)) || (a == DSP_MAIL_LO && n == 2)) {
        bool here = m->dsp_mail && m->now >= m->dsp_mail_at;
        if (!here)
            return 0;
        if (a == DSP_MAIL_HI && n == 2)
            return m->dsp_mail_value >> 16;
        /* The word read captures both halves before its low half advances the front. */
        uint32_t mail = m->dsp_mail_value;
        m->dsp_mail = false;
        if (m->zelda.count)
            rl_gc_zelda_next(m);
        else if (m->wii_ax.mail_count)
            rl_gc_dsp_next(m);
        return n == 4 ? mail : mail & 0xFFFFu;
    }
    if (stored_regs(a, n)) {
        uint32_t v = 0;
        for (unsigned i = 0; i < n; i++) {
            uint32_t k = a + i;
            uint8_t b = m->stored[k & 0xFFFFu];
            if (k == 0xcc00500a || k == 0xcc00500b)
                b = (uint8_t)(m->dsp_control >> ((k & 1) ? 0 : 8));
            if (k == CP_STATUS + 1u)
                b = cp_status(m);
            /* libogc acknowledges one source with a read-modify-write. Returning pending
             * bits here would acknowledge the other source as well. */
            if (k == RL_GC_PE_CTRL + 1u)
                b &= 3u;
            /* A display interrupt's status bit (bit 15 of its high half). */
            if (k >= RL_GC_VI_DI0 && k < RL_GC_VI_DI0 + 16u && (k - RL_GC_VI_DI0) % 4u == 0)
                b = (uint8_t)((b & 0x7Fu) | (vi_di(m, (k - RL_GC_VI_DI0) / 4u) ? 0x80u : 0u));
            v = v << 8 | b;
        }
        return v;
    }
    if (in_lc(a, n)) {
        uint32_t v = 0;
        for (unsigned i = 0; i < n; i++)
            v = v << 8 | m->lc[a - RL_GC_LC_BASE + i];
        return v;
    }
    if (n == 4 && (a & 3) == 0 && rl_gc_exi_owns(a))
        return rl_gc_exi_read(m, a);
    m->unmapped++;
    return 0;
}

static uint32_t stored_u32(const rl_gc *m, uint32_t a)
{
    return (uint32_t)stored_u16(m, a) << 16 | stored_u16(m, a + 2u);
}

/* A scanout field lies wholly in MEM1, or on a Wii in MEM2 (physical 0x10000000 up). */
static bool scanout_fits(const rl_gc *m, uint32_t a, uint64_t span)
{
    if (!a)
        return false;
    if (a + span <= RL_GC_MEM1_SIZE)
        return true;
    return m->mem2 && a >= RL_GC_MEM2_PHYS && a - RL_GC_MEM2_PHYS + span <= RL_GC_MEM2_SIZE;
}

bool rl_gc_progressive(const rl_gc *m)
{
    return m->model == RL_GC_WII && (stored_u16(m, 0xcc00206cu) & 1);
}

void rl_gc_set_widescreen(rl_gc *m, bool wide)
{
    m->widescreen = m->model == RL_GC_WII && wide;
}

bool rl_gc_widescreen(const rl_gc *m)
{
    return m->widescreen;
}

void rl_gc_set_now(rl_gc *m, uint64_t tb)
{
    m->due = 0;
    uint64_t before = m->now, field = tb / rl_gc_ticks(m, RL_GC_VI_FIELD);
    m->now = tb;
    if (m->model == RL_GC_WII) {
        /* A Wii program may never poll SI, which counts the input script's frames on a GameCube. */
        if (field != before / rl_gc_ticks(m, RL_GC_VI_FIELD))
            rl_ports_script_frame(field);
        rl_gc_hw_update(m, before);
    }
    rl_gc_di_update(m);
    rl_gc_si_update(m);
    uint64_t ax_due = m->ax_irq;
    rl_gc_audio_update(m);
    if (ax_due && !m->ax_irq && rl_wii_ax_known(m->dsp_hash)) {
        /* Audio update raised the DSP latch. Retire every reached deadline
         * and give the existing scheduler the next outstanding wakeup. */
        for (unsigned i = 0; i < RL_WII_AX_YIELD_DELAY; ++i) {
            uint64_t due = ax_due + i;
            unsigned slot = (uint8_t)due;
            uint64_t mask = UINT64_C(1) << (slot % 64);
            uint64_t *bits = &m->wii_ax.yield_irqs[slot / 64];
            if (!(*bits & mask))
                continue;
            if (due > tb) {
                m->ax_irq = due;
                break;
            }
            *bits &= ~mask;
        }
    }
    if (!m->scanout || field <= before / rl_gc_ticks(m, RL_GC_VI_FIELD))
        return;
    uint16_t control = stored_u16(m, 0xcc002002u);
    uint16_t picture = stored_u16(m, 0xcc002048u);
    uint32_t height = (stored_u16(m, 0xcc002000u) >> 4) & 1023;
    uint32_t width = ((picture >> 8) & 127) * 16u;
    uint32_t stride = (picture & 255) * 32u;
    uint32_t top = stored_u32(m, 0xcc00201cu);
    /* POFF in the top register controls the addressing unit of both fields. */
    unsigned shift = top & (1u << 28) ? 5 : 0;
    uint32_t base = (top & 0xffffff) << shift;
    uint32_t odd = (control & 4) ? 0 : (stored_u32(m, 0xcc002024u) & 0xffffff) << shift;
    if ((control & 3) != 1 || !width || !height || !stride)
        return;
    uint64_t span = (uint64_t)(height - 1) * stride + width * 2;
    if (!scanout_fits(m, base, span) || (!(control & 4) && !scanout_fits(m, odd, span)))
        return;
    m->scanout(m->scanout_user, field, base, odd, width, height, stride);
}

void rl_gc_advance(rl_gc *m, uint64_t tb)
{
    if (tb >= m->now && tb < m->due) {
        m->now = tb;
        return;
    }
    rl_gc_set_now(m, tb);
    if (m->model == RL_GC_WII)
        return;
    uint64_t due = rl_gc_audio_due(m);
    if (m->di.done && m->di.done < due)
        due = m->di.done;
    if (m->si.next && m->si.next < due)
        due = m->si.next;
    if (m->scanout) {
        uint64_t field = (tb / RL_GC_VI_FIELD + 1) * RL_GC_VI_FIELD;
        if (field < due)
            due = field;
    }
    m->due = due;
}

static void set_stored_u32(rl_gc *m, uint32_t a, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++)
        m->stored[(a & 0xFFFFu) + i] = (uint8_t)(v >> (24 - 8 * i));
}

/* A full 32-byte burst of the gather pipe to MEM1 at PI_FIFO_WP (bits 5 to 25 the physical address, bit 29 set after
 * a wrap); the write pointer moves on, and back to the base after the FIFO's last block. */
static void gp_burst(rl_gc *m)
{
    uint32_t base = stored_u32(m, RL_GC_PI_FIFO_BASE) & fifo_mask(m);
    uint32_t last = stored_u32(m, RL_GC_PI_FIFO_END) & fifo_mask(m);
    uint32_t wp = stored_u32(m, RL_GC_PI_FIFO_WP);
    uint32_t at = wp & fifo_mask(m);
    uint8_t *dest = rl_gc_ram(m, at, 32);
    if (dest)
        memcpy(dest, m->gp_buf, 32);
    else
        m->unmapped++;
    m->gp_n = 0;
    if (at >= last)
        wp = base | ((wp & 0x20000000u) ^ 0x20000000u);
    else
        wp = (wp & 0x20000000u) | (at + 32u);
    set_stored_u32(m, RL_GC_PI_FIFO_WP, wp);
    if (stored_u16(m, CP_CONTROL) & RL_GC_CP_CR_LINK) {
        cp_set_pair(m, CP_WP, cp_next(m, cp_pair(m, CP_WP)));
        cp_set_pair(m, CP_DISTANCE, (cp_pair(m, CP_DISTANCE) + 32u) & fifo_mask(m));
        cp_watermarks(m);
        cp_drain(m);
    }
}

static inline void gather_bytes(rl_gc *m, const uint8_t *b, unsigned n)
{
    if (m->pi_fifo_set || (stored_u16(m, CP_CONTROL) & RL_GC_CP_CR_LINK)) {
        /* A burst can call the sink. Keep common word stores contiguous,
         * but handle stores crossing a burst one byte at a time. */
        if (n == 4 && m->gp_n <= 28) {
            memcpy(m->gp_buf + m->gp_n, b, 4);
            m->gp_n += 4;
            if (m->gp_n == 32)
                gp_burst(m);
            return;
        }
        for (unsigned i = 0; i < n; i++) {
            m->gp_buf[m->gp_n++] = b[i];
            if (m->gp_n == 32)
                gp_burst(m);
        }
    } else if (m->gx_fn) {
        m->gx_fn(m->gx_user, b, n);
    }
}

void rl_gc_gather(rl_gc *m, unsigned n, uint32_t value)
{
    m->due = 0;
    uint8_t b[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24)};
    gather_bytes(m, b, n);
}

void rl_gc_write(rl_gc *m, uint32_t a, unsigned n, uint32_t v)
{
    m->due = 0;
    a = mirror(m, a);
    if (m->model == RL_GC_WII && n == 4 && (a & 0x3f7ffe03) == 0x0d000000 && (a >> 30 == 0 || a >> 30 == 3)) {
        rl_gc_hw_write(m, a & 511, v);
        return;
    }
    if (n == 4 && !(a & 3) && a >= 0xcc006400 && a < 0xcc006500) {
        rl_gc_si_write(m, (a - 0xcc006400) / 4, v);
        return;
    }
    if (n == 4 && !(a & 3) && a >= 0xcc006000 && a < 0xcc006028) {
        rl_gc_di_write(m, (a - 0xcc006000) / 4, v);
        return;
    }
    if (efb_word(a, n)) {
        efb_access(m, a, true, v);
        return;
    }
    if (in_lc(a, n)) {
        for (unsigned i = 0; i < n; i++)
            m->lc[a - RL_GC_LC_BASE + i] = (uint8_t)(v >> (8 * (n - 1 - i)));
        return;
    }
    if (n == 4 && (a & 3) == 0 && rl_gc_exi_owns(a)) {
        rl_gc_exi_write(m, a, v);
        return;
    }
    if (n == 4 && (a == RL_GC_PI_INTSR || a == RL_GC_PI_INTMR)) {
        if (a == RL_GC_PI_INTMR)
            m->intmr = v;
        else
            m->intsr &= ~(v & 2u); /* the reset switch's edge: write 1 to clear */
        return;
    }
    if (a >= RL_GC_GATHER_PIPE && (uint64_t)a + n <= (uint64_t)RL_GC_GATHER_PIPE + 32u) {
        uint8_t b[4];
        for (unsigned i = 0; i < n; i++)
            b[i] = (uint8_t)(v >> (8 * (n - 1 - i)));
        gather_bytes(m, b, n);
        return;
    }
    if (a <= RL_GC_PE_CTRL + 1u && RL_GC_PE_CTRL + 1u < a + n)
        m->pe_status &= (uint8_t)~((v >> (8 * (a + n - 1u - (RL_GC_PE_CTRL + 1u)))) & 0x0Cu);
    if (stored_regs(a, n)) {
        if (a >= 0xcc006c00 && a < 0xcc006c10 && n == 4 && !(a & 3)) {
            rl_gc_ai_write(m, a & 0xffff, v);
            return;
        }
        if (a >= 0xcc005000 && a + n <= 0xcc005040 && (n == 2 || n == 4) && !(a & 1)) {
            if (n == 4)
                rl_gc_dsp_write(m, a & 0xffff, (uint16_t)(v >> 16));
            rl_gc_dsp_write(m, (a & 0xffff) + n - 2, (uint16_t)v);
            return;
        }
        if (a >= CP_STATUS && a < CP_BREAK + 4u) {
            cp_write(m, a, n, v);
            return;
        }
        /* A write to a display interrupt's high half acknowledges it. */
        for (unsigned d = 0; d < 4; d++) {
            uint32_t k = RL_GC_VI_DI0 + 4u * d;
            if (a <= k && k < a + n)
                m->vi_ack[d] = m->now;
        }
        for (unsigned i = 0; i < n; i++) {
            if (a + i == RL_GC_PE_TOKEN || a + i == RL_GC_PE_TOKEN + 1u)
                continue;
            m->stored[(a & 0xFFFFu) + i] = (uint8_t)(v >> (8 * (n - 1 - i)));
        }
        if (a <= RL_GC_PI_FIFO_WP && RL_GC_PI_FIFO_WP < a + n) {
            m->pi_fifo_set = true;
            m->gp_n = 0;
        }
        return;
    }
    m->unmapped++;
}

void rl_gc_set_gx(rl_gc *m, rl_gc_gx_fn *fn, void *user)
{
    m->gx_fn = fn;
    m->gx_user = user;
}

void rl_gc_pe_token(rl_gc *m, uint16_t value, bool interrupt)
{
    m->stored[RL_GC_PE_TOKEN & 0xFFFFu] = (uint8_t)(value >> 8);
    m->stored[(RL_GC_PE_TOKEN + 1u) & 0xFFFFu] = (uint8_t)value;
    if (interrupt)
        m->pe_status |= 4u;
}

void rl_gc_pe_finish(rl_gc *m) { m->pe_status |= 8u; }

uint64_t rl_gc_unmapped(const rl_gc *m) { return m->unmapped; }

void rl_gc_set_uart(rl_gc *m, rl_gc_uart_fn *fn, void *user)
{
    m->uart_fn = fn;
    m->uart_user = user;
}

void rl_gc_uart_put(rl_gc *m, uint8_t b)
{
    if (m->uart_len == m->uart_cap) {
        size_t cap = m->uart_cap ? 2 * m->uart_cap : 256;
        uint8_t *p = realloc(m->uart, cap);
        if (!p)
            return;
        m->uart = p;
        m->uart_cap = cap;
    }
    m->uart[m->uart_len++] = b;
    if (m->uart_fn)
        m->uart_fn(m->uart_user, b);
}

const uint8_t *rl_gc_uart_bytes(const rl_gc *m, size_t *len)
{
    *len = m->uart_len;
    return m->uart;
}