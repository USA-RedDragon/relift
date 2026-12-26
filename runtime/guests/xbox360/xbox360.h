/**
 * @file xbox360.h
 * @brief The Xbox 360 guest layer: the load image of a XEX (`relift-xbox360`'s
 * Program::to_image), the 32-bit guest address space with the image at its
 * base, and the kernel exports (xboxkrnl.exe, xam.xex) as host functions bound
 * to each thunk's address. The Xenon runs with MSR[SF] = 0; this layer runs
 * the main thread on one hardware thread.
 */
#ifndef RELIFT_XBOX360_H
#define RELIFT_XBOX360_H

#include "core.h"
#include "ppc.h"

#include <stddef.h>
#include <stdint.h>

/** @brief Ticks per second of the time base: 49.875 MHz. */
#define RL_XBOX360_TICK_HZ 49875000ull

/** @brief The top of the main thread's stack: the stacks region the kernel gives threads. */
#define RL_XBOX360_STACK_TOP 0x70000000u
/** @brief The processor control region r13 points at, one page. */
#define RL_XBOX360_PCR_BASE 0x7FFF0000u
/** @brief The storage of the kernel's variable exports, one cell each. */
#define RL_XBOX360_VAR_BASE 0x7FFE0000u
/** @brief The size of each variable export's cell. */
#define RL_XBOX360_VAR_CELL 0x40u

/** @brief One import of the image. */
typedef struct rl_xbox360_import {
    /** @brief The record address: the thunk's first word, or the variable's slot. */
    uint32_t at;
    /** @brief Nonzero for a thunk, 0 for a variable. */
    uint32_t thunk;
    /** @brief The export's ordinal. */
    uint32_t ordinal;
    /** @brief The library (`xboxkrnl.exe`, `xam.xex`). */
    const char *library;
} rl_xbox360_import;

/** @brief One section of the image. */
typedef struct rl_xbox360_section {
    /** @brief The load address. */
    uint32_t addr;
    /** @brief The size in memory. */
    uint32_t size;
    /** @brief 1 executable, 2 writable. */
    uint32_t flags;
} rl_xbox360_section;

/** @brief A parsed load image; its bytes point into the buffer it was parsed from. */
typedef struct rl_xbox360_image {
    /** @brief The image base. */
    uint32_t base;
    /** @brief The image size. */
    uint32_t size;
    /** @brief The entry point. */
    uint32_t entry;
    /** @brief The main thread's stack size. */
    uint32_t stack;
    /** @brief TLS: slots, raw data address, data size, raw data size. */
    uint32_t tls[4];
    /** @brief The number of sections. */
    uint32_t nsec;
    /** @brief The sections. */
    rl_xbox360_section *sec;
    /** @brief The number of imports. */
    uint32_t nimp;
    /** @brief The imports. */
    rl_xbox360_import *imp;
    /** @brief The image bytes from base. */
    const uint8_t *memory;
    /** @brief Their length. */
    uint32_t memory_len;
    /** @brief Storage of the name copies. */
    char *names;
} rl_xbox360_image;

/** @brief Parses a load image; 0, or -1 when it is not one. */
int rl_xbox360_image_parse(rl_xbox360_image *out, const uint8_t *bytes, size_t len);
/** @brief Releases what rl_xbox360_image_parse allocated. */
void rl_xbox360_image_free(rl_xbox360_image *im);

/** @brief The host function of the export ordinal of library, or NULL when this layer has none. */
rl_fn rl_xbox360_kernel_find(const char *library, uint32_t ordinal);
/** @brief The name of the export ordinal of library, or NULL. */
const char *rl_xbox360_export_name(const char *library, uint32_t ordinal);

/** @brief Formats fmt (guest address) with the guest's variadic arguments from argument index first, into out. */
size_t rl_xbox360_format(rl_ctx *c, uint8_t *mem, uint32_t fmt, unsigned first, char *out, size_t cap);

/** @brief Runs the image (Program::to_image) over the lifted unit: 0 when the entry returned, nonzero otherwise. */
int rl_xbox360_run(const rl_unit *unit, const uint8_t *bytes, size_t len);

/** @brief Reads the big-endian word at guest address a. */
static inline uint32_t rl_xbox360_ld32(const uint8_t *mem, uint32_t a)
{
    const uint8_t *p = mem + a;
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/** @brief Writes the big-endian word v at guest address a. */
static inline void rl_xbox360_st32(uint8_t *mem, uint32_t a, uint32_t v)
{
    uint8_t *p = mem + a;
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

#endif
