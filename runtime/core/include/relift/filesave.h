/** @file filesave.h
 * @brief Resolve battery save names using the placement policy of the launcher.
 */
#ifndef RELIFT_FILESAVE_H
#define RELIFT_FILESAVE_H

#include <relift/abi_core.h>
#include <stdbool.h>
#include <stddef.h>

/** @brief Use save.dir, the app data directory, or the ROM directory.
 * Pass an empty suffix when the caller adds a media-specific extension. */
RL_RUNTIME_API bool rl_file_save_path(char *out, size_t size, const char *rom_path, const char *suffix);
/** @brief Replace the ROM extension without relocating its directory (native GB default). */
RL_RUNTIME_API bool rl_file_save_path_adjacent(char *out, size_t size, const char *rom_path, const char *suffix);
/** @brief Join the platform's files/Documents directory and the exact save filename.
 * NULL dir means the current directory. Like snprintf, retains the truncated name on overflow. */
RL_RUNTIME_API bool rl_file_save_path_in(char *out, size_t size, const char *dir, const char *filename);

#endif
