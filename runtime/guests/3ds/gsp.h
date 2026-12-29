/**
 * @file gsp.h
 * @brief The GPU's memory-side engines, the GSP module and the LCDs as an
 * application sees them (3dbrew: GSP Services, GSP Shared Memory, GPU/External
 * Registers, LCD Registers; libctru gspgpu.c, gx.c, gfx.c): pixel formats,
 * 8x8 tiling, memory fill, display transfer and texture copy over host
 * buffers (gsp_engines.c); the gsp::Gpu service with its shared memory,
 * interrupt relay queues, GX command queue and register file (srv_gsp.c);
 * the gsp::Lcd service and the two screens' presentation (lcd.c).
 *
 * Pixel formats are stored little-endian as the GPU reads them: RGBA8 is the
 * word R << 24 | G << 16 | B << 8 | A (bytes A, B, G, R), RGB8 the bytes B, G,
 * R, RGB565, RGB5A1 and RGBA4 halfwords with red in the top bits. A narrow
 * channel widens by repeating its top bits; a wide one narrows by dropping
 * its low bits. 3dbrew documents neither rounding, so a frame that relies on
 * the hardware's exact choice may differ in the lowest bit.
 */
#ifndef RELIFT_3DS_GSP_H
#define RELIFT_3DS_GSP_H

#include "ctr.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @name Pixel formats (GX_TRANSFER_FORMAT, GSPGPU_FramebufferFormat). */
/** @{ */
enum { CTR_PX_RGBA8 = 0, CTR_PX_RGB8 = 1, CTR_PX_RGB565 = 2, CTR_PX_RGB5A1 = 3, CTR_PX_RGBA4 = 4 };
/** @} */

/** @brief Bytes per pixel of format fmt (formats 5 to 7 read as RGBA4's 2, as the hardware's 3-bit field allows). */
uint32_t ctr_px_bytes(uint32_t fmt);
/** @brief The pixel at p of format fmt as R, G, B, A. */
void ctr_px_decode(uint32_t fmt, const uint8_t *p, uint8_t rgba[4]);
/** @brief Stores R, G, B, A at p in format fmt. */
void ctr_px_encode(uint32_t fmt, const uint8_t rgba[4], uint8_t *p);

/** @brief The index of pixel (x, y) of a width-wide 8x8-tiled image: tiles row by row, Morton order inside one. */
uint32_t ctr_tile_index(uint32_t x, uint32_t y, uint32_t width);

/** @name Display transfer flags (GPU/External Registers 0x1EF00C10, libctru GX_TRANSFER_*). */
/** @{ */
enum {
    CTR_XF_FLIP_V = 1u << 0,
    CTR_XF_OUT_TILED = 1u << 1,
    CTR_XF_RAW_COPY = 1u << 3,
    CTR_XF_TILED_TILED = 1u << 5,
};
/** @} */
/** @brief The scaling field (flags bits 24 and 25). */
enum { CTR_XF_SCALE_NO = 0, CTR_XF_SCALE_X = 1, CTR_XF_SCALE_XY = 2 };

/** @brief A display transfer: input and output sizes in pixels and the flags word. */
typedef struct ctr_xfer {
    uint32_t in_w, in_h, out_w, out_h, flags;
} ctr_xfer;

/**
 * @brief A display transfer from in to out: reads in_w by in_h pixels of the input format (8x8 tiled, or linear with
 * CTR_XF_OUT_TILED), averages each 2x1 or 2x2 block when scaling, converts to the output format and writes out_w by
 * out_h pixels (linear, or tiled with CTR_XF_OUT_TILED; tiled both sides with CTR_XF_TILED_TILED), rows flipped with
 * CTR_XF_FLIP_V. Output pixels with no input pixel are left as they are. False when a buffer is too small for the
 * sizes (nothing is written then).
 */
bool ctr_display_transfer(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size, const ctr_xfer *x);

/**
 * @brief A texture copy (display transfer with CTR_XF_RAW_COPY): size bytes from in to out, each side read in lines
 * of line & 0xFFFF 16-byte units with line >> 16 16-byte units skipped after each (a width of 0 copies with no gaps).
 * False when a side runs past its buffer.
 */
bool ctr_texture_copy(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size, uint32_t size, uint32_t in_line,
                      uint32_t out_line);

/** @brief 3dbrew GPU/External Registers, Memory Fill: width 0 writes halfwords, 1 or 3 three bytes, 2 words. */
void ctr_memory_fill(uint8_t *p, uint32_t size, uint32_t value, uint32_t width);

/**
 * @brief A screen's framebuffer as the viewer sees it: the LCD scans the stored image column by column (its rows are
 * the screen's columns, each from the bottom up), so pixel (x, y) of a w by h screen is at x * stride + (h - 1 - y) *
 * bpp. Writes w by h RGB888 rows to rgb.
 */
void ctr_fb_to_rgb(uint32_t fmt, const uint8_t *fb, uint32_t stride, uint32_t w, uint32_t h, uint8_t *rgb);

/** @name VRAM and the physical addresses the GPU's registers take. */
/** @{ */
#define CTR_VRAM 0x1F000000u
#define CTR_VRAM_SIZE 0x00600000u
#define CTR_VRAM_PHYS 0x18000000u
/** @} */
/** @brief The physical address of virtual address va (VRAM or the linear heap), 0 when it has none. */
uint32_t ctr_gsp_to_phys(uint32_t va);
/** @brief The virtual address of physical address pa, 0 when the process has none for it. */
uint32_t ctr_gsp_to_virt(uint32_t pa);

/** @brief The GSP's interrupts (GSPGPU_Event). */
enum { CTR_IRQ_PSC0 = 0, CTR_IRQ_PSC1, CTR_IRQ_VBLANK0, CTR_IRQ_VBLANK1, CTR_IRQ_PPF, CTR_IRQ_P3D, CTR_IRQ_DMA, CTR_IRQ_COUNT };

/** @brief The offset of the GPU's external registers (0x1EF00000) in the space WriteHWRegs takes (from 0x1EB00000). */
#define CTR_GX_REGS 0x400000u
/** @brief Bytes of external registers the GSP keeps. */
#define CTR_GX_REGS_SIZE 0x2000u

/** @brief A command list ProcessCommandList handed to the GPU: its guest address, size in bytes and flags word. */
typedef struct ctr_gsp_cmdlist {
    uint32_t addr, size, flags;
} ctr_gsp_cmdlist;
/** @brief Where command lists go (the PICA200's command processor); called with the kernel lock held. */
typedef void ctr_gsp_cmdlist_fn(const ctr_gsp_cmdlist *l, void *user);

/** @brief Maps VRAM for the process and resets the GSP and the LCDs (one per run). Returns 0 or -1. */
int ctr_gsp_init(void);
/** @brief Sets the hook command lists go to (NULL: recorded only). */
void ctr_gsp_set_cmdlist_hook(ctr_gsp_cmdlist_fn *fn, void *user);
/** @brief Command lists processed so far and the last one. */
uint64_t ctr_gsp_cmdlists(ctr_gsp_cmdlist *last);
/** @brief The register at offset off of the WriteHWRegs space (0 outside the GPU's external registers). */
uint32_t ctr_gsp_reg_read(uint32_t off);
/** @brief Writes a register as WriteHWRegs does, starting the engine whose start bit it sets. Lock held. */
void ctr_gsp_reg_write(uint32_t off, uint32_t v);
/** @brief Pushes interrupt irq to every registered relay queue and signals its event. Lock held. */
void ctr_gsp_irq(uint32_t irq);
bool ctr_gsp_pica_request(uint16_t word, uint32_t value, uint32_t mask, bool *stop);
void ctr_gsp_pica_list_executed(void);
/** @brief ARM11 ticks until the next blank (zero if unrepresentable) and whether it includes the top display. Lock held. */
uint64_t ctr_gsp_next_vblank(bool *top);
/**
 * @brief Take pending framebuffers and relay interrupts for the displays whose deadlines arrived. Lock held.
 */
void ctr_gsp_vblank(void);

/** @brief What a screen's framebuffer setup registers (PDC0, PDC1) say it shows. */
typedef struct ctr_gsp_screen {
    /** @brief The format (low 3 bits of the format register), the row stride, the select bit. */
    uint32_t format, stride, select;
    /** @brief Physical addresses of the shown left (or only) and right framebuffers. */
    uint32_t left, right;
    /** @brief PDC colour lookup table, indexed separately for each channel (3dbrew GPU/External Registers). */
    const uint32_t *colour;
    /** @brief PDC scanout and the common backlight override (3dbrew GPU/External Registers). */
    bool enabled, force_backlight;
    /** @brief The top screen is in stereoscopic mode (format bit 5). */
    bool stereo;
    /**
     * @brief The top screen is in wide mode: format bits 4-6 clear, so each stored line is one column of the panel's
     * 800 (libctru's gfxSetWide; its 2D mode sets bit 6 and every line shows twice, 3D sets bit 5).
     */
    bool wide;
} ctr_gsp_screen;
/** @brief Screen 0 (top) or 1 (bottom) as the registers set it up. */
void ctr_gsp_screen_get(uint32_t screen, ctr_gsp_screen *out);

/** @name The screens (lcd.c). */
/** @{ */
#define CTR_TOP_W 400u
/** @brief The top screen's columns in wide mode: the panel's full horizontal density. */
#define CTR_TOP_WIDE_W 800u
#define CTR_BOTTOM_W 320u
#define CTR_SCREEN_H 240u
/** @brief Which framebuffer of the top screen's stereo pair the viewer sees. */
enum { CTR_EYE_LEFT = 0, CTR_EYE_RIGHT = 1 };
/** @brief SetLcdForceBlack's state: both screens black. */
void ctr_lcd_force_black(bool on);
/** @brief Per-panel LCD Fill Color words, addressed relative to GSP's register base. */
enum { CTR_TOP_FILL = 0x202204, CTR_BOTTOM_FILL = 0x202A04 };
uint32_t ctr_lcd_fill_read(uint32_t off);
void ctr_lcd_fill_write(uint32_t off, uint32_t value);
/** @brief The LCDs as at power on: backlights on, the default brightness, not forced black. */
void ctr_lcd_reset(void);
/**
 * @brief Screen 0 (CTR_TOP_W wide, CTR_TOP_WIDE_W in wide mode) or 1 (CTR_BOTTOM_W) as RGB888 rows in rgb (room for
 * CTR_TOP_WIDE_W columns on the top screen), eye picking the top screen's framebuffer in stereo; width (may be NULL)
 * gets the columns written. False, with rgb black, when the screen is off, forced black or shows unmapped memory.
 */
bool ctr_lcd_frame(uint32_t screen, uint32_t eye, uint8_t *rgb, uint32_t *width);
/** @} */

#endif
