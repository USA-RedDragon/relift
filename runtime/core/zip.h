/**
 * @file zip.h
 * @brief A small zip writer for files a player saves to share: stored entries, no compression library.
 */
#ifndef RELIFT_CORE_ZIP_H
#define RELIFT_CORE_ZIP_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief One file of a zip: its name in the zip and its bytes. */
typedef struct rl_zip_entry {
    const char *name;
    const uint8_t *data;
    size_t size;
} rl_zip_entry;

/** @brief The CRC-32 (zip's and PNG's) of n bytes. */
RL_RUNTIME_API uint32_t rl_zip_crc32(const uint8_t *p, size_t n);

/** @brief Writes the n entries as a zip at path (stored, each with its CRC-32); false (no file left) when it fails. */
RL_RUNTIME_API bool rl_zip_write(const char *path, const rl_zip_entry *e, size_t n);

#endif
