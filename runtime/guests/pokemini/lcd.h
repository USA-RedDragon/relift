/**
 * @file lcd.h
 * @brief The Pokémon Mini LCD controller (an SED1565-class chip behind
 * $20FE, commands and status, and $20FF, display data): the 132 x 65 display
 * data RAM (nine pages of eight lines, page 8 one line, D0 only), the page
 * and column pointers with the bus holder and read-modify-write mode, the
 * start line, segment direction (ADC), common scan direction, normal or
 * reverse display, all points on, display on or off, LCD bias, power control,
 * the V5 resistor ratio, the electronic volume (contrast, a two-byte
 * command), the static indicator (a two-byte command), test mode, reset and
 * the status read; and the panel: the 96 x 64 window of columns 0-95 and
 * lines start to start + 63, as 8-bit luminance (255 white) blended over
 * the last four refreshes.
 *
 * The command set, the bus holder (a data read returns the byte the
 * previous access left in the holder, then fetches the byte under the
 * column), the status bits (BUSY, ADC, ON/OFF, RESET) and the reset command,
 * which keeps display on or off, ADC, normal or reverse, all points on and
 * the bias, follow the Epson SED1565 Series datasheet (Rev. 1.2): the
 * hardware documentation names that chip (pm-dev-docs LCD_Controller). The
 * segment direction changes only the addresses of later reads and writes,
 * as pm-dev-docs LCD_Controller says; the electronic volume takes its value
 * from the next byte written to $20FE or $20FF, also as pm-dev-docs says.
 *
 * No published hardware data gives the panel's luminance, so it follows
 * PokeMini's analog output, checked by check/oracle/pokemini: each
 * electronic volume value gives an unlit and a lit level (pm_lcd_levels; the
 * 1/7 bias gives 240 and 255), a refresh shifts each pixel's lit bit into a
 * four-refresh history, and the pixel shows (unlit * (4 - n) + lit * n) / 4
 * dark, n the lit refreshes in the history, as luminance 255 minus that.
 *
 * Where PokeMini differs from the datasheet, pm_lcd.pokemini selects
 * PokeMini's rule for check/oracle/pokemini only; the README there lists
 * each difference with its size.
 */
#ifndef RELIFT_POKEMINI_LCD_H
#define RELIFT_POKEMINI_LCD_H

#include <stdint.h>

/** @brief The visible window. */
#define PM_LCD_WIDTH 96u
#define PM_LCD_HEIGHT 64u
/** @brief Display data RAM: nine pages, each a row of 256 column bytes (columns 0-131 exist on the chip). */
#define PM_LCD_PAGES 9u
#define PM_LCD_PITCH 256u
/** @brief The last column the column counter reaches by itself. */
#define PM_LCD_LAST_COLUMN 131u

/** @brief PokeMini's rules, for check/oracle/pokemini only (pm_lcd.pokemini). */
enum {
    /** @brief Status reads 0x40 with bit 5 set while the display is on. */
    PM_LCD_PM_STATUS = 1u << 0,
    /** @brief Every data read but the one after a dummy read is itself a dummy read that returns the last byte read. */
    PM_LCD_PM_READ = 1u << 1,
    /** @brief The reset command also turns the display off and clears ADC, reverse, all points on and the bias. */
    PM_LCD_PM_RESET = 1u << 2,
    /** @brief Reverse common scan shows line 63 - ((row + start) mod 64). */
    PM_LCD_PM_SCAN = 1u << 3,
    /** @brief Power control has no effect on the panel. */
    PM_LCD_PM_POWER = 1u << 4,
    /** @brief The static indicator commands are single bytes with no effect. */
    PM_LCD_PM_INDICATOR = 1u << 5,
    /** @brief Power on sets the electronic volume to 0x1F. */
    PM_LCD_PM_VOLUME = 1u << 6
};

/** @brief Every PokeMini rule. */
#define PM_LCD_PM_ALL 0x7Fu

/** @brief The controller and the panel. */
typedef struct pm_lcd {
    /** @brief Display data RAM, page by page. */
    uint8_t ram[PM_LCD_PAGES][PM_LCD_PITCH];
    /** @brief The page and column pointers and the column read-modify-write returns to. */
    uint8_t page, column, rmw_column;
    /** @brief Read-modify-write mode. */
    uint8_t rmw;
    /** @brief The bus holder. */
    uint8_t holder;
    /** @brief Display start line (0-63). */
    uint8_t start;
    /** @brief ADC reverse, display reverse, all points on, display on, common scan reverse, 1/7 bias. */
    uint8_t adc, reverse, all_on, on, scan, bias;
    /** @brief Power control (booster, regulator, follower: 7 drives the panel) and the V5 resistor ratio. */
    uint8_t power, ratio;
    /** @brief The electronic volume (0-63). */
    uint8_t volume;
    /** @brief The second byte a two-byte command waits for: 0, PM_LCD_WAIT_VOLUME or PM_LCD_WAIT_INDICATOR. */
    uint8_t wait;
    /** @brief Static indicator on and its register (2 bits). */
    uint8_t indicator, indicator_mode;
    /** @brief Test mode. */
    uint8_t test;
    /** @brief PM_LCD_PM_READ: a dummy read is due, and the last byte read. */
    uint8_t dummy, last;
    /** @brief The unlit and lit levels (0 white to 255 black) of the current volume and bias. */
    uint8_t dark0, dark1;
    /** @brief The PokeMini rules in use (PM_LCD_PM_*); 0 for the hardware. */
    uint8_t pokemini;
    /** @brief Each pixel's lit bits of the last four refreshes, newest in bit 3. */
    uint8_t history[PM_LCD_HEIGHT * PM_LCD_WIDTH];
    /** @brief The luminance the panel shows, row by row. */
    uint8_t frame[PM_LCD_HEIGHT * PM_LCD_WIDTH];
    /** @brief Refreshes so far. */
    uint64_t refreshes;
} pm_lcd;

/** @brief The second byte of a two-byte command. */
enum { PM_LCD_WAIT_VOLUME = 1, PM_LCD_WAIT_INDICATOR = 2 };

/** @brief The unlit and lit levels of each electronic volume value at 1/9 bias, 0 white to 255 black. */
extern const uint8_t pm_lcd_levels[64][2];

/** @brief Power on (the RES state) with the PokeMini rules pokemini (0 for the hardware); the panel white. */
void pm_lcd_reset(pm_lcd *l, uint8_t pokemini);
/** @brief A byte written to $20FE: a command, or the second byte of one. */
void pm_lcd_command(pm_lcd *l, uint8_t value);
/** @brief A byte written to $20FF: display data, or the electronic volume. */
void pm_lcd_write(pm_lcd *l, uint8_t value);
/** @brief A read of $20FE: the status. */
uint8_t pm_lcd_status(pm_lcd *l);
/** @brief A read of $20FF: display data through the bus holder. */
uint8_t pm_lcd_read(pm_lcd *l);
/** @brief What a read of $20FE or $20FF would return, with no effect. */
uint8_t pm_lcd_peek(const pm_lcd *l, uint8_t reg);
/** @brief The PRC's frame copy: $300 bytes, eight pages of 96 columns from column 0, through the segment direction. */
void pm_lcd_copy(pm_lcd *l, const uint8_t *fb);
/** @brief Whether the pixel at row y, column x is lit now (before blending). */
int pm_lcd_lit(const pm_lcd *l, unsigned x, unsigned y);
/** @brief A refresh of the panel: shifts every pixel's lit bit into its history and updates frame. */
void pm_lcd_refresh(pm_lcd *l);

#endif
