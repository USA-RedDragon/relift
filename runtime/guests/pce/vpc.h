/**
 * @file vpc.h
 * @brief The SuperGrafx's HuC6202 video priority controller (VPC). It sits
 * on the VDC page ($1FE000-$1FE3FF, 32-byte mirrors): $00-$07 VDC 0,
 * $08-$0F its own registers, $10-$17 VDC 1, $18-$1F open bus (0xFF).
 *
 * Registers: $08 and $09 hold four 4-bit settings (bit 0 VDC 0 enable,
 * bit 1 VDC 1 enable, bits 2-3 priority), $08 low nibble for setting 0,
 * high nibble for setting 1, $09 for settings 2 and 3. $0A-$0B and
 * $0C-$0D are the 10-bit window 1 and window 2 widths (low byte, then bits
 * 8-9). $0E bit 0 picks the VDC that ST0, ST1 and ST2 write (not
 * readable; reads 0). $0F is unused and reads 0.
 *
 * Mixing per dot: a window covers the dot when its width is at least 64
 * and width - 64 >= master-clock position / 2. The setting used is
 * (window 1 does not cover) | (window 2 does not cover) << 1. A VDC
 * whose setting enable is clear, or whose dot has color 0, is
 * transparent. Priority 0 and 3: SP0 > BG0 > SP1 > BG1; 1: SP0 > SP1 >
 * BG0 > BG1; 2: BG0 > SP1 > BG1 > SP0. When nothing shows, the output is
 * 0 (the background color).
 */
#ifndef RELIFT_PCE_VPC_H
#define RELIFT_PCE_VPC_H

#include <stdint.h>

#include "vdc.h"

/** @brief One window region's setting. */
typedef struct pce_vpc_setting {
    uint8_t enable0, enable1, priority;
} pce_vpc_setting;

/** @brief The VPC and the two VDCs it fronts. */
typedef struct pce_vpc {
    pce_vpc_setting settings[4];
    /** @brief Window 1 and window 2 widths (10 bits). */
    uint16_t window[2];
    /** @brief The VDC that ST0, ST1 and ST2 reach. */
    uint8_t select;
    pce_vdc *vdc[2];
} pce_vpc;

/** @brief Powers the VPC on (every setting VDC 0 only, priority 0, windows 0, select 0) in front of vdc0 and vdc1. */
void pce_vpc_reset(pce_vpc *p, pce_vdc *vdc0, pce_vdc *vdc1);
/** @brief The VDC that page offset a ($0000-$03FF) addresses, or NULL for the VPC registers and the open range. */
pce_vdc *pce_vpc_target(const pce_vpc *p, uint32_t a);
/** @brief Reads page offset a. */
uint8_t pce_vpc_read(pce_vpc *p, uint32_t a);
/** @brief Writes page offset a. */
void pce_vpc_write(pce_vpc *p, uint32_t a, uint8_t data);
/** @brief ST0, ST1, ST2 after the CPU's port mapping (VDC port 0, 2 or 3) to the selected VDC. */
void pce_vpc_store(pce_vpc *p, uint8_t port, uint8_t data);
/** @brief The pce_video_mixer: the output of the dot at master-clock position dot. */
uint16_t pce_vpc_mix(void *vpc, uint32_t dot, uint16_t out0, uint16_t out1);

#endif
