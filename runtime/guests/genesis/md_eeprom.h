/** @file md_eeprom.h
 * @brief Two-wire cartridge EEPROM array and bus state, independent of mapper routing.
 */
#ifndef MD_EEPROM_H
#define MD_EEPROM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum md_eeprom_model {
    MD_EEPROM_X24C01,
    MD_EEPROM_X24C02,
    MD_EEPROM_M24C02,
    MD_EEPROM_M24C04,
    MD_EEPROM_M24C08,
    MD_EEPROM_M24C16,
    MD_EEPROM_M24C65,
} md_eeprom_model;

typedef enum md_eeprom_wiring {
    MD_EEPROM_WIRE_01,
    MD_EEPROM_WIRE_67,
    MD_EEPROM_WIRE_READ1,
    MD_EEPROM_WIRE_SPLIT,
    MD_EEPROM_WIRE_SEPARATE,
} md_eeprom_wiring;

/** @brief The physical mapper board and EEPROM model must be selected independently. */
typedef struct md_eeprom_config {
    md_eeprom_model model;
    md_eeprom_wiring wiring;
} md_eeprom_config;

typedef struct md_eeprom {
    uint8_t *data;
    size_t capacity_mask;
    size_t page_mask;
    size_t address;
    size_t address_prefix;
    size_t page_base;
    uint64_t pending;
    uint8_t page[64];
    uint8_t block_mask;
    uint8_t address_bytes;
    uint8_t phase;
    uint8_t bits;
    uint8_t input;
    bool scl;
    bool sda;
    bool pull_low;
    /** @brief Sticky flag for changed backing bytes; the caller may clear it after saving. */
    bool dirty;
} md_eeprom;

/** @brief Attach caller-owned storage of at least the chip's capacity; does not erase it. */
bool md_eeprom_init(md_eeprom *chip, md_eeprom_model model, uint8_t *data, size_t size);

/** @brief Apply master pin levels (SDA true releases it). Report separate transitions for START/STOP. */
void md_eeprom_lines(md_eeprom *chip, bool scl, bool sda);

/** @brief Return the resolved SDA level, including the master's own pull-down. */
bool md_eeprom_read(const md_eeprom *chip);

#endif
