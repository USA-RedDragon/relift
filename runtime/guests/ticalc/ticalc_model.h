/**
 * @file ticalc_model.h
 * @brief The Z80 TI calculator models and what differs between them.
 *
 * Facts: WikiTI 83Plus:Ports:04, :06, :07, :15 and :21 (memory sizes and
 * the model tests the OS makes). The TI-83 Plus is called the basic model
 * here; the Silver Edition and the 84 Plus models share one ASIC family.
 */
#ifndef RELIFT_TICALC_MODEL_H
#define RELIFT_TICALC_MODEL_H

#include <stdbool.h>
#include <stdint.h>

/** @brief The models this device layer serves. */
typedef enum ticalc_model { TICALC_83P, TICALC_83PSE, TICALC_84P, TICALC_84PSE } ticalc_model;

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

#endif
