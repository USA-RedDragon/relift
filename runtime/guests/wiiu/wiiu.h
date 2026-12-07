/**
 * @file wiiu.h
 * @brief The Wii U guest layer: the load image of an RPX (`relift-wiiu`'s
 * Program::to_image), the guest address space, and Cafe OS's coreinit as host
 * functions bound to each import's stub address. The Espresso is three 750CL
 * cores; this layer runs the main thread on one.
 */
#ifndef RELIFT_WIIU_H
#define RELIFT_WIIU_H

#include "core.h"
#include "ppc.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief Ticks per second of OSGetTime: the bus clock (248.625 MHz) over four. */
#define RL_WIIU_TICK_HZ 62156250ull

/** @brief First address of the data-import cells (the function pointers a data import names). */
#define RL_WIIU_CELL_BASE 0x01FE0000u
/** @brief First address of the host functions' slots that data-import cells point to. */
#define RL_WIIU_SLOT_BASE 0x01FF8000u

/** @brief One import of the image: the stub address the code calls or reads, and its name. */
typedef struct rl_wiiu_import {
    /** @brief The stub address. */
    uint32_t at;
    /** @brief Nonzero for a function import, 0 for a data import. */
    uint32_t func;
    /** @brief The module (`coreinit`). */
    const char *module;
    /** @brief The symbol. */
    const char *name;
} rl_wiiu_import;

/** @brief A segment of the image. */
typedef struct rl_wiiu_segment {
    /** @brief The load address. */
    uint32_t addr;
    /** @brief The size in bytes. */
    uint32_t size;
    /** @brief 1 executable, 2 writable. */
    uint32_t flags;
    /** @brief The bytes (in the image buffer). */
    const uint8_t *data;
} rl_wiiu_segment;

/** @brief A parsed load image; its strings and bytes point into the buffer it was parsed from. */
typedef struct rl_wiiu_image {
    /** @brief The entry point. */
    uint32_t entry;
    /** @brief The value of r13. */
    uint32_t sda;
    /** @brief The value of r2. */
    uint32_t sda2;
    /** @brief The main thread's stack size. */
    uint32_t stack;
    /** @brief The number of segments. */
    uint32_t nseg;
    /** @brief The segments. */
    rl_wiiu_segment *seg;
    /** @brief The number of imports. */
    uint32_t nimp;
    /** @brief The imports. */
    rl_wiiu_import *imp;
    /** @brief `__preinit_user`, or 0. */
    uint32_t preinit;
    /** @brief Storage of the name copies. */
    char *names;
} rl_wiiu_image;

/** @brief Parses a load image; 0, or -1 when it is not one. */
int rl_wiiu_image_parse(rl_wiiu_image *out, const uint8_t *bytes, size_t len);
/** @brief Releases what rl_wiiu_image_parse allocated. */
void rl_wiiu_image_free(rl_wiiu_image *im);

/** @brief The host function that implements coreinit's import name, or NULL. */
rl_fn rl_wiiu_coreinit_find(const char *name);
/** @brief The name behind a dynamic export stub at pc, or NULL. */
const char *rl_wiiu_dyn_name(uint32_t pc);
/** @brief Binds the pool of dynamic export stubs (OSDynLoad_FindExport); 0 or -1. */
int rl_wiiu_dyn_init(void);
/** @brief The thread layer's host function for a coreinit import name, or NULL. */
rl_fn rl_wiiu_threads_find(const char *name);
/** @brief Makes the calling thread the main thread at guest address `at` (the OSThread) on the main core. */
int rl_wiiu_threads_init(rl_ctx *c, uint8_t *mem, uint32_t at, uint32_t stack_top, uint32_t stack_size, uint32_t sysinfo);
/** @brief Sets up coreinit's state in the address space (the heaps, the main thread's OSThread); 0 or -1. */
int rl_wiiu_coreinit_init(rl_ctx *c, uint8_t *mem);

/**
 * @brief Runs the image on the lifted unit `unit`: sets up the core, the
 * address space, the imports and the main thread, calls `__preinit_user`,
 * then the entry point. Returns the process exit status.
 */
int rl_wiiu_main(const rl_unit *unit, const uint8_t *image, size_t len);

/** @brief Guest memory accessors: big-endian words at guest address a. */
static inline uint32_t rl_wiiu_ld32(const uint8_t *mem, uint32_t a)
{
    uint32_t v;
    memcpy(&v, mem + a, 4);
    return __builtin_bswap32(v);
}
/** @brief A big-endian store. */
static inline void rl_wiiu_st32(uint8_t *mem, uint32_t a, uint32_t v)
{
    v = __builtin_bswap32(v);
    memcpy(mem + a, &v, 4);
}

#endif
