/**
 * @file relift/arm64/native.h
 * @brief Native execution of A64 guest code on an arm64 host: the guest's own
 * instructions run on the host CPU, with guest addresses equal to host
 * addresses (rl_vm_init_identity). A build-time patch table turns every
 * instruction that would reach the host (SVC, system registers the host
 * reads differently or traps, and x18 on hosts that clobber it) into a
 * branch to an island stub; the stubs end here. Design and limits:
 * .work/design/016-native-exec.md. Not part of the lifted-code ABI.
 */
#ifndef RELIFT_ARM64_NATIVE_H
#define RELIFT_ARM64_NATIVE_H

#include <relift/arm64/abi.h>

#include <stdint.h>

/** @brief What a trap site of the patch table does (rl_arm64_native_site.kind). */
enum rl_arm64_native_kind {
    /** @brief SVC #arg: the guest layer's system call (rl_svc). */
    RL_NATIVE_SVC = 1,
    /** @brief MRS Xarg, CNTPCT_EL0 or CNTVCT_EL0: the guest's counter (rl_mrs_cntpct). */
    RL_NATIVE_CNTPCT = 2,
    /** @brief MRS Xarg, CNTFRQ_EL0 (rl_mrs_cntfrq). */
    RL_NATIVE_CNTFRQ = 3,
    /** @brief MRS Xarg, CTR_EL0: the guest CPU's value (RL_CTR_EL0); some hosts trap the read. */
    RL_NATIVE_CTR = 4,
    /** @brief An instruction the guest CPU does not have or that must not reach the host: arg is the word (rl_undefined). */
    RL_NATIVE_UNDEF = 5,
    /** @brief The exit stub: the guest returned to the address its host entry gave it. */
    RL_NATIVE_EXIT = 6,
    /** @brief A patched function entry: the host call table's entry arg runs (rl_arm64_native_set_hooks). */
    RL_NATIVE_ENTRY = 7,
    /** @brief Guest TPIDR_EL0 or TPIDRRO_EL0 move (arg is the instruction) when tp_off is zero. */
    RL_NATIVE_THREAD_REGISTER = 8,
    RL_NATIVE_BANK = 9 /**< A host call through a native bank, not a patch-table site. */
};

/** @brief A host call for a patched function entry: guest registers in c (arguments x0..x7), guest memory at mem. */
typedef uint64_t (*rl_arm64_native_hook_fn)(rl_ctx *c, uint8_t *mem, void *user);

/** @brief The return convention of a native entry hook. */
enum rl_arm64_native_action {
    RL_NATIVE_CONTINUE = 0, /**< Run the displaced instruction after the host call. */
    RL_NATIVE_REPLACE = 1, /**< Return the host result in x0 instead of entering the function. */
    RL_NATIVE_MOD = 2      /**< A bundled entry hook: nonzero requests rl_return, with results already in c. */
};

/** @brief One host call table entry. */
typedef struct rl_arm64_native_hook {
    /** @brief The call; NULL entries are invalid. */
    rl_arm64_native_hook_fn fn;
    /** @brief Passed to fn. */
    void *user;
    /** @brief One rl_arm64_native_action. */
    uint32_t action;
} rl_arm64_native_hook;

/** @brief One trap site: the patched instruction and the stub label the trap returns through. */
typedef struct rl_arm64_native_site {
    /** @brief enum rl_arm64_native_kind. */
    uint32_t kind;
    /** @brief SVC immediate, destination register, or the instruction word for RL_NATIVE_UNDEF. */
    uint32_t arg;
    /** @brief Guest address of the patched instruction (offset from the module base in a build's table). */
    uint64_t pc;
    /** @brief Guest address of the stub's return label: restores the scratch pair and branches to pc + 4. */
    uint64_t ret;
} rl_arm64_native_site;

/** @brief Island slot block filled at load: the trap entry and the offset of the per-thread slot from the thread pointer. */
typedef struct rl_arm64_native_slots {
    /** @brief Host address of rl_arm64_native_trap. */
    uint64_t trap;
    /** @brief Offset from the host thread pointer (TPIDR_EL0) to the thread's slot; zero selects the native register trap. */
    int64_t tp_off;
} rl_arm64_native_slots;

/**
 * @brief Adds a module's trap sites; pc and ret are offsets that base is added to. Returns 0, or -1 when out of
 * memory or when called on a host that cannot run A64 code.
 */
RL_RUNTIME_API int rl_arm64_native_add_sites(const rl_arm64_native_site *sites, uint32_t count, uint64_t base);
/** @brief Sets the host call table RL_NATIVE_ENTRY sites index (copied). Returns 0, or -1 when out of memory. */
RL_RUNTIME_API int rl_arm64_native_set_hooks(const rl_arm64_native_hook *hooks, uint32_t count);

/** @brief Traps taken so far by site kind (RL_NATIVE_SVC ... RL_NATIVE_BANK), every thread together; 0 for
 * a kind out of range. Each is a full register save and reload (rl_arm64_native_trap), so the counts size the cost of
 * the sites left in guest code: the runtime logs them every 2^20 traps. */
RL_RUNTIME_API uint64_t rl_arm64_native_trap_count(uint32_t kind);

/** @brief Traps taken at the patched instruction at guest address pc (RELIFT_NATIVE_TRAPS=1 logs the hottest every 2^20 traps). */
RL_RUNTIME_API uint64_t rl_arm64_native_site_hits(uint64_t pc);

/** @brief Host->guest entries so far at guest pc (summed over callers), for RELIFT_NATIVE_TRAPS runs. */
RL_RUNTIME_API uint64_t rl_arm64_native_entry_hits(uint64_t pc);
/** @brief Notes one host->guest entry at pc from return address ra. */
RL_RUNTIME_API void rl_arm64_native_note_entry(uint64_t pc, uint64_t ra);

/**
 * @brief Claims a thread's Bionic TLS slot for its native-thread record nt, so the inline thread-register stubs find
 * the context through the thread pointer on Android (a dlopened library has no TLS offset of its own). A free slot,
 * the record's own or one a thread of an earlier life of this thread pointer left (known(value) nonzero) is taken;
 * a value some other library put there is left alone. Returns 0 when claimed, -1 when the slot is foreign.
 */
RL_RUNTIME_API int rl_arm64_native_tls_claim(void **slot, void *nt, int (*known)(const void *value));
/** @brief Static file-backed host-call island: 1024 four-byte entries, with the trap pointer on the following page. */
#define RL_NATIVE_BANK_SIZE 0x4000u
/** @brief Register the entries for a host-call island at base. The entries live for the run. Returns its RX image or NULL. */
RL_RUNTIME_API const void *rl_arm64_native_bank(uint64_t base, const rl_fn_entry *entries, uint32_t count);
/** @brief Sets the guest address of the exit stub, the return address a host entry hands the guest. */
RL_RUNTIME_API void rl_arm64_native_set_exit(uint64_t addr);
/**
 * @brief Sets the guest layer's system call handler (its rl_svc) that an RL_NATIVE_SVC site calls: the CPU layer
 * links no guest, so the guest that runs native code hands it over. Without one a system call site stops the guest.
 */
RL_RUNTIME_API void rl_arm64_native_set_svc(int (*svc)(rl_ctx *c, uint8_t *mem, uint32_t imm));
/** @brief Fills an island's slot block for this host. Returns 0, or -1 when the host cannot run A64 code. */
RL_RUNTIME_API int rl_arm64_native_slots_fill(rl_arm64_native_slots *s);
/**
 * @brief Dispatch target for native code: runs the guest from c->pc on the host CPU until it leaves through a trap
 * that ends the entry. Returns RL_PENDING with the pending record set, or the guest address the guest returned to.
 */
RL_RUNTIME_API uint64_t rl_arm64_native_enter(rl_ctx *c, uint8_t *mem);
/**
 * @brief Registers [lo, hi) as native guest code (a module's text or island), which the preemption signal may
 * interrupt and save; installs the signal on first use. Returns 0, or -1 on a host that cannot run A64 code.
 */
RL_RUNTIME_API int rl_arm64_native_add_code(uint64_t lo, uint64_t hi);
/**
 * @brief Makes every host system call whose instruction lies in [lo, hi) (the guest space) stop the guest with a
 * fatal error naming it, for every thread of the process (seccomp). Returns 0, or -1 when the host cannot.
 */
RL_RUNTIME_API int rl_arm64_native_guard(uint64_t lo, uint64_t hi);
/** @brief True on a host that can run A64 guest code natively. */
RL_RUNTIME_API int rl_arm64_native_host(void);

#endif
