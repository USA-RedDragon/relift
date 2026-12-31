/**
 * @file vkdev.h
 * @brief The core's one Vulkan device, shared by the picture pipeline
 * (post.c) and the window presenter (present.c): an instance with the window
 * backend's surface extensions when a backend is up, the most capable
 * physical device with a graphics and compute queue, and a device with
 * VK_KHR_swapchain when the instance can make surfaces. Every user records
 * into its own command buffers and submits to the one queue under
 * rl_vkdev_queue_lock.
 */
#ifndef RELIFT_CORE_VKDEV_H
#define RELIFT_CORE_VKDEV_H

#include "vkmin.h"

#include <stdbool.h>

/** @brief The device and the functions loaded for it. */
typedef struct rlvk_dev {
#define RLVK_DEV_FIELD(name, ret, args) ret(RLVK_CALL *name) args;
    RLVK_INSTANCE_FNS(RLVK_DEV_FIELD)
    RLVK_DEVICE_FNS(RLVK_DEV_FIELD)
    RLVK_SURFACE_FNS(RLVK_DEV_FIELD)
    RLVK_SWAPCHAIN_FNS(RLVK_DEV_FIELD)
#undef RLVK_DEV_FIELD
    /* Only reporting trampolines leave vkdev.c, including via either proc resolver.
     * A test may interpose on a copy, never on the private driver table. */
    rlvk_result(RLVK_CALL *checked_QueueSubmit)(rlvk_handle, uint32_t, const rlvk_submit_info *, rlvk_handle);
    rlvk_result(RLVK_CALL *checked_WaitForFences)(rlvk_handle, uint32_t, const rlvk_handle *, uint32_t, uint64_t);
    rlvk_result(RLVK_CALL *checked_DeviceWaitIdle)(rlvk_handle);
    /** @brief Checked vkGetInstanceProcAddr. */
    rlvk_gipa_fn gipa;
    rlvk_handle instance, phys, device;
    rlvk_handle pipeline_cache;
    /** @brief The queue the core's own users (the presenter, the picture pipeline) submit to, and the one a guest layer submits to; one queue when the family has only one, else two. */
    rlvk_handle queue, guest_queue;
    uint32_t family, queue_count;
    char name[256];
    /** @brief The device's VkPhysicalDeviceType (1: integrated graphics). */
    int32_t type;
    rlvk_memory_properties mem;
    /** @brief The instance has VK_KHR_surface and the backend's surface extensions, the device VK_KHR_swapchain. */
    /** @brief The API version the instance was made for. */
    uint32_t instance_api;
    bool surfaces;
    /** @brief The device was created with the logicOp core feature. */
    bool has_logic_op;
    /** @brief VK_KHR_present_id and VK_KHR_present_wait are on, and vkWaitForPresentKHR is loaded: a present chained with a present id can be waited for until the display shows it. */
    bool present_wait;
#ifdef __ANDROID__
    bool hardware_buffers;
    /** @brief VK_GOOGLE_display_timing, when supported by the Android Vulkan implementation. */
    rlvk_result(RLVK_CALL *refresh_duration)(rlvk_handle, rlvk_handle, uint64_t *);
#endif
    bool present_fences;
    /**
     * @brief VK_EXT_debug_utils is on because a capture tool (RenderDoc) is in the process: a layer may label its
     * commands and name its objects for the tool. Off otherwise, so plain runs make no label calls.
     */
    bool debug_utils;
    rlvk_result(RLVK_CALL *checked_WaitForPresentKHR)(rlvk_handle device, rlvk_handle swapchain, uint64_t id, uint64_t timeout);
    /** @brief The instance extensions the instance was made with (its API version is instance_api). */
    const char *const *instance_exts;
    uint32_t ninstance_exts;
    /** @brief The device extensions the device was made with. */
    const char *const *device_exts;
    uint32_t ndevice_exts;
    /** @brief The pNext chain of the VkDeviceCreateInfo the device was made with (the features the hooks enabled). */
    const void *device_pnext;
    /** @brief vkWaitSemaphores (Vulkan 1.2), for timeline values the host signals; NULL on an older device. */
    rlvk_result(RLVK_CALL *checked_WaitSemaphores)(rlvk_handle device, const void *wait_info, uint64_t timeout);
    /** @brief Optional client dispatch, initialized under the creation lock before publication. */
    struct {
        const struct rlvk_dev *owner;
        rlvk_handle device;
        rlvk_gipa_fn resolver;
        void (*load)(struct rlvk_dev *);
        rlvk_proc entries[32];
    } extra;
} rlvk_dev;

/** @brief A buffer and its memory; map is set for a host-visible one. */
typedef struct rlvk_buf {
    rlvk_handle buffer, memory;
    void *map;
    rlvk_size size, capacity, allocation;
    bool coherent;
} rlvk_buf;

/** @brief What a requirement hook sees and fills while the core makes the device. */
typedef struct rl_vkdev_build {
    rlvk_gipa_fn gipa;
    rlvk_handle instance, phys;
    uint32_t family, instance_api;
    /** @brief The device extensions enabled so far (add with rl_vkdev_add_ext). */
    const char **exts;
    uint32_t nexts, max_exts;
    /** @brief The pNext chain of the VkDeviceCreateInfo (a hook links its feature structs in front). */
    const void *pnext;
    /**
     * @brief The physical device's core features (VkPhysicalDeviceFeatures as 55 VkBool32, in its field order) and
     * the ones the device is made with: a hook sets an entry of want that have holds.
     */
    const uint32_t *have;
    uint32_t *want;
    /** @brief One client may populate extra after the checked device dispatch is ready. */
    void (*load_extra)(rlvk_dev *);
} rl_vkdev_build;

/**
 * @brief Links the pNext chain that starts at head (structs that each begin with sType and pNext) in front of b's chain:
 * the last struct of head's chain then points at what b->pnext held, and b->pnext at head.
 */
void rl_vkdev_chain(rl_vkdev_build *b, void *head);
bool rl_vkdev_name_matches(const char *name, const char *want);
/** @brief Register a handler before device selection to reject an unavailable adapter instead of falling back. */
void rl_vkdev_on_miss(void (*handler)(const char *name));
/** @brief Both the core and forwarding layer ask before substituting another adapter for a named one. */
bool rl_vkdev_allow_fallback(const char *name);
/** @brief Merge legacy core feature requests into a hook's writable Features2, when present (VUID-00373). */
void rl_vkdev_merge_features(rlvk_device_create_info *ci);
rlvk_result rl_vkdev_attempt(rlvk_dev *d, rlvk_device_create_info ci);

/** @brief Called while the device is made, with the physical device chosen; false stops the device (the log names who). */
typedef bool rl_vkdev_hook(void *user, rl_vkdev_build *b);

/**
 * @brief Registers what a user of the device needs: the Vulkan API version of the instance, queue flags the family
 * must have, and a hook that adds device extensions and features. Guest layers call it at startup; the core makes
 * one device with the union on the first rl_vkdev call by anyone. A call after the device exists logs who came too
 * late and aborts, so the order is fixed instead of papered over.
 */
void rl_vkdev_require(const char *who, uint32_t api_version, uint32_t queue_flags, rl_vkdev_hook *hook, void *user);
/**
 * @brief Asks for an instance extension, enabled when the loader lists it. Like rl_vkdev_require, it must come before
 * the device is made; a call after that logs who came too late and aborts.
 */
void rl_vkdev_want_instance_ext(const char *who, const char *name);
/** @brief Whether the device was made (or tried) already, so a requirement now would come too late. */
bool rl_vkdev_made(void);
void rl_vkdev_cache_init(rlvk_dev *d, uint32_t vendor, uint32_t device, uint32_t driver, const uint8_t uuid[16]);
void rl_vkdev_cache_updated(void);
/** @brief Enables a device extension from a hook; false when the list is full. */
bool rl_vkdev_add_ext(rl_vkdev_build *b, const char *name);
/** @brief Takes the guest queue for a submit (the core's queue lock when the guest shares that queue). */
void rl_vkdev_guest_queue_lock(void);
/** @brief Gives it back. */
void rl_vkdev_guest_queue_unlock(void);

/**
 * @brief The device, made the first time it is asked for on any thread; NULL when Vulkan cannot start (the log says
 * why, once). Looking up an existing device never retries deferred destruction.
 */
const rlvk_dev *rl_vkdev(void);
const char *rl_vkdev_active_name(void);
int rl_vkdev_probe(void);
/** @brief Compare a forwarding loader without exposing the raw resolver. */
bool rl_vkdev_same_loader(void *loader);
/** @brief Publish device loss before releasing a queue lock; return the original result. */
rlvk_result rl_vkdev_result(rlvk_result result);
/** @brief Sticky across all users of the one device, including the retirement list. */
bool rl_vkdev_lost(void);
/** @brief Nonblocking reader for shadow page faults. Only touch resident
 * shadow bytes inside this region; never wait for a lock or call Vulkan. */
bool rl_vkdev_shadow_begin(void);
void rl_vkdev_shadow_end(void);
/**
 * @brief Copies the names of the physical devices the core device chose among (at most max) into out and returns how
 * many there are; 0 before the device was made. The settings screen offers a Graphics card row only for 2 or more.
 */
uint32_t rl_vkdev_device_names(char (*out)[128], uint32_t max);
/** @brief Takes the queue for vkQueueSubmit or vkQueuePresentKHR. */
void rl_vkdev_queue_lock(void);
/** @brief Gives the queue back. */
void rl_vkdev_queue_unlock(void);
/**
 * @brief vkDeviceWaitIdle with every queue of the device held, as Vulkan requires: the guest queue, then the core's.
 * Callers hold neither lock. Returns the original Vulkan result.
 */
rlvk_result rl_vkdev_wait_idle(const rlvk_dev *d);
/** @brief Advances only after a successful device idle with all queues held. */
uint64_t rl_vkdev_idle_epoch(void);

/** @brief Intrusive storage for deferred destruction, owned by the resource being retired. */
typedef struct rlvk_retired {
    struct rlvk_retired *next;
    void (*destroy)(struct rlvk_retired *);
} rlvk_retired;

/** @brief Transfers ownership to the shared device when completion cannot be established.
 * No allocation is needed. Stop all CPU users before calling; the callback may free the entry
 * and its owner, and runs only after the device reports idle or lost. Callers hold no queue lock.
 */
void rl_vkdev_retire(rlvk_retired *entry, void (*destroy)(rlvk_retired *));
/** @brief Retry at renderer creation/destruction and exit only. Hold neither queue lock. */
void rl_vkdev_reap(void);
/** @brief A memory type in bits with every flag of want, preferring one that also has every flag of nice; -1 if none. */
int rl_vkdev_memory_type(const rlvk_dev *d, uint32_t bits, uint32_t want, uint32_t nice);

/**
 * @brief The offscreen backend's virtual display (offscreen.c): puts its surface and swapchain functions in d, the
 * core's device, when the offscreen backend is up.
 */
void rl_offscreen_wsi(rlvk_dev *d);
/** @brief Makes b (freeing what it held): device-local, or host-visible and mapped (cached when asked). */
bool rl_vkdev_buf_make(const rlvk_dev *d, rlvk_buf *b, rlvk_size size, uint32_t usage, bool host, bool cached);
/** @brief Retry a memory allocation once on OOM if reclaim releases idle resources. */
bool rl_vkdev_buf_make_reclaim(const rlvk_dev *d, rlvk_buf *b, rlvk_size size, uint32_t usage, bool host,
                               bool cached, bool (*reclaim)(void *), void *context);
/** @brief Frees b and zeroes it. */
void rl_vkdev_buf_free(const rlvk_dev *d, rlvk_buf *b);
/** @brief Makes host writes to a mapped b visible to the device. */
void rl_vkdev_buf_flush(const rlvk_dev *d, const rlvk_buf *b);
/** @brief Enter a mapped read, checking loss and invalidating b (NULL for coherent external storage).
 * Only success acquires a reader. Finish all loads into private storage before read_end. Never enter
 * queues, report a result, or touch faultable guest memory inside: a queue owner can be the writer.
 */
rlvk_result rl_vkdev_read_begin(const rlvk_dev *d, const rlvk_buf *b);
void rl_vkdev_read_end(void);

#endif
