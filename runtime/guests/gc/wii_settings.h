/** @file wii_settings.h
 * Construct a synthetic console for a disc region and host language. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
void rl_wii_declare_settings(void);
/** Update host-controlled fields only, retaining guest preferences. */
void rl_wii_settings_update(uint8_t sys[16384], const uint8_t defaults[16384]);
void rl_wii_settings(uint8_t sys[16384], uint8_t text[256], char region, const char *locale, bool wide);
