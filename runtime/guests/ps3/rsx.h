/**
 * @file rsx.h
 * @brief The RSX of the PlayStation 3 guest (ps3-guest.md section 6): local memory in the guest window, the IO map of
 * main memory, the control register block the program writes PUT into, a puller thread that runs the GCM command
 * buffer from GET to PUT (rsx.c), the cellGcmSys and video-out HLE over it (gcm.c), and the sys_rsx system calls.
 *
 * Surfaces are drawn on the CPU in this stage: a clear fills the linear colour and depth targets in guest memory, and
 * a flip converts the display buffer to RGB888 for the presenter and the frame hook. Every draw, vertex program upload
 * and fragment program address lands in a named hook of rsx.c (rsx_draw, rsx_vp_upload, rsx_fp_address), where the
 * NV40 shader translator and Vulkan surfaces attach later; a draw stops the run with a named report until then.
 */
#ifndef RELIFT_PS3_RSX_H
#define RELIFT_PS3_RSX_H

#include "ps3.h"

struct rl_window;

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief RSX local memory in the guest window, as on the console (psdevwiki, ps3-guest.md section 9). */
#define RL_PS3_RSX_LOCAL_BASE 0xC0000000u
/** @brief The size of RSX local memory: 256 MiB. */
#define RL_PS3_RSX_LOCAL_SIZE 0x10000000u
/**
 * @brief The layout of the runtime's RSX block, after the import window and reserved like it (not a console range): the control
 * register at +0, the firmware's gcmContextData at +0x100, the buffer-full callback's descriptor at +0x200 and its code
 * address at +0x208, the labels (RL_PS3_RSX_LABELS) at +0x1000. RL_PS3_RSX_BASE and RL_PS3_RSX_SIZE (ps3.h) place it.
 * This first word is the control register: put, get and ref, 32 bits each (PSL1GHT gcmControlRegister).
 */
#define RL_PS3_RSX_CTRL (RL_PS3_RSX_BASE + 0x0u)
/** @brief The gcmContextData _cellGcmInitBody gives the program. */
#define RL_PS3_RSX_CONTEXT (RL_PS3_RSX_BASE + 0x100u)
/** @brief The descriptor of the firmware's buffer-full callback (gcmContextData.callback). */
#define RL_PS3_RSX_CALLBACK_DESC (RL_PS3_RSX_BASE + 0x200u)
/** @brief The code address of that descriptor: the miss hook answers it with rl_ps3_rsx_callback. */
#define RL_PS3_RSX_CALLBACK_CODE (RL_PS3_RSX_BASE + 0x208u)
/** @brief The 256 labels of 16 bytes each (cellGcmGetLabelAddress, the semaphore methods). */
#define RL_PS3_RSX_LABELS (RL_PS3_RSX_BASE + 0x1000u)
/** @brief The offset in IO space where the command buffer starts after _cellGcmInitBody (PSL1GHT librsx's init state offset). */
#define RL_PS3_RSX_FIFO_START 0x1000u
/** @brief SURFACE_FORMAT (0x0208) after a context reset: colour format 1 (X1R5G5B5), depth Z16, linear, centred
 * (the reset value RPCS3's rsx_methods.cpp gives the register; a fact only). The surface clip resets to 0x0, so
 * until a program sets a surface its clears and draws touch no pixel. */
#define RL_PS3_RSX_RT_FORMAT_RESET 0x121u
/** @brief SURFACE_PITCH_A (0x020c) after a context reset (the same source as RL_PS3_RSX_RT_FORMAT_RESET). */
#define RL_PS3_RSX_PITCH_RESET 0x40u
/**
 * @brief The method field relift's cellGcmSys HLE writes for a flip, its data the display buffer id: subchannel 7
 * (bits 13 to 15) method 0x920, a subchannel no PSL1GHT librsx command uses. The encoding is the runtime's own.
 */
#define RL_PS3_RSX_FLIP_METHOD 0xE920u

/** @brief CELL_GCM_ERROR_FAILURE (PSL1GHT gcm_sys.h). */
#define RL_PS3_GCM_FAILURE 0x802100FFu
/** @brief CELL_GCM_ERROR_INVALID_VALUE. */
#define RL_PS3_GCM_INVALID_VALUE 0x80210002u

/** @brief A finished frame: display buffer id, the flip's number from 1, and width by height RGB888 pixels. */
typedef void rl_ps3_frame_fn(void *user, uint32_t buffer, uint32_t flip, const uint8_t *rgb, uint32_t width,
                             uint32_t height);

/** @brief Sets the function each flip hands its frame to (NULL removes it); tests capture frames through it. */
void rl_ps3_rsx_set_frame_hook(rl_ps3_frame_fn *fn, void *user);
/** @brief Sets the window flips present to (NULL for none: a headless run). */
void rl_ps3_rsx_set_window(struct rl_window *w);
/** @brief Stops the puller and forgets the RSX state (a new process). */
void rl_ps3_rsx_reset(void);
/**
 * @brief Maps local memory, the IO map's first range [ea, ea + io_size) at IO offset 0, the control register and the
 * labels, and starts the puller with GET and PUT at put. False when it cannot.
 */
bool rl_ps3_rsx_init(uint32_t ea, uint32_t io_size, uint32_t put);
/** @brief Whether the RSX is up (rl_ps3_rsx_init succeeded). */
bool rl_ps3_rsx_up(void);
/** @brief Maps [ea, ea + size) of main memory to IO space, 1 MiB pages, at the first free offset; gives the offset. */
bool rl_ps3_rsx_map_main(uint32_t ea, uint32_t size, uint32_t *offset);
/** @brief Maps [ea, ea + size) of main memory at IO offset io; false when a page is taken or out of range. */
bool rl_ps3_rsx_map_io(uint32_t io, uint32_t ea, uint32_t size);
/** @brief Unmaps the IO pages of [io, io + size). */
void rl_ps3_rsx_unmap_io(uint32_t io, uint32_t size);
/** @brief The offset of a guest address: local memory's own offset or its IO offset; false when neither. */
bool rl_ps3_rsx_offset(uint32_t ea, uint32_t *offset);
/** @brief The guest address of an IO offset; false when unmapped. */
bool rl_ps3_rsx_io_address(uint32_t io, uint32_t *ea);
/** @brief Records display buffer id (0 to 7): its local memory offset, pitch and size. */
bool rl_ps3_rsx_display_buffer(uint32_t id, uint32_t offset, uint32_t pitch, uint32_t width, uint32_t height);
/** @brief The flip status cellGcmGetFlipStatus gives: 0 once a flip ran since cellGcmResetFlipStatus. */
uint32_t rl_ps3_rsx_flip_status(void);
/** @brief cellGcmResetFlipStatus. */
void rl_ps3_rsx_reset_flip_status(void);
/** @brief The flips run so far. */
uint32_t rl_ps3_rsx_flips(void);
/** @brief Records the guest flip handler descriptor (0 for none): a flip stops with a named report while one is set. */
void rl_ps3_rsx_set_flip_handler(uint32_t desc);
/** @brief Records the guest vertical blank handler descriptor (0 for none), with the same stop as the flip handler. */
void rl_ps3_rsx_set_vblank_handler(uint32_t desc);
/**
 * @brief The firmware's buffer-full callback (gcm.c; r3 the gcmContextData, r4 the words wanted): writes a jump to the start
 * of the command buffer, hands it to the puller, waits until the puller has run it and starts over. Gives 0.
 */
uint64_t rl_ps3_rsx_callback(rl_ctx *c);
/** @brief The wrap of the command buffer ctx: a jump to its start, PUT there, and a wait until GET reaches it. */
bool rl_ps3_rsx_wrap(uint32_t ctx);
/** @brief Writes one method and its data into the guest command buffer ctx (gcmContextData*), wrapping when full. */
bool rl_ps3_rsx_emit(uint32_t ctx, uint32_t method, uint32_t data);
/** @brief The sys_rsx system calls 668 to 677 (gcm.c): false for another n, else the value for r3 in *ret. */
bool rl_ps3_rsx_call(rl_ctx *c, uint64_t n, uint64_t *ret);
/** @brief Whether the puller stopped the run with a named report. */
bool rl_ps3_rsx_stopped(void);

/**
 * @brief One draw as the puller hands it to the Vulkan backend (rsx_vk.c) when BEGIN_END closes a primitive: the
 * NV4097 method values (reg, indexed by method / 4) and which were ever written, the 512 vertex program upload slots
 * (four words each), the 468 vertex constants, the immediate 4F attribute values, the primitive (BEGIN_END's value)
 * and the vertex indices its batches gave, plus the words of an inline array when the draw is one.
 */
typedef struct rl_ps3_draw {
    const uint32_t *reg;
    const uint8_t *written;
    const uint32_t *vp_slots;
    const float (*vp_consts)[4];
    const float (*attr)[4];
    uint32_t prim;
    const uint32_t *indices;
    uint32_t count;
    const uint32_t *inline_words;
    uint32_t ninline;
} rl_ps3_draw;

/** @brief Asks the core for the Vulkan device features the RSX backend draws with (before the device is made). */
void rl_ps3_rsx_vk_require(void);
/** @brief Runs one draw on the host's Vulkan device; 0, or -1 with the named reason in why. */
int rl_ps3_rsx_vk_draw(const rl_ps3_draw *d, char *why, size_t n);
/** @brief The Vulkan depth format (a VkFormat value) of SURFACE_FORMAT fmt's zeta field: D16_UNORM for Z16 (1),
 * X8_D24_UNORM_PACK32 for Z24S8 (2), 0 (undefined) for any other. The pipeline and depth target caches key on it, so
 * a program that switches between them gets a fresh pipeline and target. */
uint32_t rl_ps3_rsx_vk_depth_format(uint32_t fmt);

/** @brief The cellGcmSys import an FNID names, or NULL (gcm.c). */
uint64_t (*rl_ps3_gcm_import(const char *library, uint32_t nid, const char **name))(rl_ctx *c);

#endif