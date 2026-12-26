/**
 * @file ticalcce_reg.h
 * @brief Byte access to the little-endian 32-bit registers of the TI-84
 * Plus CE memory-mapped blocks (WikiTI 84PCE:Ports: "All registers are
 * little-endian and cross multiple 8-bit ports").
 */
#ifndef RELIFT_TICALCCE_REG_H
#define RELIFT_TICALCCE_REG_H

#include <stdint.h>

/** @brief Byte i (0 to 3) of a 32-bit register. */
static inline uint8_t ticalcce_get8(uint32_t reg, unsigned i)
{
    return (uint8_t)(reg >> (8u * (i & 3u)));
}

/** @brief The register with byte i replaced. */
static inline uint32_t ticalcce_put8(uint32_t reg, unsigned i, uint8_t value)
{
    unsigned sh = 8u * (i & 3u);
    return (reg & ~(0xFFu << sh)) | ((uint32_t)value << sh);
}

#endif
