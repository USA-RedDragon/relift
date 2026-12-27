/** @file md_spi_eeprom.h
 * @brief 25LC512 SPI EEPROM, with no cartridge mapper or storage allocation.
 */
#ifndef MD_SPI_EEPROM_H
#define MD_SPI_EEPROM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct md_spi_eeprom {
    uint8_t *data;
    uint16_t address;
    uint8_t page[128];
    uint8_t page_count;
    uint8_t page_next;
    uint8_t phase;
    uint8_t pins;
    uint8_t bits;
    uint8_t input;
    uint8_t output;
    uint8_t out_bits;
    uint8_t status;
    bool held;
    bool so;
    /** @brief Sticky for changed backing bytes; the caller may clear it after saving. */
    bool dirty;
} md_spi_eeprom;

/** @brief Attach at least 64 KiB of caller-owned storage without initializing its contents. */
bool md_spi_eeprom_init(md_spi_eeprom *chip, uint8_t *data, size_t size);

/** @brief Set SI (D0), SCK (D1), /HOLD (D2) and /CS (D3) physical levels. */
void md_spi_eeprom_lines(md_spi_eeprom *chip, uint8_t pins);

/** @brief Return SO, using a high level when the chip does not drive the line. */
bool md_spi_eeprom_read(const md_spi_eeprom *chip);

#endif
