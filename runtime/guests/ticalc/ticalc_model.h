/**
 * @file ticalc_model.h
 * @brief The TI calculator models and what differs between them: the Z80
 * models, then the 68000 models.
 *
 * Z80 facts: WikiTI 83Plus:Ports:04, :06, :07, :15 and :21 (memory sizes and
 * the model tests the OS makes). The TI-83 Plus is called the basic model
 * here; the Silver Edition and the 84 Plus models share one ASIC family.
 *
 * 68000 facts: Johan Eilert's "TI89 hardware programming" notes, updated
 * for TiEmu from Olivier Armand's information (J89hw.txt, version
 * 201009150001, http://tict.ticalc.org/docs/J89hw.txt): the CPU clock
 * (OSC1 about 10 MHz on hardware 1, about 12 MHz from hardware 2), OSC2
 * (680 to 770 kHz on hardware 1, 2^19 Hz on hardware 2 and later), the
 * address space and the I/O blocks; the keyboard and screen sizes from the
 * public TI-89 and TI-92 Plus specifications. The hardware versions
 * (HW1, HW2, HW3) are a property of the unit, not of the model name: a
 * TI-89 or TI-92 Plus is HW1 or HW2, the Voyage 200 is HW2, the TI-89
 * Titanium is HW3. Flash sizes (2 MiB, 4 MiB on the Voyage 200 and the
 * Titanium) are the public product specifications; J89hw.txt documents 2 MiB.
 *
 * eZ80 facts: WikiTI 84PCE:Ports:0001 (CPU speed 6, 12, 24 or 48 MHz),
 * :0003 (hardware ID: 00 TI-84 Plus CE, 01 TI-83 Premium CE, bit 4 the
 * serial flash chip of revision M and later) and 84PCE:Wait_States (4 MiB
 * flash, 256 KiB RAM, the LCD frame buffer). The TI-83 Premium CE is the same
 * hardware as the TI-84 Plus CE; the unit, not the model, says parallel or
 * serial flash.
 */
#ifndef RELIFT_TICALC_MODEL_H
#define RELIFT_TICALC_MODEL_H

#include <stdbool.h>
#include <stdint.h>

/** @brief The models this device layer serves. */
typedef enum ticalc_model { TICALC_83P, TICALC_83PSE, TICALC_84P, TICALC_84PSE, TICALC_84PCE, TICALC_83PCE } ticalc_model;

/** @brief True for the eZ80 models (TI-84 Plus CE and TI-83 Premium CE). */
static inline bool ticalc_is_ce(ticalc_model m)
{
    return m == TICALC_84PCE || m == TICALC_83PCE;
}

/** @brief Hardware ID of port 0003 bits 0-3: 0 for the TI-84 Plus CE, 1 for the TI-83 Premium CE. */
static inline uint8_t ticalc_ce_hardware_id(ticalc_model m)
{
    return m == TICALC_83PCE ? 1 : 0;
}

/** @brief CPU clock in Hz for the two-bit speed value of port 0001: 6, 12, 24 or 48 MHz. */
static inline uint32_t ticalc_ce_cpu_hz(unsigned speed)
{
    return 6000000u << (speed & 3);
}

/** @brief True for the TI-83 Plus (no crystal, no ports 20 and up). */
static inline bool ticalc_basic(ticalc_model m)
{
    return m == TICALC_83P;
}

/** @brief True for the TI-84 Plus and TI-84 Plus Silver Edition. */
static inline bool ticalc_is84(ticalc_model m)
{
    return m == TICALC_84P || m == TICALC_84PSE;
}

/** @brief Flash size in 16 KiB pages: 512 KiB, 1 MiB or 2 MiB. */
static inline uint32_t ticalc_flash_pages(ticalc_model m)
{
    return m == TICALC_83P ? 0x20 : m == TICALC_84P ? 0x40 : 0x80;
}

/** @brief RAM size in 16 KiB pages: 32 KiB on the TI-83 Plus, 128 KiB otherwise. */
static inline uint32_t ticalc_ram_pages(ticalc_model m)
{
    return m == TICALC_83P ? 2 : 8;
}

/** @brief The 68000 models this device layer serves. */
typedef enum ticalc68_model { TICALC68_89, TICALC68_92P, TICALC68_V200, TICALC68_89T } ticalc68_model;

/** @brief True when the hardware version (1 to 3) exists for the model. */
static inline bool ticalc68_hw_valid(ticalc68_model m, unsigned hw)
{
    switch (m) {
    case TICALC68_89:
    case TICALC68_92P:
        return hw == 1 || hw == 2;
    case TICALC68_V200:
        return hw == 2;
    default:
        return hw == 3;
    }
}

/** @brief True for the 240 x 128 screens (TI-92 Plus, Voyage 200). */
static inline bool ticalc68_big_screen(ticalc68_model m)
{
    return m == TICALC68_92P || m == TICALC68_V200;
}

/** @brief Visible screen width in pixels. */
static inline uint32_t ticalc68_lcd_width(ticalc68_model m)
{
    return ticalc68_big_screen(m) ? 240 : 160;
}

/** @brief Visible screen height in pixels. */
static inline uint32_t ticalc68_lcd_height(ticalc68_model m)
{
    return ticalc68_big_screen(m) ? 128 : 100;
}

/** @brief Flash size in bytes: 2 MiB, 4 MiB on the Voyage 200 and the Titanium. */
static inline uint32_t ticalc68_flash_size(ticalc68_model m)
{
    return m == TICALC68_V200 || m == TICALC68_89T ? 0x400000u : 0x200000u;
}

/** @brief Flash base address: 0x200000, 0x800000 on the Titanium. */
static inline uint32_t ticalc68_flash_base(ticalc68_model m)
{
    return m == TICALC68_89T ? 0x800000u : 0x200000u;
}

/** @brief RAM size in bytes (256 KiB on every model). */
static inline uint32_t ticalc68_ram_size(void)
{
    return 0x40000u;
}

/** @brief CPU clock (OSC1) in Hz: 10 MHz on hardware 1, 12 MHz from hardware 2. */
static inline uint32_t ticalc68_cpu_hz(unsigned hw)
{
    return hw == 1 ? 10000000u : 12000000u;
}

/** @brief OSC2 in Hz: the middle of the 680 to 770 kHz range on hardware 1, 2^19 from hardware 2. */
static inline uint32_t ticalc68_osc2_hz(unsigned hw)
{
    return hw == 1 ? 725000u : 524288u;
}


#endif
