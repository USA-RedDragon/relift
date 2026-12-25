/**
 * @file ticalc_lcd.h
 * @brief The T6A04 LCD driver of the monochrome Z80 TI calculators (ports
 * 10 to 13).
 *
 * Facts: WikiTI 83Plus:Ports:10 (commands and status) and :11 (data). The
 * command port takes 00/01 6-bit/8-bit words, 02/03 display off/on, 04-07
 * auto-decrement/increment of X (rows) or Y (columns), 08-0B and 10-13 power
 * supply settings (stored), 0C-0F screen mirroring (bit 0 horizontal, bit 1
 * vertical), 18 and 1C-1F test mode (ignored), 20-3F column, 40-7F Z
 * addressing, 80-BF row, C0-FF contrast. The display RAM is 64 rows of 120
 * pixels; a column is 8 pixels in 8-bit mode (valid 0 to 14) and 6 pixels in
 * 6-bit mode (valid 0 to 19), the most significant data bit being the
 * leftmost pixel. A data read returns the output register and then loads it
 * from the current location, so the first read after moving the pointer is
 * a dummy. The pointer advances after every data read and write. The wrap
 * of the column pointer follows z80e (MIT, see NOTICE). Ports 12 and 13
 * mirror 10 and 11 (the machine routes them).
 *
 * Z addressing: relift reads the Z value as the RAM row shown on the top
 * screen row (the T6A04 start line); the WikiTI sentence is ambiguous
 * about the direction and an oracle run settles it. The status busy bit (7)
 * reads 0: newer drivers have no busy delay.
 */
#ifndef RELIFT_TICALC_LCD_H
#define RELIFT_TICALC_LCD_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Visible columns and rows. */
enum { TICALC_LCD_W = 96, TICALC_LCD_H = 64, TICALC_LCD_STRIDE = 12 };

/** @brief Everything a save state holds. */
typedef struct ticalc_lcd_state {
    uint8_t ram[64][120];
    bool display_on;
    bool word8;
    bool up;
    bool count_y;
    int x, y;
    uint8_t z;
    uint8_t contrast;
    uint8_t supply1, supply2;
    uint8_t mirror;
    uint8_t out_reg;
    uint32_t revision;
} ticalc_lcd_state;

/** @brief The device. */
typedef struct ticalc_lcd {
    ticalc_lcd_state s;
} ticalc_lcd;

/** @brief Power on: display off, 8-bit words, X auto-increment style up, cleared RAM. */
void ticalc_lcd_init(ticalc_lcd *l);
/** @brief Port 10 read. */
uint8_t ticalc_lcd_read_status(const ticalc_lcd *l);
/** @brief Port 10 write. */
void ticalc_lcd_write_command(ticalc_lcd *l, uint8_t value);
/** @brief Port 11 read. */
uint8_t ticalc_lcd_read_data(ticalc_lcd *l);
/** @brief Port 11 write. */
void ticalc_lcd_write_data(ticalc_lcd *l, uint8_t value);
/**
 * @brief Renders the visible 96 x 64 pixels as a 1-bit plane: 12 bytes per row, the leftmost pixel in
 * bit 7, 1 = dark. A disabled display renders blank. Z addressing and mirroring are applied.
 */
void ticalc_lcd_frame(const ticalc_lcd *l, uint8_t out[TICALC_LCD_H * TICALC_LCD_STRIDE]);

#endif
