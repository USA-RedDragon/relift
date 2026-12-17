/**
 * @file nvn_capture.h
 * @brief Captures at submit (nvn_capture.c): guest memory as it was at each take, for a replay that runs later.
 */
#ifndef RELIFT_NVN_CAPTURE_H
#define RELIFT_NVN_CAPTURE_H

#include "nvn_watch.h"
#include "nvn_vm.h"

#include <stdbool.h>
#include <stddef.h>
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
/** @brief A replay read site's name: file:line and what it reads, for RELIFT_NVN_READ_STATS. */
#define NVN_RD_SITE(what) __FILE_NAME__ ":" NVN_RD_STR(__LINE__) " " what
#define NVN_RD_STR2(x) #x
#define NVN_RD_STR(x) NVN_RD_STR2(x)
/** @brief Only a disposable range installs a read guard. A rejected read fails the range;
 * it must replay on the owner, never wait, speculate or publish a result from live bytes. */
extern _Thread_local bool (*nvn_range_read_guard)(uint64_t guest, uint64_t size);
static inline bool nvn_worker_read(uint64_t guest, uint64_t size)
{
    return __builtin_expect(nvn_range_read_guard == NULL, 1) || nvn_range_read_guard(guest, size);
}

/** @brief RELIFT_NVN_READ_STATS as read (-1 before the first read: nvn_rd_note reads it). */
extern int nvn_rd_stats_flag;
/** @brief Counts the read of n bytes at guest by the replay on this thread at site (RELIFT_NVN_READ_STATS). */
void nvn_rd_note(const char *site, const uint8_t *mem, uint64_t guest, uint64_t n);
/**
 * @brief Every CPU read the replay makes of guest memory goes through here: the n bytes at guest of mem, as the
 * replay on this thread must read them (today live: mem + guest). site is NVN_RD_SITE(what) (nvn_rd).
 */
static inline const uint8_t *nvn_rd_at(const char *site, const uint8_t *mem, uint64_t guest, uint64_t n)
{
    /* Workers must preflight bulk reads before allocating or mutating anything. Also check at
     * the actual access: e.g. an earlier draw of a multidraw can add a write after preflight. */
    if (!nvn_worker_read(guest, n))
        return NULL;
    if (__builtin_expect(nvn_rd_stats_flag != 0, 0))
        nvn_rd_note(site, mem, guest, n);
    return mem + guest;
}
#define nvn_rd(what, mem, guest, n) nvn_rd_at(NVN_RD_SITE(what), mem, guest, n)
/** @brief A read through a helper that takes the memory base itself (program code): counted like nvn_rd. */
#define nvn_rd_seen(what, mem, guest, n) ((void)nvn_rd(what, mem, guest, n))
/** @brief Logs the per-present replay read lines (RELIFT_NVN_READ_STATS). */
void nvn_rd_report(double frames);
/**
 * @brief The counts of site (an NVN_RD_SITE string) since the start: reads, bytes, reads of a page written after their
 * take, of them those whose bytes at the take a kept capture holds and those late, reads of untracked pages, reads by
 * inline replay, and kept reads whose bytes at the take differ from live; false when never seen.
 */
bool nvn_rd_site_counts(const char *site, uint64_t out[8]);
/** @brief Sets RELIFT_NVN_READ_STATS as if read from the environment (1 on, 0 off), for tests. */
void nvn_rd_stats_force(int on);

/** @brief Late page reads, bytes copied, takes and nanoseconds spent taking, since the start. */
void nvn_capture_stats(uint64_t *late, uint64_t *bytes, uint64_t *takes, uint64_t *ns);
/** @brief Logs the per-present capture line. */
void nvn_capture_report(double frames);

/**
 * @brief RELIFT_NVN_REPLAY_WRITES=1 (off by default), with RELIFT_NVN_CAPTURE on and no memory mirrors: the replay's
 * own CPU writes into guest memory go through nvn_replay_write and keep captures exact (see nvn_replay_writev_at).
 */
bool nvn_replay_writes_on(void);
/** @brief Sets RELIFT_NVN_REPLAY_WRITES as if read from the environment (-1: read it again), for tests. */
void nvn_replay_writes_force(int on);
/** @brief Where in the replay a write into guest memory is made, for its per-present count. */
typedef enum nvn_rw_site {
    NVN_RW_REPORT,     /**< a counter report written at its place in the stream (nvn_counters_report) */
    NVN_RW_REPORT_GPU, /**< a counter report written by its batch's completion */
    NVN_RW_XFB,        /**< a transform feedback control word (stride, byte counts) */
    NVN_RW_XFB_DATA,   /**< transform feedback records packed on the CPU */
    NVN_RW_COPY,       /**< nvnCommandBufferCopyBufferToBuffer on the CPU */
    NVN_RW_FILL,       /**< nvnCommandBufferClearBuffer on the CPU */
    NVN_RW_UNIFORM,    /**< nvnCommandBufferUpdateUniformBuffer on the CPU */
    NVN_RW_READBACK,   /**< nvnCommandBufferCopyTextureToBuffer by readback */
    NVN_RW_SCRATCH,    /**< a driver getter's arguments on the stack */
    NVN_RW_SITES
} nvn_rw_site;
/**
 * @brief The replay's write of take take (0: now, the newest take) into guest memory mem: segs, in ascending address
 * order without overlap, as the console's GPU or driver writes them at that point of the command stream.
 *
 * Stream order: the write comes after the guest bytes of take k (k = take, or the newest take for 0) and before every
 * command after it, so every replay of a take at or after k reads it, and the guest's own bytes stay as each take
 * holds them on the rest of the page. Under the capture lock (no take, read or other replay write runs between):
 * 1. the bytes go into live memory by nvn_track_write: an armed tracked page is opened, written and armed again, so
 *    the guest's next write to it still faults and lands in the next capture, and the page is not marked written
 *    by the guest (a replay of k reads it live). A guest write that ran without a fault while the page was open is
 *    found by comparison and dirties the page, so the next take copies it: a copy too many is exact, a write lost
 *    is not;
 * 2. the same bytes go into the copies a later reader of P would take instead of live: every kept capture after k
 *    holding P (taken before this write, so without it), and the newest at or before k holding P (what a replay of
 *    k reads when P was written since). Older captures are only read by replays of takes before k, which ran.
 * Not exact, and counted: a replay of a take before k reading after this write (writes out of take order, counted
 * when a write's take is older than an earlier one's); a reader of P for whom no capture kept holds P reads live,
 * counted late by the reader as before. Bytes the guest also wrote since take k (counted by page) end as this write
 * left them, as with a console GPU writing them after the guest; inline replay wrote them before the guest.
 * Off (or captures off, or mirrors on), segs are copied directly into the checked guest view.
 */
void nvn_replay_writev_at(nvn_rw_site site, uint64_t take, nvn_guest_view view, const nvn_rw_seg *segs, uint32_t nsegs);
/** @brief nvn_replay_writev_at of n bytes from src (which may be guest memory, even overlapping) at guest addr, by the
 * replay on this thread (nvn_capture_replay_take). */
void nvn_replay_write(nvn_rw_site site, nvn_guest_view view, uint64_t addr, const void *src, uint64_t n);
/** @brief nvn_replay_write of n bytes at addr filled with the little-endian 32-bit value repeated from byte 0. */
void nvn_replay_fill32(nvn_rw_site site, nvn_guest_view view, uint64_t addr, uint32_t value, uint64_t n);
/** @brief Replay writes since the start: writes, bytes, pages written armed, pages written as they were, pages raced
 * by a guest write in the window, capture pages patched, pages the guest also wrote since the take, out of order. */
void nvn_replay_write_stats(uint64_t out[8]);
/** @brief Replay writes and bytes since the start made by site. */
void nvn_replay_write_site_stats(nvn_rw_site site, uint64_t *writes, uint64_t *bytes);

#endif