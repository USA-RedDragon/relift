/**
 * @file rlnv40.h
 * @brief The NV40 shader translator (gpus/nv40c, a static library) for the PS3 runtime: one RSX vertex program from
 * its upload slots or one fragment program from its microcode in guest memory, to a SPIR-V module. See
 * gpus/nv40/README.md for the interface the module has (locations, descriptor bindings).
 */
#ifndef RELIFT_RLNV40_H
#define RELIFT_RLNV40_H

#include <stddef.h>
#include <stdint.h>

#define RLNV40_ABI 1u
#define RLNV40_VERTEX 0u
#define RLNV40_FRAGMENT 1u

/** @brief The fragment program reads WPOS (rlnv40_out.flags). */
#define RLNV40_USES_WPOS 1u

typedef struct rlnv40_in {
    /** @brief RLNV40_VERTEX or RLNV40_FRAGMENT. */
    uint32_t stage;
    /**
     * @brief Vertex: the 512 upload slots as the NV4097 transform program upload wrote them, four words per slot,
     * each word the method's data in host order. Fragment: unused.
     */
    const uint32_t *slots;
    /** @brief Vertex: the slot the program starts at (NV4097 TRANSFORM_PROGRAM_START). */
    uint32_t start;
    /** @brief Fragment: the microcode as guest memory holds it, from the program's address to the end of its memory. */
    const uint8_t *bytes;
    uint32_t nbytes;
    /** @brief Fragment: NV4097 SHADER_CONTROL (0x40 clear: the colour is H0; 0xE: the program writes the depth). */
    uint32_t control;
    /** @brief Fragment: the colour outputs (1 to 4). */
    uint32_t colors;
} rlnv40_in;

typedef struct rlnv40_out {
    /** @brief The SPIR-V module (free it with rlnv40_free). */
    uint32_t *words;
    uint32_t nwords;
    /** @brief Fragment: the bytes of microcode the program spans (instructions and constant slots). */
    uint32_t nbytes;
    /** @brief Vertex: the instructions from start through the last one. */
    uint32_t ninsts;
    /** @brief Fragment: bit n set when texture unit n is sampled. */
    uint32_t textures;
    /** @brief RLNV40_USES_WPOS. */
    uint32_t flags;
} rlnv40_out;

/** @brief The ABI version (RLNV40_ABI). */
uint32_t rlnv40_abi(void);
/** @brief Translates in into *out. 0, or -1 with the reason in why (NUL-terminated, cut to n bytes). */
int rlnv40_translate(const rlnv40_in *in, rlnv40_out *out, char *why, size_t n);
/**
 * @brief The key of the fragment program at bytes: FNV-1a of its instruction slots with the constant slots left out,
 * so a program whose constants are patched in memory keeps its key; *span is the bytes it spans. 0, or -1 when it has
 * no end inside n bytes.
 */
int rlnv40_fp_key(const uint8_t *bytes, uint32_t n, uint64_t *key, uint32_t *span);
/** @brief Frees a module rlnv40_translate made. */
void rlnv40_free(uint32_t *words, uint32_t n);

#endif
