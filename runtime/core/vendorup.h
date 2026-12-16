/** @file vendorup.h
 * @brief Private Vulkan upscaler adapters. Relift ships neither vendor library.
 */
#ifndef RELIFT_CORE_VENDORUP_H
#define RELIFT_CORE_VENDORUP_H

#include <stdbool.h>
#include <stddef.h>

/** @brief The vendor upscalers. */
typedef enum rl_vendor_kind { RL_VENDOR_FSR4, RL_VENDOR_XESS, RL_VENDOR_FSR4FG, RL_VENDOR_DLSSGFG, RL_VENDOR_KINDS } rl_vendor_kind;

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

#include <relift/upscale.h>
#include "vkmin.h"

typedef enum rl_vendor_result { RL_VENDOR_FAILED, RL_VENDOR_OK, RL_VENDOR_RETRY } rl_vendor_result;
typedef void(RLVK_CALL *rl_vendor_barrier)(uint64_t, uint32_t, uint32_t, uint32_t, uint32_t,
                                           const rlvk_memory_barrier *, uint32_t, const void *, uint32_t, const void *);

/** @brief A context belongs to one stage. Never replace it until submitted work has retired. */
typedef struct rl_vendor {
    rl_post_device dev;
    rl_vendor_barrier barrier;
    void *context;
    void (*release)(struct rl_vendor *);
    int (*xe_destroy)(void *);
    uint32_t (*ffx_destroy)(void **, const void *);
    uint32_t flags, width, height, quality;
    bool pending;
} rl_vendor;

void rl_vendor_status(rl_vendor_kind k, uint64_t device, const char *why);
bool rl_vendor_ready(rl_vendor_kind k, uint64_t device, char *why, size_t size);
void rl_vendor_retire(rl_vendor *v);
void rl_vendor_drop(rl_vendor *v);
rlvk_image_subresource_range rl_vendor_range(const rl_upscale_image *im);
void rl_vendor_layout(rl_vendor *v, uint64_t cmd, const rl_upscale_inputs *in, bool before);
void *rl_vendor_sym(rl_vendor_kind k, const char *name);

#endif
