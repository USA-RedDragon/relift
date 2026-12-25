/**
 * @file timing.h
 * @brief The PC Engine's time base. Every device here counts master clocks
 * (21.47727 MHz, six times the NTSC color burst): the HuC6280 takes 3 or 12
 * per cycle (rl_huc6280_clocks), the VCE's dot takes 4, 3 or 2, the PSG
 * steps once every 6, the timer once every 3072. A line is 1365 master
 * clocks, a frame 262 lines (263 with the VCE's extra-line bit).
 */
#ifndef RELIFT_PCE_TIMING_H
#define RELIFT_PCE_TIMING_H

/** @brief The master clock in Hz is PCE_MASTER_HZ_NUM / PCE_MASTER_HZ_DEN (236250000 / 11). */
#define PCE_MASTER_HZ_NUM 236250000u
/** @brief See PCE_MASTER_HZ_NUM. */
#define PCE_MASTER_HZ_DEN 11u
/** @brief Master clocks per line. */
#define PCE_LINE_CLOCKS 1365u
/** @brief The last line position at which the VDC still takes a dot. */
#define PCE_LINE_LAST_DOT 1360u
/** @brief Lines per frame without the VCE's extra line. */
#define PCE_FRAME_LINES 262u
/** @brief Master clocks per PSG step (the color burst, 3.58 MHz). */
#define PCE_PSG_DIVIDER 6u
/** @brief Master clocks per timer count (1024 cycles at 7.16 MHz). */
#define PCE_TIMER_DIVIDER 3072u
/** @brief Master clocks per CPU cycle at the high speed (CSH). */
#define PCE_CPU_FAST 3u
/** @brief Master clocks per CPU cycle at the low speed (CSL). */
#define PCE_CPU_SLOW 12u

#endif
