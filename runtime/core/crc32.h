/** @file crc32.h
 * @brief Shared IEEE CRC-32 (PNG, ZIP, and diagnostic checksums).
 */
#ifndef RELIFT_CRC32_H
#define RELIFT_CRC32_H

#include <stddef.h>
#include <stdint.h>

#include <relift/abi_core.h>

/** @brief Start with 0 or pass a previous result to extend it. Empty input is allowed. */
RL_RUNTIME_API uint32_t rl_crc32(uint32_t crc, const uint8_t *data, size_t size);

#endif
