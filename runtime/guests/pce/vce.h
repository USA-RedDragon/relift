/**
 * @file vce.h
 * @brief The HuC6260 video color encoder (VCE): the 512-entry 9-bit color
 * table (256 background, 256 sprite entries), its address and data ports,
 * the dot clock select, the extra-line bit and the grayscale bit.
 *
 * A table entry is GGGRRRBBB; pce_vce_rgb turns one into 0x00RRGGBB with
 * each 3-bit level scaled to 8 bits (level * 255 / 7).
 */
#ifndef RELIFT_PCE_VCE_H
#define RELIFT_PCE_VCE_H

#include <stdint.h>

/** @brief The VCE. */
typedef struct pce_vce {
    uint16_t cram[0x200];
    uint16_t address;
    /** @brief Master clocks per dot: 4, 3 or 2. */
    uint8_t clock;
    uint8_t extra_line;
    uint8_t grayscale;
} pce_vce;

/** @brief Powers the VCE on. */
void pce_vce_reset(pce_vce *v);
/** @brief Reads port a (0-7 of the $0400 page); 4 and 5 read the table, 5 steps the address. */
uint8_t pce_vce_read(pce_vce *v, uint8_t a);
/** @brief Writes port a: 0 control, 2 and 3 the address, 4 and 5 the data (5 steps the address). */
void pce_vce_write(pce_vce *v, uint8_t a, uint8_t data);
/** @brief The color of a VDC or VPC output (its low 9 bits index the table) as 0x00RRGGBB. */
uint32_t pce_vce_color(const pce_vce *v, uint16_t output);
/** @brief A 9-bit GRB entry as 0x00RRGGBB, gray when grayscale is set. */
uint32_t pce_vce_rgb(uint16_t grb, int grayscale);

#endif
