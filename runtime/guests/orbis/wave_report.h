#ifndef RL_ORBIS_WAVE_REPORT_H
#define RL_ORBIS_WAVE_REPORT_H

#include "orbis.h"
#include "pm4.h"

void rl_orbis_wave_start(const rl_orbis_program *program);
void rl_orbis_wave_end(void);
void rl_orbis_wave_exit(void);
enum rl_orbis_wave_form { RL_ORBIS_WAVE_DIRECT, RL_ORBIS_WAVE_GFX_INDIRECT, RL_ORBIS_WAVE_MEC_INDIRECT, RL_ORBIS_WAVE_FORM_COUNT };
void rl_orbis_wave_replacement(uint64_t address, enum rl_orbis_wave_form form, const uint64_t args[6]);
void rl_orbis_wave_submit(rl_orbis_pm4 *p);
void rl_orbis_wave_finish(bool complete);

#endif
