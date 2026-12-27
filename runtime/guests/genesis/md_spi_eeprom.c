/** @file md_spi_eeprom.c
 * @brief Bounded SPI protocol from Microchip DS20002065D, sections 2 and 3.1–3.6.
 */
#include "md_spi_eeprom.h"

enum {
    SI = 1u << 0,
    SCK = 1u << 1,
    HOLD_HIGH = 1u << 2,
    CS_HIGH = 1u << 3,
    CAPACITY = 65536,
    PAGE_SIZE = 128,
    PAGE_MASK = PAGE_SIZE - 1,
    WEL = 0x02,
    BP_MASK = 0x0c,
    WPEN = 0x80,
};

enum {
    PH_OPCODE,
    PH_READ_HI,
    PH_READ_LO,
    PH_READ,
    PH_WRITE_HI,
    PH_WRITE_LO,
    PH_WRITE,
    PH_WREN,
    PH_WRDI,
    PH_RDSR,
    PH_WRSR,
    PH_WRSR_DONE,
    PH_IGNORE,
};

bool md_spi_eeprom_init(md_spi_eeprom *chip, uint8_t *data, size_t size)
{
    if (!chip || !data || size < CAPACITY)
        return false;
    *chip = (md_spi_eeprom){ .data = data, .pins = CS_HIGH | HOLD_HIGH, .so = true };
    return true;
}

static void begin_frame(md_spi_eeprom *chip, bool held)
{
    chip->phase = PH_OPCODE;
    chip->bits = 0;
    chip->input = 0;
    chip->out_bits = 0;
    chip->page_count = 0;
    chip->held = held;
    chip->so = true;
}

static bool write_allowed(const md_spi_eeprom *chip)
{
    static const uint32_t limit[] = { CAPACITY, 0xc000, 0x8000, 0 };
    return (chip->status & WEL) && chip->address < limit[(chip->status & BP_MASK) >> 2];
}

static void finish_frame(md_spi_eeprom *chip)
{
    if (chip->bits != 0)
        return;
    switch (chip->phase) {
    case PH_WREN:
        chip->status |= WEL;
        break;
    case PH_WRDI:
        chip->status &= (uint8_t)~WEL;
        break;
    case PH_WRSR_DONE:
        if (chip->status & WEL)
            chip->status = chip->input & (WPEN | BP_MASK);
        break;
    case PH_WRITE:
        if (chip->page_count != 0 && write_allowed(chip)) {
            size_t base = chip->address & 0xff80u;
            unsigned start = chip->address & PAGE_MASK;
            for (unsigned i = 0; i < chip->page_count; ++i) {
                unsigned offset = (start + i) & PAGE_MASK;
                uint8_t *dest = &chip->data[base + offset];
                if (*dest != chip->page[offset]) {
                    *dest = chip->page[offset];
                    chip->dirty = true;
                }
            }
            chip->status &= (uint8_t)~WEL;
        }
        break;
    default:
        break;
    }
}

static uint8_t opcode_phase(uint8_t byte)
{
    switch (byte) {
    case 0x01: return PH_WRSR;
    case 0x02: return PH_WRITE_HI;
    case 0x03: return PH_READ_HI;
    case 0x04: return PH_WRDI;
    case 0x05: return PH_RDSR;
    case 0x06: return PH_WREN;
    default: return PH_IGNORE;
    }
}

static void sample_si(md_spi_eeprom *chip, bool si)
{
    switch (chip->phase) {
    case PH_READ:
    case PH_RDSR:
    case PH_IGNORE:
        return;
    case PH_WREN:
    case PH_WRDI:
    case PH_WRSR_DONE:
        chip->phase = PH_IGNORE;
        return;
    default:
        break;
    }
    chip->input = (uint8_t)(((unsigned)chip->input << 1) | si);
    if (++chip->bits != 8)
        return;
    chip->bits = 0;
    switch (chip->phase) {
    case PH_OPCODE:
        chip->phase = opcode_phase(chip->input);
        break;
    case PH_READ_HI:
    case PH_WRITE_HI:
        chip->address = (uint16_t)((unsigned)chip->input << 8);
        chip->phase = chip->phase == PH_READ_HI ? PH_READ_LO : PH_WRITE_LO;
        break;
    case PH_READ_LO:
    case PH_WRITE_LO:
        chip->address |= chip->input;
        chip->page_next = chip->address & PAGE_MASK;
        chip->phase = chip->phase == PH_READ_LO ? PH_READ : PH_WRITE;
        break;
    case PH_WRITE:
        chip->page[chip->page_next] = chip->input;
        chip->page_next = (chip->page_next + 1u) & PAGE_MASK;
        if (chip->page_count < PAGE_SIZE)
            ++chip->page_count;
        break;
    case PH_WRSR:
        chip->phase = PH_WRSR_DONE;
        break;
    default:
        break;
    }
}

static void advance_so(md_spi_eeprom *chip)
{
    if (chip->phase != PH_READ && chip->phase != PH_RDSR)
        return;
    if (chip->out_bits == 0) {
        if (chip->phase == PH_READ) {
            chip->output = chip->data[chip->address];
            ++chip->address;
        } else {
            chip->output = chip->status;
        }
        chip->out_bits = 8;
    }
    chip->so = (chip->output & 0x80u) != 0;
    chip->output = (uint8_t)((unsigned)chip->output << 1);
    --chip->out_bits;
}

void md_spi_eeprom_lines(md_spi_eeprom *chip, uint8_t pins)
{
    uint8_t old = chip->pins;
    chip->pins = pins;
    if (pins & CS_HIGH) {
        if (!(old & CS_HIGH))
            finish_frame(chip);
        return;
    }
    if (old & CS_HIGH) {
        begin_frame(chip, !(pins & HOLD_HIGH));
        return;
    }
    if (!(pins & SCK)) {
        if ((old & SCK) && !chip->held)
            advance_so(chip);
        chip->held = !(pins & HOLD_HIGH);
    } else if (!(old & SCK) && !chip->held) {
        sample_si(chip, (pins & SI) != 0);
    }
}

bool md_spi_eeprom_read(const md_spi_eeprom *chip)
{
    return (chip->pins & CS_HIGH) || !(chip->pins & HOLD_HIGH) || chip->so;
}
