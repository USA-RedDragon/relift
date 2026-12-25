/**
 * @file ticalc68_lcd.h
 * @brief The LCD controller of the 68000 TI calculators: 160 x 100 (TI-89,
 * Titanium) or 240 x 128 (TI-92 Plus, Voyage 200) one-bit pixels.
 *
 * Facts: J89hw.txt (see ticalc_model.h), ports 600010, 600012, 600015 bit 0,
 * 60001C, 60001D, 700017 and 70001D, and the HW1 and HW2+ DISPLAY CONTROLLER
 * sections; WikiTI 68k:Ports:600010, :600012, :600013.
 *
 * Hardware 1: 600010 holds the frame buffer address divided by 8 (reset
 * 0x0980, 0x4C00), latched at each frame sync, and the controller reads the
 * pixels from RAM. Hardware 2 and later: 600010 does nothing; the controller
 * keeps its own 4 KiB display memory that every CPU write to the snoop range
 * of 700017 (0x4C00, 0x5C00, 0x6C00 or 0x7C00, 4 KiB each) also fills; it
 * cannot be read back. The 16-bit register 600012 (reset 0x3180) holds the
 * logical width in bits 13-8, (64 - n) * 2 bytes per row (the row pitch of
 * the frame buffer, 30 bytes by default), and the logical height in bits
 * 7-0, 256 - n rows per frame. J89hw.txt makes 600012 the width byte and
 * 600013 the height byte; WikiTI names them the other way round, which
 * contradicts the page's own reset word 0x3180, so relift follows J89hw.txt.
 * The visible screen is the top left 160 x 100 or 240 x 128 pixels. Bit 7 of
 * a byte is the leftmost pixel (the order of the OS bitmaps; the page does
 * not state it) and a set bit is dark.
 *
 * The screen is blank when the DMA enable (600015 bit 0) is clear, when the
 * row sync is off (60001C bits 5-2 = 0xF), when the screen is powered down
 * (60001D bit 4 on hardware 1, 70001D bit 1 clear on hardware 2+, or the
 * stealth power state of ticalc68_mem) . Contrast is 60001D bits 3-0, plus
 * bit 4 on hardware 2+ while 70001F bit 0 is set. The frame sync toggles
 * 70001D bit 7 every (256 - height n) * (16 - m) * 8 OSC2 ticks, m being
 * 60001C bits 5-2 (default 128 * 64 ticks). The grey scale of repeated
 * frames, the row driver shift and the DMA's bus use are not modeled; the
 * output is the 1-bit plane of the frame.
 */
#ifndef RELIFT_TICALC68_LCD_H
#define RELIFT_TICALC68_LCD_H

#include "ticalc_model.h"

/** @brief Everything a save state holds. */
typedef struct ticalc68_lcd_state {
    uint16_t base;
    uint16_t size;
    uint8_t rs;
    uint8_t power;
    uint8_t snoop;
    uint8_t ctl2;
    bool dma;
    bool fs;
    uint64_t fs_acc;
    uint8_t disp[4096];
} ticalc68_lcd_state;

/** @brief The device. */
typedef struct ticalc68_lcd {
    ticalc68_model model;
    unsigned hw;
    ticalc68_lcd_state s;
} ticalc68_lcd;

/** @brief Power on with the reset values. */
void ticalc68_lcd_init(ticalc68_lcd *l, ticalc68_model model, unsigned hw);
/** @brief Runs the frame sync over OSC2 ticks. */
void ticalc68_lcd_advance(ticalc68_lcd *l, uint64_t osc2_ticks);
/** @brief Byte read of 600010 to 600013 (index 0 to 3), 60001C and 60001D. */
uint8_t ticalc68_lcd_read(const ticalc68_lcd *l, uint32_t addr);
/** @brief The matching write. */
void ticalc68_lcd_write(ticalc68_lcd *l, uint32_t addr, uint8_t value);
/** @brief Port 600015 bit 0 write: the DMA enable. */
void ticalc68_lcd_set_dma(ticalc68_lcd *l, bool on);
/** @brief Port 700017 read (hardware 2+). */
uint8_t ticalc68_lcd_snoop_read(const ticalc68_lcd *l);
/** @brief Port 700017 write. */
void ticalc68_lcd_snoop_write(ticalc68_lcd *l, uint8_t value);
/** @brief Port 70001D read (the stored bits and the frame sync in bit 7). */
uint8_t ticalc68_lcd_ctl2_read(const ticalc68_lcd *l);
/** @brief Port 70001D write. */
void ticalc68_lcd_ctl2_write(ticalc68_lcd *l, uint8_t value);
/** @brief A CPU byte write at addr; copied into the display memory when in the snoop range (hardware 2+). */
void ticalc68_lcd_snoop(ticalc68_lcd *l, uint32_t addr, uint8_t value);
/** @brief The contrast, 0 to 31 (0 to 15 where 4 bits are used); misc is port 70001F. */
unsigned ticalc68_lcd_contrast(const ticalc68_lcd *l, uint8_t misc);
/** @brief Whether the panel shows the frame. */
bool ticalc68_lcd_on(const ticalc68_lcd *l, bool screen_power);
/** @brief Bytes per row of the output plane: 20 or 30. */
unsigned ticalc68_lcd_stride(const ticalc68_lcd *l);
/**
 * @brief Renders the visible pixels as a 1-bit plane of height rows of stride bytes (leftmost pixel in bit 7, 1 =
 * dark); ram is the 256 KiB RAM (hardware 1 reads the frame from it). A panel that is off renders blank.
 */
void ticalc68_lcd_frame(const ticalc68_lcd *l, const uint8_t *ram, bool screen_power, uint8_t *out);

#endif
