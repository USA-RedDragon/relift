#ifndef RELIFT_FORMAT_F64_H
#define RELIFT_FORMAT_F64_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    RL_FORMAT_F64_DEFAULT = -1,
    RL_FORMAT_F64_MAX_PRECISION = 4096,
    RL_FORMAT_F64_CAPACITY = RL_FORMAT_F64_MAX_PRECISION + 312,
};

/**
 * Format raw binary64 bits as e, f, g or a (also uppercase), rounding ties to even.
 * No width or positive sign is applied. Alternate is the C printf '#' flag.
 * Returns the full length excluding NUL, even if truncated. If cap is nonzero,
 * out must be nonnull and the output is NUL-terminated. Cap zero writes nothing.
 * Invalid conversion, precision or output arguments return -1 and clear out if possible.
 */
int rl_format_f64(char *out, size_t cap, uint64_t bits, char conversion, int precision, bool alternate);

#endif
