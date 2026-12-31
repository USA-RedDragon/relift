/** @file fast_unit_resources.h
 * @brief Private extents and device checks for immutable authored records. */
#ifndef RL_ORBIS_FAST_UNIT_RESOURCES_H
#define RL_ORBIS_FAST_UNIT_RESOURCES_H

#include "fast_draw_internal.h"
#include "fast_unit_pin.h"
#include "vkg_types.h"

typedef struct {
    uint32_t bytes[5], count, max_index;
    const rl_fast_variant *variant;
} rl_fast_bindings;

typedef struct {
    uint32_t reader, abi, dummy, target;
} rl_fast_picture_sizes;

/** @brief Borrow the compiler pin and separately authorized inputs. Sizes only;
 * variant two is a witness, never a dispatch or a second store authorization. */
const char *rl_fast_unit_math(const rl_fast_candidate *c, const rl_fast_inputs *in);
const char *rl_fast_unit_sizes(const rl_fast_unit_pin *pin, const rl_fast_variant *variant,
                               const rl_fast_inputs *in, rl_fast_bindings *out);
const char *rl_fast_binding_sizes(const rl_fast_candidate *c, const rl_fast_variant *variant,
                                  const rl_fast_inputs *in, const rl_orbis_fast_launch *point,
                                  bool store, rl_fast_bindings *out);
const char *rl_fast_compute_support(const rlvk_dev *v, const rl_fast_bindings *plan,
                                    const rl_fast_variant *variant, bool unit);
const char *rl_fast_compute_limits(const rl_fast_bindings *bindings, const rl_fast_variant *variant, bool unit,
                                   const VkPhysicalDeviceLimits *l, const VkPhysicalDeviceFloatControlsProperties *fp);
const char *rl_fast_reflect(const rl_fast_variant *variant, unsigned count, bool unit,
                           const VkPhysicalDeviceFloatControlsProperties *fp);

/** @brief Only for sole ownership before packing. Never reset in-flight backing. */
const char *rl_fast_unit_reset(const rl_fast_bindings *plan, const rlvk_buf buffers[4]);

/** @brief After pairing. Reader borrows the whole publication, including any
 * private store suffix. The color extent comes from the raster, not geometry. */
const char *rl_fast_unit_picture(const rl_fast_pair *pair, const rl_fast_target *target, rl_fast_picture_sizes *out);
const char *rl_fast_raster_limits(const rl_fast_pair *pair, uint64_t reader, const VkPhysicalDeviceLimits *l);
const char *rl_fast_unit_staging(const rl_fast_picture_sizes *plan, const rlvk_buf *reader, const rlvk_buf *upload,
                                 const rlvk_buf *readback, const rlvk_buf *abi, const rlvk_buf *dummy);

#endif
