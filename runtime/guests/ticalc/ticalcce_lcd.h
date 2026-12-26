/**
 * @file ticalcce_lcd.h
 * @brief The LCD controller of the TI-84 Plus CE: an ARM PrimeCell PL111
 * CLCDC (ports 4000-4FFF, memory-mapped at 0xE30000) and its RGB565 frame.
 *
 * Facts: WikiTI 84PCE:Ports:4000 (the register list, the TI-OS values, the
 * base address mask) and the ARM PrimeCell CLCD Controller (PL111) TRM,
 * DDI0293C. Registers (offset): 000 timing 0 (PPL bits 2-7: pixels per
 * line = 16 (PPL + 1); HSW 8-15, HFP 16-23, HBP 24-31, each + 1), 004
 * timing 1 (LPP bits 0-9: lines = LPP + 1; VSW 10-15, VFP 16-23, VBP
 * 24-31), 008 timing 2 (PCD bits 0-4 with the divisor PCD + 2, the other
 * fields stored), 00C timing 3, 010 upper panel base (bits 3-18 count; the
 * address is masked into 0xD00000-0xD7FFF8), 014 lower panel base, 018
 * control (bit 0 LCDEN, bits 1-3 LCDBPP: 0 1 bpp, 1 2 bpp, 2 4 bpp, 3 8 bpp
 * palette, 4 16 bpp 1:5:5:5, 5 24 bpp, 6 16 bpp 5:6:5, 7 12 bpp 4:4:4;
 * bit 5 LCDTFT, bit 8 BGR, bit 9 BEBO, bit 10 BEPO, bit 11 LCDPWR, bits
 * 12-13 LCDVCMP), 01C interrupt mask, 020 raw status, 024 masked status,
 * 028 clear (write), 02C and 030 the current base addresses (read only),
 * 200-3FC the 256 16-bit palette entries (1:5:5:5, the 1 being the least
 * significant bit of green), 800-BFC the cursor image, C00-C2C the cursor
 * registers (stored), FE0-FFC the peripheral and PrimeCell IDs. The
 * interrupt bits are 1 FUF, 2 LNBU, 3 Vcomp, 4 MBERROR.
 *
 * Pixel layout (TRM, BGR = 0 is the native order): red is in the low bits
 * of a 16 bpp pixel and of a palette entry, blue in the high bits; BGR = 1
 * swaps them, which is what TI-OS programs, so its 5:6:5 frame buffer reads
 * R in the high bits. The frame out is RGB565 with red high.
 *
 * Frame: the controller reads width x height pixels from the upper base in
 * raster order and the calculator shows them as 320 x 240 (the ST7789
 * panel scans the 240 x 320 DMA stream rotated; WikiTI 84PCE:LCD
 * Controller); ticalcce_lcd_frame gives that image. 24 bpp is three bytes
 * little-endian (red in the lowest). 12 bpp is read as 16 bits with red in
 * bits 0-3, green 4-7, blue 8-11, expanded to RGB565 by zero fill of the
 * extra bits (WikiTI 84PCE:LCD Controller). BEBO swaps bytes within a
 * 32-bit word, BEPO reverses pixels within a byte for the palette modes, as
 * the TRM says.
 *
 * Where the sources are silent (relift decisions): the pixel clock is a
 * setting (default 24 MHz, about 63 Hz with the TI-OS timing); a frame lasts
 * (HSW + HBP + 16 (PPL + 1) + HFP) x (PCD + 2) pixel clocks per line times
 * (VSW + VBP + LPP + 1 + VFP) lines; Vcomp is raised once per frame at the
 * start of the vertical sync, back porch, active video or front porch as
 * LCDVCMP says; LNBU is raised when the base loaded at frame start differs
 * from the one before; FUF and MBERROR are never raised; the cursor is
 * stored only; PeriphID2 reads 0x14; with LCDEN clear the frame is black.
 */
#ifndef RELIFT_TICALCCE_LCD_H
#define RELIFT_TICALCCE_LCD_H

#include "ticalc_model.h"

#include <stddef.h>

/** @brief Output size. */
enum { TICALCCE_LCD_WIDTH = 320, TICALCCE_LCD_HEIGHT = 240 };

/** @brief Interrupt bits. */
enum { TICALCCE_LCD_INT_FUF = 2, TICALCCE_LCD_INT_LNBU = 4, TICALCCE_LCD_INT_VCOMP = 8, TICALCCE_LCD_INT_MBERROR = 16 };

/** @brief Everything a save state holds. */
typedef struct ticalcce_lcd {
    uint32_t timing[4];
    uint32_t upbase, lpbase;
    uint32_t control;
    uint32_t imsc, ris;
    uint32_t upcurr;
    uint16_t palette[256];
    uint32_t cursor_image[256];
    uint32_t cursor[12];
    uint32_t pixel_clock_hz;
    uint64_t acc;
    uint64_t frame_pos;
    uint64_t frames;
} ticalcce_lcd;

/** @brief Power on: disabled, all registers 0, the pixel clock 24 MHz. */
void ticalcce_lcd_init(ticalcce_lcd *l);
/** @brief Sets the pixel clock in Hz. */
void ticalcce_lcd_set_pixel_clock(ticalcce_lcd *l, uint32_t hz);
/** @brief Pixel clocks in one frame at the current timing (0 while the timing is empty). */
uint64_t ticalcce_lcd_frame_clocks(const ticalcce_lcd *l);
/** @brief Runs over CPU clocks at cpu_hz; returns the frames completed. */
uint64_t ticalcce_lcd_advance(ticalcce_lcd *l, uint64_t cycles, uint32_t cpu_hz);
/** @brief Byte read of offset 0 to 0xFFF. */
uint8_t ticalcce_lcd_read(const ticalcce_lcd *l, unsigned offset);
/** @brief Byte write of offset 0 to 0xFFF. */
void ticalcce_lcd_write(ticalcce_lcd *l, unsigned offset, uint8_t value);
/** @brief Whether the interrupt line is high (masked status not 0). */
bool ticalcce_lcd_line(const ticalcce_lcd *l);
/** @brief Bits per pixel of the current mode (1, 2, 4, 8, 16, 24; 12 reads as 16). */
unsigned ticalcce_lcd_bpp(const ticalcce_lcd *l);
/** @brief The upper base as a 0xD00000-based address. */
uint32_t ticalcce_lcd_base(const ticalcce_lcd *l);
/**
 * @brief Writes the 320 x 240 RGB565 frame into out (76800 values). ram is the memory from
 * 0xD00000 on (len bytes, reads past it and the 0x80000 mirror count as 0).
 */
void ticalcce_lcd_frame(const ticalcce_lcd *l, const uint8_t *ram, size_t len, uint16_t *out);

#endif
