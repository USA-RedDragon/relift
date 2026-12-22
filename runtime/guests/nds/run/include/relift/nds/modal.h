/** @file relift/nds/modal.h
 * @brief Synchronous dual-screen display for DS mod hooks.
 */
#ifndef RELIFT_NDS_MODAL_H
#define RELIFT_NDS_MODAL_H

#include <relift/abi_core.h>
#include "../../../../nds_input.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Draw into 256 x 384 contiguous RGB666 pixels (top above bottom,
 * red in bits 0..5). The buffer starts black and persists between calls.
 * held includes the entry press. Return true to present and continue, false
 * to drain the closing input and resume. Neither pointer may be retained.
 */
typedef bool (*rl_nds_modal_callback)(void *userdata, uint32_t *pixels, const rl_nds_input *held);

/** @brief From a synchronous guest hook, including ARM9 entry, suspend both
 * CPUs until the callback finishes. Do not nest calls. Skipped without a
 * window or input script. Guest frames are frozen: script presses and
 * releases in presents (e.g. p1+p3:p1.x). Headless runs exit with
 * RL_EXIT_SOFTWARE if 3600 polls elapse without completion and release.
 */
RL_RUNTIME_API void rl_nds_modal_run(rl_nds_modal_callback callback, void *userdata);

#ifdef __cplusplus
}
#endif

#endif
