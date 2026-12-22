/**
 * @file nvn_crumb.h
 * @brief GPU breadcrumbs: which draw or dispatch the device was in when it hung or was lost.
 *
 * A kernel dump of a hung GPU job cannot always name the draw (the command buffer's contents may be unreadable). So
 * each draw and dispatch the layer records is given a marker number, and a small host-visible buffer is written by
 * the GPU with the number of the last marker the front end started (top of pipe, before the draw) and the last it
 * finished (bottom of pipe, after it). The CPU keeps a ring of the last NVN_CRUMB_RING draws indexed by marker
 * number: program keys, pipeline, guest command-buffer address and draw parameters. On a lost device the two
 * numbers are read back and the draws between them are written into the stop report: the first not finished is
 * the one the device was running.
 *
 * Without VK_AMD_buffer_marker, VK_NV_device_diagnostic_checkpoints gives the same two numbers through one
 * checkpoint per draw; with neither, nothing is recorded.
 */
#ifndef NVN_CRUMB_H
#define NVN_CRUMB_H

#include "nvn_vk.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Draws kept, a power of two. */
#define NVN_CRUMB_RING 256u
/** @brief The most unfinished draws a report lists (the first not finished leads). */
#define NVN_CRUMB_REPORT 12u

/** @brief One recorded draw or dispatch. */
typedef struct {
    /** @brief Its marker number, from 1; 0 for a slot never used. */
    uint64_t marker;
    /** @brief The batch (submit sequence) it was recorded into. */
    uint64_t batch;
    /** @brief The guest command memory pool and start byte of the command set, and the command's index in it. */
    uint64_t cmd_pool, cmd_start;
    uint32_t cmd_pos;
    /** @brief 'd' a draw, 'c' a compute dispatch, 'm' a mesh draw. */
    char kind;
    /** @brief Its parameters and program keys (a dispatch has its program key in vs). */
    nvn_draw_crumb draw;
} nvn_crumb_entry;

typedef struct {
    /** @brief The marker number the next draw takes (the last one given is next - 1). */
    uint64_t next;
    nvn_crumb_entry entry[NVN_CRUMB_RING];
} nvn_crumb_ring;

/** @brief Starts the ring with markers at 1. */
void nvn_crumb_ring_init(nvn_crumb_ring *ring);
/** @brief Takes the next marker number for this draw and keeps it; returns the number. */
uint64_t nvn_crumb_push(nvn_crumb_ring *ring, const nvn_crumb_entry *e);
/**
 * @brief Writes the draws the device started and did not finish. started and finished are the 32-bit values the
 * device wrote (what is read back after the loss); the draw after finished is the first not finished. Empty text when
 * nothing was pending or nothing was recorded.
 */
void nvn_crumb_text(const nvn_crumb_ring *ring, uint32_t started, uint32_t finished, char *out, size_t cap);

/** @brief gpu.breadcrumbs mode (0 auto, 1 on, 2 off) and the host GPU's PCI vendor id: whether draws are marked. */
bool nvn_crumb_wanted(uint32_t mode, uint32_t vendor);
/** @brief Whether draws are being marked on the host device (a marker extension and the buffer exist). */
bool nvn_crumb_on(void);
/** @brief Whether draw markers are available and enabled by the current setting. */
bool nvn_crumb_active(void);
bool nvn_crumb_supported(void);
/** @brief Makes the marker buffer when the device has an extension for it (nvn_vk.c bring-up, once). */
void nvn_crumb_init(void);
/**
 * @brief Before a draw or dispatch is recorded: gives it a marker number, keeps its entry and writes the started
 * marker. Returns the number to hand nvn_crumb_after (0: markers are off).
 */
uint64_t nvn_crumb_before(const struct replay *r, char kind, const nvn_draw_crumb *draw);
/** @brief After that draw or dispatch is recorded: writes its finished marker (or checkpoint). */
void nvn_crumb_after(uint64_t marker);
/** @brief Reads what the device reached and writes the draws it did not finish, once a device is lost. */
void nvn_crumb_lost_text(char *out, size_t cap);

/** @brief Test: use a host array of two words as the marker buffer, with no device (0: back to the device's). */
void nvn_crumb_test_attach(volatile uint32_t *words);
/** @brief Test: turn the markers on or off whatever the environment says (-1: read it). */
void nvn_crumb_test_force(int on);
/** @brief Test: forget every draw kept. */
void nvn_crumb_test_reset(void);

#endif
