/**
 * @file mdpsg.h
 * @brief The Mega Drive's SN76489, inside the VDP: the Master System's chip
 * (runtime/guests/sms/psg.h, the Sega noise register, mono) on the master
 * clock. It counts Z80 clocks (one per 15 master clocks) and makes a
 * sample every 16 of them; the console scales the four-channel mean by
 * 0.625 (ares md/vdp/psg.cpp).
 */
#ifndef RELIFT_GENESIS_MDPSG_H
#define RELIFT_GENESIS_MDPSG_H

#include <stdint.h>

#include "bus.h"
#include "psg.h"

/** @brief The console's gain on the chip's mean. */
#define MD_PSG_GAIN 0.625
/** @brief Master clocks per PSG sample. */
#define MD_PSG_SAMPLE_MCLK (MD_Z80_DIV * SMS_PSG_DIV)

/** @brief The chip's clock (Z80 clocks) at master clock now. */
static inline uint64_t md_psg_clock(uint64_t now) { return now / MD_Z80_DIV; }

/** @brief Power on. */
void md_psg_reset(sms_psg *p);
/** @brief A write of the PSG port at master clock now. */
void md_psg_write(sms_psg *p, uint64_t now, uint8_t data);
/** @brief Makes every sample completed by master clock now. */
void md_psg_catch_up(sms_psg *p, uint64_t now);
/** @brief The console's output for a sample, 0.0 to 0.625. */
double md_psg_level(const sms_psg_sample *s);

#endif
