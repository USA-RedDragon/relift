/** NVN production translation units only: keep the host runtime ABI mutable outside NVN. */
#pragma once
#include "nvn_vm.h"
#pragma GCC poison hos
static inline const uint8_t *nvn_mem_base(void) { return rl_mem_base(); }
#define rl_mem_base nvn_mem_base
#pragma GCC diagnostic error "-Wcast-qual"
#ifdef __clang__
#pragma clang diagnostic error "-Wincompatible-pointer-types-discards-qualifiers"
#else
#pragma GCC diagnostic error "-Wdiscarded-qualifiers"
#endif

/* Physical commits are not ordinary stores. Only the watch/mirror system can complete
 * pre-reserved writes (even from a signal handler); only the mapping code restores pages.
 * check_nvn_memory.py pins the exact set of files that may request these interfaces. */
#ifndef NVN_COMMIT_TRACK
#pragma GCC poison nvn_track_write
#endif
#ifdef NVN_COMMIT_LAND
void nvn_land_bytes(const uint8_t *dst, const void *src, size_t size);
#else
#pragma GCC poison nvn_land_bytes
#endif

#ifdef NVN_COMMIT_RESTORE
void nvn_restore_pages(uint64_t addr, const void *src, uint64_t n);
#else
#pragma GCC poison nvn_restore_pages
#endif
