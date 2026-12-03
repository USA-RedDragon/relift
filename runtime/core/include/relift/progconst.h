/**
 * @file progconst.h
 * @brief Patches of the constants a GPU program reads: a mod names a program, a constant bank and a word, and a
 * function that returns the float the program should read there. The guest layer applies it to the copy of the bank
 * the GPU reads for that program's draws and dispatches; the game's own memory is never changed, and other programs
 * that read the same bank slot see the game's values.
 *
 * A program is named by its key: the program's SHA-256 key in the build's shader table (at least 8 hex digits of it),
 * or `stage:<16 hex digits>`, the stage hash: FNV-1a (64 bit) over the 0xd8 bytes of the program's GLSLC control
 * section and then the code bytes the control section says there are (the 32-bit word at +0x44). The stage hash is
 * what a tool that dumps a game's shader stages names them by, so a mod can use the names of a tool it is ported
 * from. The guest layer learns the stage hash of each program when the game sets its shaders.
 */
#ifndef RELIFT_PROGCONST_H
#define RELIFT_PROGCONST_H

#include <relift/abi_core.h>

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The float the program should read where it would read value. */
typedef float rl_prog_const_fn(float value);

/** @brief Most patches. */
#define RL_PROG_CONSTS_MAX 64u

/**
 * @brief Adds a patch (program must outlive the process): bank is the constant bank's number as the program names it
 * (c[3] is the first bank the game binds), word the 4-byte word in it. With mod 0 or more it applies only while that
 * bundled mod is on (rl_mod_on); with -1 always. Returns 0, or -1 for a bad program name or when
 * RL_PROG_CONSTS_MAX are added.
 */
RL_RUNTIME_API int rl_prog_const_add(const char *program, uint32_t bank, uint32_t word, rl_prog_const_fn *fn,
                                     int32_t mod);

/** @brief Number of patches added. */
RL_RUNTIME_API size_t rl_prog_const_count(void);

/** @brief The stage hash of a program: see the file comment. end is the code's length. */
RL_RUNTIME_API uint64_t rl_stage_hash(const uint8_t *control, const uint8_t *code, uint32_t end);

/** @brief The guest layer: the program with this SHA-256 key (64 hex digits) has this stage hash. */
RL_RUNTIME_API void rl_prog_const_learn(const char *key, uint64_t stage_hash);

/**
 * @brief Applies the patches that name the program with key (64 hex digits) and bank to the n bytes at bytes, a copy
 * of the bank. Returns how many words were changed; the first change of each patch is logged.
 */
RL_RUNTIME_API uint32_t rl_prog_const_apply(const char *key, uint32_t bank, void *bytes, size_t n);

/** @brief Whether any patch names the program with key and bank (cheap: for the guest layer's fast path). */
RL_RUNTIME_API int rl_prog_const_wants(const char *key, uint32_t bank);

/** @brief Removes every patch and every learned stage hash (tests). */
RL_RUNTIME_API void rl_prog_consts_reset(void);

#ifdef __cplusplus
}
#endif

#endif
