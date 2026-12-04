/**
 * @file vendorup.h
 * @brief Temporal upscalers that live in a vendor library the user puts beside the program (AMD's FSR 4 through the
 * FidelityFX API loader, Intel's XeSS): relift ships neither. This module finds the library, loads it and resolves the
 * entry points the backend needs, and says why when it cannot, so the upscaler stage falls back to FSR 2 with a log
 * line. Private to the core.
 *
 * What is not here: recording a frame through the loaded library (creating its context from the device and
 * dispatching with depth, motion vectors and the colour image). Until that lands rl_vendor_runs is false for every
 * kind and the stage runs the fallback, so choosing fsr4 or xess changes nothing but the log.
 */
#ifndef RELIFT_CORE_VENDORUP_H
#define RELIFT_CORE_VENDORUP_H

#include <stdbool.h>
#include <stddef.h>

/** @brief The vendor upscalers. */
typedef enum rl_vendor_kind { RL_VENDOR_FSR4, RL_VENDOR_XESS, RL_VENDOR_KINDS } rl_vendor_kind;

/** @brief The libraries a kind may be, one per host, as file names (NULL-terminated; the first that loads wins). */
const char *const *rl_vendor_names(rl_vendor_kind k);

/** @brief The entry points a kind needs from its library (NULL-terminated). */
const char *const *rl_vendor_symbols(rl_vendor_kind k);

/** @brief The kind's name for logs. */
const char *rl_vendor_label(rl_vendor_kind k);

/**
 * @brief Looks for the kind's library in dir (the program's folder) then in the folder `RELIFT_<KIND>_DIR` names (FSR4,
 * XESS); true with its path in found, else false with why.
 */
bool rl_vendor_find(rl_vendor_kind k, const char *dir, char *found, size_t found_size, char *why, size_t why_size);

/** @brief Whether every symbol of the list is among the names a library exports (the rule alone, for tests). */
bool rl_vendor_has_all(const char *const *wanted, const char *const *exported, size_t n);

/** @brief Loads the library and resolves its entry points; false (why says) when it cannot. Cached. */
bool rl_vendor_load(rl_vendor_kind k, char *why, size_t why_size);

/** @brief Whether the backend records frames through the kind's library (false until the dispatch exists). */
bool rl_vendor_runs(rl_vendor_kind k);

#endif
