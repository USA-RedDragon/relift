/**
 * @file prompts.h
 * @brief Button prompts of the player's controller in the game's own files.
 *
 * `relift build` writes `prompts/` beside the program when relift.toml has a
 * `[prompts]` table (crate relift-prompts): files of the game with relift's
 * drawing of every controller family's buttons added, and `overlay.bin`,
 * which says, for each place in a file that shows a control's button, the
 * bytes to write for each family and bound input. The runtime picks the
 * variant of the family in use (rl_input_family) and the inputs bound now
 * (rl_ports_prompt_half), writes the files out, and the guest serves them in
 * place of the game's: a guest with a file system layers the folder of
 * rl_prompts_install in front of the game's files; a guest without one reads
 * a file with relift_prompt_asset and copies it into guest memory.
 *
 * The overlay's format is described in core/prompts/src/overlay.rs.
 */
#ifndef RELIFT_PROMPTS_H
#define RELIFT_PROMPTS_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @brief Writes every file of the program's prompts overlay, with the
 * variants of the inputs bound now, under the folder dir (made if missing),
 * at its path in the game's file system. A file that already holds those
 * bytes is not written again. Returns the number of files, 0 when the
 * program has no prompts, -1 when the folder cannot be written (logged).
 * Later rl_prompts_update calls keep the same folder current.
 */
RL_RUNTIME_API int rl_prompts_install(const char *dir);

/**
 * @brief When the family or the bindings changed since the last write,
 * rewrites the changed places of the installed files in place (their sizes
 * never change, so a file system built over the folder stays valid). Cheap
 * when nothing changed; a guest calls it once a frame. Returns true when
 * anything was written. A frame where neither the family nor a binding
 * changed touches no file and costs two loads. The write is in place (the
 * file keeps its size and identity) while no reader holds
 * rl_prompts_read_lock, so a guest's file request that holds it sees the
 * drawing before the change or after it, never a mix.
 */
RL_RUNTIME_API bool rl_prompts_update(void);

/**
 * @brief Held around one read of the served files (a guest's whole file
 * request), so the read sees the drawing before a change or after it, never
 * a mix: rl_prompts_update rewrites a file in place only while no read holds
 * it. Readers do not block each other.
 */
RL_RUNTIME_API void rl_prompts_read_lock(void);
/** @brief Ends rl_prompts_read_lock. */
RL_RUNTIME_API void rl_prompts_read_unlock(void);

/**
 * @brief The content of the overlay file at path (its path in the game's
 * file system) with the variants of the inputs bound now, in a malloc'd
 * block (free it) with *len set; NULL when the overlay has no such file.
 * For a guest without a file system: a mod copies the image, tiles or
 * texture into guest memory.
 */
RL_RUNTIME_API void *rl_prompts_file(const char *path, size_t *len);

/**
 * @brief The code a text shows control prompt code as now, for a change while
 * the game runs. The game keeps each code's glyph once drawn, so the font's
 * button codes keep the drawing served at start; every drawing (and each
 * button's own glyph) also has a code of its own in the font, and a mod
 * rewrites a text's codes with this before the game lays it out. code is a
 * button code of the overlay or any code of its slots; the answer is the
 * code of the drawing of the family and inputs in use now (the game's own
 * glyph's when none is drawn for them). A code of no slot comes back as is.
 */
RL_RUNTIME_API uint32_t rl_prompts_code(uint32_t code);

/**
 * @brief A number that grows each time any prompt's drawing changes (a new
 * family or a binding change), so a mod rewrites and lays its texts out
 * again only then.
 */
RL_RUNTIME_API uint32_t rl_prompts_serial(void);

/** @brief The number of files of the program's prompts overlay, 0 without one. */
RL_RUNTIME_API size_t rl_prompts_count(void);

/**
 * @brief Reads an overlay from memory in place of the program's
 * `prompts/overlay.bin`, its made files from the folder made (for tests and
 * tools). Returns false when the bytes are not an overlay.
 */
RL_RUNTIME_API bool rl_prompts_load(const void *overlay, size_t len, const char *made);

/** @brief A slot variant's family that holds the game's own bytes at the live runs (relift-prompts overlay::OWN). */
#define RL_PROMPTS_OWN 0xfe

/** @brief Bytes to write at a guest address. */
typedef struct {
    uint64_t addr, len;
    const uint8_t *bytes;
} rl_prompts_seg;

/** @brief How a guest writes segments into its memory so that what reads them (its GPU's copies) sees the change. */
typedef void rl_prompts_write_fn(void *user, const rl_prompts_seg *segs, size_t n);

/** @brief Sets the guest's writer for loaded copies of served files (none: they change only at the next start). */
RL_RUNTIME_API void rl_prompts_set_writer(rl_prompts_write_fn *fn, void *user);

/**
 * @brief The guest handed [addr, addr + size) of its memory mem (the space's base) to its GPU (a memory pool): a
 * served file with live runs (a texture archive) that it holds, known by the file's samples at one of its anchors,
 * is noted there, and from then on a new family or binding is written into it at once (rl_prompts_update, through
 * the writer), starting from the variants it was served with.
 */
RL_RUNTIME_API void rl_prompts_loaded(const uint8_t *mem, uint64_t addr, uint64_t size);
/** @brief The range noted at addr (rl_prompts_loaded) was given back: nothing is written there any more. */
RL_RUNTIME_API void rl_prompts_unloaded(uint64_t addr);

/**
 * @brief How a guest lists the ranges of its memory a game keeps its loaded files in: up to cap of them into out
 * ({first, end}); returns how many there are.
 */
typedef size_t rl_prompts_regions_fn(void *user, uint64_t (*out)[2], size_t cap);

/**
 * @brief Sets the guest's lister of its memory ranges. A served file the game keeps in its own memory (a layout
 * archive: the overlay's seek files) is looked for there, at page starts by its first bytes, when a change needs it,
 * and written only where it still holds the bytes shown there last (the game makes values of some of a loaded
 * file's bytes, such as offsets into pointers). Without a lister such a file changes only at the next start.
 */
RL_RUNTIME_API void rl_prompts_set_regions(rl_prompts_regions_fn *fn, void *user);

#endif