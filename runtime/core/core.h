/**
 * @file core.h
 * @brief Runtime core: logging, configuration, the guest and CPU descriptors,
 * guest memory, faults, host threads, the clock and dispatch.
 *
 * The core knows no guest OS and no guest CPU. A CPU layer (runtime/cpus/)
 * describes its context and code granule with an rl_cpu_desc; a guest layer
 * (runtime/guests/) describes its page size, address width and clock with an
 * rl_guest_desc and builds its OS model on top of these pieces. The core
 * includes no header of either, and runtime/charter checks that.
 */
#ifndef RELIFT_CORE_H
#define RELIFT_CORE_H

#include <relift/abi_core.h>
#include <relift/filesave.h>

#include <pthread.h>
#ifndef __wasm__
#include <setjmp.h>
#endif
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/** @brief Marks a function that logs with printf-style arguments. */
#define RL_PRINTF(f, a) __attribute__((format(printf, f, a)))

/** @brief Log levels. */
enum rl_log_level {
    /** @brief Debug detail, shown only with RELIFT_LOG=debug. */
    RL_LOG_DEBUG = 0,
    /** @brief Information. */
    RL_LOG_INFO = 1,
    /** @brief Something the guest did that the runtime does not handle fully. */
    RL_LOG_WARN = 2,
    /** @brief A failure. */
    RL_LOG_ERROR = 3
};

/** @brief Writes one log line to stderr with a level and a subsystem tag. */
RL_RUNTIME_API void rl_log(int level, const char *tag, const char *fmt, ...) RL_PRINTF(3, 4);
/** @brief The log's lock across a host fork of the process (enum rl_fork_step, declared with rl_vm_fork). */
RL_RUNTIME_API void rl_log_fork(int step);
/** @brief rl_log with a va_list. */
RL_RUNTIME_API void rl_vlog(int level, const char *tag, const char *fmt, va_list ap);

/**
 * @brief Returns true the first time it is called with a given key, false
 * afterwards. Used to report an unknown guest OS call or command once.
 */
RL_RUNTIME_API bool rl_once(uint64_t key);
/** @brief Forgets every key rl_once has seen (tests). */
RL_RUNTIME_API void rl_once_reset(void);

/**
 * @brief Reports a guest OS call, service or command the guest layer does not
 * implement: logs it as a warning the first time key is seen. Returns true
 * when RELIFT_STRICT is set, and the guest layer then stops the guest instead
 * of returning an error to it.
 */
RL_RUNTIME_API bool rl_report_unknown(uint64_t key, const char *tag, const char *fmt, ...) RL_PRINTF(3, 4);

/** @brief Runtime switches read from the environment at start-up. */
typedef struct rl_config {
    /** @brief RELIFT_STRICT: stop on an unknown guest OS call or command instead of returning an error (rl_report_unknown). */
    bool strict;
    /** @brief RELIFT_TRACE_OS: the guest layer logs every guest OS call and service request with its result and time. */
    bool trace_os;
    /** @brief RELIFT_LOG: lowest level printed (debug, info, warn, error). */
    int log_level;
    /** @brief RELIFT_HOST_PAGE: page size the memory manager assumes, at least the real one (16384 simulates Apple hosts). */
    uint32_t host_page;
    /** @brief RELIFT_ADDRESS_BITS: asks the guest layer for this address space width; 0 keeps the guest's own choice. The guest layer decides which widths it accepts. */
    uint32_t address_bits;
    /** @brief True once rl_config_load has run. */
    bool loaded;
} rl_config;

/** @brief The configuration, read once by rl_config_load and changeable by tests. */
RL_RUNTIME_API rl_config *rl_cfg(void);
/** @brief Reads the environment into rl_cfg(). Called by the runtime's init; tests may call it again. */
RL_RUNTIME_API void rl_config_load(void);

uint64_t rl_render_tuning_revision(void);
bool rl_render_tuning_apply(uint64_t revision, const char *lines);

/**
 * @brief What the guest layer tells the core about the guest platform, given
 * to rl_core_init.
 */
typedef struct rl_guest_desc {
    /** @brief Guest name for reports. */
    const char *name;
    /** @brief Guest page size in bytes: the granule of rl_vm_set, a power of two. */
    uint64_t page_size;
    /** @brief Widest guest address space the guest layer reserves, in bits (rl_vm_init refuses more). */
    uint32_t address_bits;
    /** @brief Numerator of the guest's clock rate in ticks per second (rl_ns_to_ticks). */
    uint64_t tick_hz;
    /**
     * @brief Whether the guest's lifted code sets write marks (RL_DIRTY_SHIFT in relift/abi_core.h): rl_vm_init then
     * reserves and opens the mark table below the space. The guest's build must emit the marks (the emitter's
     * write_marks) exactly when this is set: marks with no table write outside the reservation.
     */
    bool write_marks;
    /** @brief Denominator of tick_hz; zero means one for integral rates. */
    uint32_t tick_hz_denominator;
} rl_guest_desc;

/**
 * @brief What the CPU layer tells the core about its context and code, given
 * to rl_core_init. The core never reads a register; it allocates contexts of
 * ctx_size bytes and reaches its own fields at common_offset.
 */
typedef struct rl_cpu_desc {
    /** @brief CPU name for reports. */
    const char *name;
    /** @brief sizeof(rl_ctx) of this CPU layer; units must carry the same value. */
    uint32_t ctx_size;
    /** @brief Alignment of rl_ctx, a power of two at least sizeof(void *). */
    uint32_t ctx_align;
    /** @brief Offset of the rl_ctx_common block in rl_ctx, 8-byte aligned. */
    uint32_t common_offset;
    /** @brief log2 of the code granule: guest function entries are aligned to it, and the dispatch table has one slot per granule. */
    uint32_t code_shift;
    /** @brief True when guest data is big-endian (rl_guest_order16 and friends swap). */
    bool big_endian;
    /** @brief Offset of the rl_time clock in rl_ctx, 8-byte aligned, or 0 for a CPU without one (rl_sync, rl_io_read). */
    uint32_t time_offset;
    /** @brief Sets the CPU's initial state in a zeroed context (after the core filled its block), or NULL. */
    void (*ctx_init)(rl_ctx *c);
    /** @brief Called when a host thread binds a context (host CPU state that follows the guest's), or NULL. */
    void (*bind)(rl_ctx *c);
    /** @brief Writes a short register summary of c for crash reports into buf (NUL terminated), or NULL. */
    void (*describe)(const rl_ctx *c, char *buf, size_t n);
    /**
     * @brief Writes the whole register file of c for a stop report into buf,
     * one or more lines of `name value` pairs, each line ending in a newline
     * (NUL terminated), or NULL to use describe.
     */
    void (*regs)(const rl_ctx *c, char *buf, size_t n);
    /**
     * @brief The guest address of the computed call that missed, from the
     * architectural state the call left in c (the return address it set), or
     * NULL when the CPU cannot tell. Called only for a miss entered by a host
     * call from lifted code. Returns RL_SITE_NONE when unknown.
     */
    uint64_t (*call_site)(const rl_ctx *c);
    /**
     * @brief Optional: the function the runtime itself provides at guest address target (a kernel entry the
     * program has no code for), or NULL. rl_core_miss tries it for an entry that is not a call before it
     * reports missed code.
     */
    rl_fn (*miss_lookup)(rl_ctx *c, uint64_t target);
} rl_cpu_desc;

/**
 * @brief Sets the guest and CPU descriptors. The guest layer calls it before
 * it reserves guest memory or creates a thread. Returns 0, or -1 when a
 * descriptor is malformed. The descriptors must outlive the runtime.
 */
RL_RUNTIME_API int rl_core_init(const rl_guest_desc *guest, const rl_cpu_desc *cpu);
/** @brief The guest descriptor, NULL before rl_core_init. */
RL_RUNTIME_API const rl_guest_desc *rl_core_guest(void);
/** @brief The CPU descriptor rl_core_init set (CPU id 0), NULL before rl_core_init. */
RL_RUNTIME_API const rl_cpu_desc *rl_core_cpu(void);

/** @brief Most CPU descriptors one process has (rl_core_add_cpu). */
#define RL_CORE_MAX_CPUS 8u
/** @brief Most live contexts of the CPU descriptors after the first. */
#define RL_CORE_MAX_CONTEXTS 64u
/**
 * @brief Adds the descriptor of another CPU family, after rl_core_init (which
 * starts over with its own descriptor as id 0): a program whose guest has CPUs
 * of several families. Returns the new descriptor's id, from 1, or -1 when
 * the descriptor is malformed, rl_core_init has not run or RL_CORE_MAX_CPUS
 * is reached. The id names the family, not a CPU: the CPUs of one family
 * share it, and the scheduler's rl_sched_cpu is the handle of each CPU.
 */
RL_RUNTIME_API int rl_core_add_cpu(const rl_cpu_desc *cpu);
/** @brief The number of CPU descriptors, 0 before rl_core_init. */
RL_RUNTIME_API uint32_t rl_core_cpu_count(void);
/** @brief The descriptor of id, or NULL. */
RL_RUNTIME_API const rl_cpu_desc *rl_core_cpu_at(uint32_t id);
/** @brief The descriptor c was allocated for (rl_thread_alloc_cpu); id 0's for a context the core did not allocate. */
RL_RUNTIME_API const rl_cpu_desc *rl_ctx_cpu(const rl_ctx *c);
/** @brief The id of rl_ctx_cpu(c). */
RL_RUNTIME_API uint32_t rl_ctx_cpu_id(const rl_ctx *c);
/** @brief Records that c belongs to descriptor id (nothing for id 0). Returns 0, or -1 when RL_CORE_MAX_CONTEXTS are live. */
RL_RUNTIME_API int rl_core_own_ctx(rl_ctx *c, uint32_t id);
/** @brief Forgets c's record of rl_core_own_ctx. */
RL_RUNTIME_API void rl_core_disown_ctx(rl_ctx *c);

/** @brief A dispatch table of one CPU family's own (rl_cpu_table_build), for rl_dispatch_own. */
typedef struct rl_cpu_table {
    /** @brief One slot per code granule from lo, NULL where no function starts. */
    rl_fn *table;
    /** @brief The guest address of slot 0. */
    uint64_t lo;
    /** @brief Slots. */
    uint64_t count;
} rl_cpu_table;
/**
 * @brief Builds the dispatch table of the units of descriptor id's family:
 * each unit must carry RL_ABI_VERSION and that descriptor's ctx_size, and its
 * entries its code granule, else the table is refused. RL_FN_RANGE entries
 * fill their empty slots; an RL_FN_OVERRIDE entry replaces its slot. Returns 0
 * (an empty table for no entries), or -1 with *out zeroed.
 */
RL_RUNTIME_API int rl_cpu_table_build(uint32_t id, const rl_unit *const *units, uint32_t count, rl_cpu_table *out);
/** @brief Frees a table of rl_cpu_table_build and zeroes it. */
RL_RUNTIME_API void rl_cpu_table_free(rl_cpu_table *t);
/** @brief The core's block of a context. */
RL_RUNTIME_API rl_ctx_common *rl_common(rl_ctx *c);
/** @brief The clock of a context (rl_cpu_desc.time_offset), or NULL when the CPU has none. */
RL_RUNTIME_API rl_time *rl_ctx_time(rl_ctx *c);

/**
 * @brief What rl_preempt runs: the guest layer's scheduler, at a preemption
 * point whose clock budget another host thread ended (docs/abi.md section
 * 14.1). The guest registers are in the lifted code's locals, not in c, so
 * the hook must neither read nor write them; it may block, and it clears
 * the budget before it returns.
 */
typedef void rl_preempt_hook(rl_ctx *c);
/** @brief Sets the preemption hook; without one rl_preempt only clears the budget. */
RL_RUNTIME_API void rl_set_preempt_hook(rl_preempt_hook *hook);
/** @brief Ends the budget of c's clock from any host thread, so c's thread runs the preemption hook at its next preemption point. */
RL_RUNTIME_API void rl_preempt_request(rl_ctx *c);
/** @brief Called by rl_preempt_request after it ends c's budget, for a CPU layer whose code checks no budget. */
typedef void rl_preempt_kick(rl_ctx *c);
/** @brief Sets the kick rl_preempt_request calls (native execution sends the running host thread a signal). */
RL_RUNTIME_API void rl_set_preempt_kick(rl_preempt_kick *kick);
/** @brief Gives c's clock a budget that does not run out: no preemption pending. */
RL_RUNTIME_API void rl_preempt_clear(rl_ctx *c);

/** @brief Converts a 16-bit value between guest and host byte order (the CPU descriptor's big_endian). */
RL_RUNTIME_API uint16_t rl_guest_order16(uint16_t v);
/** @brief Converts a 32-bit value between guest and host byte order. */
RL_RUNTIME_API uint32_t rl_guest_order32(uint32_t v);
/** @brief Converts a 64-bit value between guest and host byte order. */
RL_RUNTIME_API uint64_t rl_guest_order64(uint64_t v);

/** @brief Host monotonic clock in nanoseconds. */
RL_RUNTIME_API uint64_t rl_clock_ns(void);
/** @brief A clock in nanoseconds that the guest layer gives the guest instead of the host's. */
typedef uint64_t rl_guest_clock_fn(void);
/** @brief Sets the guest's clock (NULL: the host's, rl_clock_ns), which rl_guest_clock_ns and the CPU's counter read. */
RL_RUNTIME_API void rl_set_guest_clock(rl_guest_clock_fn *fn);
/** @brief The guest's clock in nanoseconds: the one set with rl_set_guest_clock, else rl_clock_ns. */
RL_RUNTIME_API uint64_t rl_guest_clock_ns(void);

/** @brief Sets the frame clock for mods. Zero restores the guest clock. */
RL_RUNTIME_API void rl_set_frame_time_ns(uint64_t ns);
/** @brief Converts nanoseconds to guest clock ticks (rl_guest_desc.tick_hz). */
RL_RUNTIME_API uint64_t rl_ns_to_ticks(uint64_t ns);
/** @brief Converts guest clock ticks to nanoseconds. */
RL_RUNTIME_API uint64_t rl_ticks_to_ns(uint64_t ticks);
/** @brief Real host page size from the OS. */
RL_RUNTIME_API uint32_t rl_os_page_size(void);
/** @brief The host's online processors, at least 1. */
RL_RUNTIME_API uint32_t rl_os_cpu_count(void);
/**
 * @brief The path of the running program's executable, with '/' separators, written to buf (n bytes). Returns false
 * when the OS does not say or buf is too small.
 */
RL_RUNTIME_API bool rl_exe_path(char *buf, size_t n);
/**
 * @brief The folder of the running program's executable, with '/' separators and no trailing separator, written to
 * buf (n bytes). Returns false when the OS does not say or buf is too small.
 */
RL_RUNTIME_API bool rl_exe_dir(char *buf, size_t n);
/**
 * @brief A path that runs or reads the running program's own executable, written to buf (n bytes): on Linux and
 * Android /proc/self/exe, which still opens the program's file after it was replaced or deleted (an update while
 * running), where rl_exe_path then names "<path> (deleted)"; elsewhere rl_exe_path. For exec and for reading the
 * program's bytes, not for finding files beside it (rl_exe_dir).
 */
RL_RUNTIME_API bool rl_exe_self(char *buf, size_t n);

/** @brief A host's way to read a file the program ships inside its package (an Android APK's assets). */
typedef void *(*rl_asset_loader)(const char *name, size_t *len);
/** @brief Sets the loader rl_asset_load falls back to; NULL removes it. */
RL_RUNTIME_API void rl_set_asset_loader(rl_asset_loader fn);
/**
 * @brief Reads a file the program ships, by its path under the package's data folder (`fonts/4.ttf`, '/' separators).
 * Looks in `<exe dir>/<name>` (the build folder, an iOS bundle, a Windows folder), `<exe dir>/../share/relift/<name>`
 * (an AppImage's usr/bin), `<exe dir>/../Resources/<name>` (a macOS bundle's Contents/MacOS), then the host's asset
 * loader. Returns the bytes in a malloc'd block (free it) with *len set, or NULL when no place has the file.
 */
RL_RUNTIME_API void *rl_asset_load(const char *name, size_t *len);
/** @brief Lists the filesystem paths rl_asset_load searches, excluding any platform loader. */
RL_RUNTIME_API void rl_asset_paths(const char *name, char *list, size_t size);
/** @brief The process's memory: the physical footprint on Apple hosts, the resident set on Linux and Android, private bytes on Windows; 0 when unknown. */
RL_RUNTIME_API uint64_t rl_os_memory_bytes(void);

/**
 * @brief Guest page permission bits: the core's own encoding, not any guest
 * OS's. The bit positions are chosen to match no guest encoding, so a guest
 * layer that forgets to translate its own permission values fails its tests.
 */
enum rl_vm_perm {
    /** @brief No access. */
    RL_VM_NONE = 0,
    /** @brief Readable. */
    RL_VM_R = 1u << 8,
    /** @brief Writable; the host page is made readable too. */
    RL_VM_W = 1u << 9,
    /** @brief Executable; recorded for the guest only, never given to host memory (code is lifted). */
    RL_VM_X = 1u << 10,
    /** @brief Readable and writable. */
    RL_VM_RW = RL_VM_R | RL_VM_W,
    /** @brief Readable and executable. */
    RL_VM_RX = RL_VM_R | RL_VM_X
};

/** @brief What an rl_vm_set does to the contents of the pages. */
enum rl_vm_content {
    /** @brief Keep the bytes (permission or state change). */
    RL_VM_KEEP = 0,
    /** @brief The pages become newly mapped: they read as zero. */
    RL_VM_FRESH = 1,
    /** @brief The pages become unmapped: the bytes are dropped and the host memory released where possible. */
    RL_VM_DISCARD = 2
};

/**
 * @brief A host user's hook around each change of the host mapping or protection of guest pages that relift makes
 * outside the user's own calls (rl_vm_set, rl_vm_map_shm, rl_vm_map_fd, rl_vm_host_reapply, a kernel access,
 * rl_vm_resolve): for a user that keeps guest bytes elsewhere and hides the pages until it puts them back, which the
 * change would otherwise expose or take away. Not called for rl_vm_host_access or rl_vm_host_watch (the user's own).
 */
typedef struct rl_vm_change_hook {
    /**
     * @brief Called before the change over guest [addr, addr + size) (any alignment), with content RL_VM_KEEP when the
     * bytes stay and RL_VM_FRESH or RL_VM_DISCARD when the host pages the range covers whole lose them. Fault-hook
     * safe: rl_vm_host_reapply calls it from the code watch's fault hook.
     */
    void (*begin)(uint64_t addr, uint64_t size, int content);
    /** @brief Called once after each begin, when the change is done. Fault-hook safe. */
    void (*end)(void);
} rl_vm_change_hook;

/** @brief One block of the guest address map: a range with one permission and one guest-defined tag. */
typedef struct rl_vm_block {
    /** @brief First guest address. */
    uint64_t addr;
    /** @brief Size in bytes, a multiple of the guest page. */
    uint64_t size;
    /** @brief Opaque to the core: the guest layer's own state for the block (its memory state and attributes). */
    uint64_t tag;
    /** @brief enum rl_vm_perm. */
    uint32_t perm;
    /** @brief Nonzero for a linked executable file mapping. */
    uint32_t linked_exec;
} rl_vm_block;

/**
 * @brief The guest address space: one PROT_NONE host reservation plus the
 * exact guest map at the guest page size.
 *
 * Host protection follows docs/abi.md section 2: a host page gets the union
 * of the permissions of the guest pages in it.
 *
 * Any thread may call the functions below: the map is read and changed under
 * the space's lock, so a reader on another thread (a service writing guest
 * memory with rl_vm_kernel_write while the guest changes its map) never sees
 * a map half way through a change.
 */
/** @brief Map changes whose ranges an rl_vm keeps. */
#define RL_VM_CHANGES 64

/** @brief One change of the guest map: the map_gen it made and its range. */
typedef struct rl_vm_change {
    /** @brief map_gen after the change. */
    uint64_t gen;
    /** @brief First guest address changed. */
    uint64_t addr;
    /** @brief Bytes changed. */
    uint64_t size;
} rl_vm_change;

typedef struct rl_vm {
    /** @brief Guest address 0 in host memory: the `mem` lifted code gets. */
    uint8_t *base;
    /** @brief Guest address space size in bytes (2^bits). */
    uint64_t size;
    /** @brief Start of the host mapping including the low guard. */
    uint8_t *map_start;
    /** @brief Length of the host mapping including both guards. */
    uint64_t map_len;
    /** @brief Host page size the manager works in: real or simulated, raised to the guest page when that is larger. */
    uint64_t host_page;
    /** @brief Guest page size (rl_guest_desc.page_size). */
    uint64_t guest_page;
    /** @brief The write mark of guest page 0 (base - RL_DIRTY_OFF), or NULL when the guest declares no marks. */
    uint8_t *dirty;
    /** @brief Sorted, coalesced blocks covering [0, size). */
    rl_vm_block *blocks;
    /** @brief Number of blocks in use. */
    uint32_t count;
    /** @brief Allocated block slots. */
    uint32_t cap;
    /** @brief Number of host mprotect calls made (tests read it). */
    uint64_t protect_calls;
    /** @brief Counts changes of the guest map (rl_vm_set, rl_vm_map_shm): a host protection made before a change may be gone after it. */
    uint64_t map_gen;
    /** @brief The ranges of the last RL_VM_CHANGES map changes, by map_gen, for rl_vm_changed_since. */
    rl_vm_change changes[RL_VM_CHANGES];
    /**
     * @brief Held while the map is read or changed, and through a kernel access's unprotect, copy and protect again.
     * Recursive: a kernel copy that faults on a watched page runs the fault hooks, which read the map, on its thread.
     */
    pthread_mutex_t lock;
    /**
     * @brief Called with the range before rl_vm_set discards guest pages (RL_VM_DISCARD, keep false) or takes write
     * access from them keeping their bytes (RL_VM_KEEP without RL_VM_W, keep true), before the map lock is taken: for
     * a host user holding the pages (a device import pins them, and a fresh page under it would go unseen; the guest
     * gives pages it takes write access from to another user, as transfer memory). NULL for none.
     */
    void (*release_hook)(uint64_t addr, uint64_t size, bool keep);
    /**
     * @brief Whether a live host-pointer device import covers a page of guest [addr, addr + size). Such pages keep
     * host read and write access whatever the guest's permission, until rl_vm_host_reapply after the import ends: a
     * host driver may check every page of an import for write access at each submission (amdgpu refuses it, EPERM,
     * when one is not). Called with the map lock held, so it takes no lock. NULL for none.
     */
    bool (*host_import_hook)(uint64_t addr, uint64_t size);
    /** @brief Called around each change of the host mapping or protection (rl_vm_change_hook); NULL for none. */
    const rl_vm_change_hook *change_hook;
    /**
     * @brief The address table (rl_vm_slots_init), NULL for a flat space. A guest whose addresses do not fit one host
     * reservation (the x86_64 Mac guest: its shared cache at 0x7ff8... and commpage at 0x7fffffe00000) sees its
     * address space in slots of 2^RL_SLOT_SHIFT bytes; slot[i] is the compact slot the space holds guest slot i in,
     * or 0, the guard slot that is never mapped. Every rl_vm_* call takes guest addresses and the space works on
     * compact ones (rl_vm_in); lifted code reaches them through rl_addr_tbl.
     */
    const uint16_t *slot;
    /** @brief The guest slot each compact slot holds (rl_vm_out), for slot_count compact slots. */
    uint16_t *slot_of;
    /** @brief Compact slots, the guard included. */
    uint32_t slot_count;
    /**
     * @brief Guest code runs on the host CPU (rl_vm_init_identity): RL_VM_X pages get host execute permission, never
     * together with write; base is 0, so a guest address is the host address.
     */
    bool native_exec;
    /** @brief First usable address; zero except in an identity space. */
    uint64_t first;
    /** @brief Only explicit linked views may be executable, never guest allocations. */
    bool linked_only;
} rl_vm;

#if !defined(RL_NO_NATIVE_EXEC) && !defined(RL_NATIVE_EXEC) && !defined(_WIN32) &&                                    \
    !(defined(__APPLE__) && TARGET_OS_IPHONE) && !defined(__wasm__)
/**
 * @brief Native execution (rl_vm_init_identity) is built in: it maps guest code executable, so a player package
 * (relift build sets RL_NO_NATIVE_EXEC with RL_NO_DEBUG_STUB) and iOS, Windows and wasm leave it out, and
 * rl_vm_init_identity fails there.
 */
#define RL_NATIVE_EXEC 1
#endif

/** @brief Low guard below guest address 0 (docs/abi.md section 2). */
#define RL_VM_GUARD_LO (1ull << 20)
/** @brief High guard above the end of the guest space. */
#define RL_VM_GUARD_HI (4ull << 30)

/**
 * @brief Reserves a guest space of 2^bits bytes plus guards. Returns 0, or -1
 * when the host cannot reserve it (the caller then tries a smaller layout),
 * before rl_core_init, or when bits exceeds the guest's address_bits.
 * host_page 0 means the configured or real page size.
 */
RL_RUNTIME_API int rl_vm_init(rl_vm *vm, unsigned bits, uint64_t host_page);
/**
 * @brief Like rl_vm_init with a guest space of size bytes, a multiple of the
 * host page, for hosts that cannot reserve a whole layout (iOS caps an app's
 * address space near 64 GiB, guards included).
 */
RL_RUNTIME_API int rl_vm_init_size(rl_vm *vm, uint64_t size, uint64_t host_page);
/**
 * @brief Native execution: reserves host [lo, size) at those very addresses, so guest address and host address are
 * the same (base 0) and guest code can run on the host CPU. lo and size are host page multiples; below lo nothing is
 * reserved and nothing may be mapped. Returns -1 when the range is taken.
 */
RL_RUNTIME_API int rl_vm_init_identity(rl_vm *vm, uint64_t lo, uint64_t size, uint64_t host_page);
/** @brief Identity data with exact permissions and separately mapped linked code. Rejects software write marks. */
RL_RUNTIME_API int rl_vm_init_direct(rl_vm *vm, uint64_t lo, uint64_t size);
/**
 * @brief Native execution: maps the file pages that hold host [src, src + size) at guest addr, read and execute, from
 * the file the process mapped them from (the program's own library or executable), so guest code runs from
 * file-backed pages and never from memory the process wrote. src and addr are host page aligned and the space is an
 * identity space (rl_vm_init_identity); size rounds up to whole host pages. The file's path goes to path (n bytes).
 * Returns 0, or -1 when src is not in a file mapping, the file cannot be mapped there, or the host has no such call.
 */
RL_RUNTIME_API int rl_vm_map_host_file(rl_vm *vm, uint64_t addr, const void *src, uint64_t size, char *path, size_t n);
/**
 * @brief Counts the executable host mappings inside the space's reservation that are also writable, or anonymous
 * (not from a file). Returns 0, or -1 when the host cannot list its mappings.
 */
RL_RUNTIME_API int rl_vm_exec_audit(const rl_vm *vm, uint32_t *writable, uint32_t *anonymous);
/** @brief Releases the reservation and the map. */
RL_RUNTIME_API void rl_vm_destroy(rl_vm *vm);

/** @brief The step of a host fork that rl_vm_fork and rl_log_fork take part in. */
enum rl_fork_step {
    /** @brief Before the fork: take the lock, so no other thread holds it mid-change when the process is copied. */
    RL_FORK_PREPARE,
    /** @brief In the parent after the fork: release it. */
    RL_FORK_PARENT,
    /** @brief In the child: make it new and free (the thread that took it is not the child's thread). */
    RL_FORK_CHILD
};
/** @brief The space's lock across a host fork of the process (enum rl_fork_step). */
RL_RUNTIME_API void rl_vm_fork(rl_vm *vm, int step);
/** @brief Sets [addr, addr+size) to perm and tag. Both page aligned. Returns 0 or -1 (host failure). */
RL_RUNTIME_API int rl_vm_set(rl_vm *vm, uint64_t addr, uint64_t size, uint32_t perm, uint64_t tag, int content);
/** @brief Returns the coalesced block containing addr (addr < vm->size). */
/**
 * @brief Whether a map change since generation gen (a map_gen read earlier) touched [addr, addr + size): true when
 * one did, or when more changes came than the vm keeps, so the caller must treat its range as changed.
 */
RL_RUNTIME_API bool rl_vm_changed_since(rl_vm *vm, uint64_t gen, uint64_t addr, uint64_t size);
/**
 * @brief rl_vm_changed_since that also gives the map_gen it checked through in *at: with false, no change after gen
 * up to *at touched the range, so a later check may start from *at.
 */
RL_RUNTIME_API bool rl_vm_changed_since_at(rl_vm *vm, uint64_t gen, uint64_t addr, uint64_t size, uint64_t *at);
/**
 * @brief Calls each with the part inside [addr, addr + size) of every map change since generation gen (a map_gen
 * read earlier), and gives the map_gen it checked through in *at. Past the changes ring it calls each with the
 * 2 MiB regions a later change touched when the space keeps region stamps (rl_vm_region_changes_on) made by gen.
 * False when it cannot tell (the ring lost changes and there are no such stamps): the caller takes the whole range
 * as changed. each runs under the space's change lock, so it must not change the map.
 */
RL_RUNTIME_API bool rl_vm_changes_since(rl_vm *vm, uint64_t gen, uint64_t addr, uint64_t size, uint64_t *at,
                                        void (*each)(void *user, uint64_t addr, uint64_t size), void *user);
/**
 * @brief Makes vm keep region stamps from now on (as RELIFT_VM_REGION_CHANGES=1 does from its start), so a range
 * asked about past the changes ring is changed only where a change touched it. They tell of no change before this
 * call. Nothing when vm keeps them already.
 */
RL_RUNTIME_API void rl_vm_region_changes_on(rl_vm *vm);
RL_RUNTIME_API rl_vm_block rl_vm_query(const rl_vm *vm, uint64_t addr);
/** @brief True when [addr, addr+size) lies in one block; *out receives that block. */
RL_RUNTIME_API bool rl_vm_uniform(const rl_vm *vm, uint64_t addr, uint64_t size, rl_vm_block *out);
/** @brief True when the policy gives the host page containing addr read and write access. */
RL_RUNTIME_API bool rl_vm_host_writable(const rl_vm *vm, uint64_t addr);
/** @brief Host protection (PROT_*) the policy gives the host page containing addr. */
RL_RUNTIME_API int rl_vm_host_prot(const rl_vm *vm, uint64_t addr);
/**
 * @brief Gives the host pages of [addr, addr+size) read and write access, or
 * none, without changing the map: for tracking accesses to read-write pages
 * through a fault hook. addr and size must be host-page aligned. Logs nothing
 * and touches no shared state, so a fault hook may call it. Returns 0 or -1.
 */
RL_RUNTIME_API int rl_vm_host_access(rl_vm *vm, uint64_t addr, uint64_t size, bool access);
/**
 * @brief Makes the host pages of [addr, addr+size) read-only (watch true: the first guest or host write to them
 * faults into the fault hooks) or read and write again (watch false). Same alignment rules and fault-hook safety as
 * rl_vm_host_access. Returns 0 or -1.
 */
RL_RUNTIME_API int rl_vm_host_watch(rl_vm *vm, uint64_t addr, uint64_t size, bool watch);
/** @brief True when the guest map gives some guest page of the host page containing addr write access (the code watch aside). */
RL_RUNTIME_API bool rl_vm_guest_writes(const rl_vm *vm, uint64_t addr);
/**
 * @brief Sets the host pages of [addr, addr+size) to the policy's protection again, under the space's lock: after
 * the code watch changed (codewatch.c). Host-page aligned. Fault-hook safe as rl_vm_host_watch. Returns 0 or -1.
 */
RL_RUNTIME_API int rl_vm_host_reapply(rl_vm *vm, uint64_t addr, uint64_t size);
/**
 * @brief Runs the change hook (rl_vm.change_hook) over [addr, addr+size) with the bytes kept, before a caller changes
 * the host protection itself (a debugger's watchpoint): the hook's user puts back the bytes it hides there first.
 * Fault-hook safe.
 */
RL_RUNTIME_API void rl_vm_resolve(rl_vm *vm, uint64_t addr, uint64_t size);
/**
 * @brief The compact address of guest range [addr, addr+size) at *out: the address itself in a flat space; in a
 * space with an address table, the range's place in the compact slot that holds its guest slot. False when the range
 * is outside the space, lies in a slot nothing was ever mapped in, or crosses a slot's end (GAPS.md).
 */
static inline bool rl_vm_in(const rl_vm *vm, uint64_t addr, uint64_t size, uint64_t *out)
{
    if (!vm->slot) {
        *out = addr;
        return addr >= vm->first && addr < vm->size && size <= vm->size - addr;
    }
    const uint64_t span = 1ull << RL_SLOT_SHIFT;
    uint64_t hi = addr >> RL_SLOT_SHIFT, idx = hi & (RL_SLOT_COUNT - 1);
    if (hi != (idx < RL_SLOT_COUNT / 2 ? idx : (0xffff000ull | idx)))
        return false;
    uint16_t c = vm->slot[idx];
    uint64_t off = addr & (span - 1);
    if (!c || size > span - off)
        return false;
    *out = ((uint64_t)c << RL_SLOT_SHIFT) | off;
    return true;
}
/** @brief True when guest range [addr, addr+size) is inside the space. */
static inline bool rl_vm_contains(const rl_vm *vm, uint64_t addr, uint64_t size)
{
    uint64_t c;
    return rl_vm_in(vm, addr, size, &c);
}
/** @brief The host address of guest address addr (one inside the space: rl_vm_contains). */
static inline uint8_t *rl_vm_host(const rl_vm *vm, uint64_t addr)
{
    uint64_t c = addr;
    if (vm->slot)
        rl_vm_in(vm, addr, 1, &c);
    return vm->base + c;
}
/**
 * @brief The guest address of compact address c (a host address minus base), and whether its slot is the guard:
 * then the guest address is known only modulo the slot size, because every slot nothing was mapped in shares it.
 */
static inline uint64_t rl_vm_out(const rl_vm *vm, uint64_t c, bool *guard)
{
    *guard = false;
    if (!vm->slot)
        return c;
    uint64_t cs = c >> RL_SLOT_SHIFT, off = c & ((1ull << RL_SLOT_SHIFT) - 1);
    if (cs == 0 || cs >= vm->slot_count) {
        *guard = true;
        return off;
    }
    uint64_t g = vm->slot_of[cs];
    return (g < RL_SLOT_COUNT / 2 ? g : (0xffff000ull | g)) << RL_SLOT_SHIFT | off;
}
/**
 * @brief Turns vm (no write marks, no code watch: both work on flat spaces), freshly made by rl_vm_init_size over (count + 1) slots of 2^RL_SLOT_SHIFT bytes, into a space with
 * an address table: guest slot used[i] is held in compact slot i + 1, compact slot 0 is the guard, every other guest
 * slot reaches the guard, and rl_addr_tbl gets each slot's bias. Returns 0, or -1 when the sizes disagree.
 */
RL_RUNTIME_API int rl_vm_slots_init(rl_vm *vm, const uint16_t *used, uint32_t count);
/**
 * @brief Copies between guest ranges as the kernel would, ignoring guest
 * permissions: host pages are made writable for the copy and restored.
 */
RL_RUNTIME_API void rl_vm_kernel_copy(rl_vm *vm, uint64_t dst, uint64_t src, uint64_t size);
/** @brief Copies host bytes into guest memory ignoring guest permissions. */
RL_RUNTIME_API void rl_vm_kernel_write(rl_vm *vm, uint64_t dst, const void *src, uint64_t size);
RL_RUNTIME_API int rl_vm_kernel_write_checked(rl_vm *vm, uint64_t dst, const void *src, uint64_t size);
typedef void (*rl_vm_delta_store)(uint8_t *dst, const uint8_t *before, const uint8_t *after, size_t size);
/** @brief Apply only changed bytes under the VM and code guards after checking all changed pages.
 * The store must not fail, reenter the VM, or write unchanged bytes. NULL selects word CAS. */
RL_RUNTIME_API const char *rl_vm_kernel_delta_apply_checked(rl_vm *vm, uint64_t dst, const void *before, const void *after,
                                                            size_t size, rl_vm_delta_store store);
RL_RUNTIME_API const char *rl_vm_kernel_delta_checked(rl_vm *vm, uint64_t dst, const void *before, const void *after,
                                                      size_t size);
/**
 * @brief Write marks (relift/abi_core.h, RL_DIRTY_SHIFT): sets the mark of every page of guest [addr, addr + size),
 * after the caller wrote those bytes, for a write into guest memory not made by a lifted store (a copy the runtime
 * makes for the guest). Nothing when no space has marks. Any thread; lock-free.
 */
RL_RUNTIME_API void rl_dirty_mark(uint64_t addr, uint64_t size);
/**
 * @brief Write stamps by write faults (wstamp.c): for a guest without write marks, which host pages of a guest range
 * were written since a reader looked. rl_wstamp_arm makes the range's pages read-only; the first write to one, by
 * lifted code or the runtime, faults, stamps the page with a process-wide counter and lets the write go on. Needs
 * rl_fault_install. At most 4 trackers. Not for code pages the code watch keeps (codewatch.c).
 */
typedef struct rl_wstamp rl_wstamp;
/** @brief A tracker over guest [addr, addr + size), host-page aligned; NULL on a bad range, no fault handler, or 4 made. */
RL_RUNTIME_API rl_wstamp *rl_wstamp_new(rl_vm *vm, uint64_t addr, uint64_t size);
/** @brief Frees a tracker (NULL is fine) and gives its armed pages their write access back. */
RL_RUNTIME_API void rl_wstamp_free(rl_wstamp *w);
/**
 * @brief Arms every page of guest [addr, addr + size) the tracker covers, then returns the largest stamp among them
 * (0 when none was written since the tracker was made). Read the range after this call: when a later call returns the
 * same value, no byte of it was written in between.
 */
RL_RUNTIME_API uint64_t rl_wstamp_arm(rl_wstamp *w, uint64_t addr, uint64_t size);
/** @brief Stamps the pages of guest [addr, addr + size) as written: for a write that reaches the bytes another way. */
RL_RUNTIME_API void rl_wstamp_wrote(rl_wstamp *w, uint64_t addr, uint64_t size);
/** @brief Publish a logical write on a single-owner guest. On success the first direct read or write of any
 * touched page calls land(user) before retrying. land must be fault-hook safe and write only the given range.
 * Resolve before reusing the source or handing the range to a kernel I/O call. On failure write synchronously. */
RL_RUNTIME_API bool rl_wstamp_defer(rl_wstamp *w, uint64_t addr, uint64_t size, void (*land)(void *), void *user);
/** @brief Complete deferred writes to pages intersecting the range on the owning thread. */
RL_RUNTIME_API void rl_wstamp_resolve(rl_wstamp *w, uint64_t addr, uint64_t size);
/** @brief rl_dirty_mark in the marks of vm (nothing when it keeps none). */
RL_RUNTIME_API void rl_dirty_mark_vm(const rl_vm *vm, uint64_t addr, uint64_t size);
/** @brief True when vm keeps write marks. */
static inline bool rl_dirty_on(const rl_vm *vm) { return vm->dirty != NULL; }
/** @brief A run of written guest pages: [addr, addr + size), both multiples of RL_DIRTY_PAGE. */
typedef struct rl_dirty_run {
    uint64_t addr, size;
} rl_dirty_run;
/**
 * @brief Takes the write marks of the pages that guest [lo, hi) touches: clears them (RL_DIRTY_LINGER: owes each
 * one more report) and gives their runs in out
 * (at most max, max at least 1), in address order, adjacent pages merged. Returns the number of runs; *next gets the
 * guest address to call again from when out filled before hi (hi otherwise). Pages outside the range keep their marks.
 *
 * Ordering (enum rl_dirty_rule; with rl_dirty_sync after the batch): the bytes a guest store put before a mark this
 * call cleared are visible to the caller when it reads them.
 * A store whose mark lands after the clear leaves the mark set for the next take. So a caller that takes, then copies
 * the runs, never misses a write: a write it does not see in the copy is marked again. One caller only: a take clears
 * the marks for everyone.
 */
RL_RUNTIME_API size_t rl_dirty_take(rl_vm *vm, uint64_t lo, uint64_t hi, rl_dirty_run *out, size_t max, uint64_t *next);
/**
 * @brief How a take orders the data a mark stands for (chosen once by the host when the first space with marks is
 * made, and logged).
 */
enum rl_dirty_rule {
    /** @brief Release marks (x86-64 and other hosts that are not aarch64): a take's acquire exchange is enough. */
    RL_DIRTY_ORDERED = 0,
    /**
     * @brief Relaxed marks and a process-wide barrier (membarrier, aarch64 Linux and Android): rl_dirty_sync, after a
     * batch of takes and before reading the pages, makes visible every store made before a mark the takes cleared.
     */
    RL_DIRTY_BARRIER = 1,
    /**
     * @brief Relaxed marks with no barrier (Apple aarch64, or Linux where membarrier is missing or refused): a page a
     * take reports is reported once more by the next take of it, written or not. A store the GPU may see at a
     * submit is ordered before that submit by the guest (program order on the submitting thread or the guest's own
     * synchronization, which lifts to host atomics and fences), and the layer's take for that submit runs after the
     * submit under its lock, so the store and its mark both happen before that take: the take reports the page and
     * sees the bytes. A store that races a take can have its mark taken while its bytes are not yet visible; the page
     * then lingers into the next take, the one at the next submit, by which time the store is ordered before it if
     * the GPU may see it there. Only a store ordered before no submit until the one after that relies on the host
     * having made it visible within a submit's time (store buffers drain in well under a microsecond).
     */
    RL_DIRTY_LINGER = 2
};
/** @brief The rule in use (enum rl_dirty_rule), -1 before the first space with marks. */
RL_RUNTIME_API int rl_dirty_rule(void);
/** @brief Tests only: makes the collector use rule (enum rl_dirty_rule) from now on; returns the rule before. */
RL_RUNTIME_API int rl_dirty_test_rule(int rule);
/**
 * @brief Call once after a batch of rl_dirty_take and before reading the pages they reported. Under RL_DIRTY_BARRIER
 * it runs the process-wide barrier (only when a take of the batch reported a page); under the other rules nothing.
 */
RL_RUNTIME_API void rl_dirty_sync(void);
/** @brief True when a page that guest [lo, hi) touches is marked; clears nothing. */
RL_RUNTIME_API bool rl_dirty_any(const rl_vm *vm, uint64_t lo, uint64_t hi);
/** @brief Makes table (pages marks) the one rl_dirty_mark writes; vm.c calls it for a space made with marks. */
RL_RUNTIME_API void rl_dirty_attach(uint8_t *table, uint64_t pages);
/** @brief Undoes rl_dirty_attach of table when it is still the one rl_dirty_mark writes. */
RL_RUNTIME_API void rl_dirty_detach(const uint8_t *table);

/** @brief Copies guest bytes out ignoring guest permissions (they must be host readable or are made so). */
RL_RUNTIME_API void rl_vm_kernel_read(rl_vm *vm, void *dst, uint64_t src, uint64_t size);
RL_RUNTIME_API int rl_vm_kernel_read_checked(rl_vm *vm, void *dst, uint64_t src, uint64_t size);

/** @brief A host shared-memory object: one set of pages that can be mapped several times. */
typedef struct rl_shm {
    /** @brief File descriptor of the pages (-1 where the host has none). */
    int fd;
    /** @brief The host's object handle where it has no file descriptor (Windows). */
    void *handle;
    /** @brief Size in bytes, a multiple of the host page. */
    uint64_t size;
    /** @brief Writable host mapping of the pages. */
    uint8_t *host;
} rl_shm;

/** @brief Creates a zero-filled shared-memory object of size bytes (rounded up to the host page). Returns 0 or -1. */
RL_RUNTIME_API int rl_shm_create(rl_shm *s, uint64_t size);
/** @brief Unmaps the host view and closes the object. */
RL_RUNTIME_API void rl_shm_destroy(rl_shm *s);
#if defined(__linux__)
/** @brief Extends an unmapped sparse shared object; if size is zero, starts empty. */
RL_RUNTIME_API int rl_shm_sparse_extend(rl_shm *s, uint64_t size);
/** @brief Discards an unmapped, host-page-aligned range without shrinking the object. */
RL_RUNTIME_API int rl_shm_sparse_discard(rl_shm *s, uint64_t off, uint64_t size);
#endif
/**
 * @brief Maps size bytes of s at guest addr with no access (rl_vm_set then
 * gives the permissions). addr and size must be host-page aligned. Returns 0 or -1.
 */
RL_RUNTIME_API int rl_vm_map_shm(rl_vm *vm, uint64_t addr, uint64_t size, const rl_shm *s);
/** @brief Maps a host-page-aligned subrange of shared backing at a guest address. */
RL_RUNTIME_API int rl_vm_map_shm_range(rl_vm *vm, uint64_t addr, uint64_t size, const rl_shm *s, uint64_t off);
/**
 * @brief Maps size bytes of the host file fd from offset off over
 * [addr, addr+size) shared (MAP_SHARED: writes reach the file and every
 * other mapping of it, also in other processes), inaccessible until
 * rl_vm_set gives the range a permission with RL_VM_KEEP. addr, size and
 * off must be host page multiples. 0, or -1 (misaligned or a host failure;
 * the range is left as it was).
 */
RL_RUNTIME_API int rl_vm_map_fd(rl_vm *vm, uint64_t addr, uint64_t size, int fd, uint64_t off);
/**
 * @brief Like rl_vm_map_fd, but private (MAP_PRIVATE): the guest's writes
 * stay in its own copy of each page and never reach the file. For read-only
 * inputs mapped whole, such as a guest OS's shared library cache. 0, or -1.
 */
RL_RUNTIME_API int rl_vm_map_file(rl_vm *vm, uint64_t addr, uint64_t size, int fd, uint64_t off);

/** @brief Guest fault description passed to fault hooks and catchers. */
typedef struct rl_fault {
    /** @brief Host signal (SIGSEGV or SIGBUS). */
    int sig;
    /** @brief Host fault address. */
    uintptr_t host_addr;
    /** @brief Guest address (host_addr - base) when in_guest. */
    uint64_t guest_addr;
    /** @brief True when the address is inside the reservation or its guards. */
    bool in_guest;
    /**
     * @brief In a space with an address table, the access hit a slot nothing is mapped in: guest_addr is right only
     * modulo 2^RL_SLOT_SHIFT (every such slot shares one guard). Reports must say so.
     */
    bool guard_slot;
    /** @brief Host pc of the faulting instruction, 0 when unknown. */
    uintptr_t host_pc;
    /** @brief What the faulting access did, as the host reports it (enum rl_fault_access). */
    int access;
    /**
     * @brief For reports, only after rl_fault_want_rets(true): the link register (arm64) or the word at the stack
     * pointer (x86-64), the return address of a faulting leaf function such as memcpy; and the return address the
     * frame pointer saved. 0 when unknown or not wanted.
     */
    uintptr_t host_ret, host_fp_ret;
    /** @brief The host's context of the fault (a ucontext_t, or a CONTEXT on Windows), for rl_crash_walk_context; NULL when unknown. */
    void *host_ctx;
} rl_fault;

/** @brief Whether faults fill rl_fault.host_ret and host_fp_ret (a debug check's reports); off by default. */
RL_RUNTIME_API void rl_fault_want_rets(bool on);

/** @brief rl_fault.access: unknown, a load, a store, or an instruction fetch. */
enum rl_fault_access { RL_FAULT_ACCESS_UNKNOWN, RL_FAULT_ACCESS_READ, RL_FAULT_ACCESS_WRITE, RL_FAULT_ACCESS_EXEC };

RL_RUNTIME_API bool rl_fault_reports_exec_access(void);

/** @brief Installs SIGSEGV and SIGBUS handlers for the space in vm. Idempotent. */
RL_RUNTIME_API void rl_fault_install(rl_vm *vm);
#if defined(_WIN32)
RL_RUNTIME_API bool rl_fault_install_identity(void);
#endif
/**
 * @brief The 8-byte aligned guest addresses of the readable guest memory of the space rl_fault_install was given
 * that hold value (the first cap of them into out); returns how many there are.
 */
RL_RUNTIME_API uint32_t rl_fault_find_word(uint64_t value, uint64_t *out, uint32_t cap);
/**
 * @brief Logs, for a stop on a corrupted value (a bad return address or jump target), every guest address that holds
 * the same 8 bytes and the words around each: the buffer whose bytes landed over the slot the value was read from.
 */
RL_RUNTIME_API void rl_fault_log_word_sites(const char *what, uint64_t value);
/** @brief Gives the calling host thread an alternate signal stack. Idempotent per thread. */
RL_RUNTIME_API void rl_fault_thread_init(void);

#if defined(RL_CARTRIDGE)
/** @brief Whether the static cartridge requested no host devices. */
bool rl_cartridge_headless(void);
#endif

#ifndef __wasm__
#if defined(_WIN32) || defined(RL_CARTRIDGE)
/** @brief The fault catcher uses jmp_buf on Windows and signal-free hosts. */
typedef jmp_buf rl_fault_jmp;
#define RL_FAULT_SETJMP(jb) setjmp(jb)
#define RL_FAULT_LONGJMP(jb, v) longjmp(jb, v)
#else
typedef sigjmp_buf rl_fault_jmp;
#define RL_FAULT_SETJMP(jb) sigsetjmp(jb, 1)
#define RL_FAULT_LONGJMP(jb, v) siglongjmp(jb, v)
#endif

/**
 * @brief A per-thread fault catcher (tests and probing). While armed, a guest
 * fault on this thread records the fault and jumps to jb with 1: arm, then
 * `if (RL_FAULT_SETJMP(fc.jb) == 0) { access } else { caught }`, then disarm.
 */
typedef struct rl_fault_catch {
    /** @brief Jump target, set by the caller with RL_FAULT_SETJMP. */
    rl_fault_jmp jb;
    /** @brief The fault, valid after a catch. */
    rl_fault fault;
} rl_fault_catch;

/** @brief Arms c for the calling thread; returns the previous catcher. */
RL_RUNTIME_API rl_fault_catch *rl_fault_arm(rl_fault_catch *c);
/** @brief Disarms the catcher and restores prev. */
RL_RUNTIME_API void rl_fault_disarm(rl_fault_catch *prev);
#endif

/**
 * @brief Called first at a guest fault, before any catcher, on the faulting
 * thread inside the signal handler; return true when the fault was resolved
 * and the access should retry.
 */
typedef bool rl_fault_hook(const rl_fault *f);
/** @brief Sets the guest layer's fault hook (NULL for none). */
RL_RUNTIME_API void rl_fault_set_hook(rl_fault_hook *hook);
/**
 * @brief Adds a hook that runs after the one rl_fault_set_hook holds and any added before it, until one returns true
 * (the fault is handled and the access retried). Hooks run in the signal handler: no locks, no allocation. At most
 * RL_FAULT_HOOKS; an extra one is dropped (false). Adding a hook twice keeps one.
 */
RL_RUNTIME_API bool rl_fault_add_hook(rl_fault_hook *hook);
#define RL_FAULT_HOOKS 4
/**
 * @brief A debugger's fault hook: it runs before every other hook, with the signal's host context (a ucontext_t), so
 * it can step the faulting store and protect the page again. Returns true when it handled the fault.
 */
typedef bool rl_fault_debug_hook(const rl_fault *f, void *host_context);
/** @brief Sets the debugger's fault hook (the GDB server's watchpoints), or NULL. */
RL_RUNTIME_API void rl_fault_set_debug_hook(rl_fault_debug_hook *hook);
/** @brief True once rl_fault_install has run, so guest faults reach the hook. */
RL_RUNTIME_API bool rl_fault_installed(void);

/** @brief What a guest page holds for the code watch (codewatch.c, docs/abi.md section 6.1). */
enum rl_cw_kind {
    /** @brief No code: the page is not executable, or not registered. */
    RL_CW_NONE = 0,
    /** @brief Bytes the build lifted (an executable segment of a module), pristine until written. */
    RL_CW_FILE = 1,
    /** @brief Any other executable page: code written at run time runs from it through the interpreter. */
    RL_CW_RUN = 2
};

/** @brief Write faults on one page while it holds code after which it is no longer watched: its blocks compare their bytes instead. */
#define RL_CW_CHECKED_FAULTS 16u

/** @brief One guest page as the code watch sees it. */
typedef struct rl_cw_page {
    /** @brief enum rl_cw_kind. */
    int kind;
    /** @brief A FILE page whose bytes are still the ones the build lifted. */
    bool pristine;
    /** @brief The host page has no write access because of this page. */
    bool watched;
    /** @brief Bumped by every invalidation of the page; code taken from it at another generation is stale. */
    uint32_t gen;
} rl_cw_page;

/** @brief Counters of the code watch. */
typedef struct rl_cw_stats {
    /** @brief Write faults the hook resolved. */
    uint64_t faults;
    /** @brief Page invalidations. */
    uint64_t invalidations;
    /** @brief Pages of lifted code given back their lifted code because their bytes were the lifted ones again. */
    uint64_t restores;
} rl_cw_stats;

/**
 * @brief Binds the code watch to vm (clearing it when vm changes) and adds its fault hook when the fault handler is
 * installed. Returns 0 or -1.
 */
RL_RUNTIME_API int rl_cw_init(rl_vm *vm);
/**
 * @brief Registers guest pages [addr, addr+size) (page aligned) as kind: FILE pages become pristine and watched, and
 * get back the dispatch slots they had when first registered; RUN pages are not watched until rl_cw_watch; NONE ends
 * their code. Every page's generation is bumped when it held code. Normal context. Returns 0 or -1.
 */
RL_RUNTIME_API int rl_cw_set(uint64_t addr, uint64_t size, int kind);
/** @brief The page holding guest address addr. Lock-free. */
RL_RUNTIME_API rl_cw_page rl_cw_query(uint64_t addr);
/**
 * @brief Watches the code page holding addr (the interpreter took code from it): its next write faults into the
 * hook. A page that already faulted RL_CW_CHECKED_FAULTS times stays unwatched (rl_cw_checked). Normal context.
 * Returns 0, or -1 when the page holds no code.
 */
RL_RUNTIME_API int rl_cw_watch(uint64_t addr);
/**
 * @brief Puts the code pages of [addr, addr+size) in checked mode from the start: code taken from them compares its
 * bytes at each run and the pages are never watched. For code a write elsewhere can change unseen (a second view of
 * the same memory). Normal context.
 */
RL_RUNTIME_API void rl_cw_set_checked(uint64_t addr, uint64_t size);
/** @brief True when the page holding addr faulted too often to be watched: code taken from it must check its bytes. */
RL_RUNTIME_API bool rl_cw_checked(uint64_t addr);
/**
 * @brief Before the host or the host kernel writes guest [addr, addr+size) (a system call's output): ends the code
 * there and gives watched pages their write access back, so the write takes no fault. Normal context.
 */
RL_RUNTIME_API void rl_cw_will_write(uint64_t addr, uint64_t size);
/**
 * @brief Ends the code on the pages of [addr, addr+size) without changing host protection: the caller reapplies it
 * (vm.c does). Lock-free. True when a page was watched.
 */
RL_RUNTIME_API bool rl_cw_written(uint64_t addr, uint64_t size);
/**
 * @brief Ends, for good, the lifted code of the pages of the lifted function whose guest entry is fn: every
 * function on them runs through the engine (dispatch slots dropped, the entry guard sends direct calls there). Normal
 * context. Returns 0, or -1 when no function map names it.
 */
RL_RUNTIME_API int rl_code_interpret(uint64_t fn);
/** @brief True once the fault hook stopped on a lifted function that wrote its own code (rl_cw_crash_note says which). */
RL_RUNTIME_API bool rl_cw_self_written(void);
/** @brief Appends to a crash report why the program stopped on a lifted function that wrote its own code, if it did. */
RL_RUNTIME_API void rl_cw_crash_note(char *buf, size_t n);
/** @brief The fault hook rl_cw_init adds: a write to a watched page that the guest may write. */
RL_RUNTIME_API bool rl_cw_fault(const rl_fault *f);
/** @brief True when a watched code page lies in [addr, addr+size) of vm: its host pages get no write access. */
RL_RUNTIME_API bool rl_cw_host_masked(const rl_vm *vm, uint64_t addr, uint64_t size);
RL_RUNTIME_API void rl_cw_guard(void);
RL_RUNTIME_API void rl_cw_unguard(void);
RL_RUNTIME_API bool rl_cw_host_code_guarded(const rl_vm *vm, uint64_t addr, uint64_t size);
/** @brief True when any page of vm is watched. */
RL_RUNTIME_API bool rl_cw_any_watched(const rl_vm *vm);
/** @brief The counters. */
RL_RUNTIME_API rl_cw_stats rl_cw_stats_get(void);
/** @brief Whether guest page [addr, addr+size) holds the bytes the build lifted there (the guest layer compares with its files). */
typedef bool rl_cw_verify_fn(uint64_t addr, uint64_t size);
/** @brief Sets the guest layer's compare for rl_cw_try_restore. */
RL_RUNTIME_API void rl_cw_set_verify(rl_cw_verify_fn *verify);
/**
 * @brief A page of lifted code that was written: when its bytes are the lifted ones again (a write of the same
 * bytes, a text relocation the build applied), watches it and gives it back its lifted code and dispatch slots.
 * Normal context. Returns 1 when it did.
 */
RL_RUNTIME_API int rl_cw_try_restore(uint64_t addr);

/**
 * @brief The run-time code engine's entry (relift-rtcode's rl_rtcode_run): runs the code at pc, written at run time,
 * until execution leaves it. Returns 0 with *at the guest address execution goes on at (the context stored), or 1
 * with a pending record set.
 */
typedef uint32_t rl_rtcode_run_fn(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t *at);
/** @brief rl_rtcode_page flag: the page holds lifted code still as lifted. */
#define RL_RTCODE_PRISTINE 4u
/** @brief rl_rtcode_page flag: code from the page compares its bytes (rl_cw_checked). */
#define RL_RTCODE_CHECKED 8u
/** @brief rl_rtcode_stop kinds. */
enum rl_rtcode_stop_kind {
    /** @brief The CPU frontend does not lift the instruction. */
    RL_RTCODE_UNDEFINED = 0,
    /** @brief A guest memory access or an instruction fetch faulted. */
    RL_RTCODE_FAULT = 1,
    /** @brief The instruction needs what the engine has not (an intrinsic without C). */
    RL_RTCODE_UNSUPPORTED = 2
};
/** @brief The engine's counters (relift-rtcode's rl_rtcode_counts): traces decoded, instructions run, runs, stale traces. */
typedef void rl_rtcode_counts_fn(uint64_t *out);
/** @brief Registers the engine; the program's generated code calls it before the guest starts in builds that link one. */
RL_RUNTIME_API void rl_rtcode_set_engine(rl_rtcode_run_fn *run, rl_rtcode_counts_fn *counts);
RL_RUNTIME_API void rl_rtcode_set_identity(int (*generated)(uint64_t addr));
/** @brief Logs the engine's and the code watch's counters (RELIFT_STATS=1 runs print it at exit). */
RL_RUNTIME_API void rl_rtcode_report(void);
/** @brief The registered engine, or NULL. */
RL_RUNTIME_API rl_rtcode_run_fn *rl_rtcode_engine(void);
/**
 * @brief The dispatch miss at pc: when an engine is registered and pc is on a page of code written at run time (or of
 * lifted code written over), runs it there. Returns -1 when it is not such code (the miss is missed binary code), 0
 * with *at where execution goes on, 1 with a pending record set, or 2 when the page's bytes were the lifted ones
 * again and its lifted code is back (rl_cw_try_restore): dispatch pc again.
 */
RL_RUNTIME_API int rl_rtcode_miss(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t *at);
/** @brief Run-time code (docs/abi.md section 6.1; each CPU layer implements these): whether execution at pc leaves the engine (lifted code is there, or the host entry returns there). */
RL_RUNTIME_API int rl_rtcode_leaves(rl_ctx *c, uint64_t pc);
/** @brief Run-time code: the trap code of the instruction at pc, as lifted code calls it: the CPU layer's or the guest layer's trap entry. RL_OK or RL_PENDING. */
RL_RUNTIME_API int rl_rtcode_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint64_t next);
/** @brief Run-time code: the guard slow path code for the instruction insn at pc, as lifted code calls it. RL_OK or RL_PENDING. */
RL_RUNTIME_API int rl_rtcode_slow(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint64_t insn);
/** @brief Run-time code: whether lifted code returns directly (not trampoline mode). */
RL_RUNTIME_API int rl_rtcode_direct(void);
/** @brief Run-time code, direct returns: calls the lifted code at target until it returns to the return address the CPU layer reads from the context, which *back gets. RL_OK or RL_PENDING. */
RL_RUNTIME_API int rl_rtcode_call(rl_ctx *c, uint8_t *mem, uint64_t target, uint64_t *back);
/** @brief Run-time code: whether the thread is due a safe point (its preemption budget ended). */
RL_RUNTIME_API int rl_rtcode_due(rl_ctx *c);
/** @brief Run-time code: the safe point before pc. RL_OK or RL_PENDING. */
RL_RUNTIME_API int rl_rtcode_poll(rl_ctx *c, uint8_t *mem, uint64_t pc);
/**
 * @brief Sets the guest entries of the lifted functions that run through the engine from the start (a dev run found
 * them writing their own code; the build lists them): the guest layer applies them with rl_rtcode_apply_interpret once
 * the code watch and the function maps are set up.
 */
RL_RUNTIME_API void rl_rtcode_set_interpret(const uint64_t *entries, uint32_t count);
/** @brief Ends the lifted code of every function rl_rtcode_set_interpret named (rl_code_interpret). */
RL_RUNTIME_API void rl_rtcode_apply_interpret(void);
/** @brief Runs of the engine so far. */
RL_RUNTIME_API uint64_t rl_rtcode_entries(void);
/** @brief The engine's guest read: 0, or -1 with *at the faulting address. */
RL_RUNTIME_API int rl_rtcode_mem_read(uint64_t addr, void *buf, size_t n, uint64_t *at);
/** @brief The engine's guest write: 0, or -1 with *at the faulting address. A write to watched code ends its code (codewatch.c). */
RL_RUNTIME_API int rl_rtcode_mem_write(uint64_t addr, const void *buf, size_t n, uint64_t *at);
/**
 * @brief The code page holding addr: enum rl_cw_kind in the low bits, RL_RTCODE_PRISTINE and RL_RTCODE_CHECKED; *gen
 * its generation. An address inside a lifted function (no entry there) on a page still as lifted, whose function has
 * another page written, ends that function's lifted code first (rl_code_rewrite): the engine runs it on.
 */
RL_RUNTIME_API uint32_t rl_rtcode_page(uint64_t addr, uint32_t *gen);
/** @brief The guest page size. */
RL_RUNTIME_API uint64_t rl_rtcode_page_size(void);
/** @brief Stops the guest at pc with a report of kind (enum rl_rtcode_stop_kind); sets the pending record. */
RL_RUNTIME_API void rl_rtcode_stop(rl_ctx *c, uint64_t pc, uint32_t kind, uint64_t insn, uint64_t addr, int write, const char *msg);

/** @brief Runtime thread object (guest-neutral part). */
struct rl_thread {
    /** @brief The CPU layer's context (rl_cpu_desc.ctx_size bytes, ctx_align aligned), owned by this object. */
    rl_ctx *ctx;
    /** @brief Guest layer's per-thread object. */
    void *guest;
    /** @brief Guest entry address. */
    uint64_t entry;
    /** @brief Host thread handle, opaque. */
    void *host;
    /** @brief Host thread id for reports. */
    uint64_t host_tid;
    /** @brief The scheduler clock of this thread's CPU (rl_sched_attach), or NULL. */
    struct rl_sched_cpu *clock;
    /** @brief Set by rl_dispatch_own: the context's dispatch view is a table of its own. */
    bool own_view;
    void (*release_context)(rl_ctx *c);
};

/** @brief The calling host thread's runtime thread, NULL for a host-only thread. */
RL_RUNTIME_API struct rl_thread *rl_thread_current(void);
/** @brief Makes t the calling host thread's runtime thread and runs the CPU layer's bind hook. */
RL_RUNTIME_API void rl_thread_bind(struct rl_thread *t);
/** @brief Allocates a thread object with a zeroed, aligned context (dispatch view copied in, then the CPU layer's ctx_init); NULL before rl_core_init. */
RL_RUNTIME_API struct rl_thread *rl_thread_alloc(void);
/**
 * @brief rl_thread_alloc for the CPU family of descriptor id (rl_core_add_cpu): the context has that descriptor's
 * size, layout and initial state, and an empty dispatch view of its own until rl_dispatch_own gives it its family's
 * table. NULL for an unknown id.
 */
RL_RUNTIME_API struct rl_thread *rl_thread_alloc_cpu(uint32_t id);
/** @brief Frees a thread object and its context. */
RL_RUNTIME_API void rl_thread_free(struct rl_thread *t);
/** @brief Host thread body type. */
typedef void rl_thread_body(struct rl_thread *t);
/** @brief Starts a host thread that binds t and runs body(t). Returns 0 or -1. */
RL_RUNTIME_API int rl_thread_spawn(struct rl_thread *t, rl_thread_body *body);
/** @brief Waits for a host thread started by rl_thread_spawn to finish. */
RL_RUNTIME_API void rl_thread_join(struct rl_thread *t);
/** @brief Detaches the host thread: it frees itself when it ends. */
RL_RUNTIME_API void rl_thread_detach(struct rl_thread *t);
/** @brief Scales a priority range monotonically, mapping normal_rank exactly to normal. */
RL_RUNTIME_API int rl_thread_priority_scale(uint32_t rank, uint32_t normal_rank, uint32_t max_rank, int low, int normal, int high);
/** @brief Makes an unprivileged best-effort priority hint within the host thread's existing scheduling class.
 * rank is 0 (lowest) to max_rank (highest). False means the platform did not apply a hint. */
RL_RUNTIME_API bool rl_thread_priority_hint(struct rl_thread *t, uint32_t rank, uint32_t normal_rank, uint32_t max_rank);
/** @brief Sleeps ns nanoseconds on the host. */
RL_RUNTIME_API void rl_sleep_ns(uint64_t ns);
/** @brief Yields the host thread. */
RL_RUNTIME_API void rl_host_yield(void);
/** @brief Fills n bytes at dst from the host's random source; returns false when it has none. */
RL_RUNTIME_API bool rl_host_random(void *dst, size_t n);

/** @brief Guest exit hook: called with the status when the guest process exits; the default ends the host process. */
typedef void rl_exit_hook(uint32_t code);
/** @brief Sets the exit hook (tests catch the exit instead of ending the process). */
RL_RUNTIME_API void rl_set_exit_hook(rl_exit_hook *hook);
/**
 * @brief Adds fn to what rl_process_exit runs before the process ends (or before the exit hook), in the order added: a
 * layer's last writes of what it keeps across launches. Up to 8; returns false when the list is full.
 */
RL_RUNTIME_API bool rl_at_process_exit(void (*fn)(void));
/** @brief Ends the guest process with code (runs the hook). */
RL_RUNTIME_API void rl_process_exit(uint32_t code);
/** @brief Sets an RL_PEND_EXIT_PROCESS record in c and returns RL_PENDING. */
RL_RUNTIME_API int rl_pend_exit_process(rl_ctx *c, uint32_t code);
/** @brief Sets an RL_PEND_EXIT_THREAD record in c and returns RL_PENDING. */
RL_RUNTIME_API int rl_pend_exit_thread(rl_ctx *c);
/**
 * @brief Reports a fatal guest error with the CPU layer's register summary of
 * c appended, then sets an RL_PEND_EXIT_PROCESS record with RL_EXIT_SOFTWARE
 * and returns RL_PENDING.
 */
RL_RUNTIME_API int rl_guest_fatal(rl_ctx *c, const char *tag, const char *fmt, ...) RL_PRINTF(3, 4);

/** @brief rl_miss_info.site when the transfer site is unknown. */
#define RL_SITE_NONE UINT64_MAX
/** @brief rl_miss_info.reason of a stop at an instruction rather than a transfer (target and site are its address). */
#define RL_MISS_NONE 0u

/**
 * @brief Reports a fatal stop at the guest instruction at pc (undefined
 * instruction, trap): writes the stop report of kind with the formatted
 * summary, sets an RL_PEND_EXIT_PROCESS record with RL_EXIT_SOFTWARE and
 * returns RL_PENDING.
 */
RL_RUNTIME_API int rl_guest_stop_at(rl_ctx *c, const char *kind, uint64_t pc, const char *fmt, ...) RL_PRINTF(4, 5);

/** @brief What the runtime knows about a dispatch miss. */
typedef struct rl_miss_info {
    /** @brief Guest address with no function. */
    uint64_t target;
    /** @brief Guest address of the instruction that transferred there, or RL_SITE_NONE. */
    uint64_t site;
    /** @brief enum rl_miss_reason. */
    uint32_t reason;
    /** @brief Host return address into the lifted caller (RL_MISS_CALL), or 0. */
    uintptr_t host_ret;
} rl_miss_info;

/**
 * @brief The shipped-build miss path: writes the stop report for m (docs/abi.md
 * section 11, stop reports) and sets an RL_PEND_EXIT_PROCESS record with
 * RL_EXIT_SOFTWARE. Returns RL_PENDING.
 */
RL_RUNTIME_API int rl_core_miss_at(rl_ctx *c, uint8_t *mem, const rl_miss_info *m);
/**
 * @brief The miss entry of a CPU layer's rl_dispatch_miss: host_ret is the
 * address the dispatcher returns to. A return address in lifted code makes it
 * a computed call (site from rl_cpu_desc.call_site), anything else an entry
 * from the runtime. Returns RL_PENDING.
 */
RL_RUNTIME_API int rl_core_miss(rl_ctx *c, uint8_t *mem, uint64_t target, uintptr_t host_ret);
/** @brief rl_miss_info of a miss entered from host_ret, as rl_core_miss classifies it. */
RL_RUNTIME_API rl_miss_info rl_core_miss_classify(rl_ctx *c, uint64_t target, uintptr_t host_ret);

struct rl_fn_hit;

/**
 * @brief Guest-layer hooks for stop reports. Each may be NULL.
 */
typedef struct rl_report_guest {
    /** @brief Copies n bytes of guest code or data at guest address a into out without faulting; false when a is not readable. */
    bool (*peek)(uint64_t a, void *out, size_t n);
    /** @brief Writes what lies at guest address a (region, bank, segment) into buf, or leaves it empty. */
    void (*where)(uint64_t a, char *buf, size_t n);
    /** @brief The width in bytes of the instruction words a report prints at a target (default 4). */
    uint32_t word_bytes;
    /**
     * @brief For a guest whose code at one address changes (a ROM bank
     * window): the lifted function at guest address a in the code mapped
     * now. Returns 1 with out filled, 0 when a is in such a window and no
     * function of the mapped code holds it, -1 when a is not in one (the
     * registered function maps answer). NULL for none.
     */
    int (*find)(uint64_t a, struct rl_fn_hit *out);
} rl_report_guest;

/**
 * @brief Writes where guest address a is, as reports name it, into buf: " <module>+0x<off>" when a module holds it and
 * " in <function>+0x<off>" when a lifted function does (each part only when known; "" when nothing is). Not
 * signal-safe.
 */
RL_RUNTIME_API void rl_report_place(uint64_t a, char *buf, size_t n);
/** @brief Reads n bytes of guest memory at a through the guest layer's peek (or module code by default); false when unreadable. */
RL_RUNTIME_API bool rl_report_peek(uint64_t a, void *out, size_t n);
/** @brief Sets the guest layer's report hooks (NULL for none). */
RL_RUNTIME_API void rl_report_set_guest(const rl_report_guest *g);
/** @brief Appends guest state to owner-only stop files. Return bytes used, excluding the terminator. */
typedef size_t (*rl_report_local_writer)(char *buf, size_t capacity);
RL_RUNTIME_API void rl_report_set_local_writer(rl_report_local_writer writer);
typedef bool (*rl_report_word_reader)(const rl_ctx *c, uint64_t addr, uint64_t *word);
typedef bool (*rl_report_fallthrough_check)(const rl_ctx *c, uint64_t site, uint64_t target);
RL_RUNTIME_API void rl_report_set_code_view(rl_report_word_reader reader, uint32_t word_bytes,
                                           rl_report_fallthrough_check is_fallthrough);
/**
 * @brief Adds one `key: value` header line to every stop report, such as
 * `relift`, `guest`, `mods` or `module` (`<name> base 0x<base> size 0x<size>
 * build <id>`). A key may repeat. Copies both; up to 64 lines.
 */
RL_RUNTIME_API void rl_report_info(const char *key, const char *value);

/** @brief Writes the path of the guest's recorded pipeline list (its keys file) to out; false when it has none. */
typedef bool (*rl_pipeline_list_fn)(char *out, size_t n);
/** @brief A guest that records the pipelines play built registers where (pipeline_list.c, Save my pipeline list). */
RL_RUNTIME_API void rl_pipeline_list_register(rl_pipeline_list_fn fn);
/** @brief True when the guest registered a pipeline list (the settings screen shows Save my pipeline list then). */
RL_RUNTIME_API bool rl_pipeline_list_available(void);
/**
 * @brief Save my pipeline list: the guest's recorded list and a report as a zip in the Downloads folder; true when
 * written, its path in out (n bytes, out may be NULL).
 */
RL_RUNTIME_API bool rl_pipeline_list_save(char *out, size_t n);
/** @brief Watches the action video.save_pipeline_list (once; rl_settings_declare_runtime calls it). */
RL_RUNTIME_API void rl_pipeline_list_start(void);
/** @brief Calls fn for each header line rl_report_info kept (the build stamp: version, game, mods, build digest, modules). */
RL_RUNTIME_API void rl_report_info_each(void (*fn)(void *user, const char *key, const char *value), void *user);
/**
 * @brief Copies the last `lines` log lines (at most 512 are kept, each cut to 319 characters; development builds
 * with the debug stub only) as text into out, oldest first, and returns the bytes written. Whole lines only.
 */
RL_RUNTIME_API size_t rl_log_tail(char *out, size_t size, size_t lines);
/**
 * @brief While fn is set, every log line that passes the level filter is also handed to it as tag and message (the
 * diagnostic snapshot sorts a window's profile lines into files). fn runs under the log lock and must not log. NULL
 * stops it. Development builds with the debug stub only.
 */
RL_RUNTIME_API void rl_log_tee(void (*fn)(void *user, const char *tag, const char *msg), void *user);
/** @brief Adds a module header line and the module range used for `name+0xoff` of any guest address. */
RL_RUNTIME_API void rl_report_module(const char *name, uint64_t base, uint64_t size, const char *build_id);
/** @brief Forgets the header lines and modules (tests). */
RL_RUNTIME_API void rl_report_reset(void);
/**
 * @brief Sets the folder stop reports are written to. Without one, reports
 * go to RELIFT_REPORT_DIR, else `reports` in the app's user folder when the
 * program names an app, else the working directory.
 */
RL_RUNTIME_API void rl_report_set_dir(const char *dir);
RL_RUNTIME_API uint32_t rl_stop_code(rl_ctx *c, const char *kind, const char *fmt, ...) RL_PRINTF(3, 4);
/**
 * @brief rl_stop_code with the transfer that missed: writes the stop report of kind with the formatted summary and m (NULL
 * for none), and returns the exit status for the caller to stop with.
 */
RL_RUNTIME_API uint32_t rl_stop_code_miss(rl_ctx *c, const char *kind, const rl_miss_info *m, const char *fmt, ...)
    RL_PRINTF(4, 5);
/**
 * @brief Writes a stop report: kind (such as "missed code") and the one-line
 * summary, the transfer of m when not NULL, the registers of c, the guest
 * and host backtraces. The report goes to a new file in the report folder
 * and to stderr (and the system log on Apple hosts). Formats into static
 * buffers, so it works with a corrupt heap. path receives the file written
 * (empty when none) when not NULL. Returns 0 when the file was written.
 */
RL_RUNTIME_API int rl_report_stop(rl_ctx *c, const char *kind, const char *summary, const rl_miss_info *m, char *path,
                                  size_t path_n);
/**
 * @brief Stops through rl_stop, adding detail only to the local report file, never to stdout, stderr or the system log.
 * The file is created with mode 0600 on POSIX. On Windows the inherited directory ACL applies; no private mode is set.
 */
RL_RUNTIME_API _Noreturn void rl_stop_local(const char *kind, const char *summary, const char *detail);
/**
 * @brief Writes text (len bytes) to `<prefix>-<date>-<time>[-<pid>].txt` in the report folder, omitting the PID
 * on WASI. Path (when not NULL) gets the file's path, empty when none was written. Returns 0 when the file was
 * written, nonzero when no file is written (a run that is not a shipped build, with no report folder set) or it could not be.
 */
RL_RUNTIME_API int rl_report_write(const char *prefix, const char *text, size_t len, char *path, size_t path_n);
/** @brief Writes an owner-only report in the normal report folder on POSIX hosts. */
RL_RUNTIME_API int rl_report_write_private(const char *prefix, const char *text, size_t len);
/**
 * @brief Works out the report folder ahead of a crash (the crash handler
 * cannot): rl_fault_install and rl_report_set_dir call it. Creates the
 * folder when report files are written at all.
 */
RL_RUNTIME_API void rl_report_prepare(void);
RL_RUNTIME_API void rl_emergency_report(const char *reason);

/**
 * @brief The thread entry of a guest that uses RL_PEND_REDIRECT: runs the
 * function at guest pc and, each time the host frames unwind with a redirect
 * record, runs the function at its target in a fresh frame. Returns RL_OK
 * when a function returns normally, or RL_PENDING with any other record
 * set.
 */
RL_RUNTIME_API int rl_run_from(rl_ctx *c, uint8_t *mem, uint64_t pc);

typedef struct rl_startup rl_startup;
RL_RUNTIME_API rl_startup *rl_startup_begin(void);
RL_RUNTIME_API rl_startup *rl_startup_replace(void);
RL_RUNTIME_API rl_startup *rl_startup_current(void);
RL_RUNTIME_API void rl_startup_read_barrier(void);
RL_RUNTIME_API int rl_startup_reject(rl_startup *tx);
RL_RUNTIME_API void rl_startup_abort(rl_startup *tx);
RL_RUNTIME_API int rl_startup_commit(rl_startup *tx);
RL_RUNTIME_API int rl_startup_units(rl_startup *tx, const rl_unit *const *units, uint32_t count);
RL_RUNTIME_API int rl_startup_flat(rl_startup *tx, uint64_t lo, uint64_t hi, const rl_unit *const *units, uint32_t count,
                                   const uint8_t *image_id);
RL_RUNTIME_API int rl_startup_windows(rl_startup *tx, const uint64_t *ranges, uint32_t range_count,
                                      const rl_unit *const *units, uint32_t count, const uint8_t *image_id);
RL_RUNTIME_API int rl_startup_maps(rl_startup *tx, const rl_unit *const *units, uint32_t count);
RL_RUNTIME_API int rl_startup_code_maps(rl_startup *tx, const rl_code_map *const *maps, uint32_t count, rl_fn cold_first);
RL_RUNTIME_API int rl_startup_set(rl_startup *tx, uint64_t addr, rl_fn fn);
typedef struct rl_startup_watch rl_startup_watch;
RL_RUNTIME_API rl_startup_watch *rl_startup_watch_begin(rl_startup *tx, rl_vm *vm, rl_cw_verify_fn *verify);
RL_RUNTIME_API int rl_startup_watch_file(rl_startup_watch *watch, uint64_t addr, uint64_t size);
RL_RUNTIME_API rl_fn rl_startup_find(rl_startup *tx, uint64_t addr);
RL_RUNTIME_API int rl_startup_defer(rl_startup *tx, void (*publish)(void *), void (*discard)(void *), void *data);

/** @brief Registers units into the dispatch table. Call after rl_core_init and before any guest thread starts. Returns 0 or -1 (a unit failed its checks). */
RL_RUNTIME_API int rl_units_register(const rl_unit *const *units, uint32_t count);
/**
 * @brief Checks each code map against its units and the dispatch table
 * (docs/abi.md section 5.1): every RL_CODE_HOT slot is an entry of the hot
 * unit and set, every RL_CODE_COLD slot set and no entry of the hot unit
 * (the cold unit's entries and ranges filled it), and every RL_CODE_TRAP
 * slot no hot entry and still empty. Trap slots stay empty, so a dispatch
 * there is a miss and the miss path reports the class.
 * Then, when cold_first is not NULL (a dev build), stores cold_first in
 * every RL_CODE_COLD slot, so the first dispatch to each is logged
 * (rl_core_cold). Call after every static unit is registered. Returns 0 or
 * -1 (a map failed its checks).
 */
RL_RUNTIME_API int rl_code_maps_register(const rl_code_map *const *maps, uint32_t count, rl_fn cold_first);
/** @brief The enum rl_code_class of guest address a in the registered code maps, with the map's module name in module when not NULL; -1 when no map covers a. */
RL_RUNTIME_API int rl_code_class(uint64_t a, const char **module);
/**
 * @brief The cold function of the RL_CODE_COLD slot of guest target, for a
 * CPU layer's cold_first of rl_code_maps_register: logs the first dispatch to
 * the slot with its module offset and puts the cold function back in it.
 * Returns NULL when target is not such a slot.
 */
RL_RUNTIME_API rl_fn rl_core_cold(uint64_t target);
/** @brief Widens the dispatch table to cover guest code [lo, hi), so units loaded later fit without moving it. Call before any guest thread starts. Returns 0 or -1. */
RL_RUNTIME_API int rl_dispatch_reserve(uint64_t lo, uint64_t hi);
RL_RUNTIME_API int rl_dispatch_reserve_with_maps(uint64_t lo, uint64_t hi, const rl_unit *const *units, uint32_t count);
/**
 * @brief Declares the guest's code as count ranges [ranges[2i], ranges[2i+1]) below 2^RL_CODE_WIN_BITS, for a guest
 * whose code lies far apart (relift/abi_core.h, code windows): the dispatch table then covers only the 4 MiB windows
 * those ranges touch, in address order, and every dispatch call takes guest addresses as before. Lifted code must be
 * built with RL_CODE_WINDOWS. Call once, after rl_core_init and before any reserve or unit. Code maps (cold copies)
 * are refused under windows. Returns 0 or -1.
 */
RL_RUNTIME_API int rl_dispatch_windows(const uint64_t *ranges, uint32_t count);
RL_RUNTIME_API int rl_units_register_flat(uint64_t lo, uint64_t hi, const rl_unit *const *units, uint32_t count,
                                         const uint8_t *image_id);
RL_RUNTIME_API int rl_units_register_windows(const uint64_t *ranges, uint32_t range_count, const rl_unit *const *units,
                                             uint32_t unit_count, const uint8_t *image_id);
/** @brief Sets the dispatch slot of guest address a to fn (NULL: a miss), for guest layers that bind code at run time. Returns 0, or -1 when a is outside the table or misaligned. */
RL_RUNTIME_API int rl_dispatch_set(uint64_t a, rl_fn fn);
/**
 * @brief Registers a hot-loaded unit (docs/abi.md section 6, step 5): checks
 * its ABI version, context size, image id and entries, adds its function
 * maps, then stores each entry into an empty table slot with a release
 * store (an RL_FN_OVERRIDE entry replaces). The table never moves. Returns
 * 0, or -1 with the reason in why. Callers hold the miss lock.
 */
RL_RUNTIME_API int rl_unit_add(const rl_unit *u, char *why, size_t n);
/** @brief The image id of the registered static units, or NULL when none carries one. */
RL_RUNTIME_API const uint8_t *rl_dispatch_image(void);
/**
 * @brief The dev-build miss path (docs/abi.md section 6, steps 1 to 5): under
 * the miss lock, asks relift over RELIFT_DEV_SOCKET for the code at m->target
 * (with its site and reason; never for a trap slot of a code map),
 * loads and registers the library it builds, and returns the function now
 * registered at target. fp_mode is the CPU layer's floating-point control
 * value for the request. Returns NULL after logging why when the dev path
 * fails, and always in a build without RL_HOTLOAD.
 */
RL_RUNTIME_API rl_fn rl_core_miss_load(rl_ctx *c, const rl_miss_info *m, uint32_t fp_mode);
/** @brief Sets the image id of the guest image set (RL_IMAGE_ID_BYTES bytes) that hot-loaded units must carry, for static units that carry none. NULL leaves it unset. */
RL_RUNTIME_API void rl_dispatch_set_image(const uint8_t *id);
/** @brief Drops the dispatch table (tests). */
RL_RUNTIME_API void rl_units_reset(void);
/** @brief Keeps a copy of the dispatch table for rl_dispatch_restore (first call only; later calls keep slots filled since). Returns 0 or -1. */
RL_RUNTIME_API int rl_dispatch_keep(void);
/** @brief As rl_dispatch_keep for the slots of guest [lo, lo+size) only: the code watch's cost per file mapping is its range, not the table (75M slots for an x86-64 program). rl_dispatch_drop keeps what it empties. 0 or -1. */
RL_RUNTIME_API int rl_dispatch_keep_range(uint64_t lo, uint64_t size);
/** @brief Slots read by the keeps so far (tests). */
RL_RUNTIME_API uint64_t rl_dispatch_keep_scanned(void);
/** @brief Empties the dispatch slots of guest [lo, lo+size). Lock-free: the code watch's fault hook calls it. */
RL_RUNTIME_API void rl_dispatch_drop(uint64_t lo, uint64_t size);
/** @brief Gives the dispatch slots of guest [lo, lo+size) the functions rl_dispatch_keep kept. */
RL_RUNTIME_API void rl_dispatch_restore(uint64_t lo, uint64_t size);
/** @brief Copies the dispatch view into c. */
RL_RUNTIME_API void rl_dispatch_view(rl_ctx *c);
/** @brief The registered function at guest address a, or NULL (host-side lookup; lifted code uses its CPU layer's inline one). */
RL_RUNTIME_API rl_fn rl_dispatch_find(uint64_t a);
/**
 * @brief Gives c a dispatch table of its own: count slots, one per code
 * granule from guest address lo, which stay the caller's. For a guest layer
 * whose CPUs see different code at the same addresses.
 */
RL_RUNTIME_API void rl_dispatch_own(rl_ctx *c, rl_fn *table, uint64_t lo, uint64_t count);
/** @brief The function at guest address a in c's own table (rl_dispatch_own), else as rl_dispatch_find; NULL for none. */
RL_RUNTIME_API rl_fn rl_dispatch_find_ctx(rl_ctx *c, uint64_t a);
/**
 * @brief Makes every host override entry (RL_FN_OVERRIDE without RL_FN_LIFTED) registered from now on dispatch through wrap instead of its own
 * function, which wrap finds with rl_dispatch_host_fn: a CPU layer's one funnel around host code entered from lifted code.
 * Call before the first unit is registered; NULL stops wrapping later registrations.
 */
RL_RUNTIME_API void rl_dispatch_set_host_wrap(rl_fn wrap);
/** @brief The host function of the wrapped override entry that covers guest address a, or NULL. Lock-free. */
RL_RUNTIME_API rl_fn rl_dispatch_host_fn(uint64_t a);
/** @brief The function of the registered pad entry (rl_unit.pads) at guest address a, or NULL. */
RL_RUNTIME_API rl_fn rl_dispatch_pad_entry(uint64_t a);
/**
 * @brief The function that resumes the guest at the target of c's pending unwind when no host frame owns the target
 * any more (docs/abi.md section 7, unwinds no frame takes): the outermost host entry of a context calls it with the
 * guest stack pointer sp when an RL_PEND_UNWIND record reaches it. It is the dispatch slot of pend.pc, or the pad
 * entry there when the slot is the CPU layer's pad_resume; NULL when pend is not an unwind, pend.sp is not sp, or
 * nothing but pad_resume or a miss is there. The caller clears pend, sets the pc to pend.pc and runs the function.
 */
RL_RUNTIME_API rl_fn rl_unwind_entry(rl_ctx *c, uint64_t sp, rl_fn pad_resume);

/** @brief The value in the layer rl_settings_save writes, including a pending frame value. False if unset. */
bool rl_settings_save_layer_text(const char *key, char *out, size_t size);

/** @brief True when an input script drives this run (relift/ports.h): it holds steps or follows a file. */
bool rl_ports_script_in_use(void);
/** @brief Labels and active keyboard bindings in declaration order. */
void rl_ports_key_legend(char *out, size_t size);
bool rl_ports_control_label(const char *port_id, const char *control_id, char *out, size_t size);

/** @brief Guest memory base used by runtime entries that get only a context. */
RL_RUNTIME_API uint8_t *rl_mem_base(void);
/** @brief Sets the guest memory base (the guest layer calls this after it reserves the space). */
RL_RUNTIME_API void rl_set_mem_base(uint8_t *base);

/** @brief Apply explicit --relift-set overrides without loading any additional settings layers. */
int rl_settings_apply_sets(int argc, char *const *argv);
struct rl_setting_def;
bool rl_settings_port_default(struct rl_setting_def *def, const char *text, char **binding);

typedef enum rl_file_save_result {
    RL_FILE_SAVE_FAILED,             /**< Not replaced; old image intact (or still absent). */
    RL_FILE_SAVE_COMMITTED,          /**< New image is visible and the durability checks succeeded. */
    RL_FILE_SAVE_DURABILITY_UNKNOWN, /**< New image is visible; durability could not be confirmed. */
    RL_FILE_SAVE_UNCHANGED,          /**< Old image was already identical and was not replaced. */
    RL_FILE_SAVE_CLEANUP_FAILED,     /**< Temporary could not be deleted; an exclusive image may already be visible. */
} rl_file_save_result;

/** @brief The requested image is already visible; do not retry on a durability warning. */
static inline bool rl_file_save_complete(rl_file_save_result result)
{
    return result == RL_FILE_SAVE_COMMITTED || result == RL_FILE_SAVE_DURABILITY_UNKNOWN ||
           result == RL_FILE_SAVE_UNCHANGED;
}

/** @brief Private transaction state; initialize with rl_file_save_begin, release with rl_file_save_end. */
typedef struct rl_file_save {
    FILE *file;
    const char *path;
    rl_file_save_result begin_error;
    bool retain_on_failure, quiet;
#if defined(_WIN32)
    wchar_t *target, *tmp;
#else
    char *tmp;
#endif
} rl_file_save;

/**
 * @brief Opens an exclusive temporary for replacing path (UTF-8 on Windows), using stage as the temporary
 * name prefix if non-NULL, otherwise path. Keep path alive until end. Do not close the returned stream;
 * end consumes it. If NULL is returned, end is optional and reports the begin outcome, including a cleanup failure.
 */
RL_RUNTIME_API FILE *rl_file_save_begin(rl_file_save *save, const char *path, const char *stage);
/** @brief Open an update transaction at a reserved, exact stage name (removes a stale stage first).
 * The caller must hold an interprocess lock that owns that name. */
FILE *rl_file_save_begin_recoverable(rl_file_save *save, const char *path, const char *stage);
/** @brief Adopt a safely opened existing stage. On failure, the caller still owns the stream. */
bool rl_file_save_resume_recoverable(rl_file_save *save, const char *path, const char *stage, FILE *file);
/** @brief Flush and sync staged contents without publishing. */
bool rl_file_save_sync(FILE *file);
/** @brief Discards a reserved stage name if it exists. Requires the same interprocess lock. */
bool rl_file_save_clear_recoverable(const char *stage);
/**
 * @brief If ok, flushes, syncs and closes the stream, then atomically replaces the destination.
 * Failures before replacement leave the previous image intact. Durability and cleanup failures log a warning.
 */
RL_RUNTIME_API rl_file_save_result rl_file_save_end(rl_file_save *save, bool ok);
rl_file_save_result rl_file_save_end_visible(rl_file_save *save, bool ok);
/** @brief Like rl_file_save_end, but discards an identical temporary without syncing or replacing the old file. */
RL_RUNTIME_API rl_file_save_result rl_file_save_end_if_changed(rl_file_save *save, bool ok);
RL_RUNTIME_API FILE *rl_file_save_begin_mkdirs(rl_file_save *save, const char *path);
typedef struct rl_file_save_guard {
    bool (*owns_stage)(const rl_file_save *, void *);
    bool (*can_publish)(void *);
    void *user;
    bool exclusive;
} rl_file_save_guard;
RL_RUNTIME_API rl_file_save_result rl_file_save_end_checked(rl_file_save *save, bool ok, const rl_file_save_guard *guard);
/** @brief Convert a path from the C main() argv encoding to the save API's encoding. */
RL_RUNTIME_API bool rl_file_save_cli_path(char *out, size_t size, const char *arg);
/* A Windows path can take up to three UTF-8 bytes per Windows UTF-16 code unit. */
#if defined(_WIN32)
#define RL_FILE_SAVE_PATH_CAP (32767u * 3u + 1u)
#else
#define RL_FILE_SAVE_PATH_CAP 4096
#endif
/** @brief Open a saved image for binary reading. Save paths are UTF-8 on Windows. */
RL_RUNTIME_API FILE *rl_file_save_open(const char *path);
#if defined(_WIN32)
RL_RUNTIME_API wchar_t *rl_file_save_wide_path(const char *path);
#endif
/** @brief Create missing parent directories of a save path in save-path encoding. */
RL_RUNTIME_API bool rl_file_save_make_parents(const char *path);
/** @brief Nonblocking exclusive lock on a stable sidecar inode. Zero on failure. */
RL_RUNTIME_API intptr_t rl_file_save_try_lock(const char *path);
/** @brief Close the lock handle; zero has no effect. Do not unlink the inode. */
RL_RUNTIME_API void rl_file_save_unlock(intptr_t lease);
/** @brief Atomically write a whole image, creating parent directories as needed. */
RL_RUNTIME_API rl_file_save_result rl_file_save_write(const char *path, const void *data, size_t len);
/** @brief Like rl_file_save_write, but fails if any entry already occupies path. */
RL_RUNTIME_API rl_file_save_result rl_file_save_write_exclusive(const char *path, const void *data, size_t len);

/** @brief Maps an ordered menu position to its stable setting index. */
uint32_t rl_settings_choice_at(const char *key, uint32_t position);
/** @brief Returns the short name in the effective Auto caption. */
const char *rl_settings_upscale_caption(uint32_t choice);
/** @brief Returns the automatic sample filter at the last presentation size, or -1 before presentation. */
int rl_post_auto_filter(void);
bool rl_post_pixel_art(void);
void rl_post_publish_screenfx(bool available);
void rl_post_publish_auto_filter(int filter);
void rl_fg_publish_auto_multiplier(uint32_t multiplier);

#endif
