#include "console_policy.h"

/** @brief Relift virtual console policy, not measured defaults: US English fallback,
 * day/month/year, 24-hour clock, no summer time without host data, show notices.
 */
const struct rl_orbis_console_policy rl_orbis_console_defaults = {
    .language = 1,
    .date_format = 1,
    .time_format = 1,
    .summer_time = 0,
    /** Relift policy: use the sampled adult age level for the virtual local user, not a universal default. */
    .local_age_level = 21,
    .notice_skip = 0,
};
