/**
 * @file gxvk.h
 * @brief The GameCube GPU's host renderer: draws what the GPU front end (gpus/flipper behind rlfl.h) hands its sink
 * with Vulkan on the core's device (vkdev.h), into an embedded frame buffer (EFB) of 640x528 RGBA8 colour and D32
 * depth, and reads the EFB back at each copy to the external frame buffer (XFB).
 *
 * Per draw it takes the programs (one pipeline per program key and fixed-function state), and the fixed-function
 * state from the BP words of the register buffer: PE_ZMODE (0x40: enable bit 0, function bits 1-3, update bit 4),
 * PE_CMODE0 (0x41: blend enable bit 0, colour update bit 3, alpha update bit 4, destination factor bits 5-7, source
 * factor bits 8-10, subtract bit 11) and GEN_MODE (0x00: cull mode bits 14-15). Draws are batched into one submit
 * until a readback or explicit sync. Arena blocks grow on demand and are reused after the submit fence signals.
 *
 * Per-game gpu.gc_resident (off by default): Vulkan 1.2 and Linux GPU-resident EFB copies with a typed front end.
 * RELIFT_GC_DUMP=<dir>:<N>[,<N>...] writes VI frame at field N (raw mode: display copy N) to <dir>/gc-frame-<N>.png.
 *
 * Every call may come from any thread; calls are serialized inside.
 */
#ifndef RELIFT_GC_GXVK_H
#define RELIFT_GC_GXVK_H

#include "gc.h"
#include "rlfl.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief The EFB's size in pixels. */
#define RL_GXVK_EFB_W 640
#define RL_GXVK_EFB_H 528

/** @brief The renderer; opaque. */
typedef struct rl_gxvk rl_gxvk;
struct rl_wstamp;

/** @brief Attach guest RAM and optional cached-window stamps. Use the same memory as rlfl_new. With stamps,
 * one thread owns both renderer and RAM: a direct access can finish a pending texture copy. Keep the mapping and
 * stamps alive until detaching or destroying the renderer. Untracked RAM is written synchronously. */
void rl_gxvk_set_mem1(rl_gxvk *g, uint8_t *bytes, size_t size, struct rl_wstamp *stamps);

/** @brief Attach Wii MEM2 (physical RL_GC_MEM2_PHYS) so copies and the scanout can use it; it is written
 * synchronously, never stamped. Pass NULL to detach. */
void rl_gxvk_set_mem2(rl_gxvk *g, uint8_t *bytes, size_t size);

/** @brief Access one CPU EFB word using the current BP PE_CONTROL, including changes since the last draw. */
uint32_t rl_gxvk_efb(rl_gxvk *g, uint32_t zcontrol, const rl_gc_efb *op);

/**
 * @brief Registers what the renderer needs of the core's Vulkan device (Vulkan 1.1 for the flipped viewport, a
 * graphics queue). Call once at startup, before anything asks for the device (rl_vkdev); calling it later aborts
 * (vkdev.h). Calling it twice is harmless.
 */
void rl_gxvk_require(void);
void rl_gxvk_require_for(bool gamecube);

/** @brief A renderer on the core's device, with the EFB zeroed (colour and depth words). NULL without a device. */
rl_gxvk *rl_gxvk_create(void);
rl_gxvk *rl_gxvk_create_for(bool gamecube);
/** @brief Waits for the GPU and frees everything. NULL is fine. */
void rl_gxvk_destroy(rl_gxvk *g);

/** @brief Submit and wait for preceding draws and clears before signalling a PE event. */
bool rl_gxvk_sync(rl_gxvk *g);
/** @brief Fills s with the renderer's draw and copy callbacks (user = g); PE callbacks are left NULL for the machine. */
void rl_gxvk_sink(rl_gxvk *g, rlfl_sink *s);
/** Optional typed sink. The owner installs it on one matching front end and
 * unregisters it before renderer teardown. Rebind MEM1/2 on every binding change. */
rlfl_texture_views_v1 rl_gxvk_views(rl_gxvk *g);
#if defined(__linux__)
/** Optional bridge for a typed renderer. One renderer, one front end, one
 * owner thread. Install outside rlfl_write after attaching RAM and stamps.
 * Only certify deferred_only if every rejected draw can write RAM solely by
 * resolving this renderer's existing deferred snapshots. In particular, no
 * synchronous copies, foreign writes, RAM replacement or MEM2 stores. Use
 * false if unsure. The provider retains responsibility for token validity,
 * image retirement and preflight; this bridge never invents a resident hit.
 * Returns -1 without changing the binding if typed views are unavailable. */
int rl_gxvk_bind_views(rl_gxvk *g, rlfl *fl, const rlfl_texture_views_v1 *views, bool deferred_only);
#endif
/** Enable automatic Linux I8, IA8, RGB565, RGB5A3 and RGBA8 copies at full or half size (zero epoch disables).
 * Call after binding both RAM and provider; either memory setter disables it. */
void rl_gxvk_copy_epoch(rl_gxvk *g, uint64_t epoch);
/** Publish a complete tight MEM1 RGB565 view and its exact preconverted RGBA8
 * pixels (4 * width * height). Caller certifies copy eligibility and current
 * frontend epoch. Pixels are copied before return. False leaves no live token. */
bool rl_gxvk_publish(rl_gxvk *g, const rlfl_view_key_v1 *key, const uint8_t *rgba);
/** @brief The sink's draw callback (user is the rl_gxvk). */
void rl_gxvk_draw(void *user, const rlfl_draw *d);
/** @brief Update the EFB access format even when no triangle survived setup. */
void rl_gxvk_empty(void *user, uint32_t gen_mode, uint32_t pe_control);
/** @brief The sink's copy callback (user is the rl_gxvk). */
void rl_gxvk_copy(void *user, const rlfl_copy *c);
/** @brief Select pre-conversion EFB captures instead of VI fields for renderer comparisons. */
void rl_gxvk_raw_capture(rl_gxvk *g, bool enable);
/** @brief Weave VI-selected fields from MEM1 at byte pitch; odd is zero for progressive. */
void rl_gxvk_scanout(void *user, uint64_t field, uint32_t addr, uint32_t odd, uint32_t width, uint32_t height, uint32_t stride);

/**
 * @brief Copies the last XFB frame (RGBA8, w * h * 4 bytes, top row first) into out when cap is big enough, and
 * gives its size and frame number. Returns the frame number, 0 when there has been no frame yet or cap is too small
 * (w and h are still set).
 */
uint64_t rl_gxvk_frame(rl_gxvk *g, uint8_t *out, size_t cap, uint32_t *w, uint32_t *h);
/** @brief Writes the last XFB frame to path as an RGB PNG; false when there is none or the write failed. */
bool rl_gxvk_frame_png(rl_gxvk *g, const char *path);
struct rl_gc;
void rl_gxvk_set_display_machine(rl_gxvk *g, const struct rl_gc *m);
uint64_t rl_gxvk_frame_shown(rl_gxvk *g, uint8_t *out, size_t cap, uint32_t *w, uint32_t *h,
                             uint32_t *sw, uint32_t *sh);

/**
 * @brief Finishes every pending draw and reads EFB rectangle x, y, w, h (clamped to the EFB) as RGBA8 into out (w * h
 * * 4 bytes, in the pixel format of the last draw or copy); depth, when not NULL, gets the same rectangle's 24-bit
 * depth over 2^24 - 1. False on a GPU error.
 */
bool rl_gxvk_read_efb(rl_gxvk *g, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t *out, float *depth);

/** @brief PE feedback SSBO (binding 11). Updates are queued in draw order; the first read retires outstanding work. */
#define RL_GXVK_FEEDBACK_WORDS 16u
void rl_gxvk_feedback_write(rl_gxvk *g, uint32_t first, const uint32_t *words, uint32_t count);
uint32_t rl_gxvk_feedback_read(rl_gxvk *g, uint32_t index);
/** @brief The machine's PE feedback read callback (user is the rl_gxvk). */
uint16_t rl_gxvk_pe_read(void *user, uint32_t offset);

/** @brief How the fragment programs reach the EFB (rlfl_pe), chosen when the device was made; the front end makes its
 *  programs for it (rlfl_set_pe). */
uint32_t rl_gxvk_pe(const rl_gxvk *g);

/** @brief Counters for tests and logs; barriers counts the ordered access's waits between triangles. */
typedef struct rl_gxvk_stats {
    uint64_t draws, dropped, pipelines, textures, submits, barriers;
    /* Register blocks written to the GPU's buffer: a draw with the last draw's registers reuses them. */
    uint64_t regs_uploads;
} rl_gxvk_stats;
void rl_gxvk_get_stats(rl_gxvk *g, rl_gxvk_stats *s);

#endif
