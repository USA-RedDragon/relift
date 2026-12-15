/**
 * @file dlss.h
 * @brief NVIDIA DLSS Super Resolution for the upscaler stage (upscale.c), through the NGX library the NVIDIA driver
 * installs and the DLSS library the user puts beside the program; relift ships neither. A temporal choice, for
 * callers that give depth and motion vectors with image views (place 1). Private to the core.
 */
#ifndef RELIFT_CORE_DLSS_H
#define RELIFT_CORE_DLSS_H

#include <relift/upscale.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief DLSS started on one device. */
typedef struct rl_dlss rl_dlss;

/**
 * @brief Starts DLSS on device; NULL when it cannot run (no NVIDIA driver NGX library, no DLSS library beside the
 * program, a device without the extensions NGX needs, or a GPU DLSS does not run on). The log says which library
 * was found where, or why none was.
 */
rl_dlss *rl_dlss_new(const rl_post_device *device);

/** @brief Whether in has what DLSS needs: depth and motion vectors with their images, the rectangles at the origin. */
bool rl_dlss_takes(const rl_upscale_inputs *in);

/**
 * @brief Records one frame into cmd: writes in->out over in->out_rect. False when it recorded nothing (the sizes or
 * flags changed while records are pending): retire after the GPU is done and record again.
 */
bool rl_dlss_record(rl_dlss *d, uint64_t cmd, const rl_upscale_inputs *in);

/** @brief Says the GPU has finished everything recorded so far. */
void rl_dlss_retire(rl_dlss *d);

/**
 * @brief Looks for libnvidia-ngx-dlss.so.* in dir (the program's folder): true with its path in found, else false
 * with why naming the folder.
 */
bool rl_dlss_find(const char *dir, char *found, size_t found_size, char *why, size_t why_size);

/**
 * @brief Whether DLSS could start without a device: the driver's NGX core loads and NVIDIA's DLSS file is in the
 * program's folder (the only folder the core, called directly, looks in: measured with driver 615.78, where the
 * data folder and its models folder were not looked in, and a symbolic link in the program's folder was). False with
 * why set otherwise.
 */
bool rl_dlss_installed(char *why, size_t why_size);

/** @brief Latest known preset generation in a stock DLSS filename; 0 for unrecognized versions. */
uint32_t rl_dlss_generation(const char *path);

/** @brief NGX render hint for a model choice, GPU memory (0 unknown), library generation and PerfQualityValue. */
uint32_t rl_dlss_preset(uint32_t model, uint32_t vram_mb, uint32_t generation, uint32_t quality);

/** @brief NGX's PerfQualityValue for render width rw upscaled to ow: the quality mode whose share is closest below. */
uint32_t rl_dlss_quality_value(uint32_t rw, uint32_t ow);

/**
 * @brief Frees d's feature and parameters (the device must be idle for it); NGX itself stays up until the process
 * exits. NULL does nothing.
 */
void rl_dlss_free(rl_dlss *d);

#endif
