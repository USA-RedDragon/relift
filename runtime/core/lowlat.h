/**
 * @file lowlat.h
 * @brief Low latency for the window's presents (the video.low_latency setting): NVIDIA Reflex through
 * VK_NV_low_latency2 and AMD Anti-Lag through VK_AMD_anti_lag, where the GPU's driver has the extension.
 *
 * With it on, the presenter marks each present for the driver and, with Reflex, sleeps until the driver says the next
 * frame's work should start; Anti-Lag is told where each frame's input stage and present are. Both pace the
 * presenter's thread, which is the end of the frame's chain, not the game's input reads: how much a game gains
 * depends on how far ahead of the presenter it runs. Private to the core.
 */
#ifndef RELIFT_CORE_LOWLAT_H
#define RELIFT_CORE_LOWLAT_H

#include "vkdev.h"

#include <stdbool.h>
#include <stdint.h>

/** @brief The setting: off or on. */
#define RL_LOWLAT_KEY "video.low_latency"

/** @brief What drives the low latency. */
typedef enum rl_lowlat_kind { RL_LOWLAT_OFF, RL_LOWLAT_REFLEX, RL_LOWLAT_ANTILAG } rl_lowlat_kind;

/** @brief The kind a GPU gets: off when the setting is off, Reflex where the NVIDIA extension is there, Anti-Lag where AMD's is, else off. */
rl_lowlat_kind rl_lowlat_pick(bool on, bool has_nv, bool has_amd);

/** @brief The name of a kind, for the log. */
const char *rl_lowlat_name(rl_lowlat_kind k);

/** @brief Before vkCreateDevice: asks for the extension (and Anti-Lag's feature) the setting and the GPU allow. */
void rl_lowlat_build(const rlvk_dev *d, rl_vkdev_build *b);

/** @brief After the device exists: looks the entry points up and logs what runs. */
void rl_lowlat_start(const rlvk_dev *d);

/** @brief The kind running. */
rl_lowlat_kind rl_lowlat_active(void);

/** @brief A struct for the swapchain's pNext (NULL when the kind needs none). */
const void *rl_lowlat_swapchain_chain(void);

/** @brief After a swapchain was made: puts it in the low latency mode. */
void rl_lowlat_swapchain_made(const rlvk_dev *d, rlvk_handle swapchain);

/** @brief Whether presents must carry a present id (Reflex's markers name presents by it). */
bool rl_lowlat_wants_present_id(void);

/** @brief Just before the present of frame id is queued. */
void rl_lowlat_present_begin(const rlvk_dev *d, rlvk_handle swapchain, uint64_t id);

/** @brief Just after it was queued: ends the marker and, with Reflex, sleeps until the next frame's work should start. */
void rl_lowlat_present_end(const rlvk_dev *d, rlvk_handle swapchain, uint64_t id);

#endif
