/**
 * @file vdc.h
 * @brief The HuC6270 video display controller (VDC). It is an instance
 * type so the SuperGrafx can run two of them behind the HuC6202. The VDC
 * advances one dot per pce_vdc_hclock (the VCE's dot clock) and one line
 * per pce_vdc_vclock; pce_video drives both on master-clock time.
 *
 * Each dot's output (pce_vdc_output) is 13 bits: bits 0-3 the color, 4-7
 * the palette, bit 8 set for a sprite (the high half of the VCE's
 * 512-entry table), bit 9 set for an opaque pixel, bit 10 the blanking
 * backdrop, bit 11 burst (display off).
 */
#ifndef RELIFT_PCE_VDC_H
#define RELIFT_PCE_VDC_H

#include <stdint.h>

/** @brief Status register bits ($0000 read). */
enum {
    PCE_VDC_SR_CR = 1u << 0,
    PCE_VDC_SR_OR = 1u << 1,
    PCE_VDC_SR_RR = 1u << 2,
    PCE_VDC_SR_DS = 1u << 3,
    PCE_VDC_SR_DV = 1u << 4,
    PCE_VDC_SR_VD = 1u << 5,
};

/** @brief Output bits besides the 9-bit color index. */
enum {
    PCE_VDC_OUT_SPRITE = 1u << 8,
    PCE_VDC_OUT_OPAQUE = 1u << 9,
    PCE_VDC_OUT_BLANK = 1u << 10,
    PCE_VDC_OUT_BURST = 1u << 11,
};

/** @brief One sprite on the current line. */
typedef struct pce_vdc_object {
    uint16_t y, x, pattern;
    uint8_t mode, palette, priority, width, height, hflip, vflip, first;
} pce_vdc_object;

/** @brief The VDC. */
typedef struct pce_vdc {
    uint16_t vram[0x8000];
    uint16_t satb[0x100];
    uint16_t addr_read, addr_write, increment, data_read, data_write;
    uint8_t reg;
    /** @brief Interrupt enables and pending flags as PCE_VDC_SR_* bits. */
    uint8_t irq_enable, irq_pending;
    uint8_t ext_sync, display_output, dram_refresh;
    uint16_t raster;

    uint8_t dma_src_dec, dma_dst_dec, satb_repeat;
    uint16_t dma_src, dma_dst, dma_len, satb_src;
    uint8_t vram_active, satb_active, satb_pending;
    uint8_t satb_offset;

    uint8_t hsw, hds, hdw, hde, vsw, vds;
    uint16_t vdw;
    uint8_t vde;
    uint8_t hstate, vstate;
    uint16_t hoffset, voffset;
    uint16_t coincidence;
    uint16_t l_hsw, l_hds, l_hdw, l_hde, l_vsw, l_vds, l_vdw, l_vde;
    uint8_t l_burst;

    uint8_t bg_enable, bg_vram_mode, bg_char_mode;
    uint16_t bg_hscroll, bg_vscroll, bg_vcounter;
    uint8_t bg_width, bg_height;
    uint16_t bg_hoffset, bg_voffset;
    uint8_t bg_l_vram_mode, bg_l_char_mode;

    uint8_t sp_enable, sp_vram_mode, sp_l_vram_mode;
    pce_vdc_object objects[16];
    uint8_t object_count;

    uint16_t output;
} pce_vdc;

/** @brief Timing state names (hstate, vstate). */
enum { PCE_VDC_HDS, PCE_VDC_HDW, PCE_VDC_HDE, PCE_VDC_HSW };
/** @brief See PCE_VDC_HDS. */
enum { PCE_VDC_VSW, PCE_VDC_VDS, PCE_VDC_VDW, PCE_VDC_VCR };

/** @brief Powers the VDC on (VRAM and SATB cleared). */
void pce_vdc_reset(pce_vdc *v);
/** @brief Whether the VDC is in burst mode: display off, or outside the active lines. */
int pce_vdc_burst(const pce_vdc *v);
/** @brief Whether a VRAM or SATB transfer is running (CPU VRAM accesses wait for it). */
int pce_vdc_dma_busy(const pce_vdc *v);
/** @brief The IRQ1 output. */
static inline int pce_vdc_irq(const pce_vdc *v) { return v->irq_pending != 0; }
/** @brief Reads port a (0 status, 2 and 3 data); reading the status clears every pending flag. */
uint8_t pce_vdc_read(pce_vdc *v, uint8_t a);
/** @brief Writes port a (0 register select, 2 and 3 data low and high). */
void pce_vdc_write(pce_vdc *v, uint8_t a, uint8_t data);
/** @brief Start of a line: latches the horizontal timing. */
void pce_vdc_hsync(pce_vdc *v);
/** @brief Start of a frame: latches the vertical timing. */
void pce_vdc_vsync(pce_vdc *v);
/** @brief One dot; returns its output. */
uint16_t pce_vdc_hclock(pce_vdc *v);
/** @brief End of a line. */
void pce_vdc_vclock(pce_vdc *v);
/** @brief Runs the transfers for clocks dots. */
void pce_vdc_dma_step(pce_vdc *v, uint32_t clocks);
/** @brief The dot (1-based, from the line start) at which this line's raster compare happens. */
uint32_t pce_vdc_raster_dot(const pce_vdc *v);

#endif
