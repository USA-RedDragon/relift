/**
 * @file nvn_watch.h
 * @brief Write tracking for the guest memory a texture was read from: the layer asks to be told when the guest (or
 * the runtime on its behalf) writes a range, instead of reading the range again every frame to compare.
 *
 * A watched range has its whole host pages made read-only; the first write to one faults into a fault hook, which
 * stamps the page, makes it writable again and lets the write run. The layer re-reads a range only when a page of it
 * was stamped after the watch began (or the guest map changed), and watches it again.
 */
#ifndef RELIFT_NVN_WATCH_H
#define RELIFT_NVN_WATCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief A watch on one range: the whole host pages inside it. Zeroed means not watching. */
typedef struct nvn_watch {
    bool on;
    /** @brief Started by nvn_watch_start_exact. */
    bool exact;
    /** @brief The guest range of the whole pages watched. */
    uint64_t addr, size;
    /** @brief The write stamp when the watch began, and the guest map generation through which its pages are known unmapped by no change (when it began, moved on by each check that finds no change). */
    uint64_t stamp, map_gen;
} nvn_watch;

/**
 * @brief Starts watching the whole host pages inside [addr, addr + size). Call it before reading the range, so a
 * write that lands after the read is seen. False (w left off) where tracking is unavailable (no fault handler, no
 * whole page in the range, pages that are not read-write). The pages' bytes before addr's page start and after the
 * last whole page are not watched (the caller compares those by their bytes: w->addr and w->size say what is).
 */
bool nvn_watch_start(nvn_watch *w, uint64_t addr, uint64_t size);
/**
 * @brief nvn_watch_start for a range whose guest CPU writes must each be seen (nvn_watch_cpu_after): its pages stay
 * armed when a fault on another page of their group opens the rest of the group, so each faults on its own first
 * write. The mark stays on the pages.
 */
bool nvn_watch_start_exact(nvn_watch *w, uint64_t addr, uint64_t size);
/**
 * @brief Opens every watched page of [addr, addr + size) for writing and stamps it as written, so the watches on it
 * read their ranges again. Importing the range into the host device as a buffer needs it: the host driver pins the
 * pages for writing and refuses a range with a read-only page.
 */
void nvn_watch_release(uint64_t addr, uint64_t size);
/**
 * @brief Notes that guest [addr, addr + size) is imported into the host device as host memory (on) or no longer is
 * (off). A watched page an import covers is never write protected: the host driver may check an imported range for
 * write access at every submission (amdgpu refuses one with a read-only page of a userptr buffer object, EPERM), so
 * its watches learn writes from the write marks that lifted stores and the runtime's writers set, taken before a watch
 * answers. Calls nest per page; a page whose last import goes is armed by fault again.
 */
void nvn_watch_import(uint64_t addr, uint64_t size, bool on);
/**
 * @brief For the layer's writes into guest memory (nvn_wrote): before (the marks of the guest's earlier stores taken as
 * the guest CPU's) and after the layer marks [addr, addr + size) (taken as the layer's, when nvn_watch_internal), so a
 * watch over an imported page tells the layer's write from the guest's as a fault would. Nothing without imports.
 */
void nvn_watch_wrote(uint64_t addr, uint64_t size, bool before);
/** @brief Imported host pages (nvn_watch_import), and watched ones found written from marks by the guest and by the layer. */
void nvn_watch_import_counts(uint64_t out[3]);
/**
 * @brief A point after which the replay may observe guest CPU writes made before it: a call the replay is handed
 * (nvn_async post or an inline pump) or a wait in the command stream. A watch's collection of imported pages' marks
 * (nvn_watch_stamp, nvn_watch_log_read) runs only once after each, not at every draw.
 */
void nvn_watch_guest_sync(void);
/** @brief Collections of every imported page's marks made for watches so far (tests). */
uint64_t nvn_watch_sync_harvests(void);
/** @brief Imported pages found in shared memory or within reach of a guest stack, where marks may miss writes (each logged as an error). */
uint64_t nvn_watch_import_unsafe(void);
/** @brief A number that changes whenever a watched page is written or the guest map changes. */
uint64_t nvn_watch_stamp(void);
/** @brief True when a watched page was written since the watch began, or the guest map changed. */
bool nvn_watch_changed(const nvn_watch *w);
/**
 * @brief True when the CPU wrote a watched page since the watch began (a fault or a release), or the guest map
 * changed; writes nvn_watch_touch recorded for the GPU do not count.
 */
bool nvn_watch_cpu_changed(const nvn_watch *w);
/** @brief nvn_watch_changed for the watched pages that [addr, addr + size) touches only. */
bool nvn_watch_changed_in(const nvn_watch *w, uint64_t addr, uint64_t size);
/**
 * @brief Marks the pages of [addr, addr + size) as written now, for a write that did not go through the CPU (the GPU
 * wrote the guest's bytes): a watch that covers one of them then reports a change.
 */
void nvn_watch_touch(uint64_t addr, uint64_t size);
/** @brief The current write stamp: a page stamped later than a value read now was written after this call. */
uint64_t nvn_watch_now(void);
/**
 * @brief Marks the calling thread as the layer's own (on) or not (off). A write that faults on a watched page counts as
 * the guest CPU's (nvn_watch_cpu_after) unless the thread that made it is marked: the layer marks itself while it holds
 * the NVN lock, where its write-backs and readbacks put bytes the GPU made into guest memory. Returns the mark before.
 */
bool nvn_watch_internal(bool on);
/**
 * @brief True when the guest CPU wrote [addr, addr + size) after the write stamp since: a write that faulted on a
 * watched page while it was armed, by a thread nvn_watch_internal does not mark. Only the page that faulted counts,
 * not the pages of its group the hook opened with it.
 *
 * A host page the range covers whole counts for any fault on it. A host page it covers in part (the first or last
 * page of an unaligned range, or the only page of a range under one page, which is every range under 16 KiB on an
 * Apple or Android host) counts only for a fault whose address lies inside the range, so a neighbour's write on the
 * same page never counts. A page cannot be watched below its own size, so two cases of a write into the range go
 * unseen there: a write that begins in the neighbour's bytes and runs into the range's (one block fill over both),
 * and a write after an earlier fault in the same arming interval opened the page. The page remembers its last 4 faults;
 * once all 4 are after since, older ones may be lost and the page counts.
 */
bool nvn_watch_cpu_after(uint64_t addr, uint64_t size, uint64_t since);
#if defined(RL_CHECKS)
bool nvn_watch_cpu_after_visits(uint64_t addr, uint64_t size, uint64_t since, uint64_t *visited);
#endif
/**
 * @brief True when the guest CPU faulted on any host page [addr, addr + size) touches, whole or in part, after the
 * write stamp since, wherever in the page the write was: the page was opened and an exactly watched range on it
 * must be armed again (nvn_watch_start_exact) before the next CPU write into it can be seen. nvn_watch_cpu_after is
 * the narrower question whether the bytes of the range were written.
 */
bool nvn_watch_cpu_opened_after(uint64_t addr, uint64_t size, uint64_t since);
/**
 * @brief Arms again every exactly watched page that a write not by the guest CPU opened by a fault: the layer's own
 * (a mirror readback, nvn_watch_internal) or, on a device that runs on the host CPU, the device's into imported guest
 * pages. Called after a readback and when a batch completes, so the next CPU write into the pages is seen. Returns at
 * once when no such fault happened, so a device that writes guest memory without faults pays nothing.
 */
void nvn_watch_rearm_layer_opened(void);
/**
 * @brief Says the host device runs on the host CPU (a software device such as lavapipe): a fault at code of the
 * device's libraries or at code compiled at run time is the device's write, not the guest CPU's. relift's own threads
 * that write guest memory for the game (services, file reads, audio, kernel copies) run loaded code and stay CPU
 * writes. Linux and Android only; elsewhere every host write stays a CPU write.
 */
void nvn_watch_device_runs_on_cpu(bool on);
/** @brief Reads the loaded objects again for the device's writes (a library loaded since); does nothing on a GPU device. */
void nvn_watch_objects(void);
/** @brief Protection calls nvn_watch_rearm_layer_opened has made so far, for tests. */
uint64_t nvn_watch_rearm_calls(void);
/** @brief The whole host pages inside [addr, addr + size), and how many of them nvn_watch_cpu_after counts as written. */
void nvn_watch_cpu_pages(uint64_t addr, uint64_t size, uint64_t since, uint64_t *pages, uint64_t *written);
/**
 * @brief The ranges written since *cursor (CPU faults, releases, GPU writes), up to max into out; moves *cursor on.
 * UINT32_MAX when some were lost (the log wrapped, more than max, or the guest map changed since *map_gen): the
 * reader must then treat every watch as possibly written. Start with *cursor and *map_gen 0.
 */
uint32_t nvn_watch_log_read(uint64_t *cursor, uint64_t *map_gen, uint64_t (*out)[2], uint32_t max);
/** @brief Number of faults the hook turned into stamps, and watches started, for the layer's stats. */
void nvn_watch_stats(uint64_t *faults, uint64_t *starts);
/** @brief Running counts: protection calls of the write tracking by the layer's threads, by guest threads, and faults. */
void nvn_watch_prot_counts(uint64_t out[3]);
bool nvn_watch_uffd_active(void);
void nvn_watch_uffd_stats(uint64_t out[3]);
void nvn_watch_scan(void);
void nvn_watch_report(char *out, size_t size, double frames);

/**
 * @brief Mirror tracking: the layer keeps a device copy of guest pages and needs the pages the guest wrote since it
 * last copied them. A tracked page starts dirty (and fresh, never copied); a write to a tracked page that the
 * collector has armed faults, dirties the page and opens its group. Adding a page twice keeps one mark, so callers
 * that overlap must re-add the ranges that stay when one goes.
 */
bool nvn_track_add(uint64_t addr, uint64_t size);
/**
 * @brief nvn_track_add for a capture's tracking, by write marks where the guest space keeps them (rl_dirty_on): the
 * pages are never armed for it; each collect first takes the marks of the tracked chunks (the lifted code's stores
 * and the runtime's writes, nvn_wrote for the layer's own) and dirties the pages written. A page already tracked by
 * faults (a mirror's, nvn_track_add) keeps faults. Exactly watched pages stay armed by the collect as before, so
 * nvn_watch_cpu_after sees each first CPU write; texture watches arm their own pages as before.
 */
bool nvn_track_add_marks(uint64_t addr, uint64_t size);
/**
 * @brief Pages nvn_track_add_marks kept on faults because they lie within RL_DIRTY_STACK_REACH of a guest stack
 * (hos_stack_spans), at the add or when a thread was made over them: lifted code sets no mark for a stack store.
 */
uint64_t nvn_track_stack_pages(void);
/** @brief For tests: 0 makes nvn_track_add_marks track by faults as nvn_track_add does; -1 back to the default. */
void nvn_track_marks_force(int on);
/** @brief Collects that took marks, and the tracked pages they found written: out[0], out[1]. */
void nvn_track_mark_stats(uint64_t out[2]);
/**
 * @brief The marks check (debug.check_marks): pages tracked by marks are armed too, and a write that faults on one and
 * whose page no collect from then on finds marked is logged once per site as an unmarked write. For tests: 1 or 0
 * turns it on or off whatever the setting says, -1 back to the setting.
 */
void nvn_track_check_force(int on);
/** @brief The marks check's counts: faults checked, unmarked writes found, faults not noted (its ring was full). */
void nvn_track_check_counts(uint64_t out[3]);
/** @brief Pages ever watched exactly (nvn_watch_start_exact), and how many of them are armed now. */
void nvn_watch_exact_pages(uint64_t *pages, uint64_t *armed);
/** @brief Stops tracking the whole host pages that [addr, addr + size) touches. */
void nvn_track_remove(uint64_t addr, uint64_t size);
/**
 * @brief Marks every tracked page of the range dirty (the guest map changed under it, or the layer wrote it); the
 * epoch moves only when the range holds a tracked page.
 */
void nvn_track_dirty_all(uint64_t addr, uint64_t size);
/** @brief A number that changes whenever a tracked page was dirtied: equal to an earlier value, nothing is dirty. */
uint64_t nvn_track_epoch(void);
/** @brief Whether the tracked page holding addr is dirty: written since the collector last took it. */
bool nvn_track_page_dirty(uint64_t addr);
/** @brief The write stamp now: a CPU write to a tracked page from here on gives the page a later CPU stamp. */
uint64_t nvn_track_stamp(void);
/**
 * @brief Whether the CPU wrote a host page that [addr, addr + size) touches after stamp (nvn_track_stamp): a fault, a
 * release or a write of the layer's own through nvn_track_write, not GPU writes nvn_watch_touch records.
 */
bool nvn_track_cpu_since(uint64_t addr, uint64_t size, uint64_t stamp);
/**
 * @brief Calls run for each run of dirty tracked pages (guest address and size on host page boundaries; fresh when
 * none of its pages was ever collected), after clearing their dirty marks and arming them, so a write after the call
 * dirties them again. The callback copies the bytes of the run.
 */
void nvn_track_collect(void (*run)(void *user, uint64_t addr, uint64_t size, bool fresh), void *user);
/**
 * @brief nvn_track_collect for capture take (from 1): each page collected records take as the last take that copied
 * it (nvn_track_since) before its dirty flag is cleared.
 */
void nvn_track_collect_at(uint64_t take, void (*run)(void *user, uint64_t addr, uint64_t size, bool fresh), void *user);
/**
 * @brief nvn_track_collect without taking the write marks first: pages tracked by marks are collected as the last
 * nvn_track_harvest (or a collect that took marks) found them written. For mirrors, whose marks are taken where the
 * console's driver would see the commands (a queue submit, a CPU event signal), not at every sync.
 */
void nvn_track_collect_taken(void (*run)(void *user, uint64_t addr, uint64_t size, bool fresh), void *user);
/** @brief Takes the write marks of the pages tracked by marks and dirties those written, as a collect first does. */
void nvn_track_harvest(void);
/** @brief Takes only the marks of pages overlapping [addr, addr + size) for a mirror read of live guest bytes. */
void nvn_track_harvest_range(uint64_t addr, uint64_t size);
/** @brief Whether nvn_track_add_marks tracks by marks now (the guest space keeps them and no test forced faults). */
bool nvn_track_marks_on(void);
/** @brief The bytes of the pages tracked for captures now (a walk of every page: for reports). */
uint64_t nvn_track_tracked_bytes(void);
/** @brief nvn_track_since: a page of the range was written after the take. */
#define NVN_SINCE_WRITTEN 1u
/** @brief nvn_track_since: a page of the range is not tracked, so whether it was written is not known. */
#define NVN_SINCE_UNTRACKED 2u
/**
 * @brief How the pages of guest [addr, addr + size) stand against capture take, without a lock: NVN_SINCE_WRITTEN
 * when one was written by the guest after the take (copied by a later take's collection, or dirty), with
 * NVN_SINCE_UNTRACKED when one is not tracked; 0 when every page is tracked and unwritten since. A page a collection
 * running now copies counts as written from before its dirty flag clears. Any thread.
 */
unsigned nvn_track_since(uint64_t addr, uint64_t size, uint64_t take);

/** @brief Bytes of a unit of a tracking shadow: the guest's 4 KiB page, whatever the host page is. */
#define NVN_SHADOW_UNIT 4096u
/** @brief A shadow unit's state: no copy, a copy being made (by the fault hook or its owner), a copy held. */
enum { NVN_SHADOW_NONE, NVN_SHADOW_BUSY, NVN_SHADOW_HELD };

/**
 * @brief A host copy of the bytes of tracked guest range [guest, guest + size) (guest on a NVN_SHADOW_UNIT boundary)
 * that its owner (a mirror, nvn_mirror.c) keeps equal to its device copy: bytes[off] for guest + off, state one
 * NVN_SHADOW_* per unit. The fault hook gives a unit with no copy its copy: when a fault opens a tracked page that is
 * armed (its bytes are then the ones its owner last uploaded, and no CPU write since landed), the hook claims each of
 * its units with no copy (NONE to BUSY), copies the page's bytes into bytes, adds the unit to held and makes it HELD,
 * before the page is dirtied and made writable, so the write that faulted, and every later one, lands after the copy.
 * A unit another thread is copying (BUSY) is waited for, so no thread's write lands on a page while its copy is made.
 * The hook runs in a signal handler and allocates nothing: bytes and state exist for the whole range when the shadow
 * is set; bytes is best reserved address space whose host pages the kernel backs on first touch.
 */
typedef struct nvn_track_shadow {
    uint64_t guest, size;
    uint8_t *bytes;
    uint8_t *state;
    /** @brief Bytes of the units held (NVN_SHADOW_UNIT each), counted by the hook and the owner. */
    uint64_t held;
    /**
     * @brief Per unit, nonzero while the owner has GPU bytes for it not yet in guest memory (NULL: never); the owner
     * sets it under the page's claim (nvn_track_pend_claim) and its landing clears it.
     */
    uint8_t *pend;
} nvn_track_shadow;

/**
 * @brief Why pending GPU bytes landed: a fault by a load, by a store, by an access the host did not name; a sync of
 * the layer's (a watch start or release, a write of the layer's, an explicit nvn_track_pend_land); a collect that
 * copies the page next (an upload or a take); a readback recorded over the unit; staging reuse; the owner going away;
 * a change of the guest map or of the host protection over the page that relift makes outside the tracker
 * (rl_vm_change_hook: a guest map, unmap or permission change, a kernel access, the code watch).
 */
enum {
    NVN_LAND_READ,
    NVN_LAND_WRITE,
    NVN_LAND_FAULT,
    NVN_LAND_SYNC,
    NVN_LAND_UPLOAD,
    NVN_LAND_RECORD,
    NVN_LAND_REUSE,
    NVN_LAND_FREE,
    NVN_LAND_MAP,
    NVN_LAND_CAUSES
};

/**
 * @brief The owner's landing of unit `unit` of shadow s: writes the unit's guest bytes at dst (the unit's bytes,
 * writable, wherever the page is while it lands) from its pending GPU bytes and clears s->pend[unit]; with dst NULL
 * the unit's guest page goes away (unmapped or mapped over), so the piece is dropped: nothing is written, the bytes
 * are counted as dropped. Runs in the fault hook (a signal handler) under the page's claim: signal safe, allocates
 * nothing, takes no lock.
 */
typedef void nvn_track_land_fn(nvn_track_shadow *s, uint64_t unit, const uint8_t *dst, int cause);
/**
 * @brief Sets the landing for pending pages (and reserves the scratch pages a landing moves a page to; on hosts
 * without mremap a page lands opened in place, counted by nvn_track_pend_inplace), and installs the guest space's
 * change hook (rl_vm_change_hook): before relift changes the map or the host protection of a pending page outside
 * the tracker, the page lands (NVN_LAND_MAP), or, when its host page goes away whole, its pieces are dropped. Called
 * again after the space is made anew (a boot), as the space forgets its hook.
 */
void nvn_track_pend_hook(nvn_track_land_fn *fn);
/**
 * @brief What the owner runs before each change of the guest map or of the host protection (rl_vm_change_hook), ahead
 * of the pending pages: the range and its content (RL_VM_KEEP or not). It must return at once when it has nothing
 * over the range, as the code watch's fault hook makes such changes too.
 */
typedef void nvn_track_change_fn(uint64_t addr, uint64_t size, int content);
/**
 * @brief Sets the owner's change function (nvn_track_change_fn) and installs the guest space's change hook, as
 * nvn_track_pend_hook does; called again after the space is made anew.
 */
void nvn_track_change_hook(nvn_track_change_fn *fn);
/**
 * @brief Changes of the map or of the host protection that met a pending page and left it pending: only when a test
 * forces it (nvn_track_pend_skip_force); each is a read that may see old bytes after the change.
 */
uint64_t nvn_track_pend_map_unlanded(void);
/**
 * @brief Takes the claim of the host page holding addr, waiting while another thread holds it; false when the page is
 * not tracked.
 */
bool nvn_track_pend_claim(uint64_t addr);
/** @brief Drops the claim nvn_track_pend_claim took; pend: the page now has a pending unit (F_PEND). */
void nvn_track_pend_release(uint64_t addr, bool pend);
/**
 * @brief Makes the pending pages of [addr, addr + size) no access, after every raise of tracked protection that may
 * have missed their F_PEND has ended: from then on any access to them faults and lands them. Not in a fault hook.
 */
void nvn_track_pend_protect(uint64_t addr, uint64_t size);
/** @brief Host protection changes nvn_track_pend_protect has made: one per run of adjacent pending pages. */
uint64_t nvn_track_pend_protects(void);
/** @brief In RELIFT_NVN_LAND_AT_INVALIDATE mode, leave pending pages readable until a guest invalidate or sync. */
bool nvn_mirror_land_at_invalidate(void);
/** @brief Records whether this mirror's pool needs no invalidate after a successful sync. */
void nvn_mirror_set_uncached(const void *buf, bool uncached);
/** @brief Lands pending pages belonging to CPU_UNCACHED mirrors in invalidate mode. */
void nvn_mirror_land_synced(void);
/** @brief In that mode, land pending mirror pages touched by a guest invalidate. */
void nvn_mirror_invalidate(uint64_t guest, uint64_t size);

/** @brief Lands every pending page that [addr, addr + size) touches, for cause (NVN_LAND_*). */
void nvn_track_pend_land(uint64_t addr, uint64_t size, int cause);
/**
 * @brief Writes the layer's bytes that the device already holds (a mirror readback's landing) into the guest page of
 * addr through fn (given addr's place in the page) without dirtying it, so no upload carries them back: an armed page
 * is moved aside under its claim (an access meanwhile faults and waits for the claim), written there and put back
 * armed, its watch stamp moved (the bytes changed) and its CPU stamp not. An open page (written since its upload) is
 * written in place and stays dirty. False, with nothing written, when the page is pending, read only to the guest or
 * cannot be moved aside (no mremap): the caller writes it in place and the write's fault dirties it.
 */
bool nvn_track_write_quiet(uint64_t addr, void (*fn)(const uint8_t *at, void *user), void *user);
/** @brief Pages or runs moved aside so far for the layer's writes and landings (each two remaps). */
uint64_t nvn_track_moves(void);
/**
 * @brief nvn_track_write_quiet for guest [addr, addr + size), within one chunk of tracked pages and 72 host pages:
 * fn is called for each run of pages armed alike with where the run's first byte (guest) is now and its
 * length; a run of armed pages is moved aside at once (two remaps and two protection changes for the run, not for
 * each page). False when a page is pending or read only to the guest (nothing written), or a page could not be moved
 * (the runs before it written): the caller writes the rest a page at a time.
 */
bool nvn_track_write_quiet_range(uint64_t addr, uint64_t size,
                                 void (*fn)(const uint8_t *dst, uint64_t guest, uint64_t n, void *user), void *user);
/** @brief Whether a page that [addr, addr + size) touches is pending. */
bool nvn_track_pend_any(uint64_t addr, uint64_t size);
/**
 * @brief The memory check's probe: of the pending pages not being landed (*pending of them), how many a read would
 * reach without a fault (process_vm_readv; 0 on hosts without it). Each is a read that would see old bytes.
 */
uint64_t nvn_track_pend_probe(uint64_t *pending);
/** @brief Pages landed opened in place (no scratch page to move them to), whose landing other threads could see. */
uint64_t nvn_track_pend_inplace(void);
/**
 * @brief For a test of the memory check: arm (at a collect) and a change of the map (rl_vm_change_hook) leave pending
 * pages pending, so the page is armed readable or gets the map's protection: the violations the check must count.
 * Off again with false.
 */
void nvn_track_pend_skip_force(bool on);
/** @brief Whether a tracked page that [addr, addr + size) touches is dirty since a stamp at or before stamp. */
bool nvn_track_dirty_before(uint64_t addr, uint64_t size, uint64_t stamp);

/**
 * @brief Gives the fault hook shadow s for the tracked pages of [addr, addr + size), or (s NULL) takes the shadows
 * of the range away, waiting for any copy a fault is making into them to end, so s can then be freed. False when s is
 * not on a unit boundary or memory for the slots is out (the hook then makes no copies).
 */
bool nvn_track_shadow_set(uint64_t addr, uint64_t size, nvn_track_shadow *s);
/** @brief Units the fault hook copied into shadows so far. */
uint64_t nvn_track_shadow_copies(void);

/**
 * @brief Turns the use counts on (RELIFT_NVN_POOL_USE): from now on each fault counts on its page, and each tracked
 * page a fault opens counts as opened. False where tracking is unavailable or memory is out.
 */
bool nvn_track_use_on(void);
/**
 * @brief Takes the use counts of the whole host pages that [addr, addr + size) touches and sets them to zero: faults
 * (CPU writes that faulted) and pages opened (tracked pages a fault made writable, by its group of pages unless
 * RELIFT_NVN_TRACK_PAGE: what a mirror then copies).
 */
void nvn_track_use_take(uint64_t addr, uint64_t size, uint64_t *faults, uint64_t *pages);
/**
 * @brief Arms the tracked pages of [addr, addr + size) that a write opened, keeping their dirty marks, so the next
 * write to them faults again. For tracking nobody collects (the use counts of an imported pool); a page whose fault
 * is still opening it when it is armed may stay open until it is collected.
 */
void nvn_track_rearm(uint64_t addr, uint64_t size);

/** @brief One piece of a write the layer makes into guest memory: n bytes from src to guest addr. */
typedef struct nvn_rw_seg {
    uint64_t addr, n;
    const uint8_t *src;
} nvn_rw_seg;

/** @brief What nvn_track_write did, by host page: written armed (opened, written and armed again), written as they
 * were (open, untracked or not writable to the guest), and armed pages a guest write met in the window (dirtied). */
typedef struct nvn_rw_count {
    uint64_t armed, plain, raced;
} nvn_rw_count;

/**
 * @brief Writes segs into guest memory mem (the space's base) without opening armed tracked pages to the guest. A
 * tracked page that is armed (read-only for its tracking) is, under the space's lock, copied aside, made writable,
 * written, made read-only again, then compared: a byte outside the segments that differs from the copy, or one inside
 * that differs from its source, is a guest write that ran in the window without faulting, so the page is dirtied
 * (the next collect copies it with that write). It is not dirtied otherwise: the write is the layer's, not the
 * guest's. Its stamps move, so texture watches over it see the change. Every other page (open, untracked, not
 * writable to the guest) is written as is. segs in ascending address
 * order without overlap are written a page at a time; any other order a segment at a time. Counts go to *out.
 */
#ifdef NVN_COMMIT_TRACK
void nvn_track_write(const nvn_rw_seg *segs, uint32_t nsegs, nvn_rw_count *out);
#endif
/** @brief A function nvn_track_write calls with each armed page while it is writable (NULL: none), for tests. */
void nvn_track_write_window_hook(void (*fn)(uint64_t page));
/** @brief Where nvn_track_fault_window_hook's function is called, all inside a protection group's hold but WAIT. */
enum {
    NVN_WINDOW_OPEN = 0,    /**< a fault, after its flags and before it opens its pages */
    NVN_WINDOW_WAIT = 1,    /**< a path found its group held by another thread and is about to wait for it */
    NVN_WINDOW_ARM = 2,     /**< a collector's rearm, after the pages are read only and before F_DIRTY is cleared */
    NVN_WINDOW_RELEASE = 3, /**< nvn_watch_release, after its flags and before it opens its pages */
};
/** @brief Test hook: called at each NVN_WINDOW_* point (NULL: none). */
void nvn_track_fault_window_hook(void (*fn)(int at));
/** @brief Times a path waited for a protection group another thread held. */
uint64_t nvn_track_prot_waits(void);

/**
 * @brief The guest write watch, a debug tool: RELIFT_GUEST_WRITE_WATCH=<addr>:<len>[,<addr>:<len>...] (hex with 0x,
 * or decimal; up to 8) names guest ranges, and every write the layer makes or lets the GPU make into it is logged with what makes it (what), the
 * bytes written and the host code that noted it: memory pools whose device buffer covers it (the GPU then writes the
 * guest's bytes in place), GPU batches that may write it, mirror readbacks and the layer's own CPU copies. A CPU
 * write by guest code is not one; a debugger's watchpoint (debug.gdb) catches those. Does nothing when unset. True
 * when [guest, guest + size) meets the watched range (logged for the first 2000 such writes).
 */
bool nvn_wwatch_note(uint64_t guest, uint64_t size, const char *what);
/** @brief Watches [addr, addr + len) instead of what RELIFT_GUEST_WRITE_WATCH names (len 0: nothing), and counts anew. */
void nvn_wwatch_set(uint64_t addr, uint64_t len);
/**
 * @brief Watches the ranges of a RELIFT_GUEST_WRITE_WATCH value instead of the current ones, as the first note does
 * with the variable (it runs inside that first note, so it must not wait on the watch's own one-time start). False,
 * with a warning and no watch, for a value that is not up to 8 comma separated <addr>:<len>.
 */
bool nvn_wwatch_parse(const char *value);
/** @brief Watches [addr, addr + len) as well (up to 8 ranges in all). */
void nvn_wwatch_add(uint64_t addr, uint64_t len);
/** @brief How many writes met the watched range since it was set. */
uint32_t nvn_wwatch_hits(void);
bool nvn_wwatch_active(void);

/** @brief Why texture watches answered changed since the last call: not on, mappings changed, a page written. */
void nvn_watch_why(uint64_t out[3]);

/**
 * @brief Whether any page of [addr, addr + size) is tracked for captures, without a lock: a page that becomes tracked
 * meanwhile is added dirty (nvn_track_add), so the next take copies it whatever was written before.
 */
bool nvn_track_any(uint64_t addr, uint64_t size);
/** @brief Sets RELIFT_NVN_TRACK_PAGE as if read from the environment (-1: read it again), for tests. */
void nvn_track_page_force(int on);
/** @brief A test's choice (-1: read it again). */
void nvn_watch_map_settle_force(int on);

/** @brief Mirror pages made dirty so far by cause: 0 mark take, 1 fault, 2 watch release, 3 stack added, 4 layer write, 5 replay write (a measurement). */
uint64_t nvn_track_dirty_cause(int i);

#endif
