/** @file hollywood.h
 * @brief Broadway/IOS mailbox. Callbacks run on the machine thread.
 */
#ifndef RELIFT_HOLLYWOOD_H
#define RELIFT_HOLLYWOOD_H

#include "gc.h"

/** @brief X1 automatically raises the Y2 acknowledgement before request.
 * Poll runs on time advances and after the CPU consumes a reply. */
void rl_gc_ipc_bind(rl_gc *m, void *user, void (*request)(void *, uint32_t), void (*poll)(void *));
/** @brief Deliver Y1; false while the previous reply is still pending. */
bool rl_gc_ipc_reply(rl_gc *m, uint32_t physical);
/** @brief Checked span of either RAM bank, physical or either BAT view. */
uint8_t *rl_gc_ram(rl_gc *m, uint32_t addr, size_t size);

#endif
