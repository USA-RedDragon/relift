/** @file md_eeprom.c
 * @brief Memory-array transactions for Genesis two-wire EEPROMs.
 * @see https://fileformats.org/code/firmware/md/mappers/
 * @see https://github.com/ares-emulator/ares/blob/master/ares/component/eeprom/m24c/m24c.cpp
 */
#include "md_eeprom.h"

typedef struct md_eeprom_geometry {
    size_t capacity;
    size_t page_size;
    uint8_t block_mask;
    uint8_t address_bytes;
} md_eeprom_geometry;

static const md_eeprom_geometry geometries[] = {
    [MD_EEPROM_X24C01] = {  128,  4, 0, 0 },
    [MD_EEPROM_X24C02] = {  256,  4, 0, 1 },
    [MD_EEPROM_M24C02] = {  256,  8, 0, 1 },
    [MD_EEPROM_M24C04] = {  512, 16, 1, 1 },
    [MD_EEPROM_M24C08] = { 1024, 16, 3, 1 },
    [MD_EEPROM_M24C16] = { 2048, 16, 7, 1 },
    [MD_EEPROM_M24C65] = { 8192, 64, 0, 2 },
};

enum {
    IDLE,
    SELECT,
    ADDRESS_HIGH,
    ADDRESS_LOW,
    WRITE,
    READ,
    READ_ACK,
    READ_NEXT,
};

bool md_eeprom_init(md_eeprom *chip, md_eeprom_model model, uint8_t *data, size_t size)
{
    if (!chip || !data || (unsigned)model >= sizeof(geometries) / sizeof(geometries[0]))
        return false;
    const md_eeprom_geometry *g = &geometries[model];
    if (size < g->capacity)
        return false;
    *chip = (md_eeprom){
        .data = data,
        .capacity_mask = g->capacity - 1,
        .page_mask = g->page_size - 1,
        .block_mask = g->block_mask,
        .address_bytes = g->address_bytes,
        .scl = true,
        .sda = true,
    };
    return true;
}

static uint8_t begin_write(md_eeprom *chip)
{
    chip->page_base = chip->address & ~chip->page_mask;
    return WRITE;
}

static uint8_t receive_byte(md_eeprom *chip)
{
    size_t byte = chip->input;
    switch (chip->phase) {
    case SELECT:
        if (!chip->address_bytes) {
            chip->address = byte >> 1;
            return (byte & 1) ? READ : begin_write(chip);
        }
        chip->address_prefix = ((byte >> 1) & chip->block_mask) << 8;
        if (byte & 1) {
            if (chip->block_mask)
                chip->address = chip->address_prefix | (chip->address & 0xff);
            return READ;
        }
        return chip->address_bytes == 2 ? ADDRESS_HIGH : ADDRESS_LOW;
    case ADDRESS_HIGH:
        chip->address_prefix = byte << 8;
        return ADDRESS_LOW;
    case ADDRESS_LOW:
        chip->address = (chip->address_prefix | byte) & chip->capacity_mask;
        return begin_write(chip);
    case WRITE: {
        size_t slot = chip->address & chip->page_mask;
        chip->page[slot] = chip->input;
        chip->pending |= UINT64_C(1) << slot;
        chip->address = chip->page_base | ((slot + 1) & chip->page_mask);
        return WRITE;
    }
    default:
        return IDLE;
    }
}

/** @brief Program acknowledged bytes on STOP; write-cycle busy timing is not modeled. */
static void program_page(md_eeprom *chip)
{
    if (!chip->pending)
        return;
    for (size_t i = 0; i <= chip->page_mask; i++) {
        if (!(chip->pending & (UINT64_C(1) << i)))
            continue;
        uint8_t *cell = &chip->data[chip->page_base | i];
        if (*cell != chip->page[i]) {
            *cell = chip->page[i];
            chip->dirty = true;
        }
    }
    chip->pending = 0;
}

static void drive_read_bit(md_eeprom *chip)
{
    chip->pull_low = !(chip->data[chip->address] & (0x80u >> chip->bits));
}

/** @brief Non-block select bits are not decoded: this is a single-device memory array. */
static bool acknowledges(const md_eeprom *chip)
{
    return chip->phase != SELECT || !chip->address_bytes || (chip->input & 0xf0) == 0xa0;
}

static void clock_rising(md_eeprom *chip)
{
    switch (chip->phase) {
    case SELECT:
    case ADDRESS_HIGH:
    case ADDRESS_LOW:
    case WRITE:
        if (chip->bits < 8)
            chip->input = (uint8_t)((chip->input << 1) | chip->sda);
        chip->bits++;
        break;
    case READ:
        chip->bits++;
        break;
    case READ_ACK:
        chip->phase = chip->sda ? IDLE : READ_NEXT;
        break;
    default:
        break;
    }
}

static void clock_falling(md_eeprom *chip)
{
    switch (chip->phase) {
    case SELECT:
    case ADDRESS_HIGH:
    case ADDRESS_LOW:
    case WRITE:
        if (chip->bits == 8) {
            chip->pull_low = acknowledges(chip);
        } else if (chip->bits == 9) {
            chip->phase = chip->pull_low ? receive_byte(chip) : IDLE;
            chip->bits = 0;
            chip->input = 0;
            chip->pull_low = false;
            if (chip->phase == READ)
                drive_read_bit(chip);
        }
        break;
    case READ:
        if (chip->bits == 8) {
            chip->pull_low = false;
            chip->address = (chip->address + 1) & chip->capacity_mask;
            chip->phase = READ_ACK;
        } else {
            drive_read_bit(chip);
        }
        break;
    case READ_NEXT:
        chip->bits = 0;
        chip->phase = READ;
        drive_read_bit(chip);
        break;
    default:
        break;
    }
}

void md_eeprom_lines(md_eeprom *chip, bool scl, bool sda)
{
    bool prev_scl = chip->scl;
    bool changed_sda = chip->sda != sda;
    chip->sda = sda;
    chip->scl = scl;
    if (prev_scl && scl && changed_sda && !chip->pull_low) {
        if (sda) {
            program_page(chip);
            chip->phase = IDLE;
        } else {
            chip->pending = 0;
            chip->phase = SELECT;
        }
        chip->bits = 0;
        chip->input = 0;
    } else if (!prev_scl && scl) {
        clock_rising(chip);
    } else if (prev_scl && !scl) {
        clock_falling(chip);
    }
}

bool md_eeprom_read(const md_eeprom *chip)
{
    return chip->sda && !chip->pull_low;
}
