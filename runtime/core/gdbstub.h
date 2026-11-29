/**
 * @file gdbstub.h
 * docgen:region overview
 * @brief A GDB remote-protocol server for guest state: gdb or lldb attach over
 * TCP and see guest threads, guest registers and guest memory by guest address
 * (.work/design/debug-stub.md). The core owns the protocol and the stop; a CPU
 * layer describes its registers with an rl_gdb_cpu, a guest layer lists its
 * threads with an rl_gdb_guest and calls rl_gdb_point at its safe points.
 *
 * Off unless the debug.gdb setting names a port; the server listens on
 * 127.0.0.1 only (on a phone, reach it with adb forward). Built where
 * RL_DEBUG_STUB is defined: this header defines it on Linux, Android and macOS
 * unless RL_NO_DEBUG_STUB is, which relift build sets for every player package
 * (an AppImage, a signed .app, an iOS app, a release-signed APK). Elsewhere
 * every call is an empty inline and the server is not in the program.
 * docgen:end
 */
#ifndef RELIFT_GDBSTUB_H
#define RELIFT_GDBSTUB_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if !defined(RL_NO_DEBUG_STUB) && !defined(RL_DEBUG_STUB) && !defined(_WIN32) &&                                      \
    !(defined(__APPLE__) && TARGET_OS_IPHONE) && !defined(__wasm__)
/** @brief The stub is built in. */
#define RL_DEBUG_STUB 1
#endif

/** @brief One guest call frame of a backtrace: its pc, and the sp and frame pointer it runs with. */
typedef struct rl_gdb_frame {
    uint64_t pc, sp, fp;
} rl_gdb_frame;

/** @brief Reads n bytes of guest memory at a into dst; false when the guest cannot read them. */
typedef bool (*rl_gdb_read_fn)(uint64_t a, void *dst, size_t n);

/** @brief A CPU layer's registers as gdb numbers them, described by its target XML. */
typedef struct rl_gdb_cpu {
    /** @brief The target description (target.xml), naming the architecture and every register in gdb's order. */
    const char *target_xml;
    /** @brief Number of registers. */
    uint32_t nregs;
    /** @brief Bytes of register n. */
    uint32_t (*reg_size)(uint32_t n);
    /** @brief Writes register n of c to out, reg_size(n) bytes in the target's byte order (big_endian). */
    void (*reg_read)(const rl_ctx *c, uint32_t n, uint8_t *out);
    /** @brief Sets register n of c from in, reg_size(n) bytes in the target's byte order. */
    void (*reg_write)(rl_ctx *c, uint32_t n, const uint8_t *in);
    /** @brief The guest pc of a stopped context, for stop replies and thread names. */
    uint64_t (*pc)(const rl_ctx *c);
    /** @brief The number of the pc register (8 bytes), which a breakpoint stop reports as the function's address. */
    uint32_t pc_reg;
    /** @brief Registers go over the wire big-endian (a big-endian guest), else little-endian. */
    bool big_endian;
    /**
     * @brief Fills out with the guest call frames of a stopped context whose pc is pc, innermost first, at most max,
     * reading guest memory with read; returns how many. NULL where the CPU keeps no frame chain.
     */
    uint32_t (*frames)(const rl_ctx *c, uint64_t pc, rl_gdb_frame *out, uint32_t max, rl_gdb_read_fn read);
} rl_gdb_cpu;

/** @brief One guest thread as the guest layer reports it. */
typedef struct rl_gdb_thread {
    /** @brief The guest's thread id, above 0. */
    uint64_t id;
    /** @brief Its context. */
    rl_ctx *ctx;
    /** @brief The guest core it holds, or -1. */
    int32_t core;
    /** @brief True while it may be running lifted code (it holds a core); false when it waits in the runtime. */
    bool running;
    /**
     * @brief For a waiting thread whose context does not hold its pc: the guest pc it resumes at (pc_exact), or the
     * next pc of its last sync point (registers exact, pc from before its current access); has_pc false otherwise.
     */
    bool has_pc, pc_exact;
    uint64_t pc;
    /**
     * @brief The register layer of this thread's CPU, or NULL for the server's. It numbers registers as the server's
     * target description does; ctx is then whatever that layer reads (a coprocessor's own state).
     */
    const struct rl_gdb_cpu *cpu;
} rl_gdb_thread;

/** @brief A guest layer's side of the stub. */
typedef struct rl_gdb_guest {
    /** @brief Fills up to max threads into out and returns how many there are. */
    uint32_t (*threads)(rl_gdb_thread *out, uint32_t max);
    /** @brief The guest address space, for memory reads and writes, or NULL when mem_read and mem_write are set. */
    struct rl_vm *vm;
    /**
     * @brief Reads n bytes at guest address a into dst without side effects (a register read never clears a flag or
     * pops a queue); returns how many it read from the start. NULL: read vm.
     */
    size_t (*mem_read)(uint64_t tid, uint64_t a, uint8_t *dst, size_t n);
    /**
     * @brief Writes n bytes at guest address a as the guest's own stores would; false where it cannot. NULL: write vm.
     * Both callbacks get the id of the thread the debugger selected, for guests whose CPUs see different maps.
     */
    bool (*mem_write)(uint64_t tid, uint64_t a, const uint8_t *src, size_t n);
    /**
     * @brief The guest runs on a cycle clock whose own events bring it to a sync point often (rl_sync): a stop waits
     * for that and leaves the budget alone, since ending the budget early would move the guest's clock.
     */
    bool clocked;
    /**
     * @brief The guest's threads take turns on one host thread (fibers of one scheduler): a stop is complete once one
     * of them parks, since no other can run until it resumes.
     */
    bool one_runs;
    /**
     * @brief Breakpoints (Z0, Z1) are at guest pcs: the lifted code checks them at each instruction boundary and at
     * each function entry (RL_E_BP in the emitted code), and the stop is at the instruction about to run. False:
     * breakpoints are at lifted function entries, trapped on the host.
     */
    bool pc_breaks;
    /**
     * @brief Write watchpoints (Z2) are checked by the guest's own bus: it calls rl_gdb_watch_write from each guest
     * store, and the stop is at the instruction boundary after the store. False: pages of vm are protected on the host.
     */
    bool bus_watch;
    /**
     * @brief For bus_watch guests: sets *bus to the address the guest's stores report for the debugger's address a (a
     * physical address for a guest with a virtual address space), or returns false where a cannot be watched. NULL:
     * the same address.
     */
    bool (*watch_addr)(uint64_t tid, uint64_t a, uint64_t *bus);
} rl_gdb_guest;

#if defined(RL_DEBUG_STUB)
/** @brief Nonzero while the debugger wants every guest thread stopped; read at safe points. */
extern RL_RUNTIME_API int rl_gdb_stopping;
/**
 * @brief Starts the server when debug.gdb names a port: a host thread listens on 127.0.0.1:<port>. Returns true
 * when it listens. With debug.gdb_wait set, the call returns only once a debugger attached and continued.
 */
RL_RUNTIME_API bool rl_gdb_start(const rl_gdb_cpu *cpu, const rl_gdb_guest *guest);
/** @brief Parks the calling guest thread while the debugger holds the guest stopped. exact: c's registers are current. */
RL_RUNTIME_API void rl_gdb_park(rl_ctx *c, bool exact);
/** @brief Parks the calling guest thread as rl_gdb_park does, with exact registers and its guest pc at pc. */
RL_RUNTIME_API void rl_gdb_park_at(rl_ctx *c, uint64_t pc);
/** @brief A guest store of len bytes at addr (bus_watch guests call it from their write function; cheap unarmed). */
static inline void rl_gdb_watch_write(uint64_t addr, uint64_t len)
{
    if (__builtin_expect(__atomic_load_n(&rl_gdb_watch_armed, __ATOMIC_RELAXED), 0))
        rl_gdb_watch_note(addr, len);
}
/** @brief A safe point: c's registers are exact when exact is true. Parks while the debugger holds the guest stopped. */
static inline void rl_gdb_point(rl_ctx *c, bool exact)
{
    if (__builtin_expect(__atomic_load_n(&rl_gdb_stopping, __ATOMIC_RELAXED), 0))
        rl_gdb_park(c, exact);
}
/** @brief A safe point with exact registers whose guest pc is pc (a sync point's next instruction). */
static inline void rl_gdb_point_at(rl_ctx *c, uint64_t pc)
{
    if (__builtin_expect(__atomic_load_n(&rl_gdb_stopping, __ATOMIC_RELAXED), 0))
        rl_gdb_park_at(c, pc);
}
#else
/** @brief Without the stub nothing listens or traces; says so on the log when debug.gdb or debug.trace_fn asks. */
RL_RUNTIME_API bool rl_gdb_start(const rl_gdb_cpu *cpu, const rl_gdb_guest *guest);
static inline void rl_gdb_point(rl_ctx *c, bool exact)
{
    (void)c;
    (void)exact;
}
static inline void rl_gdb_point_at(rl_ctx *c, uint64_t pc)
{
    (void)c;
    (void)pc;
}
static inline void rl_gdb_watch_write(uint64_t addr, uint64_t len)
{
    (void)addr;
    (void)len;
}
#endif

#endif
