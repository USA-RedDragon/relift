/**
 * @file gx2_gpu.h
 * @brief The Wii U GPU side's draws (gx2_vk.c): one GX2 draw, with the register state it was recorded with, run on
 * the host's Vulkan device into the guest's colour and depth buffers.
 */
#ifndef RELIFT_WIIU_GX2_GPU_H
#define RELIFT_WIIU_GX2_GPU_H

#include <relift/screens.h>

#include <stddef.h>
#include <stdint.h>

/** @brief Words of the context register range 0x28000..0x28FFF. */
#define RL_GX2_CTX_WORDS 0x400u
/** @brief A stage's constant file: 256 four-word constants. */
#define RL_GX2_CONST_WORDS 0x400u
/** @brief Attribute buffers of the vertex shader, and words of each fetch resource. */
#define RL_GX2_ATTRIB_BUFFERS 16u
#define RL_GX2_RES_WORDS 7u

/** @brief A draw as GX2 recorded it: what the command processor would hold when it runs the draw packet. */
typedef struct rl_wiiu_draw {
    /** @brief Context registers 0x28000..0x28FFF. */
    uint32_t ctx[RL_GX2_CTX_WORDS];
    /** @brief SQ_ALU_CONSTANT of the pixel stage (0..255) and the vertex stage (256..511). */
    uint32_t ps_consts[RL_GX2_CONST_WORDS], vs_consts[RL_GX2_CONST_WORDS];
    /** @brief The vertex shader's attribute buffer resources (SQ_VTX_CONSTANT words 0..6 of resource 320 + i). */
    uint32_t attrib[RL_GX2_ATTRIB_BUFFERS][RL_GX2_RES_WORDS];
    /** @brief SQ_VTX_BASE_VTX_LOC and SQ_VTX_START_INST_LOC. */
    uint32_t base_vertex, start_instance;
    /** @brief VGT_PRIMITIVE_TYPE, the vertex or index count, the instances. */
    uint32_t prim, count, instances;
    /** @brief The indices of an indexed draw as numbers (count of them), or NULL for an auto-index draw. */
    uint32_t *indices;
} rl_wiiu_draw;

/** @brief Registers what the draws need of the host device; before the first use of the device (GX2Init). */
void rl_wiiu_gpu_require(void);
/** @brief Runs one draw on guest memory mem; 0, or -1 with the reason in why. */
int rl_wiiu_gpu_draw(const rl_wiiu_draw *d, uint8_t *mem, char *why, size_t n);

rl_screens_pen rl_wiiu_gx2_touch(rl_window *window, const rl_input_snapshot *snapshot);

/** @brief Snapshots a resident linear render target into one of the GX2 scan slots (3 per screen). */
bool rl_wiiu_gpu_scan_copy(unsigned slot, uint32_t addr, uint32_t pitch, uint32_t height, uint32_t tile,
                            uint32_t width, uint32_t lines);
/** @brief Downloads a resident scan snapshot to packed RGB888 for a CPU-only output. */
bool rl_wiiu_gpu_scan_rgb(unsigned slot, uint8_t *rgb, uint32_t width, uint32_t height);
/** @brief Retires resident source images that a CPU write may have changed. */
void rl_wiiu_gpu_written(uint32_t addr, uint32_t bytes);
/** @brief Composes scan slots (negative means a guest-memory RGB frame) into a shared presenter GPU slot. */
void rl_wiiu_gpu_present(struct rl_present *p, const rl_screens_picture *plan, const int slots[RL_SCREENS],
                          const rl_screens_frame frames[RL_SCREENS]);
/** @brief Frees the private scanout images before the device and window go away. */
void rl_wiiu_gpu_scan_reset(void);

#endif
