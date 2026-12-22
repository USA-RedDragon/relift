/**
 * @file rlx.h
 * @brief The NVIDIA GPU program translator, for the runtime to make a game's shader tables on the player's device.
 *
 * librelift_gpu_xlate.a (gpus/xlate) runs the translator relift build runs, so the tables it writes are
 * byte for byte the ones the build machine makes for the same programs and device description. It reads and writes
 * only the paths given here and opens no network connection.
 *
 */
#ifndef RELIFT_RLX_H
#define RELIFT_RLX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The ABI version this header describes; rlx_abi() of the library must equal it. */
#define RLX_ABI 5

/** @brief A device's translator and the programs it translates. */
typedef struct rlx rlx;

/** @brief What the tables hold. */
typedef struct rlx_built {
    /** @brief Programs given. */
    uint32_t programs;
    /** @brief Programs translated. */
    uint32_t translated;
    /** @brief Programs the translator refused (listed in failed.txt). */
    uint32_t refused;
} rlx_built;

/**
 * @brief The progress of rlx_write_tables: programs done and in all, after each batch, on the thread that called
 * rlx_write_tables. Returning 0 stops the work.
 */
typedef int (*rlx_progress)(void *user, uint32_t done, uint32_t total);

typedef void (*rlx_kernel_bytes)(void *user, const char key[65], const uint8_t *code, size_t code_len);
int rlx_named_kernel(const rlx *x, const char *name, rlx_kernel_bytes out, void *user, char *why, size_t why_len);

/** @brief The library's ABI version (RLX_ABI). */
uint32_t rlx_abi(void);

/** @brief The translator stamp (16 hex digits): the one every table this library writes carries in table.stamp. */
const char *rlx_stamp(void);

/**
 * @brief A translator for the device that device (device_len bytes of the runtime's device.json) describes, over the
 * programs at the path programs: a program pack file (programs.rlsp) or a shader folder with programs/ and
 * meshes.json; NULL for none. NULL on an error, with the reason in why (why_len bytes, may be NULL).
 */
rlx *rlx_new(const char *programs, const uint8_t *device, size_t device_len, char *why, size_t why_len);

/**
 * @brief The key of the device description device (device_len bytes of a device.json): 32 bytes in out, equal for two
 * descriptions exactly when the tables made for them are byte for byte the same. A description differing only in what
 * the translator does not read (sample locations, framebuffer sample counts, member order, white space) has the same
 * key. 0 on success, -1 when device is not a device description.
 */
int rlx_device_key(const uint8_t *device, size_t device_len, uint8_t out[32]);

/** @brief Frees a translator; NULL is allowed. */
void rlx_free(rlx *x);

/** @brief The number of programs the translator has. */
uint32_t rlx_programs(const rlx *x);

#define rlx_program_key rlx_abi_4_required_program_key
#define rlx_lease_acquire rlx_abi_4_required_lease_acquire
#define rlx_lease_release rlx_abi_4_required_lease_release
#define rlx_lease_verify rlx_abi_5_required_verify

typedef struct rlx_lease rlx_lease;
rlx_lease *rlx_lease_acquire(const rlx *x, const char *dir);
void rlx_lease_verify(const rlx_lease *lease);
void rlx_lease_release(rlx_lease *lease);

int rlx_program_key(const rlx *x, uint8_t *out);

/**
 * @brief Translates one program (its SPH, if any, then its code: len bytes at code) as a table holds it. On success 0
 * and *words is the SPIR-V module of *n_words words, freed with rlx_words_free; on a refusal or an error -1 with the
 * reason in why. Safe from several threads at once.
 */
int rlx_translate_one(const rlx *x, const uint8_t *code, size_t len, uint32_t **words, size_t *n_words, char *why,
                      size_t why_len);

/** @brief Frees a module from rlx_translate_one; NULL is allowed. */
void rlx_words_free(uint32_t *words, size_t n_words);

/**
 * @brief Translates the one program code (len bytes, as a table holds it: its SPH, if any, then its code) with the
 * GLSLC control section control (control_len bytes; NULL for none) beside it, as one of x's programs (their scan
 * sections, x's device), and writes in the folder dir (made if missing) the tables of that one program as
 * rlx_write_tables writes them: its module, helper modules and variants and their interface records, or its refusal
 * in failed.txt. The entries are byte for byte those a table of x's programs plus this one holds. For a program the
 * runtime meets that its tables lack. 0 on success (a refusal too), else -1 with the reason in why. Safe from several
 * threads at once with different folders.
 */
int rlx_write_one(const rlx *x, const uint8_t *code, size_t len, const uint8_t *control, size_t control_len,
                  const char *dir, char *why, size_t why_len);

/** @brief Like rlx_write_one, with table-native.* and failed-native.txt when native is true. */
int rlx_write_one_math(const rlx *x, const uint8_t *code, size_t len, const uint8_t *control, size_t control_len,
                       const char *dir, bool native, char *why, size_t why_len);

int rlx_write_tables(const rlx *x, const char *dir, bool immutable, uint32_t threads, rlx_progress progress, void *user,
                     rlx_built *out, char *why, size_t why_len);

#ifdef __cplusplus
}
#endif

#endif
