#ifndef RELIFT_ORBIS_CONSOLE_POLICY_H
#define RELIFT_ORBIS_CONSOLE_POLICY_H

#include <stdint.h>

extern const struct rl_orbis_console_policy {
    int32_t language, date_format, time_format, summer_time;
    uint32_t local_age_level;
    uint8_t notice_skip;
} rl_orbis_console_defaults;

#endif
