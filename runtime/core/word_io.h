/** @file word_io.h
 * @brief Serialize host-order 16-bit samples or pixels in little endian. */
#ifndef RELIFT_WORD_IO_H
#define RELIFT_WORD_IO_H

#include <relift/abi_core.h>
#include <stdbool.h>
#include <stdio.h>

static inline bool rl_write_le16(FILE *file, const uint16_t *data, size_t count)
{
#if RL_HOST_BE
    while (count) {
        uint16_t words[256];
        size_t n = count > 256 ? 256 : count;
        for (size_t i = 0; i < n; ++i)
            words[i] = __builtin_bswap16(data[i]);
        if (fwrite(words, sizeof *words, n, file) != n)
            return false;
        count -= n;
        data += n;
    }
    return true;
#else
    return fwrite(data, sizeof *data, count, file) == count;
#endif
}
#endif
