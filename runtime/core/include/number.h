#ifndef RL_NUMBER_H
#define RL_NUMBER_H

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static inline bool rl_number_u64(const char *name, const char *value, int base, uint64_t min, uint64_t max,
                                 uint64_t *out, char *error, size_t error_size)
{
    char *end;
    errno = 0;
    unsigned long long parsed = strtoull(value, &end, base);
    bool digit = (*value >= '0' && *value <= '9') ||
                 (base == 16 && ((*value >= 'a' && *value <= 'f') || (*value >= 'A' && *value <= 'F')));
    if (!digit || *end || errno == ERANGE || parsed > UINT64_MAX || parsed < min || parsed > max) {
        snprintf(error, error_size, "invalid %s (expected %" PRIu64 "..%" PRIu64 ")", name, min, max);
        return false;
    }
    *out = (uint64_t)parsed;
    return true;
}

static inline bool rl_number_i64(const char *name, const char *value, int base, int64_t min, int64_t max,
                                 int64_t *out, char *error, size_t error_size)
{
    const char *digits = *value == '-' ? value + 1 : value;
    char *end;
    errno = 0;
    long long parsed = strtoll(value, &end, base);
    if (*digits < '0' || *digits > '9' || *end || errno == ERANGE || parsed < min || parsed > max) {
        snprintf(error, error_size, "invalid %s (expected %" PRId64 "..%" PRId64 ")", name, min, max);
        return false;
    }
    *out = (int64_t)parsed;
    return true;
}

static inline bool rl_number_double(const char *name, const char *value, double min, double max,
                                    double *out, char *error, size_t error_size)
{
    const char *digits = *value == '-' ? value + 1 : value;
    char *end;
    errno = 0;
    double parsed = strtod(value, &end);
    if (((*digits < '0' || *digits > '9') && *digits != '.') || end == value || *end || errno == ERANGE ||
        !(parsed >= min && parsed <= max)) {
        snprintf(error, error_size, "invalid %s (expected %.15g..%.15g)", name, min, max);
        return false;
    }
    *out = parsed;
    return true;
}

#endif
