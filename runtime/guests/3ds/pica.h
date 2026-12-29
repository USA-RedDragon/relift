/**
 * @file pica.h
 * @brief The PICA200's 3D pipeline on the host (pica.c): each command list gsp::Gpu's ProcessCommandList submits goes
 * to the command processor of gpus/picac (rlpc.h), and each draw it hands back is drawn with Vulkan on the core's
 * device (vkdev.h) into images that stand for the render targets in guest memory.
 *
 * A list runs to its end before the hook returns (the GSP then queues P3D): each render target a list draws to is
 * read from guest memory at its first draw and written back, in its tiled format, when the list ends, so a memory
 * fill, display transfer, texture copy or CPU access after the list sees what was drawn.
 *
 * The command processor is a Rust static library that the program links; the runtime reaches it through the table
 * ctr_pica_bind installs (bind/rlpc.c, compiled into the program with rlpc.h), so a runtime without it still links
 * and records command lists only.
 */
#ifndef RELIFT_3DS_PICA_H
#define RELIFT_3DS_PICA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct rlpc;
struct rlpc_sink;
struct rlpc_draw;

/** @brief The command processor's entry points (rlpc.h). */
typedef struct ctr_pica_api {
    uint32_t (*abi)(void);
    struct rlpc *(*create)(const uint8_t *(*read)(void *, uint32_t, uint32_t), void *read_user,
                           const struct rlpc_sink *sink);
    void (*destroy)(struct rlpc *g);
    void (*run)(struct rlpc *g, const uint32_t *words, size_t n);
    int (*color_to_rgba)(uint32_t fmt, uint32_t w, uint32_t h, const uint8_t *src, uint8_t *rgba);
    int (*rgba_to_color)(uint32_t fmt, uint32_t w, uint32_t h, const uint8_t *rgba, uint8_t *dst);
    int (*depth_to_float)(uint32_t fmt, uint32_t w, uint32_t h, const uint8_t *src, float *depth, uint8_t *stencil);
    int (*float_to_depth)(uint32_t fmt, uint32_t w, uint32_t h, const float *depth, const uint8_t *stencil,
                          uint8_t *dst);
    uint32_t (*format_bytes)(uint32_t fmt, uint32_t is_depth);
    uint32_t (*host_formats)(uint32_t fmt, uint32_t is_depth, uint32_t *out, uint32_t max);
    uint32_t (*host_bytes)(uint32_t vk_format);
    int (*color_to_host)(uint32_t fmt, uint32_t vk_format, uint32_t w, uint32_t h, uint32_t block32,
                         const uint8_t *src, uint8_t *dst);
    int (*host_to_color)(uint32_t fmt, uint32_t vk_format, uint32_t w, uint32_t h, uint32_t block32,
                         const uint8_t *src, uint8_t *dst);
    int (*depth_to_host)(uint32_t fmt, uint32_t vk_format, uint32_t w, uint32_t h, uint32_t block32,
                         const uint8_t *src, uint8_t *depth,
                         uint8_t *stencil);
    int (*host_to_depth)(uint32_t fmt, uint32_t vk_format, uint32_t w, uint32_t h, uint32_t block32,
                         const uint8_t *depth, const uint8_t *stencil, uint8_t *dst);
} ctr_pica_api;

/** @brief Installs the command processor (before rl_3ds_main). */
void ctr_pica_bind(const ctr_pica_api *api);
/** @brief Whether a command processor is installed. */
bool ctr_pica_bound(void);
/** @brief Registers what the renderer needs of the core's Vulkan device; call before the device is made. */
void ctr_pica_require(void);
/** @brief Sets gsp::Gpu's command-list hook to the processor (after ctr_gsp_init). */
void ctr_pica_start(void);
/** @brief Waits for the GPU and frees everything. */
void ctr_pica_stop(void);

/** @brief Counters for tests and logs. */
typedef struct ctr_pica_stats {
    uint64_t lists, draws, triangles, stops, pipelines, textures, writebacks, geometry;
} ctr_pica_stats;
void ctr_pica_get_stats(ctr_pica_stats *s);

#endif
