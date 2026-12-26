/**
 * @file display.h
 * @brief The PSP's LCD and its controller (display.c, ctrl.c): sceDisplay's
 * framebuffer, latched at each vertical blank of the 59.94 Hz refresh the
 * kernel's virtual clock drives, and the picture handed to relift's window
 * (or a sink, headless); sceCtrl's samples, taken from the `psp` native
 * ports at each vertical blank or each sampling cycle.
 *
 * Facts: pspsdk's pspdisplay.h and pspctrl.h (BSD) and the results the
 * pspautotests display and ctrl tests recorded on a PSP.
 */
#ifndef RELIFT_PSP_DISPLAY_H
#define RELIFT_PSP_DISPLAY_H

#include "psp_int.h"

struct rl_window;

/** @brief The LCD's width. */
#define RL_PSP_LCD_W 480u
/** @brief The LCD's height. */
#define RL_PSP_LCD_H 272u

/** @brief Receives the picture (RGB888, rows top down) each vertical blank that shows a new frame. */
typedef void rl_psp_frame_fn(void *user, const uint8_t *rgb, uint32_t width, uint32_t height, uint64_t vcount);

/** @brief Presents the LCD in w at each vertical blank (NULL: headless). */
RL_RUNTIME_API void rl_psp_set_window(rl_psp *m, struct rl_window *w);
/** @brief Sets the sink that gets each new picture (NULL for none). */
RL_RUNTIME_API void rl_psp_set_frame_sink(rl_psp *m, rl_psp_frame_fn *fn, void *user);
/** @brief The LCD as it shows now, RGB888 (RL_PSP_LCD_W x RL_PSP_LCD_H x 3 bytes). */
RL_RUNTIME_API void rl_psp_display_picture(rl_psp *m, uint8_t *rgb);

/** @brief Serves a sceDisplay function; returns false when id is not one. */
bool rl_psp_display_hle(rl_psp *m, rl_ctx *c, uint32_t id, int *rc);
/** @brief Serves a sceCtrl function; returns false when id is not one. */
bool rl_psp_ctrl_hle(rl_psp *m, rl_ctx *c, uint32_t id, int *rc);
/** @brief Runs the vertical blanks that virtual time has passed: latches, controller samples, the input script's frame and the picture. */
void rl_psp_display_sync(rl_psp *m);
/** @brief The virtual time (microseconds) of the next vertical blank's start. */
uint64_t rl_psp_display_next_vblank(rl_psp *m);
/** @brief The virtual time of the next vertical blank interrupt to run, UINT64_MAX when no sub-interrupt handler is enabled. */
uint64_t rl_psp_display_intr_at(rl_psp *m);
/** @brief Runs the vertical blank interrupt's enabled sub-interrupt handlers when a blank started since they last ran. */
void rl_psp_display_intr(rl_psp *m);
/** @brief The controller's sample at a vertical blank that started at virtual time us. */
void rl_psp_ctrl_vblank(rl_psp *m, uint64_t us);

#endif
