/**
 * @file macos.h
 * @brief The macOS guest: what the generated program.c hands the runtime and
 * the entry point it calls. A program is an arm64 Mach-O executable; the
 * system it runs on is the player's own dyld shared cache, mapped at its
 * addresses, with the cache's dyld started the way the kernel starts it. The
 * runtime is that kernel: BSD system calls, Mach traps and the commpage.
 */
#ifndef RL_MACOS_H
#define RL_MACOS_H

#include <relift/abi_core.h>
#include <stdint.h>

/** @brief One segment of the program, as its load command says. */
typedef struct rl_macos_segment {
    /** @brief Guest address. */
    uint64_t addr;
    /** @brief Size in memory; the bytes past file_size read as zero. */
    uint64_t mem_size;
    /** @brief Where its bytes start in the file. */
    uint64_t file_offset;
    /** @brief How many bytes the file holds for it. */
    uint64_t file_size;
    /** @brief Initial VM protection: 1 read, 2 write, 4 execute. */
    uint32_t prot;
} rl_macos_segment;

/** @brief A program as the build describes it. */
typedef struct rl_macos_program {
    /** @brief The program's name, for reports. */
    const char *name;
    /** @brief The guest path of the executable: executable_path in the apple strings, and the path it opens as. */
    const char *exec_path;
    /** @brief The thin Mach-O file of the executable. */
    const uint8_t *file;
    /** @brief Its size. */
    uint64_t file_size;
    /** @brief Its segments, __PAGEZERO left out. */
    const rl_macos_segment *segments;
    /** @brief Number of segments. */
    uint32_t segment_count;
    /** @brief Guest address of its Mach-O header. */
    uint64_t header;
    /** @brief Host path of the shared cache's main file; the subcaches sit beside it. */
    const char *cache_path;
    /** @brief Host path of the Mac's feature-flags object (com.apple.featureflags.shm) the import stored. */
    const char *feature_flags_path;
    /** @brief The cache's UUID (16 bytes): the run refuses another cache. */
    const uint8_t *cache_uuid;
    /** @brief The lowest guest address of lifted code. */
    uint64_t code_lo;
    /** @brief One above the highest. */
    uint64_t code_hi;
    /** @brief Lifted units to register. */
    const rl_unit *const *units;
    /** @brief Number of units. */
    uint32_t unit_count;
    /** @brief RL_IMAGE_ID_BYTES bytes identifying the program. */
    const uint8_t *image_id;
    /** @brief The dynamic linker file the kernel maps (/usr/lib/dyld, one slice). */
    const uint8_t *dyld;
    /** @brief Its size. */
    uint64_t dyld_size;
    /** @brief Its segments, at the addresses it loads at. */
    const rl_macos_segment *dyld_segments;
    /** @brief Number of them. */
    uint32_t dyld_segment_count;
    /** @brief Its entry, the program counter of its LC_UNIXTHREAD where it loads: where the kernel starts the process. */
    uint64_t dyld_entry;
    /**
     * @brief The x86_64 program's code ranges, pairs of guest [lo, hi) (each image's text): the dispatch table covers
     * only the code windows they touch (rl_dispatch_windows). NULL and 0 for an arm64 program, whose table spans
     * code_lo to code_hi.
     */
    const uint64_t *code_ranges;
    /** @brief Number of ranges. */
    uint32_t code_range_count;
} rl_macos_program;

/** @brief Starts the program with the host's arguments; returns its exit status. */
int rl_macos_main(const rl_macos_program *p, int argc, char **argv);

#endif
