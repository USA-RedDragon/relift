/** @file dsp.h
 * @brief The standard audio component's word-address table and kernel doorbell.
 */
#ifndef RELIFT_CTR_DSP_H
#define RELIFT_CTR_DSP_H
#include "ctr.h"

/** @brief Returns a named protocol error for a bad frame, or NULL. Consumes the DSP event only. */
const char *ctr_dsp_signal(void);
bool ctr_dsp_doorbell(const ctr_event *e);

void ctr_dsp_close(void);
const char *ctr_dsp_mix(uint32_t bank, const uint16_t *layout);

#endif
