/** @file ps4host.h
 *  @brief Synchronous Flipper sink and PS4 devices for the GameCube host.
 */
#ifndef RELIFT_PS4_HOST_H
#define RELIFT_PS4_HOST_H

#include "gc.h"
#include "rlfl.h"

_Noreturn void ps4_stop(int code);
void ps4_say(const char *fmt, ...);

/* The producer owns each packet until the callback returns. */
void ps4_gx_set_mem1(uint8_t *m, size_t n);
void ps4_gx_draw(const rlfl_draw *d);
void ps4_gx_copy(const rlfl_copy *c);
void ps4_gx_sync(void);
void ps4_gx_feedback(uint32_t reg, uint32_t v);
uint16_t ps4_gx_pe_read(uint32_t off);
uint32_t ps4_gx_efb(uint32_t zcontrol, const rl_gc_efb *op);
void ps4_gx_release(void);

void ps4_scanout(void *mem1, uint64_t field, uint32_t addr, uint32_t odd, uint32_t w, uint32_t h, uint32_t stride);
void ps4_video_close(void);
void ps4_input_close(void);

#endif
