/**
 * @file mdpsg.c
 * @brief The SN76489 on the Mega Drive's master clock.
 */
#include "mdpsg.h"

void md_psg_reset(sms_psg *p) { sms_psg_reset_variant(p, false, SMS_PSG_SEGA); }

void md_psg_write(sms_psg *p, uint64_t now, uint8_t data) { sms_psg_write(p, md_psg_clock(now), data); }

void md_psg_catch_up(sms_psg *p, uint64_t now) { sms_psg_catch_up(p, md_psg_clock(now)); }

double md_psg_level(const sms_psg_sample *s) { return s->left * MD_PSG_GAIN; }
