/**
 * @file romfs.h
 * @brief Stand-ins for damaged files of a game's RomFS. A dump that came out incomplete holds some files whose
 * data is zeros, or not what the file's format starts with; a mod names such a file, the file to read in its
 * place and how to tell the file is damaged, and the guest layer serves the stand-in's bytes under the damaged
 * file's name, with the stand-in's size, when the image is opened (the image grows by the stand-in's bytes). Nothing is written to the player's files.
 * The guest layer judges each stand-in once, when it opens the image (a change of a mod's switch applies at the
 * next start), and logs the first time one is used or cannot be.
 */
#ifndef RELIFT_ROMFS_H
#define RELIFT_ROMFS_H

#include <relift/abi_core.h>

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief When a file counts as damaged. */
typedef enum rl_romfs_when {
    /** @brief Its first four bytes are neither a zstd frame's magic nor a zstd skippable frame's. */
    RL_ROMFS_NOT_ZSTD,
    /** @brief Its first 16 bytes are all zero. */
    RL_ROMFS_ZERO_START,
    /** @brief Always (a file a mod replaces by another one). */
    RL_ROMFS_ALWAYS
} rl_romfs_when;

/** @brief One stand-in. */
typedef struct rl_romfs_stand_in {
    /** @brief The damaged file's path in the image, without a leading slash: `Tex/a.bntx.zs`. */
    const char *path;
    /** @brief The file read in its place, in the same image. It must be whole by the same test. */
    const char *with;
    /** @brief How to tell the file is damaged. */
    rl_romfs_when when;
    /** @brief Index of the bundled mod it belongs to, or -1 for always. */
    int32_t mod;
} rl_romfs_stand_in;

/** @brief Most stand-ins. */
#define RL_ROMFS_STAND_INS_MAX 64u

/**
 * @brief Adds a stand-in (the strings must outlive the process). With mod 0 or more it counts only while the
 * bundled mod of that index is on (rl_mod_on) when the image is opened. Returns 0, or -1 when
 * RL_ROMFS_STAND_INS_MAX are added.
 */
RL_RUNTIME_API int rl_romfs_stand_in_add(const char *path, const char *with, rl_romfs_when when, int32_t mod);

/** @brief Number of stand-ins added. */
RL_RUNTIME_API size_t rl_romfs_stand_in_count(void);

/** @brief Stand-in i (below rl_romfs_stand_in_count), or NULL. */
RL_RUNTIME_API const rl_romfs_stand_in *rl_romfs_stand_in_get(size_t i);

/** @brief Removes every stand-in (tests). */
RL_RUNTIME_API void rl_romfs_stand_ins_reset(void);

/** @brief The guest layer's access to the game's files, for a mod that reads them (an archive it classes sounds by). */
typedef struct rl_romfs_reader {
    /** @brief The whole file at path (no leading slash) in a new allocation, its size in *n; NULL when there is none. */
    uint8_t *(*read)(const char *path, size_t *n);
    /** @brief Calls each with the path of every file below dir (no slashes at its ends). */
    void (*list)(const char *dir, void (*each)(void *user, const char *path), void *user);
} rl_romfs_reader;

/** @brief Sets the guest layer's reader (it must outlive the process); NULL: none. */
RL_RUNTIME_API void rl_romfs_set_reader(const rl_romfs_reader *r);

/** @brief The whole file at path of the game's RomFS (free it), its size in *n; NULL when there is no file or reader. Any thread. */
RL_RUNTIME_API uint8_t *rl_romfs_read(const char *path, size_t *n);

/** @brief Calls each with the path of every file of the game's RomFS below dir; nothing without a reader. Any thread. */
RL_RUNTIME_API void rl_romfs_list(const char *dir, void (*each)(void *user, const char *path), void *user);

#ifdef __cplusplus
}
#endif

#endif
