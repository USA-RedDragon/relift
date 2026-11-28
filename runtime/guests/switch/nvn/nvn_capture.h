/**
 * @file nvn_capture.h
 * @brief Captures at submit (nvn_capture.c): guest memory as it was at each take, for a replay that runs later.
 */
#ifndef RELIFT_NVN_CAPTURE_H
#define RELIFT_NVN_CAPTURE_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Captures kept: a replay may run this many takes behind the guest and still read exact bytes. */
#define NVN_CAPTURE_KEEP 32u

/** @brief RELIFT_NVN_CAPTURE=1: pools are tracked and every submit and CPU event signal takes a capture. */
bool nvn_capture_on(void);
/** @brief Sets RELIFT_NVN_CAPTURE as if read from the environment (1 on, 0 off), for tests. */
void nvn_capture_force(int on);
/** @brief Starts a new take and returns its number (from 1); its capture starts empty. */
uint64_t nvn_capture_begin(void);
/** @brief Copies guest [addr, addr + size) of mem into take's capture; false when take is not kept or out of memory. */
bool nvn_capture_add(uint64_t take, const uint8_t *mem, uint64_t addr, uint64_t size);
/**
 * @brief A take at this moment: the pages the tracker has dirty are copied into a new capture and armed again. Returns
 * its number, 0 when captures are off.
 */
uint64_t nvn_capture_take(const uint8_t *mem);
/**
 * @brief A FlushMappedRange's take: a take as nvn_capture_take, unless RELIFT_NVN_CAPTURE_AT_FLUSH=0 (then 0, and the
 * flush is only counted): a replay reads at its submit's take, which already holds every write before the submit.
 */
uint64_t nvn_capture_take_flush(const uint8_t *mem);
/** @brief Sets RELIFT_NVN_CAPTURE_AT_FLUSH as if read from the environment, for tests. */
void nvn_capture_at_flush_force(int on);
/** @brief The number of the last take (0: none). */
uint64_t nvn_capture_last(void);
/**
 * @brief Copies n bytes at guest into dst as memory was at take (see the file comment of nvn_capture.c for the rule);
 * a page whose bytes at take no capture kept is read live and counted late.
 */
void nvn_capture_read(uint64_t take, const uint8_t *mem, uint64_t guest, void *dst, uint64_t n);
/** @brief Sets the take the replay on this thread reads as (0: live) and frees its scratch for reuse. */
void nvn_capture_replay_begin(uint64_t take);
/** @brief The take the replay on this thread reads as (0: live). */
uint64_t nvn_capture_replay_take(void);
/**
 * @brief The n guest bytes at guest as the replay on this thread must read them: mem + guest when it reads live or
 * no page of the range was written since its take, else a copy as at its take in the thread's scratch (valid until
 * the next nvn_capture_replay_begin).
 */
const uint8_t *nvn_capture_view(const uint8_t *mem, uint64_t guest, uint64_t n);
/** @brief Replaces the tracker's "written since the last take" query (NULL restores it), for tests. */
void nvn_capture_written_hook(bool (*fn)(uint64_t a));
/** @brief Late page reads, bytes copied, takes and nanoseconds spent taking, since the start. */
void nvn_capture_stats(uint64_t *late, uint64_t *bytes, uint64_t *takes, uint64_t *ns);
/** @brief Logs the per-present capture line. */
void nvn_capture_report(double frames);

#endif
